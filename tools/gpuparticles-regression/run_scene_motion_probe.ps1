param([ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Run = (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
$out = Join-Path $cs "build\ALL\gp-reuse-motion\scene-motion-probe\$Run"
if (Test-Path -LiteralPath $out) { throw "Refusing to overwrite evidence: $out" }
$bin = Join-Path $out 'bin'
New-Item -ItemType Directory -Path $bin | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)

function Invoke-Native([string]$Program, [string[]]$Arguments, [string]$Name, [string]$Directory = $out) {
    $quoted = @($Arguments | ForEach-Object { '"' + $_ + '"' })
    [IO.File]::WriteAllText("$out\$Name.command.txt", "$Program $($quoted -join ' ')", $utf8)
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Program
    $info.Arguments = $quoted -join ' '
    $info.WorkingDirectory = $Directory
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    try {
        if (-not $process.Start()) { throw "Cannot start $Name" }
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $code = $process.ExitCode
        [IO.File]::WriteAllText("$out\$Name.stdout.log", $stdout.GetAwaiter().GetResult(), $utf8)
        [IO.File]::WriteAllText("$out\$Name.stderr.log", $stderr.GetAwaiter().GetResult(), $utf8)
    } finally { $process.Dispose() }
    [IO.File]::WriteAllText("$out\$Name.exit.txt", [string]$code, $utf8)
    Write-Host "$Name EXIT=$code"
    return $code
}

$featureShaders = Join-Path $cs 'features\GPUParticles\Shaders'
$coreShaders = Join-Path $cs 'package\Shaders'
$features = Join-Path $cs 'src\Features'
$fixture = Join-Path $PSScriptRoot 'scene_motion_probe.hlsl'
$hostSource = Join-Path $PSScriptRoot 'scene_motion_probe.cpp'
$runnerExit = 1
try {
    $inputs = @($fixture, $hostSource, $PSCommandPath, "$featureShaders\GPUParticles\ParticleMotion.hlsli",
        "$coreShaders\Common\MotionBlur.hlsli", "$coreShaders\Common\FrameBuffer.hlsli", "$features\GPUParticlesSceneMotion.h")
    $sourceHashes = Get-FileHash -LiteralPath $inputs -Algorithm SHA256
    $sourceHashes | Select-Object Path, Hash | Export-Csv "$out\source_sha256.csv" -NoTypeInformation -Encoding UTF8

    $fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
    # Match the game's default strictness and optimization; retain diagnostics in the per-stage logs.
    foreach ($stage in @(@('Vertex', 'vs_5_0', 'fixture-vs'), @('Pixel', 'ps_5_0', 'fixture-motion-ps'), @('ColorOnly', 'ps_5_0', 'fixture-color-ps'))) {
        $entry, $profile, $name = $stage
        $runnerExit = Invoke-Native $fxc @('/nologo', '/Ges', '/O3', '/T', $profile, '/E', $entry, '/I', $featureShaders, '/I', $coreShaders,
            '/Fo', "$bin\$name.bin", '/Fc', "$out\$name.asm.txt", $fixture) "$name-compile"
        if ($runnerExit -ne 0) { throw "FXC failed: $entry" }
        $runnerExit = 1
    }

    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $runnerExit = Invoke-Native (Get-Command cl.exe).Source @('/nologo', '/std:c++latest', '/EHsc', '/W4', '/O2', '/fp:precise', '/MT',
        "/I$features", "/Fo$out\scene_motion_probe.obj", "/Fe$bin\scene_motion_probe.exe", $hostSource, '/link', 'd3d11.lib') 'host-compile'
    if ($runnerExit -ne 0) { throw 'Host compilation failed' }
    $runnerExit = 1

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = Join-Path $out 'scene_motion_probe.zip'
    $unpacked = Join-Path $out 'unpacked'
    [IO.Compression.ZipFile]::CreateFromDirectory($bin, $archive)
    [IO.Compression.ZipFile]::ExtractToDirectory($archive, $unpacked)
    $probeExit = Invoke-Native "$unpacked\scene_motion_probe.exe" @($unpacked, $out) 'warp' $unpacked
    $runnerExit = $probeExit
    foreach ($inputHash in $sourceHashes) {
        if ((Get-FileHash -LiteralPath $inputHash.Path -Algorithm SHA256).Hash -ne $inputHash.Hash) {
            $runnerExit = 1
            Write-Warning "Source changed during run: $($inputHash.Path)"
        }
    }
    Get-FileHash -Algorithm SHA256 -LiteralPath $archive | Select-Object Path, Hash | Export-Csv "$out\archive_sha256.csv" -NoTypeInformation -Encoding UTF8
} catch {
    if ($runnerExit -eq 0) { $runnerExit = 1 }
    [IO.File]::WriteAllText("$out\runner-error.txt", $_.ToString(), $utf8)
    Write-Warning $_.ToString()
} finally {
    [IO.File]::WriteAllText("$out\runner.exit.txt", [string]$runnerExit, $utf8)
    Write-Host "SCENE_MOTION_PROBE_EXIT=$runnerExit EVIDENCE=$out"
}
exit $runnerExit
