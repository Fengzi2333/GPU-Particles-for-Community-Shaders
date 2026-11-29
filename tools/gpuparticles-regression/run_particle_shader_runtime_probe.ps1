param([switch]$Baseline, [ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Label = 'current')
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\shader-runtime-regression')
$workspace = if ($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) {
    # The real runtime handler uses Win32/CRT file APIs: keep its mirrored CWD short.
    $short = Assert-LegacyRegressionDirectory (Join-Path $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT 'w') $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT
    if (Test-Path -LiteralPath $short) { throw 'Runtime mirror already exists; choose a fresh isolated run' }
    $short
} else { Join-Path $build ("workspace-$Label-" + [Guid]::NewGuid().ToString('N')) }
$mirror = Join-Path $workspace 'Data\Shaders'
$source = Join-Path $cs 'features\GPUParticles\Shaders\GPUParticles'
# Runtime include resolution needs a single Data/Shaders tree. Build the
# fixture mirror from current sources instead of requiring a fresh AIO package.
$includeRoots = @('package\Shaders')
$includeRoots += foreach ($feature in @('IBL','Skylighting','Volumetric Shadows','Exponential Height Fog','Light Limit Fix','Inverse Square Lighting','Dynamic Cubemaps','Screen-Space Shadows','Terrain Shadows','Cloud Shadows','GPUParticles')) {
    "features\$feature\Shaders"
}
New-Item -ItemType Directory -Path $build,$mirror -Force | Out-Null
foreach ($includeRoot in $includeRoots) {
    Copy-Item -Path (Join-Path $cs "$includeRoot\*") -Destination $mirror -Recurse -Force
}
$utf8 = New-Object Text.UTF8Encoding($false)
$d3d = [IO.File]::ReadAllText((Join-Path $cs 'src\Utils\D3D.cpp'))
$match = [regex]::Match($d3d, '(?ms)^\s*struct CustomInclude : public ID3DInclude\s*\{.*?^\s*\};')
if (-not $match.Success) { throw 'Cannot extract actual CustomInclude struct' }
$header = Join-Path $build 'custom_include_under_test.h'
[IO.File]::WriteAllText($header, $match.Value, $utf8)
$manifest = @()
foreach ($file in Get-ChildItem $source -File) {
    $copied = Join-Path $mirror "GPUParticles\$($file.Name)"
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
    if ($hash -ne (Get-FileHash -LiteralPath $copied -Algorithm SHA256).Hash) { throw "Mirror mismatch: $($file.Name)" }
    $manifest += "$hash  $($file.Name)"
}
[IO.File]::WriteAllLines((Join-Path $build "$Label-shader-sha256.txt"), $manifest, $utf8)
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    $compileLog = Join-Path $build "$Label-host-build.log"
    & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$build" "$dir\particle_shader_runtime_probe.cpp" /Fe:particle_shader_runtime_probe.exe /link d3dcompiler.lib 2>&1 | Tee-Object -FilePath $compileLog
    if ($LASTEXITCODE -ne 0) { throw "Runtime probe host compilation failed: $compileLog" }
    Set-Location $workspace
    $exe = Join-Path $build 'particle_shader_runtime_probe.exe'
    $mode = if ($Baseline) { 'baseline' } else { 'all' }
    & $exe $mode 2>&1 | Tee-Object -FilePath (Join-Path $build "$Label-runtime.log")
    $result = $LASTEXITCODE
    # Verify that compilation did not mutate either source or its mirror.
    foreach ($entry in $manifest) {
        $hash, $name = $entry -split '  ', 2
        foreach ($path in @((Join-Path $source $name), (Join-Path $mirror "GPUParticles\$name"))) {
            if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $hash) { throw "Shader changed during runtime probe: $path" }
        }
    }
    Write-Host "RUNTIME_SHADER_SOURCE_MIRROR_HASHES=PASS ($($manifest.Count) files)"
    Write-Host "RUNTIME_SHADER_PROBE_EXIT=$result"
    exit $result
} finally { Pop-Location }
