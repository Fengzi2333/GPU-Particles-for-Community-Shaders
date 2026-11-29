$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\l3b-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$encoding = New-Object Text.UTF8Encoding($false)
$runtime = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\ParticleShadowRuntimeImplementation.h'))
$signature = 'void LightLimitFix::GetFrozenParticleShadows('
$start = $runtime.IndexOf($signature, [StringComparison]::Ordinal)
if ($start -lt 0 -or $runtime.IndexOf($signature, $start + 1, [StringComparison]::Ordinal) -ge 0) { throw 'unique production frozen consumer not found' }
[IO.File]::WriteAllText((Join-Path $build 'l3b_frozen_consumer_under_test.h'), $runtime.Substring($start), $encoding)
$helpers = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\LightLimitFixParticleLighting.h'))
$start = $helpers.IndexOf('namespace ParticleLightDetail', [StringComparison]::Ordinal)
$end = $helpers.IndexOf('void LightLimitFix::CaptureParticleShadow(', [StringComparison]::Ordinal)
if ($start -lt 0 -or $end -le $start) { throw 'production shadow helper namespace not found' }
[IO.File]::WriteAllText((Join-Path $build 'l3b_frozen_helpers_under_test.h'), $helpers.Substring($start, $end - $start), $encoding)
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++latest /W4 /WX /O2 /I "$build" /I "$cs\src\Features" /I "$cs\build\ALL\vcpkg_installed\x64-windows-static-md-release\include" "$dir\l3b_frozen_consumer_probe.cpp" /Fe:"$build\l3b_frozen_consumer.exe" /link d3d11.lib dxguid.lib
    if ($LASTEXITCODE -ne 0) { throw 'frozen consumer cl failed' }
    & "$build\l3b_frozen_consumer.exe"
    if ($LASTEXITCODE -ne 0) { throw 'frozen consumer behavior failed' }
} finally { Pop-Location }
