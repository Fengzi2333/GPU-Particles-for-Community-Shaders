param([Parameter(Mandatory=$true)][string]$OutputDirectory)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\legacy_regression_paths.ps1"
$workspace=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$allowed=Join-Path $workspace 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01'
$output=Assert-LegacyRegressionDirectory $OutputDirectory $allowed
if(Test-Path -LiteralPath $output){throw 'Compile evidence already exists'}
if($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT){throw 'Compile entry requires a clean output environment'}
New-Item -ItemType Directory -Path $output | Out-Null
$files=@('CommunityShaders\src\Features\GPUParticles.cpp','CommunityShaders\src\Features\GPUParticles.h','tools\gpuparticles-regression\legacy_regression_mesh_boundary.h','tools\gpuparticles-regression\legacy_regression_mesh_members.h','tools\gpuparticles-regression\particle_frame_lifecycle_probe.cpp','tools\gpuparticles-regression\emitter_reload_probe.cpp','tools\gpuparticles-regression\particle_shader_retry_probe.cpp','tools\gpuparticles-regression\volume_diagnostics_probe.cpp')
$results=@()
foreach($runner in @('run_particle_frame_lifecycle_probe.ps1','run_emitter_reload_probe.ps1','run_particle_shader_retry_probe.ps1','run_volume_diagnostics_probe.ps1')) {
    $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT=Join-Path $output ([IO.Path]::GetFileNameWithoutExtension($runner))
    New-Item -ItemType Directory -Path $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT | Out-Null
    $before=@(($files+('tools\gpuparticles-regression\'+$runner)) | ForEach-Object {Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $workspace $_) | Select-Object Path,Hash})
    try {
        $ErrorActionPreference='Continue'
        $text=& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\$runner" -CompileOnly 2>&1
        $code=$LASTEXITCODE
    } finally { $ErrorActionPreference='Stop';Remove-Item Env:GPUPARTICLES_LEGACY_OUTPUT_ROOT }
    $after=@($before | ForEach-Object {Get-FileHash -Algorithm SHA256 -LiteralPath $_.Path | Select-Object Path,Hash})
    $text | ForEach-Object { $_.ToString() } | Out-File "$output\$runner.log" -Encoding utf8
    $text | ForEach-Object {Write-Output $_.ToString()}
    $result=[PSCustomObject]@{Runner=$runner;Exit=$code;Before=$before;After=$after;SourceChanged=(($before.Hash -join ',') -ne ($after.Hash -join ','));BehaviorExecuted=$false}
    $result | ConvertTo-Json -Depth 5 | Out-File "$output\$runner.json" -Encoding utf8
    $results+=$result
}
$failed=@($results | Where-Object {$_.Exit -ne 0 -or $_.SourceChanged}).Count
Write-Output "LEGACY_SYNTAX_FAILED=$failed (compile only; no lifecycle/retry behavior claims)"
exit $failed
