param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Run=('window-'+[DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\draw-contract01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing existing run'}
$utf8=New-Object Text.UTF8Encoding($false)
$paths=@('CommunityShaders\src\Features\GPUParticles.cpp','CommunityShaders\src\Features\GPUParticlesMeshDrawBindings.h','CommunityShaders\src\Features\GPUParticlesCrossBindings.h','CommunityShaders\src\Features\GPUParticlesStateBackup.h','CommunityShaders\src\Features\Effects11\D3D11StateBackup.h','CommunityShaders\src\Features\GPUParticlesMeshLightingSources.h','CommunityShaders\src\Features\GPUParticlesMeshLightingSources.cpp','CommunityShaders\src\Features\ParticleLightingSources.h','CommunityShaders\src\Features\ParticleLightingFrame.h','tools\gpuparticles-regression\mesh_draw_contract_guard.cpp','tools\gpuparticles-regression\mesh_draw_contract_pixel.cpp','tools\gpuparticles-regression\mesh_draw_contract_window.cpp','tools\gpuparticles-regression\run_mesh_draw_contract_probe.ps1','tools\gpuparticles-regression\run_mesh_draw_contract_window.ps1')
$paths+=@('CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshRenderVS.hlsl','CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshRenderPS.hlsl','CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshSurfaceLighting.hlsli')
$paths+=@('CommunityShaders\src\Features\GPUParticlesMeshIntegration.h','CommunityShaders\src\Features\LightLimitFix.h','tools\gpuparticles-regression\mesh_draw_contract_capture_boundary.h')
function HashSources {return (($paths|ForEach-Object {"$((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root $_)).Hash)  $_"}) -join "`n")+"`n"}
$before=HashSources
# Preserve and rerun the original 177 PS / 410 narrow-guard assertions and compiled mutants.
& "$PSScriptRoot\run_mesh_draw_contract_probe.ps1" -Run $Run
[IO.File]::WriteAllText("$out\window-source-before.sha256.txt",$before,$utf8)
function Native([string]$exe,[string[]]$a,[string]$stage,[int]$expected=0){
 $quoted=($a|ForEach-Object {'"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"'}) -join ' '
 [IO.File]::WriteAllText("$out\$stage.command.txt",$exe+"`n"+($a -join "`n"),$utf8)
 $start=@{FilePath=$exe;WorkingDirectory=$out;NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$out\$stage.stdout.log";RedirectStandardError="$out\$stage.stderr.log"};if($quoted){$start.ArgumentList=$quoted}
 $p=Start-Process @start;$handle=$p.Handle;$p.WaitForExit();$p.Refresh();$exit=$p.ExitCode
 [IO.File]::AppendAllText("$out\native-exits.log","$stage=$exit expected=$expected`n",$utf8);Write-Output "$stage=$exit expected=$expected"
 if($exit -ne $expected){throw "$stage unexpected exit; evidence $out"}
}
try{
 foreach($path in $paths){$dest=Join-Path "$out\window-source-snapshot" $path;New-Item -ItemType Directory -Force (Split-Path $dest)|Out-Null;Copy-Item -LiteralPath (Join-Path $root $path) -Destination $dest}
 $bindingSource=[IO.File]::ReadAllText("$root\CommunityShaders\src\Features\GPUParticlesMeshLightingSources.cpp")
 $start=$bindingSource.IndexOf('    MeshPixelInputs CaptureMeshPixelInputs(')
 if($start -lt 0 -or -not $bindingSource.EndsWith("}`n")){throw 'MeshPixelBindings extraction boundary changed'}
 # Verbatim production CaptureMeshPixelInputs and binding methods; only named external producers are fixtures.
 $limits=[IO.File]::ReadAllText("$root\CommunityShaders\src\Features\LightLimitFix.h")
 $limit=[regex]::Match($limits,'static constexpr uint MAX_LIGHTS = (\d+);');if(-not $limit.Success){throw 'Actual LLF limit extraction failed'}
 [IO.File]::WriteAllText("$out\mesh_draw_contract_limits.generated.h",'#define MESH_DRAW_CONTRACT_MAX_LIGHTS '+$limit.Groups[1].Value+"`n",$utf8)
 [IO.File]::WriteAllText("$out\mesh_draw_contract_pixel_bindings.generated.inl","namespace GPUParticlesMesh`n{`n"+$bindingSource.Substring($start),$utf8)
 $productionSource=[IO.File]::ReadAllText("$root\CommunityShaders\src\Features\GPUParticles.cpp")
 $samplerStart=$productionSource.IndexOf("`tclass ScopedPixelSamplerSlot");$samplerEnd=$productionSource.IndexOf("`t};",$samplerStart)+4
 if($samplerStart -lt 0 -or $samplerEnd -le $samplerStart){throw 'Production sampler guard extraction boundary changed'}
 [IO.File]::WriteAllText("$out\mesh_draw_contract_sampler.generated.inl","namespace {`n"+$productionSource.Substring($samplerStart,$samplerEnd-$samplerStart)+"`n}`n",$utf8)
 $sentinelSource=[IO.File]::ReadAllText("$PSScriptRoot\mesh_draw_contract_guard.cpp")
 $start=$sentinelSource.IndexOf(' const std::string common=');$end=$sentinelSource.IndexOf(' std::ofstream debug(out+', $start)
 if($start -lt 0 -or $end -lt 0){throw 'Owned sentinel extraction boundary changed'}
 [IO.File]::WriteAllText("$out\mesh_draw_contract_sentinels.generated.inl",$sentinelSource.Substring($start,$end-$start),$utf8)
 $fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 Native $fxc @('/nologo','/T','vs_5_0','/E','main','/D','GPUPARTICLES_SORTED_LIST=1','/I',"$out\sources",'/I',"$out\sources\aio",'/Fo',"$out\mesh-vs-window.bin","$out\sources\GPUParticles\MeshRenderVS.hlsl") 'window-production-VS-compile'
 $cl=(Get-Command cl.exe).Source
 Native $cl @('/nologo','/std:c++20','/EHsc','/O2','/W3','/fp:precise',"/I$out","$PSScriptRoot\mesh_draw_contract_window.cpp","/Fe:$out\window.exe",'/link','d3d11.lib','d3dcompiler.lib') 'window-host-compile'
 foreach($case in @('window-plain-control','window-real-instances')){New-Item -ItemType Directory "$out\$case"|Out-Null;Copy-Item "$out\mesh-vs-window.bin","$out\mesh-ps.bin" "$out\$case"}
 # Plain VS/PS/CS control is not a substitute for the required class-instance contract.
 Native "$out\window.exe" @("$out\window-plain-control",'plain') 'window-plain-control-behavior'
 Native "$out\window.exe" @("$out\window-real-instances") 'window-real-instances-behavior'
 foreach($case in @('window-plain-control','window-real-instances')){
  if([IO.File]::ReadAllLines("$out\$case\window-mismatches.csv").Count -ne 1){throw 'Class-instance fix still has actual Get restoration mismatches'}
  $warnings=[IO.File]::ReadAllLines("$out\$case\window-debug.txt")
  if($warnings.Count -ne 0){throw 'Positive window must have zero D3D messages; null-point sampler warning is not exempted'}
 }
 # A valid but wrong same-type instance must fail identity assertions, not crash the runtime.
 $backup=[IO.File]::ReadAllText("$root\CommunityShaders\src\Features\Effects11\D3D11StateBackup.h")
 $correct='ctx->VSSetShader(vs, vsClassInstanceCount ? vsClassInstances : nullptr, vsClassInstanceCount);'
 $wrong='ctx->VSSetShader(vs, psClassInstanceCount ? psClassInstances : nullptr, psClassInstanceCount);'
 if(-not $backup.Contains($correct)){throw 'Outer instance-identity mutant boundary missing'}
 [IO.File]::WriteAllText("$out\mesh_draw_contract_outer_negative.h",$backup.Replace($correct,$wrong),$utf8)
 $particle=[IO.File]::ReadAllText("$root\CommunityShaders\src\Features\GPUParticlesStateBackup.h").Replace('#include "Effects11/D3D11StateBackup.h"','#include "mesh_draw_contract_outer_negative.h"')
 [IO.File]::WriteAllText("$out\mesh_draw_contract_particle_backup_negative.h",$particle,$utf8)
 $hostSource=[IO.File]::ReadAllText("$PSScriptRoot\mesh_draw_contract_window.cpp").Replace('#include "../../CommunityShaders/src/Features/GPUParticlesStateBackup.h"','#include "mesh_draw_contract_particle_backup_negative.h"')
 [IO.File]::WriteAllText("$out\mesh_draw_contract_window_negative.cpp",$hostSource,$utf8)
 Native $cl @('/nologo','/std:c++20','/EHsc','/O2','/W3','/fp:precise',"/I$out","/I$PSScriptRoot","$out\mesh_draw_contract_window_negative.cpp","/Fe:$out\window-negative.exe",'/link','d3d11.lib','d3dcompiler.lib') 'window-negative-compile'
 New-Item -ItemType Directory "$out\window-negative"|Out-Null;Copy-Item "$out\mesh-vs-window.bin","$out\mesh-ps.bin" "$out\window-negative"
 Native "$out\window-negative.exe" @("$out\window-negative") 'window-negative-behavior' 2
 $negative=[IO.File]::ReadAllText("$out\window-negative\window-mismatches.csv")
 foreach($path in 0..29){if(-not $negative.Contains("$path,VS.instances.0,")){throw 'Mutant must fail VS instance identity on every actual draw path'}}
 # Recreate the old no-fallback binding in an evidence-only copy. Must compile and fail behavior.
 $binding=[IO.File]::ReadAllText("$out\mesh_draw_contract_pixel_bindings.generated.inl")
 $correctSampler='auto* sampler = inputs.point.sampler ? inputs.point.sampler.Get() : neutralPointSampler;'
 if(-not $binding.Contains($correctSampler)){throw 'No-fallback mutation boundary missing'}
 [IO.File]::WriteAllText("$out\mesh_draw_contract_no_fallback.generated.inl",$binding.Replace($correctSampler,'auto* sampler = inputs.point.sampler.Get();'),$utf8)
 $noFallback=[IO.File]::ReadAllText("$PSScriptRoot\mesh_draw_contract_window.cpp").Replace('#include "mesh_draw_contract_pixel_bindings.generated.inl"','#include "mesh_draw_contract_no_fallback.generated.inl"')
 [IO.File]::WriteAllText("$out\mesh_draw_contract_no_fallback.cpp",$noFallback,$utf8)
 Native $cl @('/nologo','/std:c++20','/EHsc','/O2','/W3','/fp:precise',"/I$out","/I$PSScriptRoot","$out\mesh_draw_contract_no_fallback.cpp","/Fe:$out\window-no-fallback.exe",'/link','d3d11.lib','d3dcompiler.lib') 'window-no-fallback-compile'
 New-Item -ItemType Directory "$out\window-no-fallback"|Out-Null;Copy-Item "$out\mesh-vs-window.bin","$out\mesh-ps.bin" "$out\window-no-fallback"
 Native "$out\window-no-fallback.exe" @("$out\window-no-fallback") 'window-no-fallback-behavior' 2
 $samplerFailures=[IO.File]::ReadAllText("$out\window-no-fallback\window-mismatches.csv")
 foreach($path in (@(3..11)+@(18..26))){if(-not $samplerFailures.Contains("$path,PS.s3.active,")){throw 'Old no-fallback variant must fail active sampler identity on each denied-point draw'}}
 $oldWarnings=[IO.File]::ReadAllLines("$out\window-no-fallback\window-debug.txt")
 if($oldWarnings.Count -ne 18){throw 'Old no-fallback variant must reproduce eighteen unsuppressed sampler warnings'}
 foreach($warning in $oldWarnings){if($warning -notmatch '^\d+,2,352,.*Slot 3, but none is bound'){throw 'Unexpected warning in no-fallback negative control'}}
 [IO.File]::WriteAllText("$out\window-scope.txt",@'
REAL production classes: MainDrawBindings + nested Cross DrawBindings, CaptureMeshPixelInputs COMPLETE function and MeshPixelBindings (verbatim extracted definitions), ParticleLighting::PixelBindings, D3D11ScopedPostFxBackup + ScopedParticleStateBackup. Exact outer ownership ordering from GPUParticles.cpp:7662-7674; nested main/pixel ordering from GPUParticlesMeshIntegration.h. No substitute restore implementation.
REAL GPU: current production MeshRenderVS (sorted) + MeshRenderPS, actual triangle/particle/emitter/state/surface buffers, real DrawInstancedIndirect arguments (3,1,0,0), output readback (.15,.25,.35,.5). Paths: normal; intentional exception AFTER actual draw; wrong-frame publication withdrawal (actual draw returns transparent). Every path starts with the draw particle resource as nonempty OM u1 UAV, and must restore that exact UAV identity after SRV consumption.
GET coverage: VS/PS/GS/HS/DS/CS shader objects and instances; VS b0..4 t0..15; PS b0..8,b12; PS t0..18,t30..31,t39..46,t50,t60..65,t76..77,t98; PS s0,s1,s2,s3,s4 (real verbatim ScopedPixelSamplerSlot for s1); CS b0..1,t0..3,u0..3; IA layout/topology/VB0+stride+offset; RS rasterizer and two viewports; OM RTV0/DSV,u1..7,blend+four factors+sample mask,depth state+stencil reference. Relevant object/resource sentinels nonempty with real dynamic-linkage instances, except the deliberate second set of fifteen draws starts with original PS s3=null and requires that exact null restoration.
BOUNDARY: composed real GPU window, not full GPUParticles::Draw or DrawMeshGroup engine function. Named EXTERNAL producer fixtures ONLY: ParticleLighting::CapturePixelInputs, DynamicCubemaps GetParticleSpecularResources, and LLF publication.Ready verdict. They do not prove engine producer authorization (existing producer128/point117/shadow42 remain independent evidence). Actual CaptureMeshPixelInputs flags/short-circuit/ref retention/frame are NOT reimplemented. Thirty draws combine five Capture cases (success, frozen-point wrong frame, Ready denial, missing shared, incomplete specular) with normal/unwind/shader-publication withdrawal and original PS s3 nonnull/null; real generated b8 is uploaded each time. Real MeshPixelBindings borrows the neutral sampler only for missing point sampler; authorized sampler identity and flags are preserved. Missing both samplers throws before point/specular access, with common RAII rollback checked; authorized point sampler with null fallback is checked. Production integration passes existing linearClampSampler.get(), no sampler creation/budget change. Does not execute engine admission, bridge Execute/atomic transaction, simulation/sort, Ribbon/Volume paths, diagnostics, camera resolution, engine allocation/Map exception, actual indirect argument producer, game/performance. No claim those passed. Exception is deliberate host unwind after real draw. Withdrawal is real shader publication discard, not a runtime geometry failure injection.
FIXED outer shader contract: SDK-bounded fixed VS/PS/CS instance arrays, actual Get counts, complete AddRef ownership and Release. Full real-instance VS/PS/CS+GS/HS/DS process must complete all thirty actual indirect draw paths with exact Get restoration and zero debug warnings/errors. The historical Capture-denied null-s3 warning is fixed by borrowing the existing neutral sampler, without promoting authorization flags. The compiled old no-fallback variant must reproduce eighteen active-sampler mismatches and eighteen unsuppressed warning 352 entries, with behavioral exit 2 (not AV). Separate interface-free VS/PS/CS control proves zero-instance nonnull-shader behavior. Five repeated actual Save/Release cycles check acquired instance refs (+2 for shared VS/CS instance, +1 for distinct PS instance), balanced release and cleared fixed storage; null-shader Save/Restore and repeated Release are checked. Wrong-instance mutant restores the legal PS instance to VS, must compile then fail VS instance identity on all three draw paths with assertion exit 2, never an AV. Original guard410/PS177 and both original compiled behavioral mutants remain recorded. Historical window04 native access violation RED is retained unchanged.
'@,$utf8)
 Write-Output "MESH_SHADER_INSTANCE_FIX=PASS; CAPTURE_NEUTRAL_SAMPLER=PASS EVIDENCE=$out"
}finally{
 $after=HashSources;[IO.File]::WriteAllText("$out\window-source-after.sha256.txt",$after,$utf8)
 if($before -cne $after){throw 'Window source drift; evidence not accepted'}
 Get-ChildItem -LiteralPath $out -Filter 'mesh_draw_contract_*.inl' -File | Get-FileHash -Algorithm SHA256 | Export-Csv "$out\window-extraction-sha256.csv" -NoTypeInformation -Encoding UTF8
}
