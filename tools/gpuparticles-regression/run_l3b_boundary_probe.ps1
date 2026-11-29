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
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /I "$cs\features\GPUParticles\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\l3b_capacity.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\PointLightingCS.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'capacity fxc failed' }
& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /I "$cs\features\GPUParticles\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\l3b_seam.bin" "$dir\l3b_seam_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'seam fxc failed' }
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /O2 /I "$cs\src\Features" "$dir\l3b_boundary_probe.cpp" /Fe:"$build\l3b_boundary.exe" /link d3d11.lib
 if ($LASTEXITCODE -ne 0) { throw 'boundary cl failed' }
 $failures = 0
 foreach ($mode in @('capacity','seam')) {
  & "$build\l3b_boundary.exe" "$build\l3b_$mode.bin" $mode
  if ($LASTEXITCODE -ne 0) { $failures++ }
 }
 if ($failures) { throw "L3b boundary modes failed: $failures" }
} finally { Pop-Location }
