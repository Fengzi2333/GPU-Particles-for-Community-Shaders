param([ValidatePattern('^[a-z0-9-]+$')][string]$Label='consumer-lighting01')
$ErrorActionPreference = 'Stop'
$root=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$out=Join-Path $root 'CommunityShaders\build\ALL\ribbon-20261111\consumer'
python -B (Join-Path $PSScriptRoot 'ribbon_consumer_lighting.py')
if($LASTEXITCODE -ne 0){throw 'lighting fixture generation failed'}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$exe=Join-Path $out ($Label+'.exe')
& cl.exe /nologo /std:c++latest /EHsc /W4 /WX ('/I'+$out) ('/I'+(Join-Path $root 'CommunityShaders\src\Features')) ('/Fo'+(Join-Path $out ($Label+'.obj'))) ('/Fe'+$exe) (Join-Path $out 'ribbon_consumer_lighting.cpp') /link d3d11.lib d3dcompiler.lib 2>&1 | Tee-Object -FilePath (Join-Path $out ($Label+'.compile.log'))
if($LASTEXITCODE -ne 0){throw 'actual lighting control-flow compilation failed'}
& $exe | Tee-Object -FilePath (Join-Path $out ($Label+'.run.log'))
if($LASTEXITCODE -ne 0){throw 'actual lighting control-flow assertion failed'}
