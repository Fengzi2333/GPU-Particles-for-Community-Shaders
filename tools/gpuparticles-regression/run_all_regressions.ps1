# Runs every GPUParticles regression and writes each one's output to a log file.
#
# Usage:
#   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\run_all_regressions.ps1'
#
# WHY A SEPARATE LOG PER PROBE
#
# A runner prints its result to the console, and a console is not a file. This
# script runs every runner in its OWN PowerShell process and writes that
# process's whole output - stdout and stderr - to
#
#   tools\gpuparticles-regression\logs\<probe>.log
#
# so the result of a run can be read afterwards without re-running it. The
# paths are printed at the end of the run.
#
# The runners are run one after another, never at the same time: two of them
# compile shaders and the lighting one rewrites a production file while it
# runs.
#
# The exit code of this script is the number of FAILED probes (zero when all of
# them passed).

param(
	[switch]$Isolated,
	[string]$OutputDirectory = '',
	[string[]]$Probe = @(),
	[switch]$ListOnly
)

$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$workspace = [IO.Path]::GetFullPath((Join-Path $dir '..\..'))
. "$dir\legacy_regression_paths.ps1"
if ($OutputDirectory -and !$Isolated) { throw 'OutputDirectory requires -Isolated' }
if ($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) { throw 'Invoke aggregate with a clean GPUPARTICLES_LEGACY_OUTPUT_ROOT environment' }
$logs = Join-Path $dir 'logs'
if ($Isolated) {
	if (!$OutputDirectory) { throw '-Isolated requires a fresh -OutputDirectory' }
	$allowed = Join-Path $workspace 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01'
	$OutputDirectory = Assert-LegacyRegressionDirectory $OutputDirectory $allowed
	if (Test-Path -LiteralPath $OutputDirectory) { throw 'Refusing to overwrite an existing evidence run' }
	$logs = Join-Path $OutputDirectory 'logs'
}

# The runner script and the name its log gets.
$runners = @(
	@{ Script = 'run_transmittance_scattering_probe.ps1'; Name = 'transmittance-scattering' },
	@{ Script = 'run_transmittance_consumer_probe.ps1'; Name = 'transmittance-consumer' },
	@{ Script = 'run_transmittance_surface_probe.ps1'; Name = 'transmittance-surface' },
	@{ Script = 'run_transmittance_surface_probe.ps1'; Name = 'transmittance-surface-matrix'; Arguments = @('-MatrixOnly') },
	@{ Script = 'transmittance_surface_probe_negative.ps1'; Name = 'transmittance-surface-negatives' },
	@{ Script = 'run_transmittance_inputs_probe.ps1'; Name = 'transmittance-inputs' },
	@{ Script = 'run_transmittance_production_probe.ps1'; Name = 'transmittance-production' },
	@{ Script = 'run_transmittance_universal_probe.ps1'; Name = 'transmittance-universal' },
	@{ Script = 'run_mesh_sun_shadow_probe.ps1'; Name = 'mesh-sun-shadow-depth' },
	@{ Script = 'run_particle_frame_lifecycle_probe.ps1'; Name = 'particle-frame-lifecycle' },
	@{ Script = 'run_emitter_reload_probe.ps1'; Name = 'emitter-reload-lifecycle' },
	@{ Script = 'run_emission_freelist_probe.ps1'; Name = 'emission-freelist-saturation' },
	@{ Script = 'run_volume_diagnostics_probe.ps1'; Name = 'volume-visibility-diagnostics' },
	@{ Script = 'run_volume_camera_probe.ps1'; Name = 'volume-camera-bridge' },
	@{ Script = 'run_volume_integration_probe.ps1'; Name = 'volume-integration' },
	@{ Script = 'run_volume_asset_probe.ps1'; Name = 'volume-assets' },
	@{ Script = 'run_volume_draw_probe.ps1'; Name = 'volume-draw' },
	@{ Script = 'run_volume_sample_color_probe.ps1'; Name = 'volume-sample-color' },
	@{ Script = 'run_material_inputs_draw_probe.ps1'; Name = 'material-inputs-real-ps-draw' },
	@{ Script = 'run_material_inputs_probe.ps1'; Name = 'material-inputs' },
	@{ Script = 'run_material_inputs_texture_probe.ps1'; Name = 'material-inputs-textures' },
	@{ Script = 'run_particle_shader_runtime_probe.ps1'; Name = 'shader-runtime-includes' },
	@{ Script = 'run_particle_shader_retry_probe.ps1'; Name = 'shader-retry-lifecycle' },
	@{ Script = 'run_particle_lighting_frame_probe.ps1'; Name = 'lighting-frame' },
	@{ Script = 'run_particle_lighting_sources_probe.ps1'; Name = 'lighting-sources-bindings' },
	@{ Script = 'run_particle_lighting_point_execution_probe.ps1'; Name = 'lighting-point-execution' },
	@{ Script = 'run_particle_light_proxy_warp_probe.ps1'; Name = 'lighting-light-proxy-warp' },
	@{ Script = 'run_particle_lighting_material_probe.ps1'; Name = 'lighting-frame-material' },
	@{ Script = 'run_l3b_probe.ps1';                 Name = 'l3b-point-lighting' },
	@{ Script = 'run_l3a_lighting_probe.ps1';        Name = 'l3a-lighting' },
	@{ Script = 'run_lighting_probe.ps1';            Name = 'lighting' },
	@{ Script = 'run_material_diagnostics_probe.ps1'; Name = 'material-diagnostics' },
	@{ Script = 'run_colour_source_probe.ps1';       Name = 'colour-source' },
	@{ Script = 'run_shadow_camera_probe.ps1';       Name = 'shadow-camera' },
	@{ Script = 'run_shadow_diagnostic_probe.ps1';   Name = 'shadow-diagnostic' },
	@{ Script = 'run_utility_shadow_probe.ps1';      Name = 'utility-shadow' },
	@{ Script = 'run_shadow_sampler_probe.ps1';      Name = 'shadow-sampler' },
	@{ Script = 'run_downsample_shadow_probe.ps1';   Name = 'downsample-shadow' },
	@{ Script = 'run_utility_probe_sample_probe.ps1'; Name = 'utility-probe-sample' },
	@{ Script = 'run_shadow_anchor_decision_probe.ps1'; Name = 'shadow-anchor-decision' }
)

foreach ($name in $Probe) { if ($name -notin $runners.Name) { throw "Unknown probe: $name" } }
if ($Probe.Count) { $runners = @($runners | Where-Object { $_.Name -in $Probe }) }
if ($ListOnly) { $runners | ForEach-Object { Write-Output $_.Name }; exit 0 }
if ($Isolated) {
	# Claim the fresh run without -Force; a concurrent claim must fail, not merge.
	New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
}
New-Item -ItemType Directory -Path $logs -Force | Out-Null
function SourceIdentity {
	@('GPUParticles.cpp','GPUParticles.h') | ForEach-Object {
		Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $workspace "CommunityShaders\src\Features\$_") | Select-Object Path,Hash
	}
}
if ($Isolated) {
	# Hash actual dirty worktree inputs, never substitute HEAD for the accepted baseline.
	$inputRoots = @('CommunityShaders\src','CommunityShaders\features','CommunityShaders\package','tools\gpuparticles-regression','tools\gpuparticles-volume')
	$manifest = foreach ($inputRoot in $inputRoots) {
		Get-ChildItem -LiteralPath (Join-Path $workspace $inputRoot) -Recurse -File | Where-Object {
			$_.Extension -in @('.cpp','.h','.hlsl','.hlsli','.ps1','.py','.ini') -and $_.FullName -notmatch '\\(build|logs|__pycache__)\\'
		} | ForEach-Object { Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName | Select-Object Path,Hash }
	}
	$manifest | ConvertTo-Json -Depth 4 | Out-File (Join-Path $OutputDirectory 'source-sha256.json') -Encoding utf8
	@('lighting: production fault injection skipped; positive suite retained','l3a-lighting: production fault injection skipped; positive suite retained','All build-copy negative controls remain enabled','Cross/Ribbon specialist suites are not included in the historical 37 aggregate entries') | Out-File (Join-Path $OutputDirectory 'scope.txt') -Encoding utf8
}
$results = @()
foreach ($runner in $runners) {
	$path = Join-Path $dir $runner.Script
	if (-not (Test-Path $path)) {
		Write-Host "MISSING RUNNER: $path"
		$results += [PSCustomObject]@{ Name = $runner.Name; Exit = 999; Log = '' }
		continue
	}

	Write-Host ''
	Write-Host ('=' * 78)
	Write-Host "=== $($runner.Script) ==="
	Write-Host ('=' * 78)

	$arguments = @()
	if ($runner.ContainsKey('Arguments')) { $arguments = @($runner.Arguments) }
	$before = @(SourceIdentity)
	$started = Get-Date -Format o
	if ($Isolated) {
		$probeOutput = Join-Path $OutputDirectory $runner.Name
		if (Test-Path -LiteralPath $probeOutput) { throw "Probe evidence already exists: $probeOutput" }
		New-Item -ItemType Directory -Path $probeOutput | Out-Null
		if ($runner.Script -in @('run_lighting_probe.ps1','run_l3a_lighting_probe.ps1')) { $arguments += '-SkipFaultInjection' }
	}
	# The shared launcher owns/restores all temp variables for the whole process tree.
	$childDirectory = if ($Isolated) { $probeOutput } else { '' }
	$childTemporary = if ($Isolated) { Join-Path $OutputDirectory 'work-temp' } else { '' }
	$processResult = Invoke-LegacyRegressionChildProcess $path $arguments $childDirectory $childTemporary
	$output = $processResult.Output
	$exit = $processResult.Exit
	$after = @(SourceIdentity)
	if ($Isolated) {
		[PSCustomObject]@{ Name=$runner.Name; Started=$started; Exit=$exit; Before=$before; After=$after; SourceChanged=(($before.Hash -join ',') -ne ($after.Hash -join ',')); Arguments=$arguments } | ConvertTo-Json -Depth 6 | Out-File (Join-Path $probeOutput 'execution.json') -Encoding utf8
	}

	# The log is written in one go, so it holds the whole run and not a part of
	# it, and it is written even when the runner failed.
	$log = Join-Path $logs "$($runner.Name).log"
	$header = @(
		"probe     : $($runner.Name)",
		"runner    : $path",
		"started   : $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')",
		"exit code : $exit",
		''
	)
	($header + ($output | ForEach-Object { $_.ToString() })) | Out-File -FilePath $log -Encoding utf8

	$output | ForEach-Object { Write-Host $_.ToString() }
	Write-Host "--- log: $log"

	$results += [PSCustomObject]@{ Name = $runner.Name; Exit = $exit; Log = $log }
}

Write-Host ''
Write-Host ('=' * 78)
Write-Host '=== the regressions ==='
Write-Host ('=' * 78)
$failed = 0
foreach ($result in $results) {
	$state = if ($result.Exit -eq 0) { 'PASS' } else { 'FAIL' }
	Write-Host ("  {0,-24} {1,-4} (exit {2})" -f $result.Name, $state, $result.Exit)
	Write-Host ("    log: {0}" -f $result.Log)
	if ($result.Exit -ne 0) { $failed++ }
}
Write-Host ''
Write-Host "ALL_REGRESSIONS_FAILED=$failed"
exit $failed
