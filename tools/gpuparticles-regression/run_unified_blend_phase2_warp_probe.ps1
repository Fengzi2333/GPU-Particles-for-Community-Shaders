$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\unified-blend-phase2-warp-probe'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gp = Join-Path $cs 'features\GPUParticles\Shaders'
$pkg = Join-Path $cs 'package\Shaders'

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX "$PSScriptRoot\unified_blend_phase2_warp_probe.cpp" /Fe:unified_blend_phase2_warp_probe.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "WARP probe compile failed exit=$LASTEXITCODE" }
    & .\unified_blend_phase2_warp_probe.exe $gp $pkg
    if ($LASTEXITCODE -ne 0) { throw "WARP probe execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
