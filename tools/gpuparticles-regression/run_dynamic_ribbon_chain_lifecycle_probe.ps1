$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$cs = Join-Path $root 'CommunityShaders'
$out = Join-Path $cs 'build\ALL\dynamic-ribbon-chain-lifecycle-probe'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gp = Join-Path $cs 'features\GPUParticles\Shaders'
$pkg = Join-Path $cs 'package\Shaders'
$featInc = Join-Path $cs 'src\Features'

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$featInc" "$PSScriptRoot\dynamic_ribbon_chain_lifecycle_probe.cpp" /Fe:dynamic_ribbon_chain_lifecycle_probe.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "Dynamic ribbon lifecycle probe compile failed exit=$LASTEXITCODE" }
    & .\dynamic_ribbon_chain_lifecycle_probe.exe "$gp" "$pkg"
    if ($LASTEXITCODE -ne 0) { throw "Dynamic ribbon lifecycle probe execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
