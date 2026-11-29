param(
    [Alias('Evidence')]
    [ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')]
    [string]$Label = 'files-run01'
)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\files01'
$build = Join-Path $evidenceRoot $Label
if (Test-Path -LiteralPath $build) { throw "Evidence run already exists; choose a new -Label: $build" }
# No -Force: concurrent attempts must fail rather than reuse another run's evidence.
New-Item -ItemType Directory -Path $build -ErrorAction Stop | Out-Null
Write-Host "EVIDENCE=$build"
$utf8 = New-Object Text.UTF8Encoding($false)
$sources = @(
    (Join-Path $dir 'mesh_files_probe.cpp'),
    $MyInvocation.MyCommand.Path,
    (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshFiles.h'),
    (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshAsset.h'),
    (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshObj.h'),
    (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshPaths.h')
)
function Snapshot-Sources([string]$Name) {
    $text = (($sources | ForEach-Object {
        $hash = Get-FileHash -Algorithm SHA256 -LiteralPath $_
        "$($hash.Hash)  $($hash.Path)"
    }) -join "`n") + "`n"
    [IO.File]::WriteAllText((Join-Path $build "$Name.sha256.txt"), $text, $utf8)
    return $text
}
function Invoke-Native([string]$Program, [string[]]$Arguments, [string]$Prefix) {
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Program
    $info.Arguments = (($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' ')
    $info.WorkingDirectory = $build
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = New-Object Diagnostics.Process
    $process.StartInfo = $info
    $started = [DateTime]::UtcNow
    [void]$process.Start()
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.stdout.txt"), $stdout.Result, $utf8)
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.stderr.txt"), $stderr.Result, $utf8)
    $metadata = [ordered]@{ program = $Program; arguments = $Arguments; workingDirectory = $build; startedUtc = $started.ToString('o'); completedUtc = [DateTime]::UtcNow.ToString('o'); processId = $process.Id; exitCode = $process.ExitCode }
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.process.json"), ($metadata | ConvertTo-Json -Depth 5), $utf8)
    return $process.ExitCode
}
$exitCode = 2
$compileExit = $null
$probeExit = $null
$before = $null
$unchanged = $false
try {
    $before = Snapshot-Sources 'sources-before'
    $content = Join-Path $build 'content'
    $outside = Join-Path $build 'content-sibling'
    New-Item -ItemType Directory -Path (Join-Path $content 'nested\textures') -ErrorAction Stop | Out-Null
    New-Item -ItemType Directory -Path $outside -ErrorAction Stop | Out-Null
    # These are real NTFS junctions, confined to this fresh evidence directory.
    # Any privilege/filesystem failure ends the run and is retained; no fallback or cleanup.
    New-Item -ItemType Junction -Path (Join-Path $content 'escape') -Target $outside -ErrorAction Stop | Out-Null
    New-Item -ItemType Junction -Path (Join-Path $content 'inside') -Target (Join-Path $content 'nested') -ErrorAction Stop | Out-Null
    $junctions = @((Get-Item -LiteralPath (Join-Path $content 'escape')), (Get-Item -LiteralPath (Join-Path $content 'inside'))) | Select-Object FullName, LinkType, Target, Attributes
    [IO.File]::WriteAllText((Join-Path $build 'junction-fixtures.json'), ($junctions | ConvertTo-Json -Depth 5), $utf8)
    $vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $env:VSLANG = '1033'
    $exe = Join-Path $build 'mesh_files_probe.exe'
    $compileExit = Invoke-Native (Get-Command cl.exe).Source @('/nologo', '/EHsc', '/std:c++latest', '/permissive-', '/W4', '/WX', '/DNOMINMAX', '/O2', (Join-Path $dir 'mesh_files_probe.cpp'), "/Fe:$exe", "/Fo:$build\mesh_files_probe.obj", "/Fd:$build\mesh_files_probe.pdb") 'compile'
    if ($compileExit -ne 0) { $exitCode = $compileExit }
    else {
        $probeExit = Invoke-Native $exe @($build) 'probe'
        $exitCode = $probeExit
    }
} catch {
    [IO.File]::WriteAllText((Join-Path $build 'runner.stderr.txt'), ($_ | Out-String), $utf8)
    Write-Host "RUNNER_FAILURE=$($_.Exception.Message)"
    $exitCode = 2
} finally {
    try {
        $after = Snapshot-Sources 'sources-after'
        $unchanged = $null -ne $before -and $before -ceq $after
        if (-not $unchanged) { $exitCode = 3; Write-Host 'SOURCE_DRIFT=1' }
    } catch {
        [IO.File]::WriteAllText((Join-Path $build 'source-snapshot.stderr.txt'), ($_ | Out-String), $utf8)
        $exitCode = 3
    }
    $result = "COMPILE_EXIT=$compileExit`nPROBE_EXIT=$probeExit`nSOURCE_UNCHANGED=$unchanged`nRUN_EXIT=$exitCode`nFIXTURES_RETAINED=True`n"
    [IO.File]::WriteAllText((Join-Path $build 'run-exit.txt'), $result, $utf8)
    Write-Host $result
}
exit $exitCode
