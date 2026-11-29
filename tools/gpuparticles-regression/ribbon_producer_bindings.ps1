$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. "$PSScriptRoot\legacy_regression_paths.ps1"
$out = Resolve-LegacyRegressionBuildDirectory (Join-Path $root 'CommunityShaders\build\ALL\ribbon-20261111\worker')
New-Item -ItemType Directory -Force $out | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$exe = Join-Path $out 'producer-bindings.exe'
& cl.exe /nologo /std:c++latest /EHsc /W4 /WX ('/I'+(Join-Path $root 'CommunityShaders\src\Features')) ('/Fo'+(Join-Path $out 'producer-bindings.obj')) ('/Fe'+$exe) (Join-Path $PSScriptRoot 'ribbon_producer_bindings.cpp') /link d3d11.lib 2>&1 | Tee-Object -FilePath (Join-Path $out 'producer-bindings.compile.log')
if ($LASTEXITCODE -ne 0) { throw 'Bindings fixture compilation failed' }
& $exe | Tee-Object -FilePath (Join-Path $out 'producer-bindings.run.log')
if ($LASTEXITCODE -ne 0) { throw 'D3D binding assertion failed' }
