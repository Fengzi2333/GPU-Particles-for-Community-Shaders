$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\material-inputs-tests')
$deps = Join-Path $cs 'build\ALL\vcpkg_installed\x64-windows-static-md-release'
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /MD /I "$cs\src\Features" /I "$deps\include" "$dir\material_inputs_texture_probe.cpp" /Fe:material-inputs-texture.exe /link "$deps\lib\DirectXTex.lib" d3d11.lib dxguid.lib windowscodecs.lib ole32.lib
 if ($LASTEXITCODE -ne 0) { throw 'texture probe compilation failed' }
 & .\material-inputs-texture.exe
 exit $LASTEXITCODE
} finally { Pop-Location }
