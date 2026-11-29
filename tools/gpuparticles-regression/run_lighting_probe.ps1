# Runs the GPUParticles scene lighting regression.
#
# 1. fxc compiles the probe shader. It includes the PRODUCTION helpers
#    (features\GPUParticles\Shaders\GPUParticles\ParticleFade.hlsli and
#    ParticleLighting.hlsli) with the same include root the game uses, so the code
#    under test is the code the game runs and not a copy of it.
#    COMPUTESHADER is what Util::CompileShader adds for a cs_5_0 target, and
#    Common/Color.hlsli only declares the lighting helpers when it is set.
#    SSGI compiles the screen space term in, so the degradation path is the real one.
#    The SKYLIGHTING variant compiles the probe visibility in as well; it names the
#    probe array's register itself, because a compute shader has no slot fifty.
# 2. cl builds the host.
# 3. The host runs the probe on a WARP device and compares three independent answers:
#    the hand written expectation, the oracle's answer and the shader's answer.
#    The host also runs the scene a second time with the linear lighting OFF,
#    because the directional light's normalisation is a runtime decision and both of
#    its branches have to be exercised.
# 4. The digests of the SSGI and the non-SSGI variant are compared byte for byte:
#    the screen space term is borrowed from the BACKGROUND, so the background cannot
#    change the particle and the two variants have to answer the same.
# 5. The falsifiability phase: seven faults are injected into the PRODUCTION helper,
#    one at a time, and the regression has to fail for each of them. The production
#    file is restored byte for byte afterwards and its SHA256 is checked against the
#    one taken before the first injection.
#
# The exit code is the assertion result: 0 = every case agrees and every injected fault
# was caught, non-zero = a case does not agree or a fault slipped through.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_lighting_probe.ps1'
#   & '...\run_lighting_probe.ps1' -SkipFaultInjection
#
# The build environment comes from the Visual Studio DevShell module (no cmd involved).

param(
	[switch]$SkipFaultInjection
)

$ErrorActionPreference = 'Stop'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
$csRoot = Join-Path $root 'CommunityShaders'
$shaderRoot = Join-Path $csRoot 'features\GPUParticles\Shaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $dir 'build')
if ($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) { $SkipFaultInjection = $true; Write-Output 'SKIPPED_PRODUCTION_FAULT_INJECTION=lighting (isolated mode; positive suite retained)' }
$production = Join-Path $shaderRoot 'GPUParticles\ParticleLighting.hlsli'
$composition = Join-Path $shaderRoot 'GPUParticles\ParticleLightingComposition.hlsli'
$ambient = Join-Path $shaderRoot 'GPUParticles\ParticleAmbientLighting.hlsli'
$directional = Join-Path $shaderRoot 'GPUParticles\ParticleDirectionalLighting.hlsli'

Write-Host '=== paths ==='
Write-Host "regression : $dir"
Write-Host "shader root: $shaderRoot"
Write-Host "build      : $build"
Write-Host "production : $production"

foreach ($required in @(
		(Join-Path $shaderRoot 'GPUParticles\ParticleFade.hlsli'),
		$production,
		(Join-Path $dir 'lighting_probe.hlsl'),
		(Join-Path $dir 'lighting_probe.cpp'))) {
	if (-not (Test-Path $required)) { throw "missing: $required" }
	Write-Host "found     : $required"
}

if (-not (Test-Path $build)) { New-Item -ItemType Directory -Path $build | Out-Null }

$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
if (-not (Test-Path $fxc)) { $fxc = 'fxc' }

# The probe shader is compiled from the working copy of the production helper, so the
# include root is the feature's own Shaders folder. The shared headers (Common/...) come
# from the packaged tree, which is what the game compiles against.
#
# THREE variants are compiled, because the game ships three: the pixel shader is
# compiled with the SSGI define when the SSGI feature is loaded and without it when it
# is not, and with the skylighting define as well when the skylighting feature is
# loaded. The terms the shader gathers are different in them.
#
# The skylighting variant has to name the probe array's register itself: the pixel
# shader reads the probe grid from slot fifty, but a compute shader only has thirty two
# resource slots, so the probe uses slot eight - the same thing the deferred composite
# does for its own probe reads.
function Build-ProbeShader {
	param([string]$OutputPath, [string]$Variant)

	Write-Host "=== fxc: the probe shader (includes the production helpers, variant: $Variant) ==="
	$defines = @('/D', 'COMPUTESHADER')
	switch ($Variant) {
		'ssgi' { $defines += @('/D', 'SSGI') }
		'nossgi' { }
		'skylighting' {
			$defines += @('/D', 'SSGI')
			$defines += @('/D', 'SKYLIGHTING')
			$defines += @('/D', 'SKYLIGHTING_PROBE_REGISTER=t8')
		}
		default { throw "unknown variant: $Variant" }
	}
	# fxc writes its warnings to stderr, and PowerShell turns a native command's stderr
	# into an error record, which would abort the script under $ErrorActionPreference =
	# 'Stop'. The exit code is what says whether the compile worked, so it is checked
	# by hand.
	$ErrorActionPreference = 'Continue'
	& $fxc /nologo /T cs_5_0 /E main @defines /I "$shaderRoot" /I (Join-Path $csRoot 'package\Shaders') /I (Join-Path $csRoot 'build\ALL\aio\Shaders') /Fo "$OutputPath" "$dir\lighting_probe.hlsl"
	$fxcExit = $LASTEXITCODE
	$ErrorActionPreference = 'Stop'
	if ($fxcExit -ne 0) { throw "fxc failed ($fxcExit)" }
}

Write-Host '=== cl: the probe host ==='
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
if (-not (Test-Path $devShell)) { throw "the DevShell module is missing: $devShell" }
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\lighting_probe.cpp" /Fe:"$build\lighting_probe.exe" /link d3d11.lib
	if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally {
	Pop-Location
}

Build-ProbeShader -OutputPath (Join-Path $build 'lighting_probe.bin') -Variant 'ssgi'
Build-ProbeShader -OutputPath (Join-Path $build 'lighting_probe_nossgi.bin') -Variant 'nossgi'
Build-ProbeShader -OutputPath (Join-Path $build 'lighting_probe_skylighting.bin') -Variant 'skylighting'

# The digest of a run: the main run's answers and nothing else. It carries no variant
# name, so the SSGI and the non-SSGI variant have to produce the very same bytes.
$ssgiDigest = Join-Path $build 'digest_ssgi.bin'
$nossgiDigest = Join-Path $build 'digest_nossgi.bin'
$skylightingDigest = Join-Path $build 'digest_skylighting.bin'

Write-Host '=== the probe: the variant with the SSGI define ==='
& "$build\lighting_probe.exe" "$build\lighting_probe.bin" 'ssgi' $ssgiDigest
$probeExit = $LASTEXITCODE
if ($probeExit -ne 0) { throw "the probe failed ($probeExit)" }

Write-Host '=== the probe: the variant without the SSGI define ==='
& "$build\lighting_probe.exe" "$build\lighting_probe_nossgi.bin" 'nossgi' $nossgiDigest
$probeExit = $LASTEXITCODE
if ($probeExit -ne 0) { throw "the probe failed ($probeExit)" }

Write-Host '=== the probe: the variant with the skylighting define ==='
& "$build\lighting_probe.exe" "$build\lighting_probe_skylighting.bin" 'skylighting' $skylightingDigest
$probeExit = $LASTEXITCODE
if ($probeExit -ne 0) { throw "the probe failed ($probeExit)" }

# ---------------------------------------------------------------------------
# The borrowed screen space term.
#
# The two variants that differ only in the SSGI define have to answer exactly the
# same: the screen space term is borrowed from the BACKGROUND pixel, so the
# background cannot change the particle. The digests are the main run's answers as
# raw bytes, so the comparison is exact.
#
# The skylighting variant is different on purpose - it carries the probe's
# visibility - so it is not compared with the other two.
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== the borrowed screen space term ==='
foreach ($digest in @($ssgiDigest, $nossgiDigest, $skylightingDigest)) {
	if (-not (Test-Path $digest)) { throw "the probe did not write its digest: $digest" }
}
$ssgiHash = (Get-FileHash -Path $ssgiDigest -Algorithm SHA256).Hash
$nossgiHash = (Get-FileHash -Path $nossgiDigest -Algorithm SHA256).Hash
$skylightingHash = (Get-FileHash -Path $skylightingDigest -Algorithm SHA256).Hash
Write-Host "the SSGI variant's digest    : $ssgiHash"
Write-Host "the non-SSGI variant's digest : $nossgiHash"
Write-Host "the skylighting variant's     : $skylightingHash"
if ($ssgiHash -ne $nossgiHash) {
	throw 'the SSGI and the non-SSGI variant answered differently: the borrowed screen space term reached the particle'
}
Write-Host 'the SSGI and the non-SSGI variant answer the same: ok'

# ---------------------------------------------------------------------------
# The falsifiability phase.
#
# Each fault is a single replacement in the production helper. The regression has to
# FAIL with the fault in place - a regression that passes with a broken helper proves
# nothing - and the helper is restored byte for byte afterwards.
# ---------------------------------------------------------------------------
if (-not $SkipFaultInjection) {
	function Test-NumericalMutationResult([int]$Code, [string[]]$Output) {
		if ($Code -eq 0) { return $false }
		if ($Code -ne 2 -or -not ($Output -cmatch '^PROBE: MISMATCH - see the rows above$')) {
			throw "mutation infrastructure failure: exit=$Code; output=$($Output -join '; ')"
		}
		return $true
	}
	# A real host setup failure must not count as a caught shader mutation.
	$missing = Join-Path $build ([guid]::NewGuid().ToString() + '.missing.bin')
	$controlOutput = @(& "$build\lighting_probe.exe" $missing 'ssgi')
	$controlExit = $LASTEXITCODE
	$controlOutput | Write-Host
	foreach ($control in @(
		@{ Code=$controlExit; Output=$controlOutput },
		@{ Code=2; Output=@('no numerical summary') },
		@{ Code=1; Output=@('PROBE: MISMATCH - see the rows above') })) {
		$rejected = $false
		try { $null = Test-NumericalMutationResult $control.Code $control.Output } catch { $rejected = $true }
		if (-not $rejected) { throw 'mutation gate accepted an infrastructure control' }
		Write-Host "LIGHTING_GATE_CONTROL_REJECTED_EXIT=$($control.Code)"
	}
	Write-Host ''
	Write-Host '=== the falsifiability phase: seven faults in the production helper ==='

	$originals = @{}
	$hashes = @{}
	foreach ($path in @($composition, $ambient, $directional)) {
		$originals[$path] = [IO.File]::ReadAllBytes($path)
		$hashes[$path] = (Get-FileHash $path -Algorithm SHA256).Hash
	}

	$faults = @(
		@{
			Path = $composition
			Name = 'the emissive term is not added'
			Find = "	a_material.rgb *= (factor + a_emissive);"
			Replace = "	a_material.rgb *= factor;"
		},
		@{
			Path = $composition
			Name = 'the borrowed screen space term is back'
			Find = 'static const float GPUParticles_SsgiIndirectWeight = 0.0f;'
			Replace = 'static const float GPUParticles_SsgiIndirectWeight = 0.5f;'
		},
		@{
			Path = $ambient
			Name = 'the ambient is taken with another normal'
			Find = 'SharedData::GetAmbient(GPUParticles_UpNormal)'
			Replace = 'SharedData::GetAmbient(float3(0.0f, 1.0f, 0.0f))'
		},
		@{
			# The shadow strength is applied in GPUParticles_ShadowFactor, which
			# both the lighting factor and the in-game shadow diagnostic call, so
			# the fault goes there.
			Path = $composition
			Name = 'the shadow strength is not applied'
			Find = "	return lerp(1.0f, a_terms.shadow, saturate(a_terms.shadowStrength));"
			Replace = "	return lerp(1.0f, a_terms.shadow, 1.0f);"
		},
		@{
			Path = $composition
			Name = 'the alpha invariant is broken'
			Find = "	a_material.rgb *= (factor + a_emissive);`r`n	return a_material;"
			Replace = "	a_material.rgb *= (factor + a_emissive);`r`n	a_material.a *= factor.x;`r`n	return a_material;"
		},
		@{
			# The last fault is the degradation path: without the skylighting
			# feature the sky is fully visible, and that is the neutral value the
			# probe checks.
			Path = $ambient
			Name = 'the degradation path does not reach the neutral visibility'
			Find = "`ta_probeVisibility = 1.0f;"
			Replace = "`ta_probeVisibility = 0.0f;"
		},
		@{
			# The NORMALISATION of the directional light. The scene hands out an
			# irradiance that carries the linear lighting's PI, and the opaque
			# surfaces cancel that PI in their BRDF. The particle multiplies its
			# lighting factor into the sprite's colour and has no BRDF to cancel it
			# with, so it has to apply the surface's own normalisation.
			#
			# Dropping it makes the particle PI times brighter than the opaque
			# surface right behind it when the linear lighting is on - the symptom
			# the normalisation was introduced for.
			Path = $directional
			Name = 'the directional light is not normalised'
			Find = 'return Color::VanillaNormalization();'
			Replace = 'return 1.0f;'
		}
	)

	$faultFailures = @()
	try {
		foreach ($fault in $faults) {
			$path = $fault.Path
			$originalBytes = $originals[$path]
			$baselineHash = $hashes[$path]
			$text = [System.Text.Encoding]::UTF8.GetString($originalBytes)
			# Match the target's own line endings, not the runner's line endings.
			$newline = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
			$fault.Find = $fault.Find.Replace("`r`n", "`n").Replace("`n", $newline)
			$fault.Replace = $fault.Replace.Replace("`r`n", "`n").Replace("`n", $newline)
			if (-not $text.Contains($fault.Find)) {
				throw "the fault '$($fault.Name)' does not match the production file any more: the helper was changed and the fault list has to follow"
			}
			$broken = $text.Replace($fault.Find, $fault.Replace)
			$utf8 = New-Object System.Text.UTF8Encoding($false)
			[System.IO.File]::WriteAllText($path, $broken, $utf8)

			# Every compiled variant has to be tried: a fault in the terms the shader
			# gathers is only visible in the variant that does not overwrite them.
			$caught = $false
			$exits = @()
			foreach ($variant in @('ssgi', 'nossgi', 'skylighting')) {
				$variantBin = Join-Path $build "lighting_probe_fault_$variant.bin"
				Build-ProbeShader -OutputPath $variantBin -Variant $variant
				$ErrorActionPreference = 'Continue'
				$variantOutput = @(& "$build\lighting_probe.exe" $variantBin $variant)
				$variantExit = $LASTEXITCODE
				$ErrorActionPreference = 'Stop'
				$variantOutput | Write-Host
				$exits += "$($variant)=$variantExit"
				if (Test-NumericalMutationResult $variantExit $variantOutput) {
					$caught = $true
					Write-Host "LIGHTING_MUTATION_NUMERICAL_FAILURE=$($fault.Name); variant=$variant; exit=$variantExit; summary=PROBE: MISMATCH - see the rows above"
				}
			}

			if (-not $caught) {
				$faultFailures += $fault.Name
				Write-Host "  FAULT NOT CAUGHT: $($fault.Name) (the probe still passed: $($exits -join ', '))"
			} else {
				Write-Host "  caught: $($fault.Name) ($($exits -join ', '))"
			}

			# The production file goes back exactly as it was, byte for byte.
			[System.IO.File]::WriteAllBytes($path, $originalBytes)
			$restoredHash = (Get-FileHash -Path $path -Algorithm SHA256).Hash
			if ($restoredHash -ne $baselineHash) {
				throw "the production file was not restored byte for byte after the fault '$($fault.Name)'"
			}
		}
	} finally {
		# Whatever happened, the production file goes back.
		foreach ($path in $originals.Keys) {
			[IO.File]::WriteAllBytes($path, $originals[$path])
			if ((Get-FileHash $path -Algorithm SHA256).Hash -ne $hashes[$path]) {
				throw "production module not restored: $path"
			}
			Write-Host "LIGHTING_RESTORED=$path SHA256=$($hashes[$path])"
		}
	}
	if ($faultFailures.Count -gt 0) {
		throw "the regression did not catch: $($faultFailures -join ', ')"
	}
	Write-Host "all seven faults were caught and the production file is back to its baseline SHA256"
}

Write-Host ''
Write-Host 'PROBE OK'
exit 0
