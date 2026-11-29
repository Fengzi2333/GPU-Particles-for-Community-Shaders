# Runs the production downsample shadow shader's probe.
#
# 1. fxc compiles the PRODUCTION shader
#    (features\Volumetric Shadows\Shaders\VolumetricShadows\
#    DownsampleShadowCS.hlsl) with the two defines the feature uses, so the
#    code under test is the code the game runs and not a copy of it.
#
# 2. cl builds the host.
#
# 3. The host runs the shader on a WARP device with three inputs: the ESRAM
#    map missing, both maps present, and the ESRAM map carrying a legal depth
#    of zero. Both output levels are checked.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_downsample_shadow_probe.ps1'
#
# The build environment comes from the Visual Studio DevShell module (no cmd involved).

param()

$ErrorActionPreference = 'Stop'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
$csRoot = Join-Path $root 'CommunityShaders'
$featureShaderRoot = Join-Path $csRoot 'features\Volumetric Shadows\Shaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $dir 'build\downsample-shadow')
$production = Join-Path $featureShaderRoot 'VolumetricShadows\DownsampleShadowCS.hlsl'

Write-Host '=== paths ==='
Write-Host "regression : $dir"
Write-Host "production : $production"
Write-Host "build      : $build"

foreach ($required in @($production, (Join-Path $dir 'downsample_shadow_probe.cpp'))) {
	if (-not (Test-Path $required)) { throw "missing: $required" }
	Write-Host "found     : $required"
}

if (-not (Test-Path $build)) { New-Item -ItemType Directory -Path $build | Out-Null }

$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
if (-not (Test-Path $fxc)) { $fxc = 'fxc' }

function Build-ProductionShader {
	param([string]$OutputPath, [string]$Define)

	Write-Host "=== fxc: the production shader ($Define) ==="
	$args = @('/nologo', '/T', 'cs_5_0', '/E', 'main', '/D', $Define, '/Fo', "$OutputPath", "$production")
	# fxc writes its warnings to stderr, and PowerShell turns a native command's
	# stderr into an error record, which would abort the script under
	# $ErrorActionPreference = 'Stop'. The exit code is what says whether the
	# compile worked, so it is checked by hand.
	$ErrorActionPreference = 'Continue'
	& $fxc @args
	$fxcExit = $LASTEXITCODE
	$ErrorActionPreference = 'Stop'
	if ($fxcExit -ne 0) { throw "fxc failed ($fxcExit)" }
}

Build-ProductionShader -OutputPath (Join-Path $build 'downsample_mip0.cso') -Define 'DOWNSAMPLE_SHADOW_MIP0'
Build-ProductionShader -OutputPath (Join-Path $build 'downsample_mip1.cso') -Define 'DOWNSAMPLE_SHADOW_MIP1'

Write-Host '=== cl: the probe host ==='
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
if (-not (Test-Path $devShell)) { throw "the DevShell module is missing: $devShell" }
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\downsample_shadow_probe.cpp" /Fe:"$build\downsample_shadow_probe.exe" /link d3d11.lib d3dcompiler.lib
	if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally {
	Pop-Location
}

Write-Host ''
Write-Host '=== the probe ==='
& "$build\downsample_shadow_probe.exe" "$build"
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
