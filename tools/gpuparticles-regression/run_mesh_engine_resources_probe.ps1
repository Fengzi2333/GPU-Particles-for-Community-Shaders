param(
    [ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')]
    [string]$Label = ('resources-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff'))
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-engine-resources'
$out = Join-Path $evidenceRoot $Label
$utf8 = New-Object Text.UTF8Encoding($false)

# Refuse both old runs and output redirection through junctions/symlinks.
if (Test-Path -LiteralPath $out) { throw "Refusing existing evidence run: $out" }
for ($ancestor = [IO.DirectoryInfo]$evidenceRoot; $ancestor; $ancestor = $ancestor.Parent) {
    if (Test-Path -LiteralPath $ancestor.FullName) {
        $item = Get-Item -LiteralPath $ancestor.FullName
        if (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Evidence ancestor is not an ordinary directory: $($ancestor.FullName)"
        }
    }
}
if (!(Test-Path -LiteralPath $evidenceRoot)) { New-Item -ItemType Directory -Path $evidenceRoot | Out-Null }
# No -Force: a racing run cannot silently reuse this directory.
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
New-Item -ItemType Directory -Path (Join-Path $out 'obj') | Out-Null
$sourceRoot = Join-Path $out 'sources'
New-Item -ItemType Directory -Path $sourceRoot | Out-Null

$sourcePaths = @(
    'CommunityShaders\src\Features\GPUParticlesMeshResources.h',
    'CommunityShaders\src\Features\GPUParticlesMeshLoader.h',
    'CommunityShaders\src\Features\GPUParticlesMeshLoader.cpp',
    'CommunityShaders\src\Features\GPUParticlesMeshFiles.h',
    'CommunityShaders\src\Features\GPUParticlesMeshObj.h',
    'CommunityShaders\src\Features\GPUParticlesMeshAsset.h',
    'CommunityShaders\src\Features\GPUParticlesMeshPaths.h',
    'CommunityShaders\src\Features\GPUParticlesMeshConfig.h',
    'CommunityShaders\src\Features\GPUParticlesCross.h',
    'CommunityShaders\src\Features\GPUParticlesMaterial.h',
    'tools\gpuparticles-regression\mesh_engine_resources_probe.cpp',
    'tools\gpuparticles-regression\run_mesh_engine_resources_probe.ps1'
)
function Source-Snapshot([string]$Base) {
    return (($sourcePaths | ForEach-Object {
        $hash = Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Base $_)
        "$($hash.Hash)  $_"
    }) -join "`n") + "`n"
}
function Invoke-Native([string]$Executable, [string[]]$NativeArguments, [string]$Stage) {
    # ProcessStartInfo takes a Windows command line on .NET Framework/PowerShell 5.1.
    $quoted = ($NativeArguments | ForEach-Object {
        '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"'
    }) -join ' '
    [IO.File]::WriteAllText((Join-Path $out "$Stage.command.txt"), ($Executable + "`n" + ($NativeArguments -join "`n") + "`n"), $utf8)
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = $Executable
    $start.Arguments = $quoted
    $start.WorkingDirectory = $out
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = $utf8
    $start.StandardErrorEncoding = $utf8
    $process = New-Object Diagnostics.Process
    $process.StartInfo = $start
    try {
        if (!$process.Start()) { throw "$Stage failed to start" }
        $null = $process.Handle
        # Drain both streams concurrently; do not deadlock on a full stderr pipe.
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $exitCode = $process.ExitCode
        if ($null -eq $exitCode) { throw "$Stage returned no native exit code" }
        [IO.File]::WriteAllText((Join-Path $out "$Stage.stdout.log"), $stdout.GetAwaiter().GetResult(), $utf8)
        [IO.File]::WriteAllText((Join-Path $out "$Stage.stderr.log"), $stderr.GetAwaiter().GetResult(), $utf8)
        [IO.File]::AppendAllText((Join-Path $out 'native-exits.log'), "$Stage=$exitCode`n", $utf8)
        Write-Host "$Stage=$exitCode"
        if ($exitCode -ne 0) { throw "$Stage failed with native exit $exitCode; see $out" }
    } finally {
        $process.Dispose()
    }
}

$environmentNames = @('TMP', 'TEMP', 'CL', '_CL_', 'LINK', '_LINK_', 'VSLANG', 'VSCMD_SKIP_SENDTELEMETRY')
$environmentBefore = @{}
foreach ($name in $environmentNames) { $environmentBefore[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
$locationBefore = (Get-Location).Path
$before = $null
$passed = $false
$compiled = $false
$sourceUnchanged = $false
$failure = $null
try {
    # Compiler temporary/PDB/link outputs must remain in the fresh evidence run.
    $env:TMP = $out
    $env:TEMP = $out
    $env:CL = $null
    $env:_CL_ = $null
    $env:LINK = $null
    $env:_LINK_ = $null
    $env:VSLANG = '1033'
    $env:VSCMD_SKIP_SENDTELEMETRY = '1'
    $before = Source-Snapshot $root
    [IO.File]::WriteAllText((Join-Path $out 'sources-before.sha256.txt'), $before, $utf8)
    foreach ($relative in $sourcePaths) {
        $destination = Join-Path $sourceRoot $relative
        New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $root $relative) -Destination $destination -ErrorAction Stop
    }
    $copied = Source-Snapshot $sourceRoot
    [IO.File]::WriteAllText((Join-Path $out 'sources-compiled.sha256.txt'), $copied, $utf8)
    if ($before -cne $copied) { throw 'Source drift during snapshot: no compilation accepted' }

    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    if ((Get-Location).Path -cne $locationBefore) { throw 'VS DevShell unexpectedly changed the working location' }
    $env:TMP = $out
    $env:TEMP = $out
    $compiler = (Get-Command cl.exe -ErrorAction Stop).Source
    $probe = Join-Path $sourceRoot 'tools\gpuparticles-regression\mesh_engine_resources_probe.cpp'
    $loader = Join-Path $sourceRoot 'CommunityShaders\src\Features\GPUParticlesMeshLoader.cpp'
    $executable = Join-Path $out 'mesh_engine_resources_probe.exe'
    # One explicit compile+link includes BOTH unmodified production Loader and probe.
    # /Fo is an absolute directory (two TUs); /Fe, /Fd and linker outputs are absolute.
    $arguments = @(
        '/nologo', '/EHsc', '/std:c++latest', '/permissive-', '/O2', '/W4', '/WX',
        '/utf-8', '/Zc:__cplusplus', '/Zc:preprocessor', '/DNOMINMAX',
        '/DGPUPARTICLES_MESH_LOADER_OFFLINE', '/Zi',
        ('/Fo' + (Join-Path $out 'obj') + '\'),
        ('/Fd' + (Join-Path $out 'compiler.pdb')),
        ('/Fe' + $executable),
        $probe, $loader,
        '/link', '/DEBUG:FULL', '/INCREMENTAL:NO',
        ('/PDB:' + (Join-Path $out 'mesh_engine_resources_probe.pdb')),
        ('/ILK:' + (Join-Path $out 'mesh_engine_resources_probe.ilk'))
    )
    Invoke-Native $compiler $arguments 'compile-link'
    $compiled = $true
    Invoke-Native $executable @() 'probe'
    $output = [IO.File]::ReadAllText((Join-Path $out 'probe.stdout.log'), $utf8)
    if ($output -notmatch '(?m)^MESH_ENGINE_RESOURCES_PROBE=PASS\r?$' -or $output -notmatch '(?m)^CASES=11\r?$') {
        throw 'Native probe did not report all eleven behavior cases passing'
    }
    $passed = $true
} catch {
    $failure = $_.Exception.ToString()
    [IO.File]::WriteAllText((Join-Path $out 'failure.log'), $failure + "`n", $utf8)
} finally {
    try {
        if ($null -ne $before) {
            $after = Source-Snapshot $root
            [IO.File]::WriteAllText((Join-Path $out 'sources-after.sha256.txt'), $after, $utf8)
            $sourceUnchanged = $before -ceq $after
            if (!$sourceUnchanged) {
                $passed = $false
                $failure = 'Source drift during run: evidence rejected'
                [IO.File]::AppendAllText((Join-Path $out 'failure.log'), $failure + "`n", $utf8)
            }
        } else { $passed = $false }
    } catch {
        $passed = $false
        $failure = 'Unable to verify source stability: ' + $_.Exception.Message
        [IO.File]::AppendAllText((Join-Path $out 'failure.log'), $failure + "`n", $utf8)
    } finally {
        foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name, $environmentBefore[$name], 'Process') }
    }
    $scope = @(
        "MESH_ENGINE_RESOURCES_SUITE_PASS=$([int]$passed)",
        "SOURCE_UNCHANGED=$([int]$sourceUnchanged)",
        'SCOPE=offline production EngineProvider<controlled BinaryStream> and linked production MeshLoader OBJ/MTL/DDS dependency admission',
        "SOURCE_SNAPSHOT_COMPILED=$([int]$compiled)",
        'NO_PHYSICAL_ASSET_FIXTURES=1',
        'SYNTHETIC_PRIVATE_BUFFER_ONLY=1',
        'ENGINE_INTERNAL_BUFFER_CAPACITY_VALIDATED=0',
        'ENGINE_GLOBAL_CACHE_BUDGET_VALIDATED=0',
        'REAL_ENGINE_STREAM_EXECUTED=0',
        'REAL_BSMODELDB_DEMAND=0',
        'SKSE_TASK_EXECUTED=0',
        'MO2_VALIDATED=0',
        'BSA_VALIDATED=0',
        'DDS_GPU_DECODED=0',
        'GAME_RUNTIME_VALIDATED=0'
    ) -join "`n"
    [IO.File]::WriteAllText((Join-Path $out 'scope.txt'), $scope + "`n", $utf8)
    $artifacts = Get-ChildItem -LiteralPath $out -Recurse -File | Sort-Object FullName
    $artifactHashes = (($artifacts | ForEach-Object {
        "$((Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash)  $($_.FullName.Substring($out.Length + 1))"
    }) -join "`n") + "`n"
    [IO.File]::WriteAllText((Join-Path $out 'artifacts.sha256.txt'), $artifactHashes, $utf8)
}
if (!$passed) { throw "Mesh engine resource probe failed: $failure; evidence: $out" }
Write-Host "MESH_ENGINE_RESOURCES_EVIDENCE=$out"
exit 0
