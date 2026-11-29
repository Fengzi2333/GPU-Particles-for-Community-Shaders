param(
	[ValidatePattern('^[a-z0-9-]+$')][string]$Label = 'current'
)
$ErrorActionPreference = 'Stop'
$directory = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $directory '..\..')).Path
$shaderRoot = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders'
$commonRoot = Join-Path $root 'CommunityShaders\package\Shaders'
. "$directory\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $directory "build\emission-freelist-$Label")
New-Item -ItemType Directory -Path $build -Force | Out-Null

$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
foreach ($stage in @('EmitCS', 'SimulateCS')) {
	& $fxc /nologo /T cs_5_0 /E main /I $shaderRoot /I $commonRoot /Fo "$build\$stage.bin" "$shaderRoot\GPUParticles\$stage.hlsl"
	if ($LASTEXITCODE -ne 0) { throw "$stage compile failed ($LASTEXITCODE)" }
}

$visualStudio = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $visualStudio 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $visualStudio -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
	& cl.exe /nologo /EHsc /std:c++latest /O2 /W4 /WX "$directory\emission_freelist_probe.cpp" /Fe:"$build\emission_freelist_probe.exe" /link d3d11.lib d3dcompiler.lib
	if ($LASTEXITCODE -ne 0) { throw "probe host compile failed ($LASTEXITCODE)" }
	$output = & "$build\emission_freelist_probe.exe" "$build\EmitCS.bin" "$build\SimulateCS.bin"
	$result = $LASTEXITCODE
	$output | Out-File -FilePath "$build\results.log" -Encoding utf8
	$output | Write-Output
} finally {
	Pop-Location
}
Write-Output "EMISSION_FREELIST_EXIT=$result"
exit $result
