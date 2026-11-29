param([switch]$Mutant, [switch]$ChronoContext, [ValidatePattern('^[a-z0-9-]*$')][string]$Label = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$out = Join-Path $root 'CommunityShaders\build\ALL\ribbon-20261111\worker'
New-Item -ItemType Directory -Force -Path $out | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$label = if ($Label) { $Label } elseif ($Mutant) { 'config-red-mutant' } else { 'config-green' }
$source = Join-Path $PSScriptRoot 'ribbon_config_probe.cpp'
$exe = Join-Path $out ($label + '.exe')
$include = Join-Path $root 'CommunityShaders\src\Features'
[IO.File]::WriteAllBytes((Join-Path $out ($label+'.source.cpp')),[IO.File]::ReadAllBytes($source))
[IO.File]::WriteAllBytes((Join-Path $out ($label+'.production.h')),[IO.File]::ReadAllBytes((Join-Path $include 'GPUParticlesRibbon.h')))
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$compiler = 'cl.exe'
$args = @('/nologo','/std:c++latest','/EHsc','/W4','/WX',('/I'+$include),('/Fo'+(Join-Path $out ($label+'.obj'))),('/Fe'+$exe),$source)
if ($Mutant) { $args += '/DRIBBON_BAD_PARSER' }
if ($ChronoContext) { $args += '/DRIBBON_PRODUCTION_CHRONO_CONTEXT' }
& $compiler @args 2>&1 | Tee-Object -FilePath (Join-Path $out ($label+'.compile.log'))
if ($LASTEXITCODE -ne 0) { throw 'Fixture compilation failure is NOT behavior RED' }
& $exe 2>&1 | Tee-Object -FilePath (Join-Path $out ($label+'.run.log'))
$code = $LASTEXITCODE
if ($Mutant) { if ($code -ne 1) { throw 'Mutant was not rejected' } } elseif ($code -ne 0) { throw 'Config/history probe failed' }
exit 0
