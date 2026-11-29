$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$cs=(Resolve-Path "$dir\..\..\CommunityShaders").Path
. "$dir\legacy_regression_paths.ps1"
$evidence=Resolve-LegacyRegressionBuildDirectory "$cs\build\ALL\l4-consumption"
$cases=@(
 @('squareT','actual solar T1/.5/.25 exactly once'),
 @('wrongOffset','actual solar T1/.5/.25 exactly once'),
 @('iblLeak','environment/emissive unchanged'),
 @('subtractD','actual solar T1/.5/.25 exactly once'),
 @('endpoint','analytic half-path Q integral oracle, not endpoint'),
 @('neverClear','Off On clears first frame'),
 @('alwaysClear','never enabled preserves original baseline')
)
. "$dir\legacy_regression_scattering_paths.ps1"
$legacyBuild=[IO.Path]::GetFullPath("$cs\build\ALL\l4-consumption\task-2b-tests")
$cpuFixture=Join-Path (Resolve-LegacyScatteringBuildDirectory $legacyBuild) 'task-2b-cpu-under-test.h'
$originalFixture=[IO.File]::ReadAllBytes($cpuFixture)
try { foreach($case in $cases){
 $mode=$case[0];$log="$evidence\task-2b-negative-$mode.log";$stderr="$log.stderr"
 $cpu=$mode -in @('neverClear','alwaysClear')
 $runner=if($cpu){"$dir\transmittance_scattering_probe_cpu.ps1"}else{"$dir\run_transmittance_scattering_probe.ps1"}
 $extra=if($cpu){'-ReuseBase'}else{'-SkipRoots'}
 $process=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$runner`" $extra -Mutation $mode" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError $stderr
 $text=[IO.File]::ReadAllText($log)+[IO.File]::ReadAllText($stderr)
 $marker=if($cpu){'CPU_COMPILE_EXIT=0'}else{'COMPILE_EXIT=0'}
 if($process.ExitCode -eq 0 -or !$text.Contains($marker) -or !$text.Contains("FAIL: $($case[1])") -or $text -match 'error [CX][0-9]+') {throw "Mutation $mode failed to compile then hit designated assertion; inspect $log"}
 Write-Output "SCATTERING_NEGATIVE_$mode=PASS compiled, designated behavior rejected: $($case[1])"
}
} finally { [IO.File]::WriteAllBytes($cpuFixture,$originalFixture) }
if((Get-FileHash $cpuFixture -Algorithm SHA256).Hash -ne ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($originalFixture)).Replace('-',''))){throw 'CPU fixture raw restore mismatch'}
Write-Output 'TRANSMITTANCE_SCATTERING_NEGATIVE_EXIT=0 COUNT=7 GENERATED_FIXTURE_RAW_RESTORED=1'
