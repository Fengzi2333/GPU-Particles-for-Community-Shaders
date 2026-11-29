param([switch]$NegativeControl)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\lighting-architecture\task3-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$source = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\ParticleLightingSources.cpp'))
$start = $source.IndexOf('namespace ParticleLighting', [StringComparison]::Ordinal)
if ($start -lt 0) { throw 'production sources namespace missing' }
[IO.File]::WriteAllText((Join-Path $build 'particle_lighting_sources_under_test.h'), $source.Substring($start), (New-Object Text.UTF8Encoding($false)))
$header = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\ParticleLightingSources.h'))
if ($NegativeControl) { $header = $header.Replace('~PixelBindings() { Bind(saved_); }', '~PixelBindings() {}') }
[IO.File]::WriteAllText((Join-Path $build 'ParticleLightingSources.h'), $header, (New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$build" /I "$cs\src\Features" "$dir\particle_lighting_sources_probe.cpp" /Fe:sources.exe /link d3d11.lib
 if ($LASTEXITCODE -ne 0) { throw 'sources probe compilation failed' }
 & .\sources.exe
 exit $LASTEXITCODE
} finally { Pop-Location }
