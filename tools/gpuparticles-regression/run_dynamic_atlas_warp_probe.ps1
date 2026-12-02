$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\dynamic-atlas-warp-probe'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$cs\src\Features" "$PSScriptRoot\dynamic_atlas_warp_probe.cpp" /Fe:dynamic_atlas_warp_probe.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "Dynamic atlas WARP probe compile failed exit=$LASTEXITCODE" }
    & .\dynamic_atlas_warp_probe.exe
    if ($LASTEXITCODE -ne 0) { throw "Dynamic atlas WARP probe execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
