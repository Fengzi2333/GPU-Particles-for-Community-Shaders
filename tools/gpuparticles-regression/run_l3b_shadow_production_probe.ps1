$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\l3b-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 /I "$cs\src\Features" "$dir\l3b_shadow_production_probe.cpp" /Fe:"$build\l3b_shadow_production.exe"
    if ($LASTEXITCODE -ne 0) { throw 'shadow production cl failed' }
    & "$build\l3b_shadow_production.exe"
    if ($LASTEXITCODE -ne 0) { throw 'shadow production behavior failed' }
} finally { Pop-Location }
