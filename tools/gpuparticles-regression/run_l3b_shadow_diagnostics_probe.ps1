$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\l3b-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$source = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\LightLimitFixParticleLighting.h'))
$start = $source.IndexOf('namespace ParticleLightDetail')
$end = $source.IndexOf('void LightLimitFix::CaptureParticleRooms')
if ($start -lt 0 -or $end -le $start) { throw 'production shadow helpers not found' }
[IO.File]::WriteAllText((Join-Path $build 'l3b_shadow_helpers_under_test.h'),$source.Substring($start,$end-$start),(New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /O2 /I "$build" /I "$cs\src\Features" /I "$cs\build\ALL\vcpkg_installed\x64-windows-static-md-release\include" "$dir\l3b_shadow_diagnostics_probe.cpp" /Fe:"$build\l3b_shadow_diagnostics.exe" /link d3d11.lib
 if ($LASTEXITCODE -ne 0) { throw 'shadow diagnostic cl failed' }
 & "$build\l3b_shadow_diagnostics.exe"
 if ($LASTEXITCODE -ne 0) { throw 'shadow diagnostic behavior failed' }
} finally { Pop-Location }
