$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\light-proxy-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'

$inc = @(
    '/I', "$cs\features\GPUParticles\Shaders",
    '/I', "$cs\package\Shaders",
    '/I', "$cs\features\IBL\Shaders",
    '/I', "$cs\features\Skylighting\Shaders",
    '/I', "$cs\features\Volumetric Shadows\Shaders",
    '/I', "$cs\features\Exponential Height Fog\Shaders",
    '/I', "$cs\features\Light Limit Fix\Shaders",
    '/I', "$cs\features\Inverse Square Lighting\Shaders",
    '/I', "$cs\features\Dynamic Cubemaps\Shaders",
    '/I', "$cs\features\Screen-Space Shadows\Shaders",
    '/I', "$cs\features\Terrain Shadows\Shaders",
    '/I', "$cs\features\Cloud Shadows\Shaders"
)

& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_SCENE=1 @inc /Fo "$build\proxy_bake_scene.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc bake scene failed: $LASTEXITCODE" }

& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_PARTICLE=1 @inc /Fo "$build\proxy_bake_particle.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc bake particle failed: $LASTEXITCODE" }

& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_LOCAL_ATLAS=1 @inc /Fo "$build\proxy_bake_local_atlas.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc bake local atlas failed: $LASTEXITCODE" }

& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER @inc /Fo "$build\simulate_batched.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\SimulateBatchedCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc simulate batched failed: $LASTEXITCODE" }

& $fxc /nologo /T vs_5_0 /E main /D GPUPARTICLES_SORTED_LIST=1 @inc /Fo "$build\render_vs_sorted.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc render vs failed: $LASTEXITCODE" }

& $fxc /nologo /T ps_5_0 /E main /D PSHADER @inc /Fo "$build\render_ps.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc render ps failed: $LASTEXITCODE" }

& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D LIGHT_LIMIT_FIX=1 @inc /Fo "$build\volume_froxel_light.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\VolumeFroxelLightCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc volume froxel failed: $LASTEXITCODE" }

Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++20 /O2 /W4 /WX "$dir\particle_light_proxy_warp_probe.cpp" /Fe:"$build\particle_light_proxy_warp_probe.exe" /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "cl failed: $LASTEXITCODE" }
    & "$build\particle_light_proxy_warp_probe.exe" `
        "$build\proxy_bake_scene.bin" `
        "$build\proxy_bake_particle.bin" `
        "$build\render_vs_sorted.bin" `
        "$build\render_ps.bin" `
        "$build\volume_froxel_light.bin" `
        "$build\proxy_bake_local_atlas.bin" `
        "$build\simulate_batched.bin"
    exit $LASTEXITCODE
} finally {
    Pop-Location
}