$ErrorActionPreference = 'Stop'
$workspace = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$features = Join-Path $workspace 'CommunityShaders\src\Features'
$priorEvidence = Join-Path $workspace 'CommunityShaders\build\ALL\gp-reuse-native'
$runId = 'run-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssfffZ') + "-$PID"
$evidence = Join-Path (Join-Path $priorEvidence 'merged-receipts') $runId
if (Test-Path -LiteralPath $evidence) { throw "Refusing to overwrite evidence: $evidence" }
New-Item -ItemType Directory -Path $evidence | Out-Null

$env:TMP = $evidence
$env:TEMP = $evidence
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'
$compiler = (Get-Command cl.exe).Source

$probe = Join-Path $PSScriptRoot 'native_input_receipt_probe.cpp'
$legacy = Join-Path $priorEvidence 'NativeInputsRegression.cpp'
$sources = @([pscustomobject]@{ Name = 'receipt'; Path = $probe; Expected = 45; Marker = 'native_input_receipt_probe' })
$hasLegacy = Test-Path -LiteralPath $legacy -PathType Leaf
if ($hasLegacy) {
    $sources += [pscustomobject]@{ Name = 'legacy'; Path = $legacy; Expected = 238; Marker = 'native_inputs_regression' }
}
$tracked = @($PSCommandPath) + @($sources | ForEach-Object { $_.Path }) + @(
    (Join-Path $features 'GPUParticlesNativeInputsCore.h'),
    (Join-Path $features 'GPUParticlesContactPipeline.h'),
    (Join-Path $features 'GPUParticlesContactCore.h'))
$before = @(Get-FileHash -Algorithm SHA256 -LiteralPath $tracked | Select-Object Path, Hash)

$results = foreach ($test in $sources) {
    foreach ($fp in @('strict', 'fast')) {
        $name = "$($test.Name).$fp"
        $compileArgs = @('/nologo', '/std:c++latest', '/Zc:__cplusplus', '/Zc:preprocessor', '/permissive-',
            '/EHsc', '/W4', '/WX', '/O2', '/utf-8', "/fp:$fp", "/I`"$features`"", "/Fo$name.obj", "/Fe$name.exe", "`"$($test.Path)`"")
        $build = Start-Process -FilePath $compiler -WorkingDirectory $evidence -ArgumentList $compileArgs -NoNewWindow -Wait -PassThru `
            -RedirectStandardOutput (Join-Path $evidence "$name.compile.log") -RedirectStandardError (Join-Path $evidence "$name.compile.stderr.log")
        $runExit = $null
        $checks = $null
        $failures = $null
        if ($build.ExitCode -eq 0) {
            $stdout = Join-Path $evidence "$name.run.log"
            $run = Start-Process -FilePath (Join-Path $evidence "$name.exe") -WorkingDirectory $evidence -NoNewWindow -Wait -PassThru `
                -RedirectStandardOutput $stdout -RedirectStandardError (Join-Path $evidence "$name.run.stderr.log")
            $runExit = $run.ExitCode
            $summary = [IO.File]::ReadAllText($stdout, [Text.Encoding]::UTF8)
            $match = [regex]::Match($summary, ('(?m)^' + $test.Marker + ' checks=(\d+) failed=(\d+)\r?$'))
            if ($match.Success) {
                $checks = [int]$match.Groups[1].Value
                $failures = [int]$match.Groups[2].Value
            }
        }
        [pscustomobject]@{
            case = $name; source = $test.Path; compileExit = $build.ExitCode; runExit = $runExit
            checks = $checks; failures = $failures; expectedChecks = $test.Expected
            passed = ($build.ExitCode -eq 0 -and $runExit -eq 0 -and $checks -eq $test.Expected -and $failures -eq 0)
        }
    }
}

$after = @(Get-FileHash -Algorithm SHA256 -LiteralPath $tracked | Select-Object Path, Hash)
$stable = @(Compare-Object -ReferenceObject $before -DifferenceObject $after -Property Path, Hash).Count -eq 0
$allPassed = $stable -and @($results | Where-Object { -not $_.passed }).Count -eq 0
$exitCode = if ($allPassed) { 0 } else { 1 }
$receipt = [pscustomobject]@{
    scope = 'CPU only; production core headers; no engine, game or shaders run'
    compiler = $compiler; evidence = $evidence; legacyFixturePresent = $hasLegacy
    inputHashesStable = $stable; exitCode = $exitCode; inputs = $before; results = @($results)
}
if (-not $stable) { $receipt | Add-Member -NotePropertyName inputsAfter -NotePropertyValue $after }
$receiptPath = Join-Path $evidence 'receipt.json'
[IO.File]::WriteAllText($receiptPath, ($receipt | ConvertTo-Json -Depth 5), [Text.UTF8Encoding]::new($false))
foreach ($row in $results) {
    Write-Output ('{0}: compile_exit={1} run_exit={2} checks={3} failed={4}' -f $row.case, $row.compileExit, $row.runExit, $row.checks, $row.failures)
}
Write-Output "receipt=$receiptPath input_hashes_stable=$stable exit=$exitCode"
exit $exitCode
