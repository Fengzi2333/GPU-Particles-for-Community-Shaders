$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\batched-fastpath-warp-probe'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$sdk = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0'
$fxc = Join-Path $sdk 'x64\fxc.exe'
$gp = Join-Path $cs 'features\GPUParticles\Shaders'
$pkg = Join-Path $cs 'package\Shaders'

& $fxc /nologo /T cs_5_0 /E main /O3 /I $gp /I $pkg /Fo "$out\EmitBatchedCS.cso" "$gp\GPUParticles\EmitBatchedCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "EmitBatchedCS fxc compile failed exit=$LASTEXITCODE" }
& $fxc /nologo /T cs_5_0 /E main /O3 /I $gp /I $pkg /Fo "$out\SimulateBatchedCS.cso" "$gp\GPUParticles\SimulateBatchedCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "SimulateBatchedCS fxc compile failed exit=$LASTEXITCODE" }
& $fxc /nologo /T cs_5_0 /E main /O3 /D GPUPARTICLES_BATCHED_SORT=1 /I $gp /I $pkg /Fo "$out\SortBuildBatchedCS.cso" "$gp\GPUParticles\SortBuildCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "SortBuildBatchedCS fxc compile failed exit=$LASTEXITCODE" }
& $fxc /nologo /T cs_5_0 /E main /O3 /I $gp /I $pkg /Fo "$out\DepthCollisionPrepareCS.cso" "$gp\GPUParticles\DepthCollisionPrepareCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw "DepthCollisionPrepareCS fxc compile failed exit=$LASTEXITCODE" }

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$cs\src\Features" "$PSScriptRoot\batched_fastpath_warp_probe.cpp" /Fe:batched_fastpath_warp_probe.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "Batched fastpath WARP probe compile failed exit=$LASTEXITCODE" }
    & .\batched_fastpath_warp_probe.exe
    if ($LASTEXITCODE -ne 0) { throw "Batched fastpath WARP probe execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
