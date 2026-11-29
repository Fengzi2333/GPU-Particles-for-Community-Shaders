$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Src = Join-Path $PSScriptRoot "volume_realtime_probe.cpp"
$Exe = Join-Path $Root "CommunityShaders\build\ALL\l3a-regression\volume_realtime_probe.exe"
$Obj = Join-Path $Root "CommunityShaders\build\ALL\l3a-regression\volume_realtime_probe.obj"
$Vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"

$cmd = "call `"$Vcvars`" && cl /nologo /std:c++20 /EHsc /W4 /WX /Fo`"$Obj`" `"$Src`" /link /OUT:`"$Exe`""
cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Push-Location $Root
try {
    & $Exe
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
