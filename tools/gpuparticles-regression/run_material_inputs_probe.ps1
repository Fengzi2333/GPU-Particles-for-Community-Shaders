param([switch]$GpuOnly)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\material-inputs-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 if (-not $GpuOnly) {
  & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$cs\src\Features" "$dir\material_inputs_probe.cpp" /Fe:material-inputs-cpu.exe
  if ($LASTEXITCODE -ne 0) { throw 'CPU probe compilation failed' }
  & .\material-inputs-cpu.exe
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
 }
 $available = if (Test-Path "$cs\features\GPUParticles\Shaders\GPUParticles\MaterialInputs.hlsli") { 1 } else { 0 }
 $fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 & $fxc /nologo /T cs_5_0 /E main /D "MATERIAL_INPUTS_AVAILABLE=$available" /I "$cs\features\GPUParticles\Shaders" /Fo "$build\material-inputs.bin" "$dir\material_inputs_probe.hlsl"
 if ($LASTEXITCODE -ne 0) { throw 'material shader compilation failed' }
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$cs\src\Features" "$dir\material_inputs_gpu_probe.cpp" /Fe:material-inputs-gpu.exe /link d3d11.lib
 if ($LASTEXITCODE -ne 0) { throw 'GPU host compilation failed' }
 & .\material-inputs-gpu.exe "$build\material-inputs.bin"
 exit $LASTEXITCODE
} finally { Pop-Location }
