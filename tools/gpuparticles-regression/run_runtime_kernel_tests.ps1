$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\runtime-kernel-tests'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$cs\src\Features" "$PSScriptRoot\runtime_kernel_unit_test.cpp" /Fe:runtime_kernel_unit_test.exe
    if ($LASTEXITCODE -ne 0) { throw "Unit test compile failed exit=$LASTEXITCODE" }
    & .\runtime_kernel_unit_test.exe
    if ($LASTEXITCODE -ne 0) { throw "Unit test execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
