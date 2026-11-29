param([ValidatePattern('^[a-z0-9-]+$')][string]$Label='consumer-runtime01',[switch]$LegacyPlanMutant)
$ErrorActionPreference = 'Stop'
$root=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. "$PSScriptRoot\legacy_regression_paths.ps1"
$out=Resolve-LegacyRegressionBuildDirectory (Join-Path $root 'CommunityShaders\build\ALL\ribbon-20261111\consumer')
New-Item -ItemType Directory -Force $out | Out-Null
if($LegacyPlanMutant){python -B (Join-Path $PSScriptRoot 'ribbon_consumer_runtime.py') --plan-mutant}else{python -B (Join-Path $PSScriptRoot 'ribbon_consumer_runtime.py')}
if($LASTEXITCODE -ne 0){throw 'consumer fixture generation failed'}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
foreach($name in @('ribbon_consumer_runtime.cpp','ribbon_consumer_members.h','ribbon_consumer_methods.h')){Copy-Item -LiteralPath (Join-Path $out $name) -Destination (Join-Path $out ($Label+'.'+$name))}
if($LegacyPlanMutant){Copy-Item -LiteralPath (Join-Path $out 'plan-rollback-mutant.h') -Destination (Join-Path $out ($Label+'.render.h'))}else{Copy-Item -LiteralPath (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesRibbonRender.h') -Destination (Join-Path $out ($Label+'.render.h'))}
$exe=Join-Path $out ($Label+'.exe')
& cl.exe /nologo /std:c++latest /EHsc /W4 /WX ('/I'+$out) ('/I'+$PSScriptRoot) ('/I'+(Join-Path $root 'CommunityShaders\src\Features')) ('/Fo'+(Join-Path $out ($Label+'.obj'))) ('/Fe'+$exe) (Join-Path $out 'ribbon_consumer_runtime.cpp') /link d3d11.lib 2>&1 | Tee-Object -FilePath (Join-Path $out ($Label+'.compile.log'))
if($LASTEXITCODE -ne 0){throw 'actual consumer compilation failed, not behavior RED'}
& $exe $out | Tee-Object -FilePath (Join-Path $out ($Label+'.run.log'))
if($LASTEXITCODE -ne 0){throw 'actual consumer runtime failed'}
