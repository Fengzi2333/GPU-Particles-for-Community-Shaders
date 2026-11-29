# Runs the production sampler's mip range probe.
#
# 1. fxc compiles the probe shader. It includes the PRODUCTION Volumetric
#    Shadows helper (features\Volumetric Shadows\Shaders\VolumetricShadows\
#    VolumetricShadows.hlsli) through the PRODUCTION include chain
#    (Common/ShadowSampling.hlsli pulls it in when VOLUMETRIC_SHADOWS is
#    defined) and calls the PRODUCTION's own sampling function, so the code
#    under test is the code the game runs and not a copy of it.
#
#    The include root of the FEATURE comes first, so the working copy of
#    VolumetricShadows.hlsli is the one that is compiled.
#
# 2. cl builds the host. The host includes the very header the production
#    includes for the sampler description
#    (CommunityShaders\src\Utils\LinearClampSampler.h), so the state it binds
#    IS the production's state.
#
# 3. The host runs the probe on a WARP device: two mips with maximally
#    different moments, one sample point, and the answer says which mip each
#    cascade read.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_shadow_sampler_probe.ps1'
#
# The build environment comes from the Visual Studio DevShell module (no cmd involved).

param()

$ErrorActionPreference = 'Stop'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
$csRoot = Join-Path $root 'CommunityShaders'
$featureShaderRoot = Join-Path $csRoot 'features\Volumetric Shadows\Shaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $dir 'build\shadow-sampler')

Write-Host '=== paths ==='
Write-Host "regression : $dir"
Write-Host "feature    : $featureShaderRoot"
Write-Host "build      : $build"

foreach ($required in @(
		(Join-Path $dir 'shadow_sampler_probe.hlsl'),
		(Join-Path $dir 'shadow_sampler_probe.cpp'),
		(Join-Path $csRoot 'src\Utils\LinearClampSampler.h'))) {
	if (-not (Test-Path $required)) { throw "missing: $required" }
	Write-Host "found     : $required"
}

if (-not (Test-Path $build)) { New-Item -ItemType Directory -Path $build | Out-Null }

# The shared headers come from the packaged tree: the tree the game ships when
# it is there, and the source tree otherwise.
$packagedShaders = Join-Path $csRoot 'build\ALL\aio\Shaders'
if (-not (Test-Path (Join-Path $packagedShaders 'Common\ShadowSampling.hlsli'))) {
	$packagedShaders = Join-Path $csRoot 'package\Shaders'
}
if (-not (Test-Path (Join-Path $packagedShaders 'Common\ShadowSampling.hlsli'))) {
	throw "the shared headers are missing: $packagedShaders"
}
Write-Host "packaged  : $packagedShaders"

$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
if (-not (Test-Path $fxc)) { $fxc = 'fxc' }

function Build-ProbeShader {
	param([string]$OutputPath, [string]$Target, [string]$Entry, [string[]]$Defines)

	Write-Host "=== fxc: the probe shader ($Target, entry $Entry) ==="
	$args = @('/nologo', '/T', $Target, '/E', $Entry)
	foreach ($define in $Defines) {
		$args += @('/D', $define)
	}
	$args += @('/I', "$featureShaderRoot", '/I', "$packagedShaders", '/Fo', "$OutputPath", "$dir\shadow_sampler_probe.hlsl")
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

Build-ProbeShader -OutputPath (Join-Path $build 'shadow_sampler_probe.vs') -Target 'vs_5_0' -Entry 'mainVS' -Defines @('VSHADER', 'PSHADER', 'WINPC', 'DX11')
Build-ProbeShader -OutputPath (Join-Path $build 'shadow_sampler_probe.ps') -Target 'ps_5_0' -Entry 'mainPS' -Defines @('PSHADER', 'WINPC', 'DX11')

Write-Host '=== cl: the probe host ==='
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
if (-not (Test-Path $devShell)) { throw "the DevShell module is missing: $devShell" }
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++17 /O2 /I "$csRoot\src" "$dir\shadow_sampler_probe.cpp" /Fe:"$build\shadow_sampler_probe.exe" /link d3d11.lib
	if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally {
	Pop-Location
}

Write-Host ''
Write-Host '=== the probe ==='
& "$build\shadow_sampler_probe.exe" "$build\shadow_sampler_probe"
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
