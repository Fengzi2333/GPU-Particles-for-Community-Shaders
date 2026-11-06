$ErrorActionPreference='Stop'
$dir=$PSScriptRoot
$build=(Resolve-Path "$dir\..\..\CommunityShaders\build\ALL\l4-consumption").Path
foreach($mode in @('wrongOffset','duplicateT','ambientLeak','grassMissing','vsmGate','nativeGate','pathEndpoint','waterSunEndpoint')){
 $log="$build\task-2a-negative-$mode.log"
 $p=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$dir\run_transmittance_surface_probe.ps1`" -Mutation $mode" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.stderr"
 $text=[IO.File]::ReadAllText($log)
 $expected=switch($mode){
  'nativeGate' {'valid T1 is exactly native baseline'}
  'pathEndpoint' {'actual complete spatial consumer samples every path position exactly once'}
  'waterSunEndpoint' {'water sun samples actual surface, not last path endpoint'}
  default {'actual root directional T1/.5/.25 and ambient invariance'}
 }
 if($p.ExitCode -eq 0 -or $text -notmatch 'COMPILE_EXIT=0' -or $text -match 'COMPILE_EXIT=[1-9]' -or $text -notmatch 'EXECUTION_EXIT=1' -or $text -notmatch [regex]::Escape("FAIL: $expected")){throw "Mutation $mode did not compile then fail its designated behavior. See $log"}
 Write-Output "BEHAVIOR_NEGATIVE=$mode COMPILE=0 EXECUTION=1 ASSERTION=$expected CAUGHT=PASS"
}
Write-Output 'SURFACE_NEGATIVE_CONTROLS=8 PASS'
