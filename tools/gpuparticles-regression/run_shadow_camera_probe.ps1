# Runs the GPUParticles shadow camera probe.
#
# 1. fxc compiles the probe shader. It includes the PRODUCTION Volumetric
#    Shadows helper (features\Volumetric Shadows\Shaders\VolumetricShadows\
#    VolumetricShadows.hlsli) through the PRODUCTION include chain
#    (Common/ShadowSampling.hlsli pulls it in when VOLUMETRIC_SHADOWS is
#    defined), so the code under test is the code the game runs and not a copy
#    of it.
#
#    The include root of the FEATURE comes first, so the working copy of
#    VolumetricShadows.hlsli is the one that is compiled. The shared headers
#    (Common/...) come from the packaged tree, which is what the game compiles
#    against. The script checks that the working copy and the packaged copy of
#    the helper are byte for byte the same, so nothing is hidden by that
#    choice.
#
#    The probe is a PIXEL shader, because the directional shadow light data is
#    bound at t98 and a compute shader only has thirty two shader resource
#    slots. The production path is a pixel shader too, and the game binds the
#    same buffer at slot 98 (src\Deferred.cpp:582).
#
# 2. cl builds the host.
#
# 3. The host runs the probe on a WARP device, in three modes, and compares
#    the production helper's answers against an INDEPENDENT C++ oracle at
#    every camera angle. It also prints the finding: a fixed world point whose
#    shadow changes when the camera rotates.
#
# The exit code is the assertion result of the probe's own hypotheses. It is
# NOT a verdict on the production code: the probe's finding is that the
# production shadow term of a FIXED world point DOES change with the camera.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_shadow_camera_probe.ps1'
#
# The build environment comes from the Visual Studio DevShell module (no cmd involved).

param()

$ErrorActionPreference = 'Stop'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
$csRoot = Join-Path $root 'CommunityShaders'
$featureShaderRoot = Join-Path $csRoot 'features\Volumetric Shadows\Shaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $dir 'build\shadow-camera')
$production = Join-Path $featureShaderRoot 'VolumetricShadows\VolumetricShadows.hlsli'

Write-Host '=== paths ==='
Write-Host "regression : $dir"
Write-Host "feature    : $featureShaderRoot"
Write-Host "build      : $build"
Write-Host "production : $production"

foreach ($required in @(
		$production,
		(Join-Path $featureShaderRoot 'VolumetricShadows\VolumetricShadows.hlsli'),
		(Join-Path $dir 'shadow_camera_probe.hlsl'),
		(Join-Path $dir 'shadow_camera_probe.cpp'))) {
	if (-not (Test-Path $required)) { throw "missing: $required" }
	Write-Host "found     : $required"
}

if (-not (Test-Path $build)) { New-Item -ItemType Directory -Path $build | Out-Null }

# The shared headers come from the packaged tree: the tree the game ships when
# it is there, and the source tree otherwise.
$packagedShaders = Join-Path $csRoot 'build\ALL\aio\Shaders'
if (-not (Test-Path (Join-Path $packagedShaders 'Common\SharedData.hlsli'))) {
	$packagedShaders = Join-Path $csRoot 'package\Shaders'
}
if (-not (Test-Path (Join-Path $packagedShaders 'Common\ShadowSampling.hlsli'))) {
	throw "the shared headers are missing: $packagedShaders"
}
Write-Host "packaged  : $packagedShaders"

# The working copy of the production helper and the packaged copy of it have to
# be the same file, or "the production helper" would be ambiguous.
$packagedProduction = Join-Path $packagedShaders 'VolumetricShadows\VolumetricShadows.hlsli'
if (Test-Path $packagedProduction) {
	$workingHash = (Get-FileHash -Path $production -Algorithm SHA256).Hash
	$packagedHash = (Get-FileHash -Path $packagedProduction -Algorithm SHA256).Hash
	Write-Host "the working copy's SHA256    : $workingHash"
	Write-Host "the packaged copy's SHA256    : $packagedHash"
	if ($workingHash -ne $packagedHash) {
		throw 'the working copy and the packaged copy of the production helper differ: the probe would compile a different file than the game ships'
	}
	Write-Host 'the working copy and the packaged copy are the same bytes: ok'
}

# The files the probe reads are hashed before the run and again afterwards, so
# the run cannot quietly change anything it reads.
$watched = @(
	$production,
	(Join-Path $packagedShaders 'Common\ShadowSampling.hlsli'),
	(Join-Path $packagedShaders 'Common\SharedData.hlsli'),
	(Join-Path $packagedShaders 'Common\FrameBuffer.hlsli'))
$before = @{}
foreach ($file in $watched) {
	if (Test-Path $file) { $before[$file] = (Get-FileHash -Path $file -Algorithm SHA256).Hash }
}

$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
if (-not (Test-Path $fxc)) { $fxc = 'fxc' }

function Build-ProbeShader {
	param([string]$OutputPath, [string]$Target, [string]$Entry, [string[]]$Defines)

	Write-Host "=== fxc: the probe shader ($Target, entry $Entry) ==="
	# The stage defines are the ones Util::CompileShader adds for the target
	# (CommunityShaders/src/Utils/D3D.cpp:171-191), so the probe compiles the
	# production headers exactly as the game compiles them.
	#
	# Both entry points live in one file, so both get PSHADER: the shared
	# include chain puts the colour helpers (Color::DirectionalLight, which the
	# production shadow path calls) behind the stage define, and nothing in the
	# vertex stage reads them.
	$args = @('/nologo', '/T', $Target, '/E', $Entry)
	foreach ($define in $Defines) {
		$args += @('/D', $define)
	}
	$args += @('/I', "$featureShaderRoot", '/I', "$packagedShaders", '/Fo', "$OutputPath", "$dir\shadow_camera_probe.hlsl")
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

Build-ProbeShader -OutputPath (Join-Path $build 'shadow_camera_probe.vs') -Target 'vs_5_0' -Entry 'mainVS' -Defines @('VSHADER', 'PSHADER', 'WINPC', 'DX11')
Build-ProbeShader -OutputPath (Join-Path $build 'shadow_camera_probe.ps') -Target 'ps_5_0' -Entry 'mainPS' -Defines @('PSHADER', 'WINPC', 'DX11')

Write-Host '=== cl: the probe host ==='
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
if (-not (Test-Path $devShell)) { throw "the DevShell module is missing: $devShell" }
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\shadow_camera_probe.cpp" /Fe:"$build\shadow_camera_probe.exe" /link d3d11.lib
	if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally {
	Pop-Location
}

# The four runs. The four modes differ in the shadow map's CONTENT and in the
# two cascades' footprints, because the four questions need four different
# setups. The exit codes are reported one by one.
$modes = @('consistent', 'divergent', 'spatial', 'coverage')
$results = @()
foreach ($mode in $modes) {
	Write-Host ''
	Write-Host "=== the probe: the shadow map mode '$mode' ==="
	& "$build\shadow_camera_probe.exe" "$build\shadow_camera_probe" $mode
	$exit = $LASTEXITCODE
	Write-Host "PROBE EXIT ($mode)=$exit"
	$results += [PSCustomObject]@{ Mode = $mode; Exit = $exit }
}

Write-Host ''
Write-Host '=== the files the probe reads are unchanged ==='
$changed = @()
foreach ($file in $before.Keys) {
	$after = (Get-FileHash -Path $file -Algorithm SHA256).Hash
	if ($after -ne $before[$file]) { $changed += $file }
}
if ($changed.Count -gt 0) {
	throw "the probe changed a file it reads: $($changed -join ', ')"
}
Write-Host "all $($before.Count) watched file(s) have their original SHA256"

Write-Host ''
Write-Host '=== the exit codes ==='
foreach ($result in $results) {
	Write-Host "  $($result.Mode): $($result.Exit)"
}
$failed = @($results | Where-Object { $_.Exit -ne 0 })
if ($failed.Count -gt 0) {
	Write-Host ''
	Write-Host 'PROBE FAILED'
	exit 1
}

Write-Host ''
Write-Host 'PROBE OK'
exit 0
