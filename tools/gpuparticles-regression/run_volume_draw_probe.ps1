param([switch]$FaultExtinction, [switch]$FaultVoxelStep)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\volume-draw-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
foreach ($stage in @('VS','PS')) {
 $source = "$cs\features\GPUParticles\Shaders\GPUParticles\Volume$stage.hlsl"
 if ($FaultExtinction -and $stage -eq 'PS') {
  # Negative control executes a BUILD COPY of the production PS, never edits it.
  $text = [IO.File]::ReadAllText($source)
  $anchor = 'float displayedSigma=physicalSigma*displayWeight;'
  if (-not $text.Contains($anchor)) { throw 'volume extinction fault anchor changed' }
  $source = Join-Path $build 'volume-ps-extinction-fault.hlsl'
  [IO.File]::WriteAllText($source, $text.Replace($anchor, 'float displayedSigma=2*physicalSigma*displayWeight;'), (New-Object Text.UTF8Encoding($false)))
 }
 if ($FaultVoxelStep -and $stage -eq 'PS') {
  # Restore the reviewed undersampling defect in a BUILD COPY only.
  $text = [IO.File]::ReadAllText($source)
  $anchor = 'if(maximumVoxelVelocity>0) step=min(step,.5f/maximumVoxelVelocity);'
  if (-not $text.Contains($anchor)) { throw 'volume voxel step fault anchor changed' }
  $source = Join-Path $build 'volume-ps-voxel-step-fault.hlsl'
  [IO.File]::WriteAllText($source, $text.Replace($anchor, 'step=min(step,L/(2*max(m.dimensions.x,max(m.dimensions.y,m.dimensions.z))));'), (New-Object Text.UTF8Encoding($false)))
 }
 & $fxc /nologo /T "$($stage.ToLower())_5_0" /E main /D PSHADER /I "$cs\features\GPUParticles\Shaders" /I "$cs\package\Shaders" /I "$cs\features\Exponential Height Fog\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\volume-$stage.bin" $source
 if ($LASTEXITCODE -ne 0) { throw "production Volume$stage compilation failed" }
}
& $fxc /nologo /T vs_5_0 /E main /I "$cs\features\GPUParticles\Shaders" /Fo "$build\volume-layout.bin" "$dir\volume_draw_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'production metadata layout compilation failed' }
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$cs\src\Features" "$dir\volume_draw_probe.cpp" /Fe:volume-draw.exe /link d3d11.lib d3dcompiler.lib dxguid.lib
 if ($LASTEXITCODE -ne 0) { throw 'volume WARP host compilation failed' }
 & .\volume-draw.exe "$build\volume-VS.bin" "$build\volume-PS.bin" "$build\volume-layout.bin"
 exit $LASTEXITCODE
} finally { Pop-Location }
