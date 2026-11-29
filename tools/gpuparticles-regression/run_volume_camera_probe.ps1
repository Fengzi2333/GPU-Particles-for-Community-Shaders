param()
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\volume-camera-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
# Exercise the exact runtime constructor, not a separately handwritten inverse.
$source = [IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")
$start = $source.IndexOf('GPUParticlesVolume::Frame frame;')
if ($start -lt 0) { throw 'production Volume frame anchor missing' }
$start += 'GPUParticlesVolume::Frame frame;'.Length
$end = $source.IndexOf('if (finite) {', $start)
if ($end -lt 0) { throw 'production Volume finite gate anchor missing' }
$body = $source.Substring($start, $end - $start)
$fixture = "inline bool BuildProductionInverse(const CameraInput& perFrame, GPUParticlesVolume::Frame& frame) {`n" + $body + "`nreturn finite;`n}`n"
[IO.File]::WriteAllText("$build\volume_camera_under_test.h", $fixture, (New-Object Text.UTF8Encoding($false)))
$pixel = [IO.File]::ReadAllText("$cs\features\GPUParticles\Shaders\GPUParticles\VolumePS.hlsl")
$start = $pixel.IndexOf('float3 VolumeUnproject(')
$end = $pixel.IndexOf('float4 main(', $start)
if ($start -lt 0 -or $end -lt 0) { throw 'production VolumeUnproject anchors missing' }
[IO.File]::WriteAllText("$build\volume_camera_unproject_under_test.hlsli", $pixel.Substring($start, $end - $start), (New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
& $fxc /nologo /T cs_5_0 /E main /I "$build" /I "$cs\features\GPUParticles\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\camera.bin" "$dir\volume_camera_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'production forward/unproject shader compilation failed' }
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$build" /I "$cs\src\Features" "$dir\volume_camera_probe.cpp" /Fe:volume-camera.exe /link d3d11.lib d3dcompiler.lib dxguid.lib
    if ($LASTEXITCODE -ne 0) { throw 'production camera constructor fixture compilation failed' }
    & .\volume-camera.exe "$build\camera.bin"
    exit $LASTEXITCODE
} finally { Pop-Location }
