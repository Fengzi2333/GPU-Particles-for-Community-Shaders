param([ValidatePattern('^[a-z0-9-]+$')][string]$Label = 'producer-runtime')
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. "$PSScriptRoot\legacy_regression_paths.ps1"
$out = Resolve-LegacyRegressionBuildDirectory (Join-Path $root 'CommunityShaders\build\ALL\ribbon-20261111\worker')
New-Item -ItemType Directory -Force $out | Out-Null
if ($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) {
    & python.exe -B "$PSScriptRoot\legacy_regression_runtime.py" --producer-shaders $out
    if ($LASTEXITCODE -ne 0) { throw 'Current Ribbon producer shader compilation failed' }
}
$features = Join-Path $root 'CommunityShaders\src\Features'
$source = [IO.File]::ReadAllText((Join-Path $features 'GPUParticles.cpp')).Replace("`r`n","`n")
$header = [IO.File]::ReadAllText((Join-Path $features 'GPUParticles.h')).Replace("`r`n","`n")
$start = $header.IndexOf("`tstruct RibbonFlow")
$end = $header.IndexOf("`t/** Cross resources",$start)
if ($start -lt 0 -or $end -lt 0) { throw 'Production Ribbon members extraction failed' }
[IO.File]::WriteAllText((Join-Path $out 'ribbon_producer_members.h'),$header.Substring($start,$end-$start),(New-Object Text.UTF8Encoding $false))
$methods = @('bool GPUParticles::PrepareParticleUpdate()','void GPUParticles::EarlyPrepass()','void GPUParticles::EnsureUpdatedForFrame(','bool GPUParticles::QueryFrameState(')
$extracted = ''
foreach ($method in $methods) {
 $begin = $source.IndexOf($method)
 $finish = $source.IndexOf("`n}`n",$begin)
 if ($begin -lt 0 -or $finish -lt 0) { throw "Production method extraction failed: $method" }
 $extracted += $source.Substring($begin,$finish+3-$begin) + "`n"
}
[IO.File]::WriteAllText((Join-Path $out 'ribbon_producer_early.h'),$extracted,(New-Object Text.UTF8Encoding $false))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$exe = Join-Path $out ($Label+'.exe')
& cl.exe /nologo /std:c++latest /EHsc /W4 /WX ('/I'+$out) ('/I'+$features) ('/Fo'+(Join-Path $out ($Label+'.obj'))) ('/Fe'+$exe) (Join-Path $PSScriptRoot 'ribbon_producer_runtime.cpp') /link d3d11.lib 2>&1 | Tee-Object -FilePath (Join-Path $out ($Label+'.compile.log'))
if ($LASTEXITCODE -ne 0) { throw 'Actual production runtime fixture compilation failed, NOT behavior RED' }
& $exe $out | Tee-Object -FilePath (Join-Path $out ($Label+'.run.log'))
if ($LASTEXITCODE -ne 0) { throw 'Actual production runtime assertion failed' }
