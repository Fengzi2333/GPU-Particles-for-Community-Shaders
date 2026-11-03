param([switch]$SkipFaultInjection)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$build = Join-Path $PSScriptRoot 'build/ibl-lighting'
New-Item -ItemType Directory -Force $build | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$productionRoot = Join-Path $root 'CommunityShaders/features/GPUParticles/Shaders'
$shared = Join-Path $root 'CommunityShaders/build/ALL/aio/Shaders'
function Compile-Probe([string]$includeRoot, [string]$output) {
    & $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D IBL /I $includeRoot /I $productionRoot /I $shared /Fo $output "$PSScriptRoot/ibl_lighting_probe.hlsl"
    if ($LASTEXITCODE -ne 0) { throw 'IBL GPU probe compilation failed' }
}
Compile-Probe $productionRoot "$build/probe.bin"
Import-Module 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
Enter-VsDevShell -VsInstallPath 'C:\Program Files\Microsoft Visual Studio\18\Community' -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
& cl.exe /nologo /EHsc /std:c++17 /O2 "$PSScriptRoot/ibl_lighting_probe.cpp" "/Fo:$build/probe.obj" "/Fe:$build/probe.exe" /link d3d11.lib
if ($LASTEXITCODE -ne 0) { throw 'IBL GPU host compilation failed' }
& "$build/probe.exe" "$build/probe.bin"
if ($LASTEXITCODE -ne 0) { throw 'IBL GPU oracle failed' }
if (-not $SkipFaultInjection) {
    # Only an isolated include override is mutated; production bytes never change.
    $source = Join-Path $productionRoot 'GPUParticles/ParticleLighting.hlsli'
    $text = [IO.File]::ReadAllText($source)
    $hash = (Get-FileHash $source).Hash
    $override = Join-Path $build 'fault/GPUParticles'
    New-Item -ItemType Directory -Force $override | Out-Null
    $faults = @(
        @('-GPUParticles_UpNormal', 'GPUParticles_UpNormal'),
        @('a_terms.probeVisibility);', 'a_terms.probeVisibility) * a_terms.probeVisibility;'),
        @('a_iblAvailable && SharedData::iblSettings.EnableIBL', 'false'),
        @('a_terms.ambient, -GPUParticles_UpNormal', 'a_terms.ambient * a_terms.probeVisibility, -GPUParticles_UpNormal')
    )
    $index = 0
    foreach ($fault in $faults) {
        if (-not $text.Contains($fault[0])) { throw "fault anchor missing: $($fault[0])" }
        [IO.File]::WriteAllText((Join-Path $override 'ParticleLighting.hlsli'), $text.Replace($fault[0], $fault[1]), (New-Object Text.UTF8Encoding($false)))
        Compile-Probe (Join-Path $build 'fault') "$build/fault.bin"
        & "$build/probe.exe" "$build/fault.bin" | Out-Null
        if ($LASTEXITCODE -eq 0) { throw "fault escaped: $index" }
        Write-Host "IBL fault $index caught"
        $index++
    }
    if ((Get-FileHash $source).Hash -ne $hash) { throw 'production changed during isolated injection' }
}
Write-Host 'IBL_GPU_PROBE_EXIT=0'
