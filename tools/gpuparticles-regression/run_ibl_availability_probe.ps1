# Runs the regression for the image based lighting's availability decision.
#
# The probe is a pure CPU test: it includes the shipping header
# (CommunityShaders/src/Features/IBLAvailability.h), drives the shipping
# producer bookkeeping and the shipping decision, and checks every case of the
# decision against its expectation.
#
# There is no shader in it: the decision is about bookkeeping, not arithmetic.
#
# The exit code is the assertion result: 0 = every case agrees, non-zero = a case
# does not agree.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_ibl_availability_probe.ps1'

$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '../..')
Push-Location $root
try {
	$build = 'tools/gpuparticles-regression/build/ibl-availability'
	New-Item -ItemType Directory -Force $build | Out-Null

	Import-Module 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
	Enter-VsDevShell -VsInstallPath 'C:\Program Files\Microsoft Visual Studio\18\Community' -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

	& cl.exe /nologo /EHsc /std:c++17 /O2 'tools/gpuparticles-regression/ibl_availability_probe.cpp' "/Fo:$build/probe.obj" "/Fe:$build/probe.exe"
	if ($LASTEXITCODE -ne 0) { throw 'the probe host did not compile' }

	& "$build/probe.exe"
	if ($LASTEXITCODE -ne 0) { throw 'the availability probe failed' }
} finally { Pop-Location }
