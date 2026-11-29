$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. "$PSScriptRoot\legacy_regression_paths.ps1"
$out = Resolve-LegacyRegressionBuildDirectory (Join-Path $root 'CommunityShaders\build\ALL\ribbon-reload-20261113')
[IO.Directory]::CreateDirectory($out) | Out-Null
$code = 1
try {
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $python = (Get-Command python.exe -ErrorAction Stop).Source
    $script = Join-Path $PSScriptRoot 'ribbon_reload_probe.py'
    $process = Start-Process -FilePath $python -ArgumentList @('-B',('"'+$script+'"')) -PassThru -NoNewWindow -RedirectStandardOutput (Join-Path $out 'runner.stdout.log') -RedirectStandardError (Join-Path $out 'runner.stderr.log')
    # Cache the native handle before WaitForExit: PS 5.1 can otherwise lose ExitCode.
    $nativeHandle = $process.Handle
    if (-not $process.WaitForExit(240000)) {
        & taskkill.exe /PID $process.Id /T /F | Out-Null
        $code = 124
        throw 'Whole probe hard timeout (240s); process tree terminated'
    }
    $process.WaitForExit()
    $nativeCode = $process.ExitCode
    if ($null -eq $nativeCode) { throw 'Missing runner exit code' }
    $code = [int]$nativeCode
} catch {
    [IO.File]::WriteAllText((Join-Path $out 'launcher.failure.log'),($_ | Out-String),(New-Object Text.UTF8Encoding $false))
} finally {
    [IO.File]::WriteAllText((Join-Path $out 'launcher.exit.json'),(@{exit=$code;timeout=($code -eq 124)} | ConvertTo-Json),(New-Object Text.UTF8Encoding $false))
}
Write-Output ('RIBBON_RELOAD_PROBE_EXIT='+$code)
exit $code
