param(
 [Parameter(Mandatory=$true)][ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Run,
 # Set ONLY after the owner explicitly confirms production source stability. Dry runs are never final PASS.
 [switch]$Frozen
)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-opaque-fix\window-$Run"
if(Test-Path -LiteralPath $out){throw "Refusing to overwrite evidence: $out"}
for($ancestor=Get-Item -LiteralPath (Join-Path $root 'CommunityShaders\build\ALL');$ancestor;$ancestor=$ancestor.Parent){if($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Reparse output ancestor rejected'}}
New-Item -ItemType Directory -Path "$out\sources\host","$out\sources\production","$out\sources\provenance","$out\sources\shaders","$out\production","$out\negative-depth","$out\negative-om","$out\negative-off" | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$tracked=New-Object System.Collections.Generic.List[object]
$edges=New-Object System.Collections.Generic.List[object]
$compiles=New-Object System.Collections.Generic.List[object]
function Text([string]$Path,[string]$Value){[IO.File]::WriteAllText($Path,$Value,$utf8)}
function Csv([string]$Path,$Rows){Text $Path ((@($Rows | ConvertTo-Csv -NoTypeInformation) -join "`r`n")+"`r`n")}
function Relative([string]$Path,[string]$Base){return $Path.Substring($Base.Length).TrimStart('\','/')}
function Freeze([string]$From,[string]$To){
 $hash=(Get-FileHash -LiteralPath $From -Algorithm SHA256).Hash
 New-Item -ItemType Directory -Path (Split-Path -Parent $To) -Force | Out-Null
 Copy-Item -LiteralPath $From -Destination $To
 if((Get-FileHash -LiteralPath $To -Algorithm SHA256).Hash -ne $hash){throw "Source drift during freeze: $From"}
 $tracked.Add([pscustomobject]@{Source=(Relative $From $root);Snapshot=(Relative $To $out);SHA256=$hash})
}
$cppRoot=Join-Path $root 'CommunityShaders\src'
$cppSeen=@{}
function Freeze-Cpp([string]$From){
 $From=(Resolve-Path -LiteralPath $From).Path
 if(!$From.StartsWith($cppRoot+'\',[StringComparison]::OrdinalIgnoreCase)){throw "C++ input escaped source root: $From"}
 if($cppSeen.ContainsKey($From)){return};$cppSeen[$From]=$true
 $to=Join-Path "$out\sources\production" (Relative $From $cppRoot);Freeze $From $to
 foreach($match in [regex]::Matches([IO.File]::ReadAllText($to),'(?m)^\s*#\s*include\s*"([^"\r\n]+)"')){
  $name=$match.Groups[1].Value;$included=Join-Path (Split-Path -Parent $From) $name
  if(!(Test-Path -LiteralPath $included -PathType Leaf)){throw "Missing production C++ include: $name from $From"}
  $edges.Add([pscustomobject]@{Domain='cpp';Including=(Relative $From $cppRoot);Include=$name;Resolved=(Relative ([IO.Path]::GetFullPath($included)) $cppRoot)})
  Freeze-Cpp $included
 }
}
function Freeze-Shaders {
 $roots=@((Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders'),(Join-Path $root 'CommunityShaders\package\Shaders'))
 $roots+=@(Get-ChildItem -LiteralPath (Join-Path $root 'CommunityShaders\features') -Directory | Sort-Object Name | ForEach-Object {Join-Path $_.FullName 'Shaders'} | Where-Object {Test-Path -LiteralPath $_ -PathType Container})
 $roots=@($roots | Select-Object -Unique);$seen=@{}
 function Resolve-Shader([string]$Including,[string]$Name){
  $candidates=@((Join-Path (Split-Path -Parent $Including) $Name))+@($roots | ForEach-Object {Join-Path $_ $Name})
  foreach($candidate in $candidates){if(!(Test-Path -LiteralPath $candidate -PathType Leaf)){continue};$full=(Resolve-Path -LiteralPath $candidate).Path
   foreach($base in $roots){if($full.StartsWith($base+'\',[StringComparison]::OrdinalIgnoreCase)){return [pscustomobject]@{Source=$full;Virtual=(Relative $full $base)}}}
   throw "Shader escaped production roots: $full"
  };throw "Missing quoted shader include: $Name from $Including"
 }
 function Walk-Shader([string]$From,[string]$Virtual){
  $key=$Virtual.Replace('/','\');if($seen.ContainsKey($key)){if($seen[$key] -ne $From){throw "Ambiguous virtual shader: $key"};return};$seen[$key]=$From
  $to=Join-Path "$out\sources\shaders" $key;Freeze $From $to
  foreach($match in [regex]::Matches([IO.File]::ReadAllText($to),'(?m)^\s*#\s*include\s*"([^"\r\n]+)"')){
   $name=$match.Groups[1].Value;$included=Resolve-Shader $From $name;$edges.Add([pscustomobject]@{Domain='shader';Including=$key;Include=$name;Resolved=$included.Virtual});Walk-Shader $included.Source $included.Virtual
  }
 }
 foreach($entry in @('GPUParticles/MeshRenderVS.hlsl','GPUParticles/MeshOpaquePS.hlsl','GPUParticles/MeshRenderPS.hlsl')){$resolved=Resolve-Shader (Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\entry.hlsl') $entry;Walk-Shader $resolved.Source $resolved.Virtual}
}
function Native([string]$Program,[string[]]$Arguments,[string]$Name){
 $quoted=@($Arguments | ForEach-Object {'"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"'})
 Text "$out\$Name.command.txt" ($Program+' '+($quoted -join ' '))
 $p=Start-Process -FilePath $Program -ArgumentList ($quoted -join ' ') -WorkingDirectory $out -RedirectStandardOutput "$out\$Name.stdout.log" -RedirectStandardError "$out\$Name.stderr.log" -PassThru -NoNewWindow
 $handle=$p.Handle;$p.WaitForExit();$p.Refresh();$code=$p.ExitCode
 if($null -eq $code){throw "Native exit unavailable: $Name"}
 Text "$out\$Name.exit.txt" ([string]$code)
 Write-Host "$Name EXIT=$code";return [int]$code
}
# Extract balanced production definitions with comments/string literals ignored ONLY for brace counting.
# The returned text itself is not normalized, rewritten, instrumented or shortened.
function Extract-Function([string]$Source,[string]$Anchor){
 $start=$Source.IndexOf($Anchor,[StringComparison]::Ordinal);if($start -lt 0 -or $Source.IndexOf($Anchor,$start+1,[StringComparison]::Ordinal) -ge 0){throw "Missing/ambiguous function: $Anchor"}
 $brace=$Source.IndexOf('{',$start);$tokens=[regex]::Matches($Source.Substring($brace),'(?s)//[^\r\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|''(?:\\.|[^''\\])*''|[{}]')
 $depth=0;foreach($token in $tokens){if($token.Value -eq '{'){$depth++}elseif($token.Value -eq '}'){$depth--;if($depth -eq 0){return $Source.Substring($start,$brace+$token.Index+1-$start)}}}
 throw "Unbalanced definition: $Anchor"
}
function Verify-Inputs {
 $after=@(foreach($entry in $tracked){$live=(Get-FileHash -LiteralPath (Join-Path $root $entry.Source) -Algorithm SHA256).Hash;$snapshot=(Get-FileHash -LiteralPath (Join-Path $out $entry.Snapshot) -Algorithm SHA256).Hash;[pscustomobject]@{Source=$entry.Source;Snapshot=$entry.Snapshot;Before=$entry.SHA256;SourceAfter=$live;SnapshotAfter=$snapshot;Unchanged=($live -eq $entry.SHA256 -and $snapshot -eq $entry.SHA256)}})
 Csv "$out\source_after.csv" $after
 if(@($after | Where-Object {!$_.Unchanged}).Count){throw 'SOURCE_DRIFT: this run is not accepted as PASS'}
}
$exit=3
try {
 foreach($name in @('GPUParticlesMeshGpu.h','GPUParticlesMeshDrawBindings.h','GPUParticlesStateBackup.h','GPUParticlesMeshLightingSources.h','GPUParticlesMeshOpaqueDepth.h','GPUParticlesMeshOpaqueFog.h','GPUParticlesMeshGeometry.h')){Freeze-Cpp (Join-Path $cppRoot "Features\$name")}
 Freeze-Cpp (Join-Path $cppRoot 'Buffer.h')
 foreach($name in @('GPUParticles.cpp','GPUParticles.h','GPUParticlesMeshIntegration.h','GPUParticlesMeshMainRuntime.h','GPUParticlesMeshLightingSources.cpp','LightLimitFix.h')){Freeze (Join-Path $cppRoot "Features\$name") "$out\sources\provenance\$name"}
 foreach($name in @('mesh_render_probe.cpp','mesh_draw_contract_guard.cpp','mesh_draw_contract_window.cpp','mesh_draw_contract_capture_boundary.h')){Freeze (Join-Path $PSScriptRoot $name) "$out\sources\provenance\$name"}
 foreach($name in @('mesh_opaque_window_probe.cpp','run_mesh_opaque_window_probe.ps1')){Freeze (Join-Path $PSScriptRoot $name) "$out\sources\host\$name"}
 Freeze-Shaders
 $integration=[IO.File]::ReadAllText("$out\sources\provenance\GPUParticlesMeshIntegration.h")
 $mesh=Extract-Function $integration 'bool GPUParticles::DrawMeshGroup('
 $opaque=Extract-Function $integration 'ID3D11DepthStencilView* GPUParticles::DrawOpaqueMeshes('
 Text "$out\sources\window_methods.generated.inl" ($mesh+"`n`n"+$opaque+"`n")
 $depthSource=[IO.File]::ReadAllText("$out\sources\production\Features\GPUParticlesMeshOpaqueDepth.h")
 $depthAnchor='writeDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;'
 if(([regex]::Matches($depthSource,[regex]::Escape($depthAnchor))).Count -ne 1){throw 'Depth fault mutation boundary changed'}
 Text "$out\sources\window_depth_resources_negative.generated.h" ($depthSource.Replace($depthAnchor,'writeDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;'))
 $completedAnchor='return sceneReady ? runtime.opaqueDepth.ReadOnlyView(true) : nullptr;'
 $last=$opaque.LastIndexOf($completedAnchor,[StringComparison]::Ordinal)
 if($last -lt 0){throw 'Completed-On preservation mutation boundary changed'}
 $lostOn=$opaque.Remove($last,$completedAnchor.Length).Insert($last,'return nullptr;')
 Text "$out\sources\window_methods_negative_off.generated.inl" ($mesh+"`n`n"+$lostOn+"`n")
 Text "$out\negative-mutations.txt" "depth: production DepthResources WriteState description ALL -> ZERO in frozen resource-header COPY`nom: omit RestoreOutputMerger in frozen ScopedParticleStateBackup COPY`noff: restore unconditional return-null after exception, losing initialized current On depth COPY`nAll compile and execute the same host/oracles. Originals are immutable.`n"
 $state=[IO.File]::ReadAllText("$out\sources\production\Features\GPUParticlesStateBackup.h")
 $anchor='RestoreOutputMerger(sharedBackup->omRTVs, sharedBackup->omDSV);'
 if(([regex]::Matches($state,[regex]::Escape($anchor))).Count -ne 1){throw 'OM fault mutation boundary changed'}
 Text "$out\sources\window_state_backup_negative.generated.h" ($state.Replace('#include "Effects11/D3D11StateBackup.h"','#include "production/Features/Effects11/D3D11StateBackup.h"').Replace($anchor,'/* compiled negative: intentionally omit OM UAV restoration */'))
 $leaf=[IO.File]::ReadAllText("$out\sources\provenance\mesh_render_probe.cpp");$start=$leaf.IndexOf('int main(')
 if($start -lt 0){throw 'Leaf fixture prefix boundary changed'}
 Text "$out\sources\window_leaf.generated.inl" ($leaf.Substring(0,$start).Replace('#define NOMINMAX','').Replace('#include "../../CommunityShaders/src/Features/GPUParticlesMeshGpu.h"','#include "production/Features/GPUParticlesMeshGpu.h"'))
 $guard=[IO.File]::ReadAllText("$out\sources\provenance\mesh_draw_contract_guard.cpp");$start=$guard.IndexOf(' const std::string common=');$end=$guard.IndexOf(' std::ofstream debug(out+',$start)
 if($start -lt 0 -or $end -lt 0){throw 'Sentinel fixture extraction changed'}
 Text "$out\sources\window_sentinels.generated.inl" ($guard.Substring($start,$end-$start))
 $window=[IO.File]::ReadAllText("$out\sources\provenance\mesh_draw_contract_window.cpp");$start=$window.IndexOf('struct WindowSnapshot {');$end=$window.IndexOf('int main(',$start)
 if($start -lt 0 -or $end -lt 0){throw 'Snapshot fixture extraction changed'}
 Text "$out\sources\window_snapshot.generated.inl" ($window.Substring($start,$end-$start).Replace('7u,8u,12u','7u,8u,9u,12u'))
 $capture=[IO.File]::ReadAllText("$out\sources\provenance\GPUParticlesMeshLightingSources.cpp");$start=$capture.IndexOf('    MeshPixelInputs CaptureMeshPixelInputs(')
 if($start -lt 0){throw 'Complete Capture+MeshPixelBindings extraction changed'}
 Text "$out\sources\window_pixel_bindings.generated.inl" ("namespace GPUParticlesMesh`n{`n"+$capture.Substring($start))
 $limits=[IO.File]::ReadAllText("$out\sources\provenance\LightLimitFix.h");$limit=[regex]::Match($limits,'static constexpr uint MAX_LIGHTS = (\d+);');if(!$limit.Success){throw 'LLF limit extraction failed'}
 Text "$out\sources\mesh_draw_contract_limits.generated.h" ('#define MESH_DRAW_CONTRACT_MAX_LIGHTS '+$limit.Groups[1].Value+"`n")
 $boundary=[IO.File]::ReadAllText("$out\sources\provenance\mesh_draw_contract_capture_boundary.h")
 Text "$out\sources\window_capture_boundary.generated.h" ($boundary.Replace('struct SpecularProducer {','struct SpecularProducer {bool loaded=false;'))
 $header=[IO.File]::ReadAllText("$out\sources\provenance\GPUParticles.h");$enums=@(foreach($name in @('BlendMode','RenderMode')){$match=[regex]::Match($header,'(?s)enum class '+$name+'\s*\{.*?\};');if(!$match.Success){throw "Production enum missing: $name"};$match.Value})
 Text "$out\sources\window_enums.generated.inl" ($enums -join "`n")
 $source=[IO.File]::ReadAllText("$out\sources\provenance\GPUParticles.cpp");$start=$source.IndexOf('D3D11_BLEND_DESC blendDesc{};');$end=$source.IndexOf('premultipliedBlendState.put()',$start)
 if($start -lt 0 -or $end -lt 0){throw 'Production transparent blend boundary changed'}
 $assign=@([regex]::Matches($source.Substring($start,$end-$start),'(?m)^\s*blendDesc\.RenderTarget\[0\]\.[^;]+;') | ForEach-Object {$_.Value.Trim()})
 if($assign.Count -ne 9){throw "Production transparent blend assignments changed: $($assign.Count)"}
 Text "$out\sources\window_blend.generated.inl" ("inline D3D11_BLEND_DESC ProductionBlend(unsigned mode){D3D11_BLEND_DESC blendDesc{};`n"+($assign[0..7] -join "`n")+"`nif(mode!=0){"+$assign[8]+"}return blendDesc;}`n")
 Csv "$out\source_before.csv" $tracked;Csv "$out\include_edges.csv" $edges
 Text "$out\scope.txt" @'
REAL: verbatim GPUParticles::DrawOpaqueMeshes and DrawMeshGroup bodies, actual MainDrawBindings/Cross DrawBindings,
complete CaptureMeshPixelInputs + MeshPixelBindings, ParticleLighting PixelBindings, ScopedParticleStateBackup,
Effects11 D3D11ScopedPostFxBackup, Buffer/ConstantBuffer, BuildFogData and private DepthResources.
REAL GPU: production MeshRenderVS sorted-list variant (production compiles this even when DrawMeshGroup sorted=false),
MeshOpaquePS with plain/SKYLIGHTING defines, independent old MeshRenderPS and premult variant. Actual DrawInstancedIndirect,
real immutable references (0,0), real (3,1,0,0) args, source depth/stencil and private color/depth readback.
NAMED EXTERNAL FIXTURES: MeshReady/EmitterOccluded/sort admission, Geometry::Execute (returns already created
triangle-reference/indirect buffers), loader/sidecar data, smState primary-scene fog property, common/LLF/specular
producer authorization boundaries. No claim of engine producer authorization, GPU bridge generation, sorting or simulation.
Depth telemetry forwards real production Begin/Poll/copy/clear/allocations unchanged; no ReadState, ShaderView,
DepthOnlyBlendState or separate depth-only PS exists in this single-pass suite. Each actual Opaque draw writes
color and depth together with WriteALL, blend disabled and all channels enabled. The Opaque render path does not
clear/replace original PS t17 (the existing outer guard may unbind it during restoration); current EHF uses clip.w,
not t17. Later transparent consumers use the returned read-only On DSV.
CB telemetry forwards real ConstantBuffer Map/Unmap except named pre-upload checkpoints. Geometry publication
has an explicit test-only scope-exit fault: with valid preparation, the unchanged DrawMeshGroup already issued
its real DrawInstancedIndirect before that destructor throws into its original catch. GPU IA counts and color/depth
readback prove actual submission; this is not a real driver exception, Map failure or production destructor contract.
WindowSnapshot is the old independent fixture plus b9; all production guard/method bodies remain immutable.
All Get state, shader objects and real class instance identities, PS t17/b9/s0, OM RTV/DSV/UAVs/blend/depth are compared.
Matrix includes two overlapping Opaque batches, reversed emitter indices and actual triangle indices, On/Off and
LESS_EQUAL/GREATER_EQUAL, partial material/lifetime alpha, native fog/EHF/background independence, per-mode Begin counts,
frame refresh/cache reuse, invalid shader/fog publication, wrong-size rejection and idle no-allocation/no-draw.
Named CB/Geometry checkpoints, exhausted budget, unavailable opaque shaders, Mesh-only/sorted admission and old
transparent overlap/DepthZERO/production blend equations are checked. P1 late-Off budget/Geometry failure must preserve
completed On depth, then block a REAL old Alpha Mesh behind On; source depth/stencil and original transparent t17 survive.
P2 adds separate left/right On geometry: first/second preparation failures and actual-draw scope-exit failures.
A fresh clone with zero submitted colors is legal: depth must equal the source and real Alpha must remain visible.
Submitted colors must protect their own pixels from behind Alpha; uncolored pending geometry must not occlude it.
The compiled old return-null mutant must visibly mix Alpha into On/P2 submitted pixels and fail the SAME pixel oracle.
Typed D32_FLOAT_S8X24 source depth/stencil remains unchanged. Loaded Skylighting supplies ONLY Opaque key 32
across frames 7->8 in the SAME runtime/cache while the probe changes null->nonnull: actual SKYLIGHTING PS must draw.
The named common producer denies probe
permission, so actual b8 bit4 remains zero and real nonzero PBR ambient pixels equal the no-SKYLIGHTING neutral
reference (not an Unlit bypass). These checks do not claim the full engine producer or specular authorization path.
A dry run is never a final PASS. Frozen switch requires owner stability confirmation; any live/snapshot drift rejects it.
No game, MO2, deployment, main project build, full FXC matrix, VR/dynamic-resolution or GPU performance claim.
Source .h/.cpp closure and every shader quoted include are frozen before compilation; actual FXC /Vi inputs verified.
Negative controls are successful native compiles followed by the SAME behavioral oracle exiting 2; setup errors exit 3.
C++ host diagnostics must be zero. FXC must exit zero; raw FXC include warnings are retained and counted separately,
not suppressed or erased and not treated as D3D debug warnings. No claim of warning-free production shader includes.
'@
 $frozenInputs=@(Get-ChildItem -LiteralPath "$out\sources" -Recurse -File | Sort-Object FullName | ForEach-Object {[pscustomobject]@{Path=(Relative $_.FullName $out);SHA256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}})
 Csv "$out\frozen_inputs_sha256.csv" $frozenInputs;$byPath=@{};foreach($entry in $frozenInputs){$byPath[$entry.Path]=$entry.SHA256}
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community';Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll";Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
 $cl=(Get-Command cl.exe).Source;$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 foreach($variant in @('production','negative-depth','negative-om','negative-off')){
  $args=@('/nologo','/std:c++23preview','/EHsc','/O2','/W3','/fp:precise','/showIncludes',"/I$out\sources","/Fo$out\$variant.obj","/Fd$out\$variant.pdb","/Fe$out\$variant.exe")
  if($variant -eq 'negative-depth'){$args+='/DWINDOW_NEGATIVE_DEPTH=1'}
  if($variant -eq 'negative-om'){$args+='/DWINDOW_NEGATIVE_OM=1'}
  if($variant -eq 'negative-off'){$args+='/DWINDOW_NEGATIVE_OFF=1'}
  $code=Native $cl ($args+@("$out\sources\host\mesh_opaque_window_probe.cpp",'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib','runtimeobject.lib')) "$variant-host-compile"
  if($code -ne 0){throw "Host compile failed: $variant"}
 }
 $shaderRoot="$out\sources\shaders"
 foreach($compile in @(
  @{Name='mesh-vs';File='MeshRenderVS.hlsl';Profile='vs_5_0';Defines=@('GPUPARTICLES_SORTED_LIST=1')},
  @{Name='opaque-ps';File='MeshOpaquePS.hlsl';Profile='ps_5_0';Defines=@('PSHADER=1')},
  @{Name='opaque-sky-ps';File='MeshOpaquePS.hlsl';Profile='ps_5_0';Defines=@('PSHADER=1','SKYLIGHTING=1')},
  @{Name='legacy-ps';File='MeshRenderPS.hlsl';Profile='ps_5_0';Defines=@('PSHADER=1')},
  @{Name='legacy-premult-ps';File='MeshRenderPS.hlsl';Profile='ps_5_0';Defines=@('PSHADER=1','GPUPARTICLES_PREMULTIPLIED=1')}
 )){
  $args=@('/nologo','/T',$compile.Profile,'/E','main','/O3','/Ges','/Vi','/I',$shaderRoot,'/Fo',"$out\$($compile.Name).bin")
  foreach($define in $compile.Defines){$args+=@('/D',$define)};$file=Join-Path "$shaderRoot\GPUParticles" $compile.File
  $code=Native $fxc ($args+@($file)) ($compile.Name+'-compile');$compiles.Add([pscustomobject]@{Name=$compile.Name;File=$file;Profile=$compile.Profile;Defines=($compile.Defines -join ';');Exit=$code})
  if($code -ne 0){throw "FXC compile failed: $($compile.Name)"}
 }
 Csv "$out\shader_compiles.csv" $compiles
 $actual=@(foreach($compile in $compiles){$trace=[IO.File]::ReadAllText("$out\$($compile.Name)-compile.stdout.log")+[IO.File]::ReadAllText("$out\$($compile.Name)-compile.stderr.log");$matches=[regex]::Matches($trace,'(?m)^Resolved to \[([^\]\r\n]+)\]');if(!$matches.Count){throw "FXC include trace missing: $($compile.Name)"}
  foreach($path in @(@($compile.File)+@($matches | ForEach-Object {$_.Groups[1].Value}) | Sort-Object -Unique)){
   $full=[IO.Path]::GetFullPath($path);if(!$full.StartsWith("$out\sources\",[StringComparison]::OrdinalIgnoreCase)){throw "Actual FXC input escaped frozen closure: $full"};$relative=Relative $full $out;$after=(Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash
   if(!$byPath[$relative] -or $byPath[$relative] -ne $after){throw "Actual FXC input not frozen: $relative"};[pscustomobject]@{Compile=$compile.Name;Path=$relative;SHA256=$after}
  }
 })
 Csv "$out\actual_fxc_include_closure.csv" $actual
 $results=@(foreach($variant in @('production','negative-depth','negative-om','negative-off')){$code=Native "$out\$variant.exe" @($out,"$out\$variant") "$variant-run";$summary=$null;if(Test-Path -LiteralPath "$out\$variant\summary.json"){$summary=[IO.File]::ReadAllText("$out\$variant\summary.json") | ConvertFrom-Json};[pscustomobject]@{Variant=$variant;Exit=$code;Summary=$summary}})
 $positive=$results[0].Exit -eq 0 -and $results[0].Summary.pass -and $results[0].Summary.failures -eq 0 -and $results[0].Summary.warningErrors -eq 0
 $negativeDepth=$results[1].Exit -eq 2 -and $results[1].Summary.failures -gt 0
 $negativeOM=$results[2].Exit -eq 2 -and $results[2].Summary.failures -gt 0
 $negativeOff=$results[3].Exit -eq 2 -and $results[3].Summary.failures -gt 0
 $depthFailures=@();$omFailures=@();$offFailures=@();$partialFailures=@()
 foreach($variant in @('negative-depth','negative-om','negative-off')){
  $assertions=Join-Path $out "$variant\assertions.csv"
  if(Test-Path -LiteralPath $assertions){$failures=@(Import-Csv -LiteralPath $assertions | Where-Object {$_.pass -eq '0'})
   if($variant -eq 'negative-depth'){$depthFailures=@($failures | Where-Object {$_.category -eq 'depth' -or $_.category -eq 'pixel'})}
   if($variant -eq 'negative-om'){$omFailures=@($failures | Where-Object {$_.category -eq 'state'})}
   if($variant -eq 'negative-off'){$offFailures=@($failures | Where-Object {$_.category -eq 'late_failure' -and $_.label -eq 'behind_Alpha_must_not_mix_into_On'});$partialFailures=@($failures | Where-Object {$_.category -eq 'partial_failure' -and $_.label -eq 'Alpha_protects_drawn_and_reveals_uncolored'})}
  }
 }
 $negativeDepth=$negativeDepth -and $depthFailures.Count -gt 0
 $negativeOM=$negativeOM -and $omFailures.Count -gt 0
 $negativeOff=$negativeOff -and @($offFailures | Where-Object {$_.case -eq 'late_off_1'}).Count -gt 0 -and @($offFailures | Where-Object {$_.case -eq 'late_off_2'}).Count -gt 0 -and @($partialFailures | Where-Object {$_.case -eq 'partial_on_2'}).Count -gt 0 -and @($partialFailures | Where-Object {$_.case -eq 'partial_on_4'}).Count -gt 0
 $diagnostics=@(Get-ChildItem -LiteralPath $out -Filter '*-compile.*.log' -File | ForEach-Object {$file=$_;foreach($line in [IO.File]::ReadAllLines($file.FullName)){if($line -match '\b(?:warning|error) [CX]\d+'){[pscustomobject]@{Log=$file.Name;Diagnostic=$line}}}})
 Csv "$out\compiler_diagnostics.csv" $diagnostics
 $hostDiagnostics=@($diagnostics | Where-Object {$_.Log -like '*-host-compile.*'})
 $shaderDiagnostics=@($diagnostics | Where-Object {$_.Log -notlike '*-host-compile.*'})
 # Acceptance requires all FXC native exits zero and retains every raw warning; unlike D3D debug
 # warnings, existing unrelated include diagnostics are not silently promoted to a new task gate.
 $positive=$positive -and $hostDiagnostics.Count -eq 0
 $suite=[ordered]@{OwnerFrozen=[bool]$Frozen;ProductionPassed=$positive;DepthWriteMutantRejected=$negativeDepth;OMRestoreMutantRejected=$negativeOM;CompletedOnMutantRejected=$negativeOff;NativeResults=$results;ShaderCompiles=$compiles.Count;ActualFXCIncludeStageFiles=$actual.Count;FrozenFiles=$frozenInputs.Count;CompilerDiagnostics=$diagnostics.Count;HostCompilerDiagnostics=$hostDiagnostics.Count;FXCIncludeDiagnostics=$shaderDiagnostics.Count;MutantDepthPixelFailures=$depthFailures.Count;MutantOMStateFailures=$omFailures.Count;MutantCompletedOnPixelFailures=$offFailures.Count;MutantPartialOnPixelFailures=$partialFailures.Count;SinglePassColorDepth=$true;PrivateDepthShaderResource=$false;ProductionFunctionBodiesVerbatim=$true;GeometryAndEngineProducersAreFixtures=$true}
 Text "$out\suite.json" ($suite | ConvertTo-Json -Depth 8)
 Verify-Inputs
 foreach($entry in $frozenInputs){if((Get-FileHash -LiteralPath (Join-Path $out $entry.Path) -Algorithm SHA256).Hash -ne $entry.SHA256){throw "Frozen input drift: $($entry.Path)"}}
 if(!$positive -or !$negativeDepth -or !$negativeOM -or !$negativeOff){$exit=2;throw 'Behavior oracle failed; inspect suite/native logs (setup exit 3 is not mutant rejection)'}
 $exit=0
 Text "$out\acceptance.txt" $(if($Frozen){'FROZEN_PASS: owner stability confirmed, exact source closure unchanged, positive + three behavioral mutants accepted.'}else{'DRY_RUN_ONLY: frozen snapshots executed but production owner has not confirmed stability; NOT a final PASS.'})
}catch{
 Text "$out\runner-error.txt" ($_ | Out-String);Write-Host $_
}finally{
 try{Verify-Inputs}catch{$exit=2;Text "$out\source-drift-error.txt" ($_ | Out-String);Write-Host $_}
 $artifacts=@(Get-ChildItem -LiteralPath $out -Recurse -File | Where-Object {$_.Name -ne 'artifact_sha256.csv'} | Sort-Object FullName | ForEach-Object {[pscustomobject]@{Path=(Relative $_.FullName $out);SHA256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}})
 Csv "$out\artifact_sha256.csv" $artifacts
}
if($exit -ne 0){Write-Host "MESH_OPAQUE_WINDOW_SUITE=FAIL EXIT=$exit $out";exit $exit}
if($Frozen){Write-Host "MESH_OPAQUE_WINDOW_SUITE=FROZEN_PASS $out"}else{Write-Host "MESH_OPAQUE_WINDOW_SUITE=DRY_RUN_ONLY $out"}
exit 0
