$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\phase-a-plus-tests'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$cs\src\Features" "$PSScriptRoot\phase_a_plus_unit_test.cpp" /Fe:phase_a_plus_unit_test.exe
    if ($LASTEXITCODE -ne 0) { throw "Unit test compile failed exit=$LASTEXITCODE" }
    & .\phase_a_plus_unit_test.exe
    if ($LASTEXITCODE -ne 0) { throw "Unit test execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
