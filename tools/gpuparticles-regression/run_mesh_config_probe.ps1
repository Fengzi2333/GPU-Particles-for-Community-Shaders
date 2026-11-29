param(
    [ValidatePattern('^[a-z0-9-]+$')][string]$Label = 'config01',
    [ValidateSet('None', 'BudgetOverflow')][string]$Mutant = 'None'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$out = Join-Path $root ('CommunityShaders\build\ALL\mesh-20261114\' + $Label)
if (Test-Path -LiteralPath $out) { throw "Refusing to replace evidence directory: $out" }
New-Item -ItemType Directory -Path $out | Out-Null
$encoding = New-Object System.Text.UTF8Encoding($false)
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$env:VSLANG = '1033'
$compiler = (Get-Command cl.exe).Source
function Invoke-Captured([string]$program, [string[]]$nativeArguments, [string]$prefix) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $program
    $info.Arguments = (($nativeArguments | ForEach-Object { '"' + $_ + '"' }) -join ' ')
    $info.WorkingDirectory = $out
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $info
    if (-not $process.Start()) { throw 'Native process failed to start' }
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    $exitCode = $process.ExitCode
    [IO.File]::WriteAllText((Join-Path $out ($prefix + '.stdout.log')), $stdout.Result, $encoding)
    [IO.File]::WriteAllText((Join-Path $out ($prefix + '.stderr.log')), $stderr.Result, $encoding)
    Write-Host $stdout.Result
    if ($stderr.Result) { Write-Host $stderr.Result }
    $process.Dispose()
    return $exitCode
}
$source = Join-Path $PSScriptRoot 'mesh_config_probe.cpp'
$features = Join-Path $root 'CommunityShaders\src\Features'
$exe = Join-Path $out 'mesh_config_probe.exe'
$compileIncludes = $features
if ($Mutant -ne 'None') {
    $compileIncludes = Join-Path $out 'mutant'
    New-Item -ItemType Directory -Path $compileIncludes | Out-Null
    $original = Join-Path $features 'GPUParticlesMeshConfig.h'
    $text = [IO.File]::ReadAllText($original)
    $needle = 'bytes > limit_ - resident_'
    if ($text.Split(@($needle), [StringSplitOptions]::None).Count -ne 2) { throw 'Mutation target not unique' }
    $mutated = $text.Replace($needle, 'false')
    [IO.File]::WriteAllText((Join-Path $compileIncludes 'GPUParticlesMeshConfig.h'), $mutated, $encoding)
    Copy-Item -LiteralPath (Join-Path $features 'GPUParticlesMeshGpu.h') -Destination (Join-Path $compileIncludes 'GPUParticlesMeshGpu.h')
}
$arguments = @('/nologo', '/std:c++latest', '/EHsc', '/W4', '/WX', '/permissive-', '/utf-8', ('/I' + $compileIncludes), ('/I' + $features), ('/Fo' + (Join-Path $out 'mesh_config_probe.obj')), ('/Fe' + $exe), $source)
$compileExit = Invoke-Captured $compiler $arguments 'compile'
if ($compileExit -ne 0) { throw "Mesh config compilation failed: $compileExit" }
$runExit = Invoke-Captured $exe @() 'run'
$record = [ordered]@{ compile_exit = $compileExit; run_exit = $runExit; mutant = $Mutant; source_sha256 = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash; inputs = @() }
foreach ($name in @('GPUParticlesMeshConfig.h', 'GPUParticlesMeshGpu.h', 'GPUParticlesMeshPaths.h', 'GPUParticlesCross.h', 'GPUParticlesMaterial.h')) {
    $path = Join-Path $features $name
    $record.inputs += [ordered]@{ path = $path; sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
}
[IO.File]::WriteAllText((Join-Path $out 'result.json'), ($record | ConvertTo-Json -Depth 8), $encoding)
if ($Mutant -ne 'None') {
    if ($runExit -ne 1) { throw "Compiled budget mutant was not rejected by original assertions: $runExit" }
    Write-Output 'MESH_CONFIG_COMPILED_MUTANT_REJECTED=1'
} else {
    if ($runExit -ne 0) { throw "Mesh config assertion failed: $runExit" }
    Write-Output ('MESH_CONFIG_EXIT=' + $runExit)
}
