param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Run=([DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-lighting-frame-fix\warp-$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite an existing warp evidence label'}
New-Item -ItemType Directory -Path $out | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$manifest=New-Object System.Collections.Generic.List[object]
function Text([string]$Path,[string]$Value){[IO.File]::WriteAllText($Path,$Value,$utf8)}
function Snapshot([string]$From,[string]$To,[string]$Kind){
 if(Test-Path -LiteralPath $To){throw "Snapshot collision: $To"}
 New-Item -ItemType Directory -Force -Path (Split-Path $To) | Out-Null
 $hash=(Get-FileHash -LiteralPath $From -Algorithm SHA256).Hash
 [IO.File]::WriteAllBytes($To,[IO.File]::ReadAllBytes($From))
 if((Get-FileHash -LiteralPath $To -Algorithm SHA256).Hash -ne $hash -or (Get-FileHash -LiteralPath $From -Algorithm SHA256).Hash -ne $hash){throw "Snapshot drift: $From"}
 $manifest.Add([pscustomobject]@{Kind=$Kind;Source=$From;Frozen=$To;SHA256=$hash})
}
function Native([string]$Exe,[string[]]$Arguments,[string]$Stage,[int]$Expected=0){
 $quoted=($Arguments | ForEach-Object {'"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"'}) -join ' '
 Text "$out\$Stage.command.txt" ($Exe+"`n"+($Arguments -join "`n")+"`n")
 $start=@{FilePath=$Exe;WorkingDirectory=$out;NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$out\$Stage.stdout.log";RedirectStandardError="$out\$Stage.stderr.log"}
 if($quoted){$start.ArgumentList=$quoted}
 $process=Start-Process @start
 # Retain the handle before WaitForExit: PS5.1 otherwise occasionally loses ExitCode.
 $handle=$process.Handle
 $process.WaitForExit();$process.Refresh();$code=$process.ExitCode
 if($null -eq $code){throw "Missing native exit code: $Stage"}
 foreach($log in @("$out\$Stage.stdout.log","$out\$Stage.stderr.log")){Text $log ([IO.File]::ReadAllText($log))}
 [IO.File]::AppendAllText("$out\native-exits.log","$Stage=$code expected=$Expected`n",$utf8)
 Write-Host "$Stage=$code expected=$Expected"
 if($code -ne $Expected){throw "$Stage unexpected exit=$code; expected=$Expected; retained evidence $out"}
 return $code
}
$success=$false
try {
 $current=Join-Path $out 'frozen-current'
 $hostTree=Join-Path $out 'frozen-host'
 New-Item -ItemType Directory -Path $current,$hostTree | Out-Null
 $shaderRoots=New-Object System.Collections.Generic.List[string]
 $shaderRoots.Add((Join-Path $root 'CommunityShaders\package\Shaders'))
 foreach($feature in [IO.Directory]::EnumerateDirectories((Join-Path $root 'CommunityShaders\features'))){$candidate=Join-Path $feature 'Shaders';if([IO.Directory]::Exists($candidate)){$shaderRoots.Add($candidate)}}
 $visited=@{}
 function FreezeInclude([string]$Physical,[string]$Logical){
  $logicalFull=[IO.Path]::GetFullPath((Join-Path $current $Logical))
  if(-not $logicalFull.StartsWith($current+'\',[StringComparison]::OrdinalIgnoreCase)){throw "Escaping quoted include: $Logical"}
  $logical=$logicalFull.Substring($current.Length+1)
  if($visited.ContainsKey($logical)){if($visited[$logical] -ne $Physical){throw "Ambiguous include: $Logical"};return}
  if(-not $Physical.StartsWith($root+'\',[StringComparison]::OrdinalIgnoreCase)){throw "Out-of-workspace include: $Physical"}
  $visited[$logical]=$Physical
  Snapshot $Physical $logicalFull 'CURRENT-quoted-include-closure'
  $text=[IO.File]::ReadAllText($logicalFull,[Text.Encoding]::UTF8)
  foreach($match in [regex]::Matches($text,'(?m)^\s*#\s*include\s*"([^"\r\n]+)"')){
   $include=$match.Groups[1].Value.Replace('/','\')
   $local=[IO.Path]::GetFullPath((Join-Path (Split-Path $Physical) $include))
   if([IO.File]::Exists($local)){
    $parent=Split-Path $logical
    $next=if($parent){Join-Path $parent $include}else{$include}
    FreezeInclude $local $next
   } else {
    $found=@($shaderRoots | ForEach-Object {$p=[IO.Path]::GetFullPath((Join-Path $_ $include));if([IO.File]::Exists($p)){$p}} | Select-Object -Unique)
    if($found.Count -ne 1){throw "Unresolved/ambiguous quoted include '$include' from $Physical; matches=$($found.Count)"}
    FreezeInclude $found[0] $include
   }
  }
 }
 # Conservative quoted closure includes inactive feature branches too; /Vi below
 # independently records the actual compiler-opened include set for each variant.
 FreezeInclude (Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshRenderPS.hlsl') 'GPUParticles\MeshRenderPS.hlsl'
 FreezeInclude (Join-Path $PSScriptRoot 'mesh_render_ps_fixture.hlsl') 'mesh_render_ps_fixture.hlsl'
 foreach($name in @('mesh_lighting_frame_probe.cpp','run_mesh_lighting_frame_probe.ps1')){Snapshot (Join-Path $PSScriptRoot $name) (Join-Path $hostTree $name) 'host-and-runner'}
 foreach($name in @('GPUParticlesMeshLightingSources.h','ParticleLightingSources.h','ParticleLightingFrame.h')){Snapshot (Join-Path $root "CommunityShaders\src\Features\$name") (Join-Path $hostTree $name) 'production-native-header'}
 foreach($name in @('GPUParticlesMeshLightingSources.cpp','GPUParticles.cpp','LightLimitFix.h')){Snapshot (Join-Path $root "CommunityShaders\src\Features\$name") (Join-Path "$out\producer-source" $name) 'production-CPU-domain-evidence'}
 Snapshot (Join-Path $root 'CommunityShaders\src\State.cpp') "$out\producer-source\State.cpp" 'production-CPU-domain-evidence'
 $capture=[IO.File]::ReadAllText("$out\producer-source\GPUParticlesMeshLightingSources.cpp",[Text.Encoding]::UTF8)
 $begin=$capture.IndexOf('    MeshPixelInputs CaptureMeshPixelInputs(')
 $end=$capture.IndexOf('    MeshPixelBindings::MeshPixelBindings(',[Math]::Max(0,$begin))
 if($begin -lt 0 -or $end -le $begin){throw 'Verbatim Capture extraction anchors changed'}
 Text "$hostTree\capture-mesh-pixel-inputs.generated.inl" ("namespace GPUParticlesMesh`n{`n"+$capture.Substring($begin,$end-$begin)+"}`n")
 $limits=[IO.File]::ReadAllText("$out\producer-source\LightLimitFix.h",[Text.Encoding]::UTF8)
 $limit=[regex]::Match($limits,'static constexpr uint MAX_LIGHTS = (\d+);')
 if(-not $limit.Success){throw 'Actual LightLimitFix MAX_LIGHTS extraction failed'}
 Text "$hostTree\mesh-lighting-frame-limits.generated.h" ('#define MESH_LIGHTING_FRAME_MAX_LIGHTS '+$limit.Groups[1].Value+"`n")
 # Never use HEAD: old PS is the parent's exact pre-fix baseline, distinguished
 # from CURRENT in source_sha256.csv and copied whole into the old consumer tree.
 $baseline=Join-Path $root 'CommunityShaders\build\ALL\mesh-lighting-frame-fix\baseline01\MeshRenderPS.hlsl'
 Snapshot $baseline "$out\baseline\MeshRenderPS.hlsl" 'BASELINE01-pre-fix-PS-not-HEAD'
 $ps=[IO.File]::ReadAllText("$current\GPUParticles\MeshRenderPS.hlsl",[Text.Encoding]::UTF8)
 $surface=[IO.File]::ReadAllText("$current\GPUParticles\MeshSurfaceLighting.hlsli",[Text.Encoding]::UTF8)
 $actual=',SharedData::FrameCountAlwaysActive)+emission;'
 $guard='MeshLightingPublication.y!=renderFrame || '
 if(([regex]::Matches($ps,[regex]::Escape($actual))).Count -ne 1 -or ([regex]::Matches($surface,[regex]::Escape($guard))).Count -ne 1){throw 'Current frame fix/mutation anchors changed'}
 $old=[IO.File]::ReadAllText("$out\baseline\MeshRenderPS.hlsl",[Text.Encoding]::UTF8)
 if(-not $old.Contains(',GPUParticles_FrameIndex)+emission;')){throw 'Provided pre-fix baseline does not have the old consumer'}
 $trees=@{current=$current}
 foreach($variant in @('old-consumer','temporal-consumer','no-expiry')){
  $tree=Join-Path $out "frozen-$variant"
  Copy-Item -LiteralPath $current -Destination $tree -Recurse
  if($variant -eq 'old-consumer'){[IO.File]::WriteAllBytes("$tree\GPUParticles\MeshRenderPS.hlsl",[IO.File]::ReadAllBytes("$out\baseline\MeshRenderPS.hlsl"))}
  elseif($variant -eq 'temporal-consumer'){Text "$tree\GPUParticles\MeshRenderPS.hlsl" ($ps.Replace($actual,',SharedData::FrameCount)+emission;'))}
  else {Text "$tree\GPUParticles\MeshSurfaceLighting.hlsli" ($surface.Replace($guard,''))}
  $trees[$variant]=$tree
 }
 foreach($tree in @($trees.Values)+@($hostTree)){foreach($file in Get-ChildItem -LiteralPath $tree -Recurse -File){$file.IsReadOnly=$true}}
 $sourceManifest=($manifest | ConvertTo-Csv -NoTypeInformation) -join "`n"
 Text "$out\source_sha256.csv" ($sourceManifest+"`n")
 $frozenFiles=@(foreach($tree in @($trees.Values)+@($hostTree)){Get-ChildItem -LiteralPath $tree -Recurse -File})
 $frozenHashes=@($frozenFiles | Get-FileHash -Algorithm SHA256)
 Text "$out\frozen-before.sha256.csv" ((($frozenHashes | ConvertTo-Csv -NoTypeInformation)-join "`n")+"`n")
 Text "$out\scope.txt" @'
REAL: production MeshRenderPS and complete quoted include closure; actual FXC PS_5_0 bytecode executed by D3D11 WARP with RGBA32F readback. Reused simple mesh_render_ps_fixture VS, not production VS, not full engine draw/facing/NIF/indirect transaction. LL runtime 0/1; sun only, diffuse SH environment only, both. Positive PBR has zero emission and is not Unlit. Ordinary FrameCount may be zero; uint32 equality cases include signed boundary, UINT_MAX, wrap to zero, simulation pause/skip/reload rollback. b1/b4 geometry guard independent from b5/b8 render lighting guard. Exact reflected FrameCount and FrameCountAlwaysActive must be distinct uints at b5; no hardcoded offsets.
REAL CPU SUBSET: exact production ParticleLighting::Frame and native lighting declarations; complete CaptureMeshPixelInputs body extracted verbatim from current CPU source. Real captured publication is uploaded as b8 for all draws; stale/future withdrawal and core-optional extra flags are named negative fixture modifications after Capture. Point producer checks record frozenPoint.frame gating, actual Ready request frame/limit and publication frame at five CS uint boundaries; a point stamped with simulation frame is rejected before Ready.
EXTERNAL FIXTURES: ParticleLighting::CapturePixelInputs returns the exact host b5/b6/b12 resources; DynamicCubemaps publication is absent; LLF Ready verdict is explicit fixture (requested frame/limit logged). This does NOT execute engine CapturePixelInputs, LLF producer, real frozen upload or full MeshPixelBindings consumption window. Parent must use existing window/producer regressions for those contracts. No engine/game/GPU-performance claim. Shader main variant uses PSHADER=1 only; feature permutations remain the independent production HLSL gate.
NEGATIVE CONTROLS: whole exact pre-fix baseline PS (NOT HEAD), current PS using temporal-gated FrameCount, current surface with frame comparison removed but core flag guard kept. All must compile exit 0, then same unchanged oracle must return assertion exit 2 (host/setup failures use exit 3). Same-domain current vs pre-fix pixels compared separately in runner. All trees read-only before compilation, only frozen /I roots; original /Vi output retained per stage. Conservative lexical closure can contain inactive includes; actual compiler trace is separate.
'@
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community'
 Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
 Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
 $env:VSLANG='1033'
 $cl=(Get-Command cl.exe).Source
 $fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 $null=Native $cl @('/nologo','/Bv','/std:c++20','/EHsc','/O2','/W4','/utf-8','/fp:precise',"/I$hostTree","/Fo$out\host.obj","/Fe$out\mesh_lighting_frame_probe.exe","$hostTree\mesh_lighting_frame_probe.cpp",'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib') 'host-compile'
 $null=Native $fxc @('/nologo','/T','vs_5_0','/E','main','/O3','/Vi','/I',$current,'/Fo',"$out\fixture-vs.bin","$current\mesh_render_ps_fixture.hlsl") 'fixture-vs-compile'
 foreach($variant in @('current','old-consumer','temporal-consumer','no-expiry')){
  $dir=Join-Path $out $variant;New-Item -ItemType Directory -Path $dir | Out-Null
  $tree=$trees[$variant]
  $null=Native $fxc @('/nologo','/T','ps_5_0','/E','main','/O3','/Vi','/D','PSHADER=1','/I',$tree,'/Fo',"$dir\mesh-ps.bin","$tree\GPUParticles\MeshRenderPS.hlsl") "$variant-ps-compile"
  $trace=[IO.File]::ReadAllText("$out\$variant-ps-compile.stdout.log")
  if(-not $trace.Contains('Opening file')){throw "No actual fxc include trace: $variant"}
  $expectedExit=if($variant -eq 'current'){0}else{2}
  $null=Native "$out\mesh_lighting_frame_probe.exe" @("$dir\mesh-ps.bin","$out\fixture-vs.bin",$dir) "$variant-behavior" $expectedExit
  if($variant -ne 'current'){
   $assertions=Import-Csv -LiteralPath "$dir\assertions.csv"
   $required=if($variant -eq 'old-consumer'){'different_domains_LL1_source0'}elseif($variant -eq 'temporal-consumer'){'temporal_off_LL1_source0'}else{'lighting_stale_LL1_source0'}
   $failed=@($assertions | Where-Object {$_.case -eq $required -and $_.pass -eq '0'})
   if($failed.Count -eq 0){throw "Compiled mutant failed for the wrong reason, required original assertion $required"}
  }
 }
 $new=@(Import-Csv -LiteralPath "$out\current\pixels.csv" | Where-Object {$_.case -eq 'same_domain'})
 $oldPixels=@(Import-Csv -LiteralPath "$out\old-consumer\pixels.csv" | Where-Object {$_.case -eq 'same_domain'})
 if($new.Count -ne 6 -or $oldPixels.Count -ne 6){throw 'Missing original same-domain pixel controls'}
 $equivalent=0
 for($i=0;$i -lt 6;++$i){foreach($channel in @('r','g','b','a')){
  $a=[double]::Parse($new[$i].$channel,[Globalization.CultureInfo]::InvariantCulture);$b=[double]::Parse($oldPixels[$i].$channel,[Globalization.CultureInfo]::InvariantCulture)
  if([Math]::Abs($a-$b) -gt 0.00003){throw "Same-domain pixel changed: row=$i channel=$channel current=$a baseline=$b"}
  ++$equivalent
 }}
 Text "$out\same-domain-equivalence.txt" "PASS assertions=$equivalent LL=0,1 sources=sun,SH_environment,both current_vs_exact_pre_fix_baseline`n"
 Text "$out\result.txt" "MESH_LIGHTING_FRAME_SUITE=PASS`ncurrent_exit=0`nold_consumer_compile=0 behavior=2`ntemporal_consumer_compile=0 behavior=2`nno_expiry_compile=0 behavior=2`nsame_domain_equivalence_assertions=$equivalent`nquoted_closure_files=$($visited.Count)`nevidence=$out`n"
 $success=$true
} catch {
 Text "$out\failure.txt" ($_.ToString()+"`n"+$_.ScriptStackTrace+"`n")
 Write-Error $_ -ErrorAction Continue
} finally {
 $drift=New-Object System.Collections.Generic.List[string]
 foreach($entry in $manifest){if((Get-FileHash -LiteralPath $entry.Source -Algorithm SHA256).Hash -ne $entry.SHA256){$drift.Add($entry.Source)}}
 if($frozenHashes){foreach($entry in $frozenHashes){if((Get-FileHash -LiteralPath $entry.Path -Algorithm SHA256).Hash -ne $entry.Hash){$drift.Add($entry.Path)}}}
 Text "$out\source-drift.txt" (($drift -join "`n")+"`n")
 if($drift.Count -gt 0){$success=$false;Write-Host 'Source drift invalidates this run'}
 if($manifest.Count -gt 0){Text "$out\source_sha256.csv" ((($manifest | ConvertTo-Csv -NoTypeInformation)-join "`n")+"`n")}
 $artifacts=Get-ChildItem -LiteralPath $out -Recurse -File | Where-Object {$_.Name -ne 'artifact_sha256.csv'} | Get-FileHash -Algorithm SHA256
 Text "$out\artifact_sha256.csv" ((($artifacts | ConvertTo-Csv -NoTypeInformation)-join "`n")+"`n")
}
if(-not $success){Write-Host "MESH_LIGHTING_FRAME_SUITE=FAIL evidence=$out";exit 1}
Write-Host "MESH_LIGHTING_FRAME_SUITE=PASS evidence=$out"
exit 0
