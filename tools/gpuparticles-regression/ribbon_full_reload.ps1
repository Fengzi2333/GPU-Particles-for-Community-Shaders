$ErrorActionPreference='Stop'
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
python -B (Join-Path $PSScriptRoot 'ribbon_full_reload.py')
if($LASTEXITCODE -ne 0){throw 'Ribbon full-reload boundary failed; inspect report.json and first-failed-phase.txt'}
