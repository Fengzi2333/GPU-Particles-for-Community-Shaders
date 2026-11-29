# Runs the GPUParticles material stage diagnostic regression.
#
# 1. fxc compiles the probe shader. It includes the PRODUCTION helpers
#    (features\GPUParticles\Shaders\GPUParticles\ParticleFade.hlsli and
#    MaterialDiagnostics.hlsli) with the same include root the game uses, so the code
#    under test is the code the game runs and not a copy of it.
# 2. cl builds the host.
# 3. The host runs the probe on a WARP device and compares three independent answers:
#    the hand written expectation, the oracle's verdict and the shader's verdict.
#
# The exit code is the assertion result: 0 = every case agrees, non-zero = a case does not.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_material_diagnostics_probe.ps1'
#
# The build environment comes from the Visual Studio DevShell module (no cmd involved).

$ErrorActionPreference = 'Stop'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
$csRoot = Join-Path $root 'CommunityShaders'
$shaderRoot = Join-Path $csRoot 'features\GPUParticles\Shaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $dir 'build')

Write-Host '=== paths ==='
Write-Host "regression : $dir"
Write-Host "shader root: $shaderRoot"
Write-Host "build      : $build"

foreach ($required in @(
		(Join-Path $shaderRoot 'GPUParticles\ParticleFade.hlsli'),
		(Join-Path $shaderRoot 'GPUParticles\MaterialDiagnostics.hlsli'),
		(Join-Path $dir 'material_diagnostics_probe.hlsl'),
		(Join-Path $dir 'material_diagnostics_probe.cpp'))) {
	if (-not (Test-Path $required)) { throw "missing: $required" }
	Write-Host "found     : $required"
}

if (-not (Test-Path $build)) { New-Item -ItemType Directory -Path $build | Out-Null }

$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
if (-not (Test-Path $fxc)) { $fxc = 'fxc' }

Write-Host '=== fxc: the probe shader (includes the production helpers) ==='
& $fxc /nologo /T cs_5_0 /E main /I "$shaderRoot" /Fo "$build\material_diagnostics_probe.bin" "$dir\material_diagnostics_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc failed ($LASTEXITCODE)" }

Write-Host '=== cl: the probe host ==='
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
if (-not (Test-Path $devShell)) { throw "the DevShell module is missing: $devShell" }
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\material_diagnostics_probe.cpp" /Fe:"$build\material_diagnostics_probe.exe" /link d3d11.lib
	if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally {
	Pop-Location
}

Write-Host '=== the probe ==='
& "$build\material_diagnostics_probe.exe" "$build\material_diagnostics_probe.bin"
exit $LASTEXITCODE
