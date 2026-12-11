param([Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-opaque-fix\pixel-$Run"
$baseline=Join-Path $root 'CommunityShaders\build\ALL\mesh-opaque-fix\baseline01\source'
if(Test-Path -LiteralPath $out){throw "Refusing to overwrite evidence: $out"}
if(!(Test-Path -LiteralPath "$baseline\CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshRenderPS.hlsl")){throw 'Required pre-fix full-source baseline01 snapshot is absent'}
New-Item -ItemType Directory -Path "$out\sources\current\shaders","$out\sources\baseline\shaders","$out\sources\host","$out\sources\generated","$out\sources\provenance","$out\production","$out\negative-alpha","$out\negative-depth" | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$tracked=New-Object System.Collections.Generic.List[object]
$includeEdges=New-Object System.Collections.Generic.List[object]
$compiles=New-Object System.Collections.Generic.List[object]
function Text([string]$Path,[string]$Value){[IO.File]::WriteAllText($Path,$Value,$utf8)}
function Csv([string]$Path,$Rows){Text $Path ((@($Rows | ConvertTo-Csv -NoTypeInformation) -join "`r`n")+"`r`n")}
function Relative([string]$Path,[string]$Base){return $Path.Substring($Base.Length).TrimStart('\','/')}
function Freeze([string]$From,[string]$To){
 $before=(Get-FileHash -LiteralPath $From -Algorithm SHA256).Hash
 New-Item -ItemType Directory -Path (Split-Path -Parent $To) -Force | Out-Null
 Copy-Item -LiteralPath $From -Destination $To
 $hash=(Get-FileHash -LiteralPath $To -Algorithm SHA256).Hash
 if($hash -ne $before){throw "Input changed while freezing: $From"}
 $tracked.Add([pscustomobject]@{Source=(Relative $From $root);Snapshot=(Relative $To $out);SHA256=$hash})
}
function Freeze-Tree([string]$Base,[string]$Domain,[string[]]$Entries){
 $shaderRoot=Join-Path $out "sources\$Domain\shaders"
 $roots=@((Join-Path $Base 'CommunityShaders\package\Shaders'),(Join-Path $Base 'CommunityShaders\features\GPUParticles\Shaders'))
 $roots+=@(Get-ChildItem -LiteralPath (Join-Path $Base 'CommunityShaders\features') -Directory | Sort-Object Name | ForEach-Object {Join-Path $_.FullName 'Shaders'} | Where-Object {Test-Path -LiteralPath $_ -PathType Container})
 if($Domain -eq 'baseline'){
  # baseline01 captured the changed GPUParticles domain, not every common include.
  # Missing files are explicit shared read-only dependencies, snapshotted identically
  # in both domains NOW. This is reconstruction, not an old upload/full-tree capture.
  $roots+=@((Join-Path $root 'CommunityShaders\package\Shaders'),(Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders'))
  $roots+=@(Get-ChildItem -LiteralPath (Join-Path $root 'CommunityShaders\features') -Directory | Sort-Object Name | ForEach-Object {Join-Path $_.FullName 'Shaders'} | Where-Object {Test-Path -LiteralPath $_ -PathType Container})
 }
 $roots=@($roots | Select-Object -Unique)
 $seen=@{}
 function Resolve-Quoted([string]$Including,[string]$Name){
  $candidates=@((Join-Path (Split-Path -Parent $Including) $Name))+@($roots | ForEach-Object {Join-Path $_ $Name})
  foreach($candidate in $candidates){
   if(!(Test-Path -LiteralPath $candidate -PathType Leaf)){continue}
   $resolved=(Resolve-Path -LiteralPath $candidate).Path
   foreach($includeRoot in $roots){if($resolved.StartsWith($includeRoot+'\',[StringComparison]::OrdinalIgnoreCase)){return [pscustomobject]@{Source=$resolved;Virtual=(Relative $resolved $includeRoot)}}}
   throw "Include escaped $Domain production shader roots: $resolved"
  }
  throw "Missing quoted include '$Name' from '$Including'"
 }
 function Walk([string]$From,[string]$Virtual){
  $key=$Virtual.Replace('/','\')
  if($seen.ContainsKey($key)){if($seen[$key] -ne $From){throw "Ambiguous virtual include: $key"};return}
  $seen[$key]=$From
  $to=Join-Path $shaderRoot $key
  Freeze $From $to
  foreach($match in [regex]::Matches([IO.File]::ReadAllText($to),'(?m)^\s*#\s*include\s*"([^"\r\n]+)"')){
   $name=$match.Groups[1].Value
   $included=Resolve-Quoted $From $name
   $includeEdges.Add([pscustomobject]@{Domain=$Domain;Including=$key;Include=$name;Resolved=$included.Virtual;Source=(Relative $included.Source $root);SharedCurrentDependency=($Domain -eq 'baseline' -and !$included.Source.StartsWith($baseline+'\',[StringComparison]::OrdinalIgnoreCase))})
   Walk $included.Source $included.Virtual
  }
 }
 foreach($entry in $Entries){$resolved=Resolve-Quoted (Join-Path $Base 'CommunityShaders\features\GPUParticles\Shaders\entry.hlsl') $entry;Walk $resolved.Source $resolved.Virtual}
}
function Native([string]$Program,[string[]]$Arguments,[string]$Name){
 $quoted=@($Arguments | ForEach-Object {'"'+$_+'"'})
 Text "$out\$Name.command.txt" ($Program+' '+($quoted -join ' '))
 $process=Start-Process -FilePath $Program -ArgumentList $quoted -WorkingDirectory $out -RedirectStandardOutput "$out\$Name.stdout.log" -RedirectStandardError "$out\$Name.stderr.log" -PassThru -NoNewWindow
 $handle=$process.Handle
 $process.WaitForExit()
 $code=$process.ExitCode
 if($null -eq $code){throw "Missing native exit code: $Name"}
 Text "$out\$Name.exit.txt" ([string]$code)
 foreach($suffix in @('stdout','stderr')){$path="$out\$Name.$suffix.log";Text $path ([IO.File]::ReadAllText($path))}
 Write-Host "$Name EXIT=$code"
 return [int]$code
}
function Compile([string]$Tree,[string]$File,[string]$Profile,[string[]]$Defines,[string]$Binary,[string]$Name){
 $arguments=@('/nologo','/T',$Profile,'/E','main','/O3','/Ges','/Vi','/I',$Tree,'/Fo',$Binary)
 foreach($define in $Defines){$arguments+=@('/D',$define)}
 $arguments+=@($File)
 $code=Native $fxc $arguments $Name
 $compiles.Add([pscustomobject]@{Name=$Name;Tree=$Tree;Entry=$File;Profile=$Profile;Defines=($Defines -join ';');Exit=$code;Binary=$Binary})
 if($code -ne 0){throw "Shader compilation failed: $Name"}
}
function Verify-Inputs{
 $after=foreach($entry in $tracked){
  $original=(Get-FileHash -LiteralPath (Join-Path $root $entry.Source) -Algorithm SHA256).Hash
  $snapshot=(Get-FileHash -LiteralPath (Join-Path $out $entry.Snapshot) -Algorithm SHA256).Hash
  [pscustomobject]@{Source=$entry.Source;Snapshot=$entry.Snapshot;Before=$entry.SHA256;OriginalAfter=$original;SnapshotAfter=$snapshot;Unchanged=($original -eq $entry.SHA256 -and $snapshot -eq $entry.SHA256)}
 }
 Csv "$out\source_after.csv" $after
 if(@($after | Where-Object {!$_.Unchanged}).Count){throw 'Production/baseline/host source changed during the probe; do not reuse this result'}
}
$failed=$true
try{
 Freeze-Tree $root 'current' @('GPUParticles/MeshRenderVS.hlsl','GPUParticles/MeshOpaquePS.hlsl','GPUParticles/MeshRenderPS.hlsl')
 Freeze-Tree $baseline 'baseline' @('GPUParticles/MeshRenderPS.hlsl')
 foreach($name in @('mesh_opaque_pixel_probe.cpp','run_mesh_opaque_pixel_probe.ps1')){Freeze (Join-Path $PSScriptRoot $name) "$out\sources\host\$name"}
 foreach($name in @('mesh_facing_probe.cpp','run_mesh_facing_probe.ps1','mesh_render_ps_fixture.hlsl')){Freeze (Join-Path $PSScriptRoot $name) "$out\sources\provenance\$name"}
 Freeze (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshGpu.h') "$out\sources\provenance\GPUParticlesMeshGpu.h"
 Text "$out\sources\generated\pixel-fixture.hlsl" @'
// Adapted test-only mesh_render_ps_fixture.hlsl; exact original frozen in provenance.
// Fixed CCW authored front under the existing production FrontCounterClockwise=TRUE.
#include "GPUParticles/MeshRender.hlsli"
cbuffer PixelFixture : register(b0) { float4 world,camera,view,tint,vertexColor; uint4 flags; };
MeshRenderOutput main(uint id : SV_VertexID)
{
    MeshRenderOutput result=(MeshRenderOutput)0;
    float2 points[3]={float2(-1,-1),float2(3,-1),float2(-1,3)};
    result.positionCS=float4(points[id],view.w,1); result.uv=.5; result.screenUV=.5;
    result.positionWS=world.xyz; result.cameraWS=camera.xyz; result.viewPos=view.xyz;
    result.normalWS=float3(0,0,1); result.tangentWS=float4(1,0,0,1);
    result.color=tint; result.vertexColor=vertexColor; result.materialIndex=flags.z; result.meshFlags=uint3(flags.xy,0u);
    return result;
}
'@
 $current=Join-Path $out 'sources\current\shaders'; $old=Join-Path $out 'sources\baseline\shaders'
 $mutant=Join-Path $out 'sources\negative-alpha\shaders'
 New-Item -ItemType Directory -Path (Split-Path -Parent $mutant) | Out-Null
 Copy-Item -LiteralPath $current -Destination $mutant -Recurse
 $path=Join-Path $mutant 'GPUParticles\MeshRenderPS.hlsl'
 $text=[IO.File]::ReadAllText($path)
 $anchor='return float4(MeshOpaqueApplyFog(color,input.viewPos,input.positionWS-input.cameraWS,input.cameraWS),1);'
 if(([regex]::Matches($text,[regex]::Escape($anchor))).Count -ne 1){throw 'Opaque alpha mutation anchor is missing/ambiguous'}
 $replacement='return float4(MeshOpaqueApplyFog(color,input.viewPos,input.positionWS-input.cameraWS,input.cameraWS),1) * (SharedData::exponentialHeightFogSettings.enabled ? 1-ExponentialHeightFog::GetExponentialHeightFogNoVolumetric(input.positionWS-input.cameraWS,input.cameraWS,1).w : 1);'
 Text $path ($text.Replace($anchor,$replacement))
 Text "$out\negative-alpha-mutation.txt" ("ORIGINAL: $anchor`nMUTANT: $replacement`nOnly frozen copy changed; same host and original pixel oracles.`n")
 Csv "$out\source_before.csv" $tracked
 Csv "$out\include_edges.csv" $includeEdges
 $frozen=@(Get-ChildItem -LiteralPath "$out\sources" -Recurse -File | Sort-Object FullName | ForEach-Object {[pscustomobject]@{Path=(Relative $_.FullName $out);SHA256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}})
 Csv "$out\frozen_inputs_sha256.csv" $frozen
 $frozenByPath=@{};foreach($entry in $frozen){$frozenByPath[$entry.Path]=$entry.SHA256}
 Text "$out\contract.txt" @'
Actual production MeshOpaquePS and MeshRenderPS compiled by fxc ps_5_0 /O3 /Ges /Vi PSHADER=1 IBL=1.
Opaque executes ONE ordinary color+DepthWrite ALL submission per draw, blend disabled; NO depth prepass or private-depth SRV.
Four current transparent variants: Ribbon x Skylighting, each compared against both captured historical shader spellings.
Only the archived baseline is compiled with the retired macro; eight historical comparisons still run.
Full compiler trees are frozen before compilation. baseline01 omitted common/other-feature dependencies: missing includes are
explicitly reconstructed from the shared current read-only sources, NOT claimed to be captured at the original baseline timestamp.
include_edges.csv marks every SharedCurrentDependency; both trees use identical frozen bytes for these dependencies.
Transparent WARP pixels compare bitwise, with independent old opacity*soft*near*(1-EHF.w) / production ONE blend equations.
Each transparent variant covers LL0/1, PBR/Unlit, alpha0/partial/1, EHF off/on, soft+near off/on, Additive/Alpha/Premultiplied.
Opaque PBR/Unlit numerics cover LL0/1, native/EHF off/on, density, originalFogColorAmount, near/far colors, power/clamp, IBL fog,
vanillaDisable, valid/missing/wrong publication and actual b12 FrameParams.y/z gating. Emission zero for PBR positives.
CPU FogParam mapping is a reconstruction from named BSFogProperty fields, NOT an observed capture of native upload bytes.
The independent CPU analytical fog reference is restricted to heightFalloff/startDistance/directional scattering = 0.
Opaque ignores all continuous alpha/opacity-texture/soft/near coverage and is background-independent; output alpha exactly 1.
Actual production MeshRenderVS links the actual opaque PS for 16x16 fully overlapping nearest/far surfaces within ONE Mesh.
Opposite reference/index orders and separate-draw order combinations must equal the nearest-only production reference bitwise.
Separate submissions bind a one-reference structured SRV slice; they do not incorrectly assume SV_InstanceID includes StartInstanceLocation.
Nearest-only order comparisons cover LL0/1 and EHF off/on with the actual production VS+OpaqueColor PS in one pass.
Private writable depth and blend descriptors are explicit host fixtures; no engine Draw/window integration claim.
Seven production OpaqueColor guard cases read BOTH color and depth: main marker, strict b4, material index, mirror and DoubleSided.
Reflection proves opaque does not consume t17 or t19; old transparent fixtures retain DepthWrite ZERO.
A completed-far / skipped-near fixture tests publication pixel semantics: later Alpha behind the completed surface is rejected,
Alpha between it and the unsubmitted nearer batch remains visible, and Alpha never writes the published depth.
Skipping that draw is a fixture, NOT an injected failure in the engine's preparation callback or a whole-frame transaction claim.
Existing SharedData DepthTexture is t17. Current EHF returns projected clip.w (near-clamped), NOT a depth texture load;
the existing scene SRV is never replaced with private depth. Every D3D warning/error and message truncation is a failure.
No t19 volumetric fog authorization or execution. No game, deployment, NIF loading, dynamic-resolution/VR or GPU timing claim.
Both negative controls compile successfully: fog alpha attenuation restored in an isolated shader copy; DepthWrite ZERO fixture.
They run the SAME executable, test matrices and oracles. Expected exit 2 is rejection, never a positive pass.
images.rgba32f: concatenated row-major 16x16 little-endian RGBA float images; pixels.csv maps ordinal and records three pixels/image.
All host/shader inputs frozen before compilation; actual /Vi includes must belong to that frozen hash manifest. Native exits and raw warnings retained.
'@
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community'
 Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
 Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
 $fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 $code=Native 'cl.exe' @('/nologo','/Bv','/std:c++23preview','/EHsc','/O2','/W4','/WX','/fp:precise',"/Fo$out\host.obj","/Fd$out\host.pdb","/Fe$out\mesh_opaque_pixel_probe.exe","$out\sources\host\mesh_opaque_pixel_probe.cpp",'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib') 'host-compile'
 if($code -ne 0){throw 'Isolated host compilation failed'}
 Compile $current "$out\sources\generated\pixel-fixture.hlsl" 'vs_5_0' @() "$out\fixture-vs.bin" 'fixture-vs-compile'
 Compile $current "$out\sources\generated\pixel-fixture.hlsl" 'vs_5_0' @('GPUPARTICLES_RIBBON_RENDER=1') "$out\fixture-ribbon-vs.bin" 'fixture-ribbon-vs-compile'
 Compile $current "$current\GPUParticles\MeshRenderVS.hlsl" 'vs_5_0' @('GPUPARTICLES_SORTED_LIST=1') "$out\mesh-vs.bin" 'production-vs-compile'
 Compile $current "$current\GPUParticles\MeshOpaquePS.hlsl" 'ps_5_0' @('PSHADER=1','IBL=1') "$out\opaque-ps.bin" 'opaque-ps-compile'
 for($variant=0;$variant -lt 8;$variant++){
  $defines=@('PSHADER=1','IBL=1')
  if($variant -band 2){$defines+=@('GPUPARTICLES_RIBBON_RENDER=1')}
  if($variant -band 4){$defines+=@('SKYLIGHTING=1')}
  if(-not ($variant -band 1)){
   Compile $current "$current\GPUParticles\MeshRenderPS.hlsl" 'ps_5_0' $defines "$out\current-$variant.bin" "current-$variant-compile"
  }
  $historicalDefines=$defines
  if($variant -band 1){$historicalDefines+=@('GPUPARTICLES_PREMULTIPLIED=1')}
  Compile $old "$old\GPUParticles\MeshRenderPS.hlsl" 'ps_5_0' $historicalDefines "$out\baseline-$variant.bin" "baseline-$variant-compile"
 }
 Compile $mutant "$mutant\GPUParticles\MeshOpaquePS.hlsl" 'ps_5_0' @('PSHADER=1','IBL=1') "$out\negative-alpha-ps.bin" 'negative-alpha-ps-compile'
 Csv "$out\shader_compiles.csv" $compiles
 $dxbc=@(for($variant=0;$variant -lt 8;$variant++){
  $currentVariant=$variant -band 6
  $a=(Get-FileHash -LiteralPath "$out\current-$currentVariant.bin" -Algorithm SHA256).Hash
  $b=(Get-FileHash -LiteralPath "$out\baseline-$variant.bin" -Algorithm SHA256).Hash
  [pscustomobject]@{Variant=$variant;CurrentVariant=$currentVariant;HistoricalRetiredMacro=[bool]($variant -band 1);CurrentSHA256=$a;BaselineSHA256=$b;ByteIdentical=($a -eq $b)}
 })
 Csv "$out\transparent_dxbc.csv" $dxbc
 $actual=@(foreach($compile in $compiles){
  $trace=[IO.File]::ReadAllText("$out\$($compile.Name).stdout.log")+[IO.File]::ReadAllText("$out\$($compile.Name).stderr.log")
  $resolved=[regex]::Matches($trace,'(?m)^Resolved to \[([^\]\r\n]+)\]')
  if(!$resolved.Count){throw "Missing fxc include trace: $($compile.Name)"}
  $paths=@($compile.Entry)+@($resolved | ForEach-Object {$_.Groups[1].Value})
  foreach($path in @($paths | Sort-Object -Unique)){
   $full=[IO.Path]::GetFullPath($path)
   if(!$full.StartsWith("$out\sources\",[StringComparison]::OrdinalIgnoreCase)){throw "Actual compiler input escaped frozen sources: $full"}
   $relative=Relative $full $out; $before=$frozenByPath[$relative]; $after=(Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash
   if(!$before -or $before -ne $after){throw "Actual include not frozen before compilation: $relative"}
   [pscustomobject]@{Compile=$compile.Name;Path=$relative;SHA256BeforeCompile=$before;SHA256AfterCompile=$after}
  }
 })
 Csv "$out\actual_include_closure.csv" $actual
 $positiveExit=Native "$out\mesh_opaque_pixel_probe.exe" @($out,"$out\production",'production') 'production-run'
 $negativeBinaries=Join-Path $out 'negative-alpha\binaries'; New-Item -ItemType Directory -Path $negativeBinaries | Out-Null
 foreach($binary in Get-ChildItem -LiteralPath $out -Filter '*.bin' -File){Copy-Item -LiteralPath $binary.FullName -Destination $negativeBinaries}
 Copy-Item -LiteralPath "$out\negative-alpha-ps.bin" -Destination "$negativeBinaries\opaque-ps.bin" -Force
 $alphaExit=Native "$out\mesh_opaque_pixel_probe.exe" @($negativeBinaries,"$out\negative-alpha",'production') 'negative-alpha-run'
 $depthExit=Native "$out\mesh_opaque_pixel_probe.exe" @($out,"$out\negative-depth",'depth-zero') 'negative-depth-run'
 function Summary([string]$Path){if(Test-Path -LiteralPath $Path){return [IO.File]::ReadAllText($Path) | ConvertFrom-Json};return $null}
 $positive=Summary "$out\production\summary.json"; $negativeAlpha=Summary "$out\negative-alpha\summary.json"; $negativeDepth=Summary "$out\negative-depth\summary.json"
 $positiveAccepted=$positiveExit -eq 0 -and $null -ne $positive -and $positive.pass -and $positive.failures -eq 0
 $alphaRejected=$alphaExit -eq 2 -and $null -ne $negativeAlpha -and $negativeAlpha.alphaFailures -gt 0 -and $negativeAlpha.legacyFailures -eq 0
 $depthRejected=$depthExit -eq 2 -and $null -ne $negativeDepth -and $negativeDepth.depthFailures -gt 0 -and $negativeDepth.nearestFailures -gt 0 -and $negativeDepth.legacyFailures -eq 0
 $warnings=@(foreach($compile in $compiles){foreach($line in @([IO.File]::ReadAllLines("$out\$($compile.Name).stdout.log"))+@([IO.File]::ReadAllLines("$out\$($compile.Name).stderr.log"))){if($line -match 'warning X\d+'){[pscustomobject]@{Compile=$compile.Name;Warning=$line}}}})
 Csv "$out\fxc_warnings.csv" $warnings
 $suite=[ordered]@{ProductionPassed=$positiveAccepted;ProductionExit=$positiveExit;Production=$positive;CompiledFogAlphaMutantRejected=$alphaRejected;AlphaMutantExit=$alphaExit;AlphaMutant=$negativeAlpha;DepthWriteZeroRejected=$depthRejected;DepthMutantExit=$depthExit;DepthMutant=$negativeDepth;TransparentDXBCVariants=$dxbc.Count;TransparentDXBCIdentical=@($dxbc | Where-Object {$_.ByteIdentical}).Count;ShaderCompiles=$compiles.Count;ActualIncludeStageFiles=$actual.Count;FXCWarningLines=$warnings.Count;HostStatesAreFixture=$true;OpaqueSingleColorDepthPass=$true;ProductionDepthOnlyStage=$false;PrivateDepthSRV=$false;SkippedBatchPublicationIsPixelFixture=$true;CPUFogMappingIsReconstructed=$true;EHFCurrentlyDoesNotSampleDepthTexture=$true;BaselineMissingIncludesReconstructedFromSharedReadOnlySources=$true;BaselineSharedIncludeEdges=@($includeEdges | Where-Object {$_.SharedCurrentDependency}).Count}
 Text "$out\suite.json" ($suite | ConvertTo-Json -Depth 6)
 Verify-Inputs
 foreach($entry in $frozen){if((Get-FileHash -LiteralPath (Join-Path $out $entry.Path) -Algorithm SHA256).Hash -ne $entry.SHA256){throw "Frozen input mutated: $($entry.Path)"}}
 if(!$positiveAccepted -or !$alphaRejected -or !$depthRejected){throw 'Opaque pixel suite failed; inspect suite.json, original oracles and raw native logs'}
 $failed=$false
}catch{
 Text "$out\runner-error.txt" ($_ | Out-String)
 Write-Host $_
}finally{
 $artifacts=@(Get-ChildItem -LiteralPath $out -Recurse -File | Where-Object {$_.Name -ne 'artifact_sha256.csv'} | Sort-Object FullName | ForEach-Object {[pscustomobject]@{Path=(Relative $_.FullName $out);SHA256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}})
 Csv "$out\artifact_sha256.csv" $artifacts
}
if($failed){Write-Host "MESH_OPAQUE_PIXEL_SUITE=FAIL $out";exit 2}
Write-Host "MESH_OPAQUE_PIXEL_SUITE=PASS $out"
exit 0
