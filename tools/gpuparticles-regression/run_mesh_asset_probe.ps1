param(
    [ValidateSet('red','green')][string]$Phase = 'green',
    [Alias('Evidence')]
    [ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')]
    [string]$Label = 'asset-run01'
)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\asset01'
$build = Join-Path $evidenceRoot $Label
if (Test-Path -LiteralPath $build) { throw "Evidence run already exists; choose a new -Label: $build" }
# No -Force: a concurrent attempt with the same label must also fail, never reuse it.
New-Item -ItemType Directory -Path $build -ErrorAction Stop | Out-Null
Write-Host "EVIDENCE=$build"
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$sources = @((Join-Path $dir 'mesh_asset_probe.cpp'), (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshAsset.h'), (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshObj.h'), (Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshPaths.h'), $MyInvocation.MyCommand.Path)
$hashes = $sources | ForEach-Object { Get-FileHash -Algorithm SHA256 -LiteralPath $_ } | Format-Table -AutoSize | Out-String -Width 500
[IO.File]::WriteAllText((Join-Path $build "$Phase-source-sha256.txt"), $hashes, (New-Object Text.UTF8Encoding($false)))
$env:VSLANG = '1033'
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
    [void]$process.Start()
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.stdout.txt"), $stdout.Result, (New-Object Text.UTF8Encoding($false)))
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.stderr.txt"), $stderr.Result, (New-Object Text.UTF8Encoding($false)))
    return $process.ExitCode
}
Push-Location $build
try {
    $exe = Join-Path $build "mesh_asset_$Phase.exe"
    $compileExit = Invoke-Native (Get-Command cl.exe).Source @('/nologo', '/EHsc', '/std:c++latest', '/permissive-', '/W4', '/WX', '/O2', (Join-Path $dir 'mesh_asset_probe.cpp'), "/Fe:$exe", "/Fo:$build\mesh_asset_$Phase.obj") "$Phase-compile"
    if ($compileExit -ne 0) { Write-Host "COMPILE_EXIT=$compileExit"; exit $compileExit }
    if ($Phase -eq 'red') { $probeExit = Invoke-Native $exe @('authored') $Phase }
    else { $probeExit = Invoke-Native $exe @() $Phase }
    [IO.File]::WriteAllText((Join-Path $build "$Phase-exit.txt"), "COMPILE_EXIT=$compileExit`nPROBE_EXIT=$probeExit`n", (New-Object Text.UTF8Encoding($false)))
    Write-Host "COMPILE_EXIT=$compileExit PROBE_EXIT=$probeExit"
    exit $probeExit
} finally { Pop-Location }
