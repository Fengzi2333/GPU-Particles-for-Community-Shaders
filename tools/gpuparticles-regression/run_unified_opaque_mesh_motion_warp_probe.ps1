$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\unified-opaque-mesh-motion-warp-probe'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gp = Join-Path $cs 'features\GPUParticles\Shaders'
$pkg = Join-Path $cs 'package\Shaders'
$vcpkgInc = Join-Path $cs 'build\ALL\vcpkg_installed\x64-windows-static-md-release\include'
$featInc = Join-Path $cs 'src\Features'

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$vcpkgInc" /I "$featInc" "$PSScriptRoot\unified_opaque_mesh_motion_warp_probe.cpp" /Fe:unified_opaque_mesh_motion_warp_probe.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "Opaque mesh motion WARP probe compile failed exit=$LASTEXITCODE" }
    & .\unified_opaque_mesh_motion_warp_probe.exe $gp $pkg
    if ($LASTEXITCODE -ne 0) { throw "Opaque mesh motion WARP probe execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
