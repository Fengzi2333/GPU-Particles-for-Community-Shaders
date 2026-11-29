# Keep FXC's standard include handler below MAX_PATH for copied mutation sources.
# The public legacy directory is unchanged outside an explicitly isolated run.
function Resolve-LegacyScatteringBuildDirectory([string]$LegacyDirectory) {
    $validated = Resolve-LegacyRegressionBuildDirectory $LegacyDirectory
    if (!$env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) { return $validated }
    $root = $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT
    return Assert-LegacyRegressionDirectory (Join-Path $root 's') $root
}
