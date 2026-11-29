param([Parameter(Mandatory=$true)][string]$OutputDirectory)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\legacy_regression_paths.ps1"
$workspace=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$allowed=Join-Path $workspace 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01'
$output=Assert-LegacyRegressionDirectory $OutputDirectory $allowed
if(Test-Path -LiteralPath $output){throw 'Validation evidence already exists'}
New-Item -ItemType Directory -Path $output | Out-Null
$checks=0
function Require([bool]$Condition,[string]$Message){if(!$Condition){throw $Message};$script:checks++}
try {
    @('legacy_regression_paths.ps1','legacy_regression_validate.ps1','run_all_regressions.ps1','run_volume_asset_probe.ps1','legacy_regression_environment_validate.ps1','legacy_regression_environment_probe.cpp') | ForEach-Object { Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $PSScriptRoot $_) | Select-Object Path,Hash } | ConvertTo-Json -Depth 4 | Out-File "$output\source-sha256.json" -Encoding utf8
    $aggregate=[IO.File]::ReadAllText("$PSScriptRoot\run_all_regressions.ps1")
    $runners=@([regex]::Matches($aggregate,"Script = '([^']+)'",'IgnoreCase') | ForEach-Object {$_.Groups[1].Value})
    Require ($runners.Count -eq 37) 'Historical aggregate entry count changed'
    Require (@($runners | Sort-Object -Unique).Count -eq 36) 'Historical runner count changed'
    $files=@($runners)+@('run_all_regressions.ps1','legacy_regression_paths.ps1','legacy_regression_validate.ps1','legacy_regression_compile.ps1','legacy_regression_environment_validate.ps1')
    $files+=@('transmittance_scattering_probe_cpu.ps1','transmittance_scattering_probe_negative.ps1','transmittance_scattering_probe_fix_suite.ps1','transmittance_scattering_probe_fix.ps1','transmittance_scattering_probe_dispatch.ps1')
    $files+=@('run_l3b_shadow_diagnostics_probe.ps1','run_l3b_exception_probe.ps1','run_l3b_boundary_probe.ps1','run_l3b_write_trace_probe.ps1','run_l3b_shadow_production_probe.ps1','run_l3b_atlas_snapshot_probe.ps1','run_l3b_shadow_hook_probe.ps1','run_l3b_frozen_consumer_probe.ps1','run_l3b_runtime_diagnostics_probe.ps1')
    $hashes=foreach($file in @($files | Sort-Object -Unique)) {
        $path=Join-Path $PSScriptRoot $file
        $tokens=$null;$errors=$null
        [void][System.Management.Automation.Language.Parser]::ParseFile($path,[ref]$tokens,[ref]$errors)
        Require ($errors.Count -eq 0) "PowerShell parser failure: $file : $errors"
        if($file -notin @('run_all_regressions.ps1','legacy_regression_paths.ps1','legacy_regression_validate.ps1','legacy_regression_compile.ps1','legacy_regression_environment_validate.ps1')) {
            Require ([IO.File]::ReadAllText($path).Contains('Resolve-LegacyRegressionBuildDirectory')) "Runner output not isolated: $file"
        }
        Get-FileHash -Algorithm SHA256 -LiteralPath $path | Select-Object Path,Hash
    }
    $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT=$output
    $default=Join-Path $workspace 'CommunityShaders\build\ALL\particle-frame-tests'
    $redirected=Resolve-LegacyRegressionBuildDirectory $default
    Require ($redirected.StartsWith($output+'\')) 'Default did not redirect'
    Require ((Resolve-LegacyRegressionBuildDirectory $redirected) -eq $redirected) 'Explicit derived directory redirected twice'
    foreach($bad in @($allowed,(Join-Path $workspace 'tools\escape'),($output+'\bad:stream'),($output+'\alias.\child'),($output+'\alias \child'))) {
        $rejected=$false
        try{[void](Assert-LegacyRegressionDirectory $bad $allowed)}catch{$rejected=$true}
        Require $rejected "Unsafe evidence path accepted: $bad"
    }
    # Pure validation only: never create or open a device-named filesystem entry.
    $devices=@('CON','PRN','AUX','NUL','CLOCK$','CONIN$','CONOUT$')
    foreach($prefix in @('COM','LPT')) {
        foreach($digit in 0..9){$devices+=$prefix+$digit}
        foreach($digit in @(0xB9,0xB2,0xB3)){$devices+=$prefix+[char]$digit}
    }
    foreach($device in $devices) {
        foreach($spelling in @($device,($device.ToLowerInvariant()+'.txt'),($device+' .txt'))) {
            foreach($candidate in @("$output\future-run\$spelling","$output\$spelling\child")) {
                $message=''
                try{[void](Assert-LegacyRegressionDirectory $candidate $allowed)}catch{$message=$_.ToString()}
                Require ($message.Contains('Reserved Windows device evidence path component')) "Device component accepted or rejected for wrong reason: $candidate"
            }
        }
    }
    foreach($name in @('COM10','LPT10','CONSOLE','PRINTER','AUXILIARY','NULL','COM1x','prefix-CON','CoNfIg.txt')) {
        Require ((Assert-LegacyRegressionDirectory "$output\future-run\$name" $allowed).EndsWith($name)) "Ordinary near-device component rejected: $name"
    }
    # Existing extern is a project junction: inspect its own attributes only.
    $rejected=$false
    try{[void](Assert-LegacyRegressionDirectory (Join-Path $workspace 'extern\legacy-boundary-test') $workspace)}catch{$rejected=$true}
    Require $rejected 'Reparse ancestor was accepted'
    Remove-Item Env:GPUPARTICLES_LEGACY_OUTPUT_ROOT
    try {
        $ErrorActionPreference='Continue'
        $overwrite=& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\run_all_regressions.ps1" -Isolated -OutputDirectory $output -ListOnly 2>&1
        $overwriteExit=$LASTEXITCODE
    } finally { $ErrorActionPreference='Stop';$env:GPUPARTICLES_LEGACY_OUTPUT_ROOT=$output }
    $overwrite | ForEach-Object {$_.ToString()} | Out-File "$output\overwrite-negative.log" -Encoding utf8
    Require ($overwriteExit -ne 0 -and ($overwrite -join "`n").Contains('Refusing to overwrite an existing evidence run')) 'Aggregate overwrite guard did not reject existing run'
    $base=[IO.File]::ReadAllText("$PSScriptRoot\run_particle_frame_lifecycle_probe.ps1")
    $anchor="ResolveFixtureBuildDirectory `$cs `$BuildDirectory 'particle-frame-tests'"
    Require ($base.Contains($anchor)) 'Derived lifecycle output anchor missing'
    $adapted=$base.Replace($anchor,"ResolveFixtureBuildDirectory `$cs '$output' 'particle-frame-tests'")
    Require (!$adapted.Contains($anchor) -and $adapted.Contains("ResolveFixtureBuildDirectory `$cs '$output'")) 'Explicit derived BuildDirectory adaptation failed'
    . "$PSScriptRoot\legacy_regression_environment_validate.ps1"
    Test-LegacyRegressionEnvironment $output
    $hashes += Get-FileHash -Algorithm SHA256 -LiteralPath "$PSScriptRoot\legacy_regression_environment_probe.cpp" | Select-Object Path,Hash
    $hashes | ConvertTo-Json -Depth 4 | Out-File "$output\source-sha256.json" -Encoding utf8
    "LEGACY_ENTRY_VALIDATION=PASS CHECKS=$checks EXIT=0" | Tee-Object -FilePath "$output\validation.log"
} catch {
    "LEGACY_ENTRY_VALIDATION=FAIL EXIT=1 $_" | Out-File "$output\validation.log" -Encoding utf8
    throw
} finally { Remove-Item Env:GPUPARTICLES_LEGACY_OUTPUT_ROOT -ErrorAction SilentlyContinue }
exit 0
