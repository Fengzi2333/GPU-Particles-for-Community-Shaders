param([Parameter(Mandatory=$true)][ValidatePattern('^warp-[A-Za-z0-9_-]+$')][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-facing-fix\$Run"
if(Test-Path -LiteralPath $out){throw "Refusing to overwrite evidence: $out"}
New-Item -ItemType Directory -Path "$out\sources\shaders","$out\sources\host","$out\sources\generated","$out\production","$out\old-false" | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$tracked=New-Object System.Collections.Generic.List[object]
$shaderFiles=@{}
$includeEdges=New-Object System.Collections.Generic.List[object]
$shaderRoot=Join-Path $out 'sources\shaders'
$includeRoots=@((Join-Path $root 'CommunityShaders\package\Shaders'),(Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders'))
$includeRoots+=@(Get-ChildItem -LiteralPath (Join-Path $root 'CommunityShaders\features') -Directory | Sort-Object Name | ForEach-Object {Join-Path $_.FullName 'Shaders'} | Where-Object {Test-Path -LiteralPath $_ -PathType Container})
$includeRoots=@($includeRoots | Select-Object -Unique)
function Text([string]$Path,[string]$Value){[IO.File]::WriteAllText($Path,$Value,$utf8)}
function Csv([string]$Path,$Rows){Text $Path ((@($Rows | ConvertTo-Csv -NoTypeInformation) -join "`r`n")+"`r`n")}
function Relative([string]$Path,[string]$Base){return $Path.Substring($Base.Length).TrimStart('\','/')}
function Freeze([string]$From,[string]$To){
 $before=(Get-FileHash -LiteralPath $From -Algorithm SHA256).Hash
 New-Item -ItemType Directory -Path (Split-Path -Parent $To) -Force | Out-Null
 Copy-Item -LiteralPath $From -Destination $To
 $frozen=(Get-FileHash -LiteralPath $To -Algorithm SHA256).Hash
 if($before -ne $frozen){throw "Input changed while freezing: $From"}
 $tracked.Add([pscustomobject]@{Source=(Relative $From $root);Snapshot=(Relative $To $out);SHA256=$frozen})
}
function Resolve-Include([string]$Including,[string]$Name){
 $candidates=@((Join-Path (Split-Path -Parent $Including) $Name))
 $candidates+=@($includeRoots | ForEach-Object {Join-Path $_ $Name})
 foreach($candidate in $candidates){
  if(!(Test-Path -LiteralPath $candidate -PathType Leaf)){continue}
  $resolved=(Resolve-Path -LiteralPath $candidate).Path
  foreach($base in $includeRoots){
   if($resolved.StartsWith($base+'\',[StringComparison]::OrdinalIgnoreCase)){
    return [pscustomobject]@{Source=$resolved;Virtual=(Relative $resolved $base)}
   }
  }
  throw "Include escaped production shader roots: $resolved"
 }
 throw "Unresolved quoted include '$Name' from '$Including'"
}
function Freeze-Shader([string]$From,[string]$Virtual){
 $key=$Virtual.Replace('/','\')
 if($shaderFiles.ContainsKey($key)){
  if($shaderFiles[$key] -ne $From){throw "Ambiguous shader virtual path: $Virtual"}
  return
 }
 $shaderFiles[$key]=$From
 $to=Join-Path $shaderRoot $key
 Freeze $From $to
 # Snapshot a conservative quoted-include closure, including inactive branches.
 # All actual fxc includes must subsequently resolve inside this frozen tree.
 $content=[IO.File]::ReadAllText($to)
 foreach($match in [regex]::Matches($content,'(?m)^\s*#\s*include\s*"([^"\r\n]+)"')){
  $name=$match.Groups[1].Value
  $included=Resolve-Include $From $name
  $includeEdges.Add([pscustomobject]@{Including=$key;Include=$name;Resolved=$included.Virtual})
  Freeze-Shader $included.Source $included.Virtual
 }
}
function Native([string]$Program,[string[]]$Arguments,[string]$Name){
 $quoted=@($Arguments | ForEach-Object {'"'+$_+'"'})
 Text "$out\$Name.command.txt" ($Program+' '+($quoted -join ' '))
 $process=Start-Process -FilePath $Program -ArgumentList $quoted -WorkingDirectory $out -RedirectStandardOutput "$out\$Name.stdout.log" -RedirectStandardError "$out\$Name.stderr.log" -PassThru -NoNewWindow
 # Keep the real process handle alive; PS 5.1 otherwise sometimes loses ExitCode.
 $handle=$process.Handle
 $process.WaitForExit()
 $code=$process.ExitCode
 if($null -eq $code){throw "Missing native exit code: $Name"}
 Text "$out\$Name.exit.txt" ([string]$code)
 # Normalize process logs to UTF-8 without BOM, preserving all raw stdout/stderr text.
 foreach($suffix in @('stdout','stderr')){
  $path="$out\$Name.$suffix.log"
  $value=[IO.File]::ReadAllText($path)
  Text $path $value
 }
 Write-Host "$Name EXIT=$code"
 return [int]$code
}
function Verify-FrozenInputs{
 $after=foreach($entry in $tracked){
  $original=(Get-FileHash -LiteralPath (Join-Path $root $entry.Source) -Algorithm SHA256).Hash
  $snapshot=(Get-FileHash -LiteralPath (Join-Path $out $entry.Snapshot) -Algorithm SHA256).Hash
  [pscustomobject]@{Source=$entry.Source;Snapshot=$entry.Snapshot;Before=$entry.SHA256;OriginalAfter=$original;SnapshotAfter=$snapshot;Unchanged=($original -eq $entry.SHA256 -and $snapshot -eq $entry.SHA256)}
 }
 Csv "$out\source_after.csv" $after
 if(@($after | Where-Object {!$_.Unchanged}).Count){throw 'Frozen or original input changed during the regression'}
}
$failed=$true
try{
 Freeze-Shader (Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshRenderVS.hlsl') 'GPUParticles\MeshRenderVS.hlsl'
 Freeze-Shader (Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshRenderPS.hlsl') 'GPUParticles\MeshRenderPS.hlsl'
 foreach($name in @('mesh_facing_probe.cpp','run_mesh_facing_probe.ps1')){Freeze (Join-Path $PSScriptRoot $name) "$out\sources\host\$name"}
 $integration=Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshIntegration.h'
 $integrationSnapshot=Join-Path $out 'sources\GPUParticlesMeshIntegration.h'
 Freeze $integration $integrationSnapshot
 $integrationText=[IO.File]::ReadAllText($integrationSnapshot)
 # Extract the descriptor verbatim through (but not including) its exact production Create call.
 $pattern='(?s)D3D11_RASTERIZER_DESC\s+raster\s*\{\s*\}\s*;(?:(?!D3D11_RASTERIZER_DESC).)*?(?=\s*DX::ThrowIfFailed\(globals::d3d::device->CreateRasterizerState\(&raster,\s*runtime\.rasterizer\.put\(\)\)\);)'
 $matches=[regex]::Matches($integrationText,$pattern)
 if($matches.Count -ne 1){throw 'Production rasterizer extraction anchor is missing or ambiguous'}
 $snippet=$matches[0].Value
 Text "$out\rasterizer-exact-fragment.txt" $snippet
 $integrationHash=(Get-FileHash -LiteralPath $integrationSnapshot -Algorithm SHA256).Hash
 $header="#pragma once`ninline constexpr const char* ProductionMeshIntegrationSHA256 = `"$integrationHash`";`ninline D3D11_RASTERIZER_DESC ProductionMeshRasterizerDesc()`n{`n$snippet`nreturn raster;`n}`n"
 Text "$out\sources\generated\production_mesh_rasterizer.h" $header
 Csv "$out\source_before.csv" $tracked
 Csv "$out\include_edges.csv" $includeEdges
 # Publish the frozen hashes BEFORE invoking any compiler. No HEAD or AIO shader input.
 $frozen=@(Get-ChildItem -LiteralPath "$out\sources" -Recurse -File | Sort-Object FullName | ForEach-Object {[pscustomobject]@{Path=(Relative $_.FullName $out);SHA256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}})
 Csv "$out\frozen_inputs_sha256.csv" $frozen
 $frozenByPath=@{};foreach($entry in $frozen){$frozenByPath[$entry.Path]=$entry.SHA256}
 Text "$out\contract.txt" @'
Production VS and PS, directly linked; no fixture shader and no forged meshFlags.
CCW/outward cube, six separate face tests per scene, no depth test or blending.
Eight engine-handed views (det=-1), including supplied rounded engine rotation.
Positive X/Y perspective, positive-Z forward, nonzero absolute camera and model origin.
Nine scales: identity plus all eight +/- XYZ combinations at nonuniform magnitudes 1.3/0.8/1.7.
Single-sided near coverage must equal DoubleSided; single-sided far coverage must be zero.
Explicit DoubleSided must draw both orientations. Alpha=0.5, Unlit; no lighting-frame acceptance claim.
Same-draw production legacy billboard mask must equal billboard-only mask (alpha=0.75).
old-false uses identical bytecode/resources/oracles, changing only extracted FrontCounterClockwise to FALSE.
Negative result must be exit 2 with failed SINGLE_SIDED_COVERAGE assertions, never counted as a positive pass.
.f32 images contain row-major 192x192 little-endian float alpha, no header.
billboard-masks.u8 contains 72 consecutive row-major 192x192 masks, one byte per pixel.
Old/new billboard masks must match exactly (length and SHA256), not only pixel counts.
The frozen quoted-include closure is conservative; fxc /Vi logs preserve the actual opened include trace.
actual_include_closure.csv checks every opened shader against its pre-compilation frozen SHA256.
'@
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community'
 Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
 Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
 $fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 $code=Native 'cl.exe' @('/nologo','/Bv','/std:c++20','/EHsc','/O2','/W4','/WX','/fp:precise',"/I$out\sources\generated","/Fo$out\host.obj","/Fd$out\host.pdb","/Fe$out\mesh_facing_probe.exe","$out\sources\host\mesh_facing_probe.cpp",'/link','d3d11.lib') 'host-compile'
 if($code -ne 0){throw 'Isolated WARP probe compilation failed'}
 foreach($stage in @('vs','ps')){
  $name=if($stage -eq 'vs'){'MeshRenderVS'}else{'MeshRenderPS'}
  $arguments=@('/nologo','/T',"${stage}_5_0",'/E','main','/O3','/Ges','/Vi','/I',$shaderRoot,'/Fo',"$out\mesh-$stage.bin")
  if($stage -eq 'vs'){$arguments+=@('/D','GPUPARTICLES_SORTED_LIST=1')}else{$arguments+=@('/D','PSHADER=1')}
  $arguments+=@("$shaderRoot\GPUParticles\$name.hlsl")
  $code=Native $fxc $arguments "$stage-compile"
  if($code -ne 0){throw "Production $stage compilation failed"}
 }
 $actualIncludes=@(foreach($stage in @('vs','ps')){
  $name=if($stage -eq 'vs'){'MeshRenderVS'}else{'MeshRenderPS'}
  $trace=[IO.File]::ReadAllText("$out\$stage-compile.stdout.log")+[IO.File]::ReadAllText("$out\$stage-compile.stderr.log")
  $resolved=[regex]::Matches($trace,'(?m)^Resolved to \[([^\]\r\n]+)\]')
  if(!$resolved.Count){throw "No actual include trace from $stage"}
  $paths=@("$shaderRoot\GPUParticles\$name.hlsl")+@($resolved | ForEach-Object {$_.Groups[1].Value})
  foreach($path in @($paths | Sort-Object -Unique)){
   $full=[IO.Path]::GetFullPath($path)
   if(!$full.StartsWith($shaderRoot+'\',[StringComparison]::OrdinalIgnoreCase)){throw "Compiler include escaped frozen tree: $full"}
   $relative=Relative $full $out
   $before=$frozenByPath[$relative]
   $after=(Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash
   if(!$before -or $before -ne $after){throw "Actual include was not frozen before compilation: $relative"}
   [pscustomobject]@{Stage=$stage;Path=$relative;SHA256BeforeCompile=$before;SHA256AfterCompile=$after}
  }
 })
 Csv "$out\actual_include_closure.csv" $actualIncludes
 $productionExit=Native "$out\mesh_facing_probe.exe" @($out,"$out\production",'production') 'production-run'
 # Always retain the historical failure, even if the production candidate is unexpectedly red.
 $negativeExit=Native "$out\mesh_facing_probe.exe" @($out,"$out\old-false",'old-false') 'old-false-run'
 $positive=if(Test-Path -LiteralPath "$out\production\summary.json"){[IO.File]::ReadAllText("$out\production\summary.json") | ConvertFrom-Json}else{$null}
 $negative=if(Test-Path -LiteralPath "$out\old-false\summary.json"){[IO.File]::ReadAllText("$out\old-false\summary.json") | ConvertFrom-Json}else{$null}
 $negativeAccepted=$negativeExit -eq 2 -and $null -ne $negative -and $negative.coverageFailures -gt 0 -and $negative.failures -eq $negative.coverageFailures
 $positiveAccepted=$productionExit -eq 0 -and $null -ne $positive -and $positive.pass -and $positive.failures -eq 0
 $legacyEqual=$false
 $legacyHash=$null
 if($null -ne $positive -and $null -ne $negative){
  $positiveMasks=Get-Item -LiteralPath "$out\production\billboard-masks.u8"
  $negativeMasks=Get-Item -LiteralPath "$out\old-false\billboard-masks.u8"
  $legacyHash=(Get-FileHash -LiteralPath $positiveMasks.FullName -Algorithm SHA256).Hash
  $legacyEqual=$positiveMasks.Length -eq 192*192*$positive.legacyCases -and $positiveMasks.Length -eq $negativeMasks.Length -and $legacyHash -eq (Get-FileHash -LiteralPath $negativeMasks.FullName -Algorithm SHA256).Hash
 }
 $suite=[ordered]@{ProductionPassed=$positiveAccepted;ProductionExit=$productionExit;Production=$positive;OldFalseRejectedBySameCoverageOracle=$negativeAccepted;OldFalseExit=$negativeExit;OldFalseExpectedExit=2;Negative=$negative;OldNewBillboardMasksIdentical=$legacyEqual;BillboardMaskSHA256=$legacyHash;IntegrationSHA256=$integrationHash;ShaderSnapshotFiles=$shaderFiles.Count;ActualIncludeStageFiles=$actualIncludes.Count}
 Text "$out\suite.json" ($suite | ConvertTo-Json -Depth 6)
 Verify-FrozenInputs
 foreach($entry in $frozen){if((Get-FileHash -LiteralPath (Join-Path $out $entry.Path) -Algorithm SHA256).Hash -ne $entry.SHA256){throw "Frozen input mutated: $($entry.Path)"}}
 if(!$positiveAccepted -or !$negativeAccepted -or !$legacyEqual){throw 'Facing coverage suite failed; inspect suite.json and raw run logs'}
 $failed=$false
}catch{
 Text "$out\runner-error.txt" ($_ | Out-String)
 Write-Host $_
}finally{
 $artifacts=@(Get-ChildItem -LiteralPath $out -Recurse -File | Where-Object {$_.Name -ne 'artifact_sha256.csv'} | Sort-Object FullName | ForEach-Object {[pscustomobject]@{Path=(Relative $_.FullName $out);SHA256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}})
 Csv "$out\artifact_sha256.csv" $artifacts
}
if($failed){Write-Host "MESH_FACING_SUITE=FAIL $out";exit 2}
Write-Host "MESH_FACING_SUITE=PASS $out"
exit 0
