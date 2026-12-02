$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs 'build\ALL\phase-c-binder-tests'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$jsonInc = Join-Path $cs 'build\ALL\vcpkg_installed\vcpkg\pkgs\nlohmann-json_x64-windows-static-md-release\include'
if (!(Test-Path (Join-Path $jsonInc 'nlohmann\json.hpp'))) {
    throw "Missing nlohmann/json.hpp at $jsonInc"
}

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$cs\src\Features" /I $jsonInc "$PSScriptRoot\phase_c_binder_test.cpp" /Fe:phase_c_binder_test.exe
    if ($LASTEXITCODE -ne 0) { throw "Phase C binder test compile failed exit=$LASTEXITCODE" }
    & .\phase_c_binder_test.exe
    if ($LASTEXITCODE -ne 0) { throw "Phase C binder test execution failed exit=$LASTEXITCODE" }
} finally {
    Pop-Location
}
