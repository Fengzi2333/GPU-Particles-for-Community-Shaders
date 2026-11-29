$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\l3b-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$source = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\LightLimitFix.cpp'))
$body = [regex]::Match($source, '(?s)void LightLimitFix::Prepass\(\)\s*\{.*?\r?\n\}').Value
if (-not $body) { throw 'production Prepass not found' }
[IO.File]::WriteAllText((Join-Path $build 'l3b_prepass_under_test.h'), $body, (New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /O2 /I "$build" /I "$cs\src\Features" "$dir\l3b_exception_probe.cpp" /Fe:"$build\l3b_exception.exe"
 if ($LASTEXITCODE -ne 0) { throw 'exception probe cl failed' }
 & "$build\l3b_exception.exe"
 if ($LASTEXITCODE -ne 0) { throw 'production exception isolation behavior failed' }
} finally { Pop-Location }
