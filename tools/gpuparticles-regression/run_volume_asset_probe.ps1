param([string]$AssetPath = '')
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $dir '..\..')
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $root 'CommunityShaders\build\ALL\volume-static\probe')
New-Item -ItemType Directory -Force -Path $build | Out-Null
$mamba = Join-Path $root 'CommunityShaders\build\ALL\vdb-inspection\micromamba.exe'
$environment = Join-Path $root 'CommunityShaders\build\ALL\vdb-inspection\env'
$savedTemp = @{}
foreach ($name in @('TMP','TEMP','TMPDIR','PYTHONDONTWRITEBYTECODE')) { $savedTemp[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
try {
    if ($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) {
        $temporary = Assert-LegacyRegressionDirectory (Join-Path $build 'work-temp') $build
        New-Item -ItemType Directory -Path $temporary -Force | Out-Null
        $env:TMP=$temporary; $env:TEMP=$temporary; $env:TMPDIR=$temporary; $env:PYTHONDONTWRITEBYTECODE='1'
    }
    & $mamba --no-rc run --prefix $environment python -m unittest discover -s (Join-Path $root 'tools\gpuparticles-volume') -v
    if ($LASTEXITCODE -ne 0) { throw "volume converter tests failed ($LASTEXITCODE)" }
    & $mamba --no-rc run --prefix $environment python (Join-Path $root 'tools\gpuparticles-volume\create_probe_fixture.py') $build
    if ($LASTEXITCODE -ne 0) { throw "converter fixture failed ($LASTEXITCODE)" }
# Keep the redirected environment through DevShell, cl.exe and the C++ executable.
$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    if ($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) {
        foreach ($name in @('TMP','TEMP','TMPDIR')) {
            if ([Environment]::GetEnvironmentVariable($name,'Process') -ne $temporary) { throw "Volume native temp mismatch: $name" }
        }
        if ($env:PYTHONDONTWRITEBYTECODE -ne '1') { throw 'Volume native bytecode environment mismatch' }
        Write-Output "VOLUME_ASSET_NATIVE_ENVIRONMENT=PASS TEMP=$temporary"
    }
    & cl.exe /nologo /EHsc /std:c++latest /W4 /WX /O2 "$dir\volume_asset_probe.cpp" /Fe:"$build\volume_asset_probe.exe"
    if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
    if ($AssetPath) { & "$build\volume_asset_probe.exe" "$build" "$AssetPath" }
    else { & "$build\volume_asset_probe.exe" "$build" }
    if ($LASTEXITCODE -ne 0) { throw "volume asset probe failed ($LASTEXITCODE)" }
} finally { Pop-Location }
} finally {
    foreach ($name in $savedTemp.Keys) { [Environment]::SetEnvironmentVariable($name, $savedTemp[$name], 'Process') }
}
