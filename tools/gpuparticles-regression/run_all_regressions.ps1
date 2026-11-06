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

param()

$ErrorActionPreference = 'Continue'

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$logs = Join-Path $dir 'logs'
if (-not (Test-Path $logs)) { New-Item -ItemType Directory -Path $logs | Out-Null }

# The runner script and the name its log gets.
$runners = @(
	@{ Script = 'run_transmittance_scattering_probe.ps1'; Name = 'transmittance-scattering' },
	@{ Script = 'run_transmittance_consumer_probe.ps1'; Name = 'transmittance-consumer' },
	@{ Script = 'run_transmittance_surface_probe.ps1'; Name = 'transmittance-surface' },
	@{ Script = 'run_transmittance_surface_probe.ps1'; Name = 'transmittance-surface-matrix'; Arguments = @('-MatrixOnly') },
	@{ Script = 'transmittance_surface_probe_negative.ps1'; Name = 'transmittance-surface-negatives' },
	@{ Script = 'run_transmittance_inputs_probe.ps1'; Name = 'transmittance-inputs' },
	@{ Script = 'run_transmittance_production_probe.ps1'; Name = 'transmittance-production' },
	@{ Script = 'run_particle_frame_lifecycle_probe.ps1'; Name = 'particle-frame-lifecycle' },
	@{ Script = 'run_emitter_reload_probe.ps1'; Name = 'emitter-reload-lifecycle' },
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
	$output = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $path @arguments 2>&1
	$exit = $LASTEXITCODE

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
