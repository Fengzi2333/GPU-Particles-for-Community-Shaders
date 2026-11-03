$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
$build = Join-Path $cs 'build\ALL\lighting-architecture\task3-tests'
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$cs\src\Features" "$dir\particle_lighting_frame_probe.cpp" /Fe:frame.exe
 if ($LASTEXITCODE -ne 0) { throw 'frame probe compilation failed' }
 & .\frame.exe
 exit $LASTEXITCODE
} finally { Pop-Location }
