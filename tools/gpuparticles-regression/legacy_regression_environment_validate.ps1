# Called by entry-validation; only generated children/artifacts live in its fresh evidence directory.
function Test-LegacyRegressionEnvironment([string]$EvidenceDirectory) {
    $scope = Join-Path $EvidenceDirectory 'environment-scope'
    New-Item -ItemType Directory -Path $scope | Out-Null
    $temporary = Join-Path $scope 'work-temp'
    $names = @('TMP','TEMP','TMPDIR','PYTHONDONTWRITEBYTECODE','GPUPARTICLES_LEGACY_OUTPUT_ROOT')
    $original = @{}
    foreach ($name in $names) { $original[$name] = [Environment]::GetEnvironmentVariable($name,'Process') }
    $encoding = New-Object Text.UTF8Encoding($false)
    [IO.File]::WriteAllText("$scope\environment-grandchild.py",@'
import json, os, pathlib, sys, tempfile
expected = sys.argv[1]
for name in ('TMP', 'TEMP', 'TMPDIR'):
    assert os.environ[name] == expected, name
assert os.environ['PYTHONDONTWRITEBYTECODE'] == '1'
assert sys.dont_write_bytecode
assert tempfile.gettempdir() == expected
with tempfile.NamedTemporaryFile(delete=False) as stream:
    created = stream.name
assert pathlib.Path(created).parent == pathlib.Path(expected)
print('PYTHON_ENVIRONMENT=PASS ' + json.dumps({'temp': created, 'pid': os.getpid()}))
'@,$encoding)
    [IO.File]::WriteAllText("$scope\environment-child.ps1",@'
param([string]$Expected,[string]$Native,[int]$ExitCode=0)
$ErrorActionPreference='Stop'
foreach($name in @('TMP','TEMP','TMPDIR')) {
    if([Environment]::GetEnvironmentVariable($name,'Process') -ne $Expected){throw "Child environment mismatch: $name"}
}
if($env:PYTHONDONTWRITEBYTECODE -ne '1'){throw 'Child bytecode environment mismatch'}
if($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT -ne $PSScriptRoot){throw 'Child root mismatch'}
& $Native $Expected
if($LASTEXITCODE -ne 0){throw "Native environment failed: $LASTEXITCODE"}
& python.exe -B "$PSScriptRoot\environment-grandchild.py" $Expected
if($LASTEXITCODE -ne 0){throw "Python environment failed: $LASTEXITCODE"}
Write-Output 'CHILD_ENVIRONMENT=PASS'
exit $ExitCode
'@,$encoding)
    try {
        $vs='C:\Program Files\Microsoft Visual Studio\18\Community'
        Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
        Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
        $compile = Invoke-LegacyRegressionEnvironment $scope {
            foreach ($name in @('TMP','TEMP','TMPDIR')) { Require ([Environment]::GetEnvironmentVariable($name,'Process') -eq $temporary) "Compiler temp mismatch: $name" }
            Require ($env:PYTHONDONTWRITEBYTECODE -eq '1') 'Compiler bytecode environment mismatch'
            $messages=@(& cl.exe /nologo /EHsc /std:c++20 /W4 /WX "$PSScriptRoot\legacy_regression_environment_probe.cpp" "/Fo:$scope\environment-native.obj" "/Fe:$scope\environment-native.exe" 2>&1)
            [PSCustomObject]@{Output=$messages;Exit=$LASTEXITCODE}
        }
        $compile.Output | ForEach-Object {$_.ToString()} | Out-File "$scope\native-compile.log" -Encoding utf8
        $compile.Exit | Out-File "$scope\native-compile.exit.txt" -Encoding utf8
        Require ($compile.Exit -eq 0) 'Native environment fixture did not compile'
        $child = "$scope\environment-child.ps1"
        $arguments = @('-Expected',$temporary,'-Native',"$scope\environment-native.exe")
        # Test absent and populated caller variables; children always receive the same isolated set.
        foreach ($state in @('absent','populated')) {
            $expected = @{}
            foreach ($name in $names) {
                $expected[$name] = if($state -eq 'absent'){$null}else{Join-Path $scope ("caller-$name")}
                [Environment]::SetEnvironmentVariable($name,$expected[$name],'Process')
            }
            $result = Invoke-LegacyRegressionChildProcess $child $arguments $scope
            $result.Output | ForEach-Object {$_.ToString()} | Out-File "$scope\$state-child.log" -Encoding utf8
            $result.Exit | Out-File "$scope\$state-child.exit.txt" -Encoding utf8
            Require ($result.Exit -eq 0) "Environment child failed: $state"
            foreach ($marker in @('CHILD_ENVIRONMENT=PASS','NATIVE_ENVIRONMENT_CHECKS=6 EXIT=0','PYTHON_ENVIRONMENT=PASS')) {
                Require (($result.Output -join "`n").Contains($marker)) "Missing $state grandchild observation: $marker"
            }
            foreach ($name in $names) { Require ([Environment]::GetEnvironmentVariable($name,'Process') -ceq $expected[$name]) "Environment not restored after child: $state/$name" }
            $caught=$false
            try {
                Invoke-LegacyRegressionEnvironment $scope {
                    $failure=Invoke-LegacyRegressionChildProcess $child ($arguments+@('-ExitCode','23')) $scope
                    $failure.Output | ForEach-Object {$_.ToString()} | Out-File "$scope\$state-failing-child.log" -Encoding utf8
                    $failure.Exit | Out-File "$scope\$state-failing-child.exit.txt" -Encoding utf8
                    Require ($failure.Exit -eq 23) 'Real failing child exit code was not preserved'
                    throw 'EXPECTED_ENVIRONMENT_EXCEPTION_AFTER_CHILD'
                }
            } catch {
                if(!$_.ToString().Contains('EXPECTED_ENVIRONMENT_EXCEPTION_AFTER_CHILD')){throw}
                $caught=$true
            }
            Require $caught "Exception negative control did not execute: $state"
            foreach ($name in $names) { Require ([Environment]::GetEnvironmentVariable($name,'Process') -ceq $expected[$name]) "Environment not restored after exception: $state/$name" }
        }
    } finally {
        foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name,$original[$name],'Process') }
    }
}
