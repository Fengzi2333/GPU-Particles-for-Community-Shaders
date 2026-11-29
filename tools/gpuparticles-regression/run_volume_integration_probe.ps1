param()
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\volume-integration-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
& $fxc /nologo /T cs_5_0 /E main /I "$cs\features\GPUParticles\Shaders" /Fo "$build\integration.bin" "$dir\volume_integration_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'production volume integration helper compilation failed' }
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++17 /W4 /WX "$dir\volume_integration_probe.cpp" /Fe:volume-integration.exe /link d3d11.lib d3dcompiler.lib dxguid.lib
    if ($LASTEXITCODE -ne 0) { throw 'volume integration WARP host compilation failed' }
    & .\volume-integration.exe "$build\integration.bin"
    exit $LASTEXITCODE
} finally { Pop-Location }
