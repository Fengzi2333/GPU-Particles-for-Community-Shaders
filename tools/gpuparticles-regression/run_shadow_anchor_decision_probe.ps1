# Runs the fixed world anchor probe's input decision regression.
#
# The rule under test is GPUParticles::DecideShadowAnchor, in
# CommunityShaders/src/Features/GPUParticlesShadowAnchorDecision.h. The test
# includes that header, so it calls the production's own decision; the last
# part of the test also checks that the production calls it at both sites.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_shadow_anchor_decision_probe.ps1'
#
# The build environment comes from the Visual Studio DevShell module (no cmd involved).

param()

$ErrorActionPreference = 'Stop'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
$csRoot = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $dir 'build\shadow-anchor-decision')

Write-Host '=== paths ==='
Write-Host "regression : $dir"
Write-Host "build      : $build"

foreach ($required in @(
		(Join-Path $dir 'shadow_anchor_decision_probe.cpp'),
		(Join-Path $csRoot 'src\Features\GPUParticlesShadowAnchorDecision.h'),
		(Join-Path $csRoot 'src\Features\GPUParticles.cpp'))) {
	if (-not (Test-Path $required)) { throw "missing: $required" }
	Write-Host "found     : $required"
}

if (-not (Test-Path $build)) { New-Item -ItemType Directory -Path $build | Out-Null }

Write-Host '=== cl: the probe host ==='
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
if (-not (Test-Path $devShell)) { throw "the DevShell module is missing: $devShell" }
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++17 /O2 /I "$csRoot\src" "$dir\shadow_anchor_decision_probe.cpp" /Fe:"$build\shadow_anchor_decision_probe.exe"
	if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally {
	Pop-Location
}

Write-Host ''
Write-Host '=== the probe ==='
& "$build\shadow_anchor_decision_probe.exe" "$csRoot\src\Features\GPUParticles.cpp"
$exit = $LASTEXITCODE
Write-Host "PROBE EXIT=$exit"

if ($exit -ne 0) {
	Write-Host ''
	Write-Host 'PROBE FAILED'
	exit 1
}

Write-Host ''
Write-Host 'PROBE OK'
exit 0
