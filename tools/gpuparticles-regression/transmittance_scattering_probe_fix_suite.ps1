$ErrorActionPreference='Stop';$dir=Split-Path -Parent $MyInvocation.MyCommand.Path;$cs=(Resolve-Path "$dir\..\..\CommunityShaders").Path;$e="$cs\build\ALL\l4-consumption"
. "$dir\legacy_regression_paths.ps1"
$e=Resolve-LegacyRegressionBuildDirectory $e
New-Item -ItemType Directory -Force $e | Out-Null
function Case($name,$runner,$parameters,$expected){
 $log="$e\task-2b-fix1-$name.log";$err="$log.stderr"
 $p=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$dir\$runner`" $parameters" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError $err
 $text=[IO.File]::ReadAllText($log)+[IO.File]::ReadAllText($err)
 if($expected){if($p.ExitCode -eq 0 -or $text -notmatch 'COMPILE_EXIT=0' -or !$text.Contains("FAIL: $expected") -or $text -match 'error [CX][0-9]+'){throw "Designated behavior RED missing $name"}}
 else{if($p.ExitCode -ne 0){throw "Fix GREEN failed $name; inspect $log"}}
 Write-Output "FIX1_CASE_$name=PASS exit=$($p.ExitCode) assertion=$expected"
}
foreach($case in @(@('publish','failed current integration must publish neutral RGBA'),@('retryFog','Fog failed getter must not recompile every frame'),@('retryEffects','Effects failed preparation must not recompile every frame'))){
 Case "red-$($case[0])" 'transmittance_scattering_probe_fix.ps1' "-Round0 -Mode $($case[0])" $case[1]
 Case "green-$($case[0])" 'transmittance_scattering_probe_fix.ps1' "-Mode $($case[0])" ''
}
Case 'negative-staleOutput' 'transmittance_scattering_probe_fix.ps1' '-Mode publish -Mutation staleOutput' 'failed current integration must publish neutral RGBA'
Case 'negative-repeatCompile' 'transmittance_scattering_probe_fix.ps1' '-Mode retryFog -Mutation repeatCompile' 'Fog failed getter must not recompile every frame'
Case 'negative-flatWeights' 'run_transmittance_scattering_probe.ps1' '-SkipRoots -Mutation flatWeights' 'nonzero positive/negative falloff spatial Q difference oracle'
Case 'negative-missingSlices' 'transmittance_scattering_probe_dispatch.ps1' '-Mutation missingSlices' 'actual CPU dispatch must cover every odd-z cell'
Case 'dispatch' 'transmittance_scattering_probe_dispatch.ps1' '' ''
# Regenerate and execute the unmutated publication fixture for frozen raw evidence.
Case 'green-publish' 'transmittance_scattering_probe_fix.ps1' '-Mode publish' ''
Write-Output 'TASK2B_FIX1_SUITE_EXIT=0 RED=3 GREEN=3 NEGATIVE=4 DISPATCH=PASS'
