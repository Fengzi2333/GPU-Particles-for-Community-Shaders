param([ValidateSet('red','green')][string]$Label='green')
$ErrorActionPreference='Stop'
$root=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$out=Join-Path $root ('CommunityShaders\build\ALL\ribbon-20261111\consumer\fix1\'+$Label)
python -B (Join-Path $PSScriptRoot 'ribbon_consumer_additive.py') $Label
if($LASTEXITCODE -ne 0){throw 'additive fixture generation failed, not behavior RED'}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'ribbon_consumer_additive.cpp') -Destination (Join-Path $out 'fixture.cpp')
$exe=Join-Path $out 'additive.exe'
& cl.exe /nologo /std:c++latest /EHsc /W4 /WX ('/I'+$out) ('/I'+(Join-Path $root 'CommunityShaders\src\Features')) ('/Fo'+(Join-Path $out 'additive.obj')) ('/Fe'+$exe) (Join-Path $out 'fixture.cpp') /link d3d11.lib d3dcompiler.lib 2>&1 | Tee-Object -FilePath (Join-Path $out 'compile.log')
if($LASTEXITCODE -ne 0){throw 'additive fixture C++ compilation failed, not behavior RED'}
& $exe $out | Tee-Object -FilePath (Join-Path $out 'run.log')
if($LASTEXITCODE -ne 0){throw 'actual production additive binding + real GPU geometry assertion failed'}
