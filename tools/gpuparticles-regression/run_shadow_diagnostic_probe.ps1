# Runs the GPUParticles shadow diagnostic probe.
#
# 1. fxc compiles the probe shader. It includes the PRODUCTION shadow
#    diagnostic header
#    (features\GPUParticles\Shaders\GPUParticles\ShadowDiagnostics.hlsli)
#    with the same include root the game uses, so the code under test is the
#    code the game runs and not a copy of it. The header pulls in the shared
#    shadow sampling header, which pulls in the volumetric shadow helper - the
#    one the game reads the shadow map with.
#
# 2. cl builds the host.
#
# 3. The host runs the probe on a WARP device, in every view and at every
#    camera angle, and compares the production diagnostic's answers against an
#    INDEPENDENT C++ oracle: its own projection, its own linearisation, its own
#    cascade selection, its own light space volume test and its own colour
#    choice.
#
# The exit code is the assertion result of the probe's own hypotheses. It is
# NOT a verdict on the production shadow, and it does not change it: the probe's
# subject is the DIAGNOSTIC.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_shadow_diagnostic_probe.ps1'
#
# The build environment comes from the Visual Studio DevShell module (no cmd involved).

$ErrorActionPreference = 'Stop'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
$csRoot = Join-Path $root 'CommunityShaders'
$shaderRoot = Join-Path $csRoot 'features\GPUParticles\Shaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $dir 'build\shadow-diagnostic')

Write-Host '=== paths ==='
Write-Host "regression : $dir"
Write-Host "shader root: $shaderRoot"
Write-Host "build      : $build"

foreach ($required in @(
		(Join-Path $shaderRoot 'GPUParticles\ShadowDiagnostics.hlsli'),
		(Join-Path $dir 'shadow_diagnostic_probe.hlsl'),
		(Join-Path $dir 'shadow_diagnostic_probe.cpp'))) {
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

# The files the probe reads are hashed before the run and again afterwards, so
# the run cannot quietly change anything it reads.
$watched = @(
	(Join-Path $shaderRoot 'GPUParticles\ShadowDiagnostics.hlsli'),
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
	$args += @('/I', "$shaderRoot", '/I', "$packagedShaders", '/Fo', "$OutputPath", "$dir\shadow_diagnostic_probe.hlsl")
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

Build-ProbeShader -OutputPath (Join-Path $build 'shadow_diagnostic_probe.vs') -Target 'vs_5_0' -Entry 'mainVS' -Defines @('VSHADER', 'PSHADER', 'WINPC', 'DX11')
Build-ProbeShader -OutputPath (Join-Path $build 'shadow_diagnostic_probe.ps') -Target 'ps_5_0' -Entry 'mainPS' -Defines @('PSHADER', 'WINPC', 'DX11')

& $fxc /nologo /T vs_5_0 /E main /D VSHADER /D WINPC /D DX11 /I "$shaderRoot" /I "$packagedShaders" /Fo "$build\shadow_diagnostic_probe.anchor.vs" "$shaderRoot\GPUParticles\ShadowAnchorProbe.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'anchor VS compile failed' }
& $fxc /nologo /T ps_5_0 /E main /D PSHADER /D WINPC /D DX11 /I "$shaderRoot" /I "$packagedShaders" /Fo "$build\shadow_diagnostic_probe.anchor.ps" "$shaderRoot\GPUParticles\ShadowAnchorProbe.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'anchor PS compile failed' }

Write-Host '=== cl: the probe host ==='
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
if (-not (Test-Path $devShell)) { throw "the DevShell module is missing: $devShell" }
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\shadow_diagnostic_probe.cpp" /Fe:"$build\shadow_diagnostic_probe.exe" /link d3d11.lib
	if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally {
	Pop-Location
}

Write-Host '=== the probe ==='
& "$build\shadow_diagnostic_probe.exe" "$build\shadow_diagnostic_probe"
$exit = $LASTEXITCODE
Write-Host "PROBE EXIT=$exit"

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

if ($exit -ne 0) {
	Write-Host ''
	Write-Host 'PROBE FAILED'
	exit 1
}

Write-Host ''
Write-Host 'PROBE OK'
exit 0
