param()
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
$build = Join-Path $cs 'build\ALL\particle-frame-tests'
New-Item -ItemType Directory -Path $build -Force | Out-Null
$text = [IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")
$header = [IO.File]::ReadAllText("$cs\src\Features\GPUParticles.h")
$encoding = New-Object Text.UTF8Encoding($false)
function Slice([string]$Start,[string]$End,[int]$Offset=0) {
    $a=$text.IndexOf($Start,$Offset,[StringComparison]::Ordinal)
    if($a -lt 0){throw "Missing production start: $Start"}
    $b=$text.IndexOf($End,$a+$Start.Length,[StringComparison]::Ordinal)
    if($b -le $a){throw "Missing production end: $End"}
    $text.Substring($a,$b-$a)
}
$types=''
foreach($name in @('EmitterData','ParticleData','PerFrameData','FrameState')) {
    $a=$header.IndexOf("struct $name`r`n")
    $b=$header.IndexOf('};',$a)
    if($a -lt 0 -or $b -lt $a){throw "Missing actual type $name"}
    $types += $header.Substring($a,$b+2-$a)+"`r`n"
}
[IO.File]::WriteAllText("$build\particle_frame_types.h",$types,$encoding)
# L4 consumer has its own real-source/WARP probe; preserve every core assertion here.
$fixture=Slice 'void GPUParticles::CreateUpdateShaders()' 'void GPUParticles::InvalidateTransmittance()'
$fixture+=Slice 'void GPUParticles::EarlyPrepass()' 'void GPUParticles::Draw()'
$fixture+=Slice 'uint32_t GPUParticles::ComputeSpawnCount(' 'GPUParticles::EmitterData GPUParticles::BuildEmitterData('
$fixture+=Slice 'void GPUParticles::LoadEmitters(bool a_reloadAssets)' '// Assets are keyed by path'
$fixture+='(void)a_reloadAssets; ++loads; for(auto& e:emitters){e.quota=std::min(e.maxParticles,poolLimit); e.emitterInitialized=false;}' + "`r`n}`r`n"
# Execute the real Draw fallback/query gate and render admission; only the remaining
# late camera/lighting/sort/draw plumbing is represented by a consumption observation.
$draw=$text.IndexOf('void GPUParticles::Draw()')
$fixture+=Slice 'void GPUParticles::Draw()' '// The render groups of this frame.'
$fixture+='const bool diagFrame = (updateTiming.frameIndex % 30) == 0;' + "`r`n"
$fixture+=Slice 'const bool diagnosticFrame = diagFrame && panelVisible;' '// The clip probe runs' $draw
$fixture+=Slice 'const bool readbackCounts = countReadbackRequested && diagnosticFrame;' 'countReadbackRequested = false;' $draw
$fixture+='countReadbackRequested = false; if(readbackCounts) ++readbackVisits;' + "`r`n"
$fixture+=Slice 'if (!renderVS || !renderPS || !simulateCS || !emitCS)' '// Frustum culling is disabled again' $draw
$fixture+=Slice 'auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];' '// Step 3 of docs/particle-emission-pool.md' $draw
$fixture+='++drawVisits;' + "`r`n}`r`n"
$fixture+=Slice 'void GPUParticles::DrawForPostProcess(' 'void GPUParticles::CreateUpdateShaders()'
$fixture+="void GPUParticles::DrawLifecyclePanel() {`r`n"
$fixture+=Slice 'const uint32_t lastUpdateFrame = frameLifecycle.Frame();' 'if (shaderCompilationAttempted &&'
$fixture+="`r`n}`r`n"
$fixturePath="$build\particle_frame_under_test.h"
[IO.File]::WriteAllText($fixturePath,$fixture,$encoding)
$lifecycle=[IO.File]::ReadAllText("$cs\src\Features\GPUParticlesFrameLifecycle.h")
New-Item -ItemType Directory -Path "$build\GPUParticles", "$build\Common" -Force | Out-Null
foreach($file in @('EmitCS.hlsl','SimulateCS.hlsl')) {Copy-Item "$cs\features\GPUParticles\Shaders\GPUParticles\$file" "$build\$file"}
Copy-Item "$cs\features\GPUParticles\Shaders\GPUParticles\GPUParticles.hlsli" "$build\GPUParticles\GPUParticles.hlsli"
Copy-Item "$cs\package\Shaders\Common\Random.hlsli" "$build\Common\Random.hlsli"
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
function Compile([string]$Name) {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" /I "$cs\src\Features" "$dir\particle_frame_lifecycle_probe.cpp" "/Fe:$Name.exe" /link d3d11.lib d3dcompiler.lib
    if($LASTEXITCODE -ne 0){throw "Fixture did not compile (not behavior RED): $Name"}
}
try {
    [IO.File]::WriteAllText("$build\GPUParticlesFrameLifecycle.h",$lifecycle,$encoding)
    Compile 'particle-frame'
    & .\particle-frame.exe
    if($LASTEXITCODE -ne 0){throw 'Production lifecycle behavior failed'}
    # Persist executable fault-injection controls. No production source mutation.
    foreach($mode in @('once','invalidate')) {
        if($mode -eq 'once'){$mutated=$lifecycle.Replace('if (attempted && attemptFrame == frame)','if (false)')}
        else{$mutated=$lifecycle.Replace('published = false; ++generation;', '/* injected: no invalidation */')}
        if($mutated -eq $lifecycle){throw "Negative mutation missing: $mode"}
        [IO.File]::WriteAllText("$build\GPUParticlesFrameLifecycle.h",$mutated,$encoding)
        [IO.File]::WriteAllText("$build\particle_frame_negative_$mode.h",$mutated,$encoding)
        Compile "particle-frame-negative-$mode"
        $output=& ".\particle-frame-negative-$mode.exe"
        $exit=$LASTEXITCODE
        $output | Write-Output
        if($exit -eq 0 -or ($output -join "`n") -notmatch 'FAIL: (once attempt gate|invalidation revokes publication)'){throw "Negative control did not reject $mode"}
        Write-Output "RED confirmed: $mode mutation rejected by executable assertion"
    }
    [IO.File]::WriteAllText("$build\GPUParticlesFrameLifecycle.h",$lifecycle,$encoding)
    $mutated=$fixture.Replace('if (!frameLifecycle.TryBegin(state->frameCount, a_phase))','if ((frameLifecycle.TryBegin(state->frameCount, a_phase), false))')
    if($mutated -eq $fixture){throw 'Missing production once-attempt admission'}
    [IO.File]::WriteAllText($fixturePath,$mutated,$encoding)
    [IO.File]::WriteAllText("$build\particle_frame_negative_production_once.h",$mutated,$encoding)
    Compile 'particle-frame-negative-production-once'
    $output=& .\particle-frame-negative-production-once.exe
    $exit=$LASTEXITCODE
    $output | Write-Output
    if($exit -eq 0 -or ($output -join "`n") -notmatch 'FAIL: Early Early Late must not dispatch twice'){throw 'Production once-attempt negative did not reject duplicate dispatch'}
    Write-Output 'RED confirmed: production Ensure bypass rejected by real WARP dispatch assertion'
} finally {
    [IO.File]::WriteAllText($fixturePath,$fixture,$encoding)
    [IO.File]::WriteAllText("$build\GPUParticlesFrameLifecycle.h",$lifecycle,$encoding)
    Pop-Location
}
exit 0
