param([ValidatePattern('^[a-z0-9-]+$')][string]$Label='consumer-ps01')
$ErrorActionPreference = 'Stop'
$root=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$out=Join-Path $root 'CommunityShaders\build\ALL\ribbon-20261111\consumer'
python -B (Join-Path $PSScriptRoot 'ribbon_consumer_ps.py')
if($LASTEXITCODE -ne 0){throw 'PS compilation failed'}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$exe=Join-Path $out ($Label+'.exe')
& cl.exe /nologo /std:c++latest /EHsc /W4 /WX ('/Fo'+(Join-Path $out ($Label+'.obj'))) ('/Fe'+$exe) (Join-Path $PSScriptRoot 'ribbon_consumer_ps.cpp') /link d3d11.lib d3dcompiler.lib 2>&1 | Tee-Object -FilePath (Join-Path $out ($Label+'.compile.log'))
if($LASTEXITCODE -ne 0){throw 'PS fixture compilation failed'}
& $exe (Join-Path $out 'ps-offscreen-new.bin') (Join-Path $out 'ps-offscreen-old.bin') (Join-Path $out 'ps-offscreen-material.bin') | Tee-Object -FilePath (Join-Path $out ($Label+'.run.log'))
if($LASTEXITCODE -ne 0){throw 'PS behavior assertion failed'}
