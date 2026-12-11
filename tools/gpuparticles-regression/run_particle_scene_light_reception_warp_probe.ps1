$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\particle-scene-light-reception-warp-probe'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX "$PSScriptRoot\particle_scene_light_reception_warp_probe.cpp" /Fe:particle_scene_light_reception_warp_probe.exe /link d3d11.lib d3dcompiler.lib dxguid.lib
    if ($LASTEXITCODE -ne 0) { throw "Scene light reception WARP probe compile failed exit=$LASTEXITCODE" }
    & .\particle_scene_light_reception_warp_probe.exe $cs
    if ($LASTEXITCODE -ne 0) { throw "Scene light reception WARP probe execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
