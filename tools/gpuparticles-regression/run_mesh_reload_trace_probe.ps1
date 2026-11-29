param([Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\reload-trace01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite evidence'}
New-Item -ItemType Directory $out | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$paths=@((Join-Path $root 'CommunityShaders\src\Features\GPUParticlesReloadTrace.h'),"$PSScriptRoot\mesh_reload_trace_probe.cpp",$MyInvocation.MyCommand.Path)
$before=($paths|ForEach-Object{(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash})-join "`n"
Copy-Item -LiteralPath $paths -Destination $out
function Native([string]$Program,[string[]]$Arguments,[string]$Stem){
 $options=@{FilePath=$Program;WorkingDirectory=$out;NoNewWindow=$true;Wait=$true;PassThru=$true;RedirectStandardOutput="$out\$Stem.stdout.txt";RedirectStandardError="$out\$Stem.stderr.txt"}
 if($Arguments.Count){$options.ArgumentList=$Arguments}
 $p=Start-Process @options
 [IO.File]::WriteAllText("$out\$Stem.exit.txt",[string]$p.ExitCode,$utf8)
 Write-Host "$Stem EXIT=$($p.ExitCode)";return $p.ExitCode
}
$include=Join-Path $root 'CommunityShaders\build\ALL\vcpkg_installed\x64-windows-static-md-release\include'
$code=Native (Get-Command cl.exe).Source @('/nologo','/std:c++20','/EHsc','/O2','/W4','/WX','/DSPDLOG_FMT_EXTERNAL','/DFMT_HEADER_ONLY',('/I"'+$include+'"'),('"'+$PSScriptRoot+'\mesh_reload_trace_probe.cpp"'),('/Fe:"'+$out+'\mesh_reload_trace_probe.exe"')) 'compile'
if($code -ne 0){throw 'Real trace header native compile failed'}
$code=Native "$out\mesh_reload_trace_probe.exe" @() 'probe'
$after=($paths|ForEach-Object{(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash})-join "`n"
[IO.File]::WriteAllText("$out\source-identities.txt",$before+"`nUNCHANGED="+($before -eq $after),$utf8)
if($code -ne 0 -or $before -ne $after){throw 'Trace behavior failed or source changed'}
Write-Host 'MESH_RELOAD_TRACE=PASS'
