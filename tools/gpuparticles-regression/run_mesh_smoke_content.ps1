param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,47}\z')][string]$Run = ('content-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$example = Join-Path $root 'examples\mesh-smoke-test'
$build = Join-Path $root "CommunityShaders\build\ALL\mesh-smoke-test\$Run"
$include = Join-Path $root 'CommunityShaders\build\ALL\vcpkg_installed\x64-windows-static-md-release\include'
$utf8 = New-Object Text.UTF8Encoding($false)
if (Test-Path -LiteralPath $build) { throw "Refusing to overwrite an existing run: $build" }
for ($path = $build; $path; $path = Split-Path -Parent $path) {
    if ((Test-Path -LiteralPath $path) -and ((Get-Item -LiteralPath $path).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Reparse ancestor: $path" }
}
New-Item -ItemType Directory -Path $build -ErrorAction Stop | Out-Null
$files = @((Get-ChildItem -LiteralPath $example -File -Recurse).FullName)
$features = Join-Path $root 'CommunityShaders\src\Features'
$files += @((Get-ChildItem -LiteralPath $features -Filter 'GPUParticlesMesh*' -File).FullName)
$files += @((Join-Path $features 'GPUParticlesCross.h'), (Join-Path $features 'GPUParticlesMaterial.h'))
$files += @((Join-Path $PSScriptRoot 'mesh_smoke_content_probe.cpp'), $PSCommandPath)
$files += @((Join-Path $include 'ClibUtil\detail\SimpleIni.h'))
$featureIni = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\Features\GPUParticles.ini'
$files += $featureIni
function Snapshot([string]$name) {
    $text = (($files | Sort-Object -Unique | ForEach-Object { "$((Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash)  $_" }) -join "`n") + "`n"
    [IO.File]::WriteAllText((Join-Path $build "$name.sha256.txt"), $text, $utf8)
    return $text
}
function Invoke-Native([string]$executable, [string[]]$nativeArguments, [string]$stage, [int]$expectedExit = 0) {
    $quoted = ($nativeArguments | ForEach-Object { '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"' }) -join ' '
    [IO.File]::WriteAllText((Join-Path $build "$stage.command.txt"), ($executable + "`n" + ($nativeArguments -join "`n") + "`n"), $utf8)
    $launch = @{ FilePath = $executable; WorkingDirectory = $build; NoNewWindow = $true; PassThru = $true; RedirectStandardOutput = (Join-Path $build "$stage.stdout.log"); RedirectStandardError = (Join-Path $build "$stage.stderr.log") }
    if ($quoted) { $launch.ArgumentList = $quoted }
    # Wait only for this exact native process, not compiler telemetry descendants.
    $process = Start-Process @launch
    $nativeHandle = $process.Handle
    $process.WaitForExit()
    $code = $process.ExitCode
    if ($null -eq $code -or $nativeHandle -eq [IntPtr]::Zero) { throw "Missing native process status: $stage" }
    [IO.File]::AppendAllText((Join-Path $build 'native-exits.log'), "$stage=$code EXPECTED=$expectedExit`n", $utf8)
    Write-Output "$stage=$code EXPECTED=$expectedExit"
    if ($code -ne $expectedExit) { throw "$stage failed; see $build" }
}
$before = Snapshot 'sources-before'
try {
    if ([IO.File]::ReadAllText($featureIni) -notmatch '(?m)^Version\s*=\s*1-20-0\s*$') { throw 'This test targets GPUParticles 1-20-0' }
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $compiler = (Get-Command cl.exe).Source
    $probe = Join-Path $build 'mesh_smoke_content_probe.exe'
    Invoke-Native $compiler @('/nologo','/EHsc','/std:c++latest','/permissive-','/O2','/W4','/WX','/utf-8','/DNOMINMAX','/DGPUPARTICLES_MESH_LOADER_OFFLINE','/external:W0',('/external:I' + $include),(Join-Path $PSScriptRoot 'mesh_smoke_content_probe.cpp'),(Join-Path $features 'GPUParticlesMeshLoader.cpp'),('/Fe:' + $probe)) 'compile'
    Invoke-Native $probe @((Join-Path $example 'Data')) 'positive'
    Write-Output ([IO.File]::ReadAllText((Join-Path $build 'positive.stdout.log')))

    # Evidence-copy mutation only: reject an optional PBR preset silently using Unlit.
    $negative = Join-Path $build 'negative-data'
    Copy-Item -LiteralPath (Join-Path $example 'Data') -Destination $negative -Recurse
    $negativePreset = Join-Path $negative 'SKSE\Plugins\GPUParticles\Emitters\000_mesh_smoke_test.ini.pbr-example'
    $negativeText = [IO.File]::ReadAllText($negativePreset)
    if ($negativeText -notmatch '(?m)^Shading = PBR\s*$') { throw 'Missing exact PBR mutation anchor' }
    [IO.File]::WriteAllText($negativePreset, $negativeText.Replace('Shading = PBR', 'Shading = Unlit'), $utf8)
    Invoke-Native $probe @($negative) 'negative-pbr-is-unlit' 1
    if ([IO.File]::ReadAllText((Join-Path $build 'negative-pbr-is-unlit.stderr.log')) -notmatch 'preset body shading matches declared test') { throw 'Negative failed for the wrong reason' }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zipPath = Join-Path $build 'GPUParticles-Mesh-Smoke-Test.zip'
    [IO.Compression.ZipFile]::CreateFromDirectory((Join-Path $example 'Data'), $zipPath)
    $archive = [IO.Compression.ZipFile]::Open($zipPath, [IO.Compression.ZipArchiveMode]::Update)
    try { [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $example 'TESTCASE.zh-CN.txt'), 'TESTCASE.zh-CN.txt') | Out-Null }
    finally { $archive.Dispose() }
    $expected = @{}
    foreach ($file in Get-ChildItem -LiteralPath (Join-Path $example 'Data') -Recurse -File) {
        $relative = $file.FullName.Substring((Join-Path $example 'Data').Length + 1).Replace('\','/')
        $expected[$relative] = $file.FullName
    }
    $expected['TESTCASE.zh-CN.txt'] = Join-Path $example 'TESTCASE.zh-CN.txt'
    $rows = @()
    $archive = [IO.Compression.ZipFile]::OpenRead($zipPath)
    try {
        if ($archive.Entries.Count -ne $expected.Count) { throw 'Unexpected ZIP entry count' }
        $seen = @{}
        foreach ($entry in $archive.Entries) {
            $name = $entry.FullName.Replace('\','/')
            if (!$expected.ContainsKey($name) -or $seen.ContainsKey($name)) { throw "Unexpected/duplicate ZIP entry: $name" }
            $seen[$name] = $true
            $stream = $entry.Open()
            $sha = [Security.Cryptography.SHA256]::Create()
            try { $actual = ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-','') }
            finally { $stream.Dispose(); $sha.Dispose() }
            $source = Get-FileHash -Algorithm SHA256 -LiteralPath $expected[$name]
            if ($actual -ne $source.Hash) { throw "ZIP bytes differ from validated input: $name" }
            $rows += [ordered]@{ path = $name; bytes = $entry.Length; sha256 = $actual }
        }
    } finally { $archive.Dispose() }
    $activeIni = @($rows | Where-Object { $_.path -like 'SKSE/Plugins/GPUParticles/Emitters/*.ini' })
    if ($activeIni.Count -ne 1) { throw 'Exactly one auto-loaded test emitter required' }
} finally {
    $after = Snapshot 'sources-after'
    if ($before -cne $after) { throw 'Source drift during smoke-content validation; evidence rejected' }
}
$result = [ordered]@{
    passed = $true; sourceUnchanged = $true; featureVersion = '1-20-0'; nativeExits = @{ compile = 0; positive = 0; negativePbrIsUnlit = 1 }
    archive = $zipPath; archiveSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash; files = $rows
    scope = 'Actual SimpleIni, production Mesh parsers/material resolution and OBJ Loader; archive byte identity. No game/GPU/NIF/VR/performance proof. No deployment.'
}
[IO.File]::WriteAllText((Join-Path $build 'result.json'), (($result | ConvertTo-Json -Depth 8) + "`n"), $utf8)
Write-Output "MESH_SMOKE_CONTENT=PASS`nARCHIVE=$zipPath`nEVIDENCE=$build"
