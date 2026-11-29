param(
    [ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')]
    [string]$Label = ('resource-budget-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff'))
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-engine-resources'
$out = Join-Path $evidenceRoot $Label
$utf8 = New-Object Text.UTF8Encoding($false)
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
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
$sourceRoot = Join-Path $out 'sources'
$generated = Join-Path $out 'generated'
New-Item -ItemType Directory -Path $sourceRoot, $generated | Out-Null
$features = Join-Path $root 'CommunityShaders\src\Features'
$sourcePaths = @(
    'CommunityShaders\src\Features\GPUParticles.cpp',
    'CommunityShaders\src\Features\GPUParticles.h',
    'CommunityShaders\src\Features\GPUParticlesMeshLoader.cpp',
    'CommunityShaders\src\Features\GPUParticlesCross.h',
    'CommunityShaders\src\Features\GPUParticlesMaterial.h',
    'CommunityShaders\src\Features\GPUParticlesRibbon.h',
    'CommunityShaders\src\Features\GPUParticlesRibbonBindings.h',
    'CommunityShaders\src\Features\GPUParticlesSpritePrep.h',
    'CommunityShaders\src\Features\ParticleLightingSources.h',
    'CommunityShaders\src\Features\ParticleLightingFrame.h',
    'CommunityShaders\src\Buffer.h',
    'CommunityShaders\src\Utils\D3D.h',
    'CommunityShaders\src\Utils\D3D11ScopedBindings.h',
    'tools\gpuparticles-regression\mesh_transaction_contract_probe.cpp',
    'tools\gpuparticles-regression\mesh_transaction_contract_device.h',
    'tools\gpuparticles-regression\mesh_transaction_contract_extract.py',
    'tools\gpuparticles-regression\mesh_engine_resource_budget_probe.cpp',
    'tools\gpuparticles-regression\run_mesh_engine_resource_budget_probe.ps1'
)
$sourcePaths += @(Get-ChildItem -LiteralPath $features -Filter 'GPUParticlesMesh*.h' -File | ForEach-Object { $_.FullName.Substring($root.Length + 1) })
$sourcePaths = @($sourcePaths | Sort-Object -Unique)
function Source-Snapshot([string]$Base) {
    return (($sourcePaths | ForEach-Object {
        "$((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Base $_)).Hash)  $_"
    }) -join "`n") + "`n"
}
function Invoke-Native([string]$Executable, [string[]]$NativeArguments, [string]$Stage, [int]$ExpectedExit = 0) {
    $quoted = ($NativeArguments | ForEach-Object {
        '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"'
    }) -join ' '
    [IO.File]::WriteAllText((Join-Path $out "$Stage.command.txt"), $Executable + "`n" + ($NativeArguments -join "`n") + "`n", $utf8)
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
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $exitCode = $process.ExitCode
        if ($null -eq $exitCode) { throw "$Stage returned no native exit code" }
        [IO.File]::WriteAllText((Join-Path $out "$Stage.stdout.log"), $stdout.GetAwaiter().GetResult(), $utf8)
        [IO.File]::WriteAllText((Join-Path $out "$Stage.stderr.log"), $stderr.GetAwaiter().GetResult(), $utf8)
        [IO.File]::AppendAllText((Join-Path $out 'native-exits.log'), "$Stage=$exitCode expected=$ExpectedExit`n", $utf8)
        Write-Host "$Stage=$exitCode expected=$ExpectedExit"
        if ($exitCode -ne $ExpectedExit) { throw "$Stage unexpected native exit $exitCode; see $out" }
    } finally { $process.Dispose() }
}
function Read-Normalized([string]$Relative) {
    return [IO.File]::ReadAllText((Join-Path $sourceRoot $Relative), $utf8).Replace("`r`n", "`n")
}
function Between([string]$Text, [string]$Start, [string]$End) {
    $first = $Text.IndexOf($Start, [StringComparison]::Ordinal)
    if ($first -lt 0) { throw "Production extraction start missing: $Start" }
    $last = $Text.IndexOf($End, $first + $Start.Length, [StringComparison]::Ordinal)
    if ($last -lt 0) { throw "Production extraction end missing: $End" }
    return $Text.Substring($first, $last - $first)
}
function Extract-Transaction {
    # Same complete spans as mesh_transaction_contract_extract.py and review_whole_transaction.cpp.
    # No Queue/Loader/Atlas/budget algorithm is reimplemented or patched here.
    $particles = Read-Normalized 'CommunityShaders\src\Features\GPUParticles.cpp'
    $integration = Read-Normalized 'CommunityShaders\src\Features\GPUParticlesMeshIntegration.h'
    $header = Read-Normalized 'CommunityShaders\src\Features\GPUParticles.h'
    $control = Between $particles 'void GPUParticles::LoadEmitters(bool a_reloadAssets)' 'std::string GPUParticles::NormalizeAssetPath('
    $control += Between $integration 'void GPUParticles::QueueMeshAssets()' 'void GPUParticles::PrepareMeshFrame()'
    $factory = 'GPUParticlesMesh::Resources::CreateEngineProvider()'
    if ([regex]::Matches($control, [regex]::Escape($factory)).Count -ne 1) { throw 'Expected exactly one engine-provider factory boundary' }
    $control = $control.Replace($factory, 'BudgetResourceProvider()')
    [IO.File]::WriteAllText((Join-Path $generated 'mesh_transaction_contract_control.h'), $control, $utf8)
    $ini = Between $particles 'const std::string renderMode = GetIniString(ini, "Emitter", "RenderMode", "Billboard");' 'if (parsed.renderMode == RenderMode::Ribbon) {'
    [IO.File]::WriteAllText((Join-Path $generated 'mesh_transaction_contract_ini.h'), $ini, $utf8)
    $types = Between $header "`tstruct EmitterData`n" "`tstruct PerFrameData`n"
    $close = $types.IndexOf('};', [StringComparison]::Ordinal)
    if ($close -lt 0) { throw 'Production EmitterData closing declaration missing' }
    [IO.File]::WriteAllText((Join-Path $generated 'mesh_transaction_contract_types.h'), $types.Substring(0, $close + 2), $utf8)
    [IO.File]::WriteAllText((Join-Path $out 'extraction.txt'), "COMPLETE_LOAD_EMITTERS=1`nCOMPLETE_QUEUE_PREPARE=1`nCOMPLETE_MESH_INI_BRANCH=1`nONLY_PROVIDER_FACTORY_REBOUND=1`nPRODUCTION_ALGORITHMS_MUTATED=0`n", $utf8)
}

$environmentNames = @('TMP', 'TEMP', 'CL', '_CL_', 'LINK', '_LINK_', 'VSLANG', 'VSCMD_SKIP_SENDTELEMETRY')
$environmentBefore = @{}
foreach ($name in $environmentNames) { $environmentBefore[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
$locationBefore = (Get-Location).Path
$before = $null
$libraryBefore = $null
$passed = $false
$sourceUnchanged = $false
$negativeCaught = 0
$failure = $null
try {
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
    Extract-Transaction
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    if ((Get-Location).Path -cne $locationBefore) { throw 'VS DevShell unexpectedly changed working location' }
    $env:TMP = $out
    $env:TEMP = $out
    $compiler = (Get-Command cl.exe -ErrorAction Stop).Source
    $vcpkg = Join-Path $root 'CommunityShaders\build\ALL\vcpkg_installed\x64-windows-static-md-release'
    $library = Join-Path $vcpkg 'lib\DirectXTex.lib'
    if (!(Test-Path -LiteralPath $library -PathType Leaf)) { throw "Existing build dependency unavailable; no install attempted: $library" }
    $libraryBefore = (Get-FileHash -Algorithm SHA256 -LiteralPath $library).Hash
    [IO.File]::WriteAllText((Join-Path $out 'DirectXTex-before.sha256.txt'), $libraryBefore + "  $library`n", $utf8)
    $probe = Join-Path $sourceRoot 'tools\gpuparticles-regression\mesh_engine_resource_budget_probe.cpp'
    $loader = Join-Path $sourceRoot 'CommunityShaders\src\Features\GPUParticlesMeshLoader.cpp'
    foreach ($variant in @('positive', 'negative')) {
        $variantOut = Join-Path $out $variant
        New-Item -ItemType Directory -Path $variantOut | Out-Null
        New-Item -ItemType Directory -Path (Join-Path $variantOut 'obj') | Out-Null
        $executable = Join-Path $variantOut 'mesh_engine_resource_budget_probe.exe'
        $arguments = @(
            '/nologo', '/std:c++latest', '/EHsc', '/MD', '/O2', '/Zi', '/W3', '/DNOMINMAX',
            '/DGPUPARTICLES_MESH_LOADER_OFFLINE', '/utf-8', '/Zc:__cplusplus', '/Zc:preprocessor',
            ('/I' + $generated), ('/I' + (Join-Path $sourceRoot 'CommunityShaders\src\Features')),
            ('/I' + (Join-Path $vcpkg 'include')), '/external:W0',
            ('/Fo' + (Join-Path $variantOut 'obj') + '\'),
            ('/Fd' + (Join-Path $variantOut 'compiler.pdb')), ('/Fe' + $executable)
        )
        if ($variant -eq 'negative') { $arguments += '/DMESH_RESOURCE_BUDGET_NEGATIVE_READ_CEILING' }
        $arguments += @(
            $probe, $loader, '/link', '/DEBUG:FULL', '/INCREMENTAL:NO',
            ('/PDB:' + (Join-Path $variantOut 'mesh_engine_resource_budget_probe.pdb')),
            ('/ILK:' + (Join-Path $variantOut 'mesh_engine_resource_budget_probe.ilk')),
            'dbghelp.lib', $library, 'd3d11.lib', 'd3dcompiler.lib', 'dxgi.lib', 'dxguid.lib',
            'windowscodecs.lib', 'ole32.lib', 'uuid.lib', 'windowsapp.lib'
        )
        Invoke-Native $compiler $arguments "$variant-compile-link"
        foreach ($scenario in @('whole', 'atlas')) {
            $caseDirectory = Join-Path $variantOut $scenario
            New-Item -ItemType Directory -Path $caseDirectory | Out-Null
            $stage = "$variant-$scenario"
            if ($variant -eq 'positive') {
                Invoke-Native $executable @($caseDirectory, $scenario) $stage
                $text = [IO.File]::ReadAllText((Join-Path $out "$stage.stdout.log"), $utf8)
                if ($text -notmatch ("(?m)^MESH_ENGINE_RESOURCE_BUDGET_CASE=PASS CASE=" + $scenario + '\r?$')) {
                    throw "$stage did not complete the measured peak assertions"
                }
            } else {
                Invoke-Native $executable @($caseDirectory, $scenario) $stage 2
                $text = [IO.File]::ReadAllText((Join-Path $out "$stage.stderr.log"), $utf8)
                if ($text -notmatch ('ACTUAL_CPP_PEAK_EXCEEDED CASE=' + $scenario + ' LIMIT=\d+ PEAK=\d+')) {
                    throw "$stage failed for the wrong reason; actual peak oracle must catch the compiled boundary fault"
                }
                ++$negativeCaught
            }
        }
    }
    $passed = $negativeCaught -eq 2
} catch {
    $failure = $_.Exception.ToString()
    [IO.File]::WriteAllText((Join-Path $out 'failure.log'), $failure + "`n", $utf8)
} finally {
    try {
        if ($null -ne $before) {
            $after = Source-Snapshot $root
            [IO.File]::WriteAllText((Join-Path $out 'sources-after.sha256.txt'), $after, $utf8)
            $sourceUnchanged = $before -ceq $after
            if (!$sourceUnchanged) { throw 'Source drift during run: evidence rejected' }
        } else { $passed = $false }
        if ($null -ne $libraryBefore) {
            $libraryAfter = (Get-FileHash -Algorithm SHA256 -LiteralPath $library).Hash
            [IO.File]::WriteAllText((Join-Path $out 'DirectXTex-after.sha256.txt'), $libraryAfter + "  $library`n", $utf8)
            if ($libraryBefore -cne $libraryAfter) { throw 'DirectXTex dependency drift during run' }
        }
    } catch {
        $passed = $false
        $failure = $_.Exception.Message
        [IO.File]::AppendAllText((Join-Path $out 'failure.log'), $failure + "`n", $utf8)
    } finally {
        foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name, $environmentBefore[$name], 'Process') }
    }
    $scope = @(
        "MESH_ENGINE_RESOURCE_BUDGET_SUITE_PASS=$([int]$passed)", "SOURCE_UNCHANGED=$([int]$sourceUnchanged)",
        "COMPILED_PEAK_NEGATIVES_CAUGHT=$negativeCaught", 'WHOLE_TRANSACTION_CPU_LIMIT=8388608',
        'WHOLE_DDS_COUNT=21', 'WHOLE_EACH_DDS_BYTES=614400', 'TINY_ATLAS_CPU_LIMIT=65536', 'TINY_ATLAS_DDS_BYTES=2097152',
        'MEASUREMENT=ordinary and aligned C++ new/new[] requested-byte live high-water during actual production transaction/Atlas; prebuilt fixture store and WARP warmup excluded',
        'FAULT_BOUNDARY=provider intentionally ignores both caller read ceilings; production algorithms unchanged',
        'ENGINE_INTERNAL_BUFFER_CAPACITY_VALIDATED=0', 'ENGINE_GLOBAL_CACHE_BUDGET_VALIDATED=0',
        'REAL_ENGINE_STREAM_EXECUTED=0', 'REAL_BSMODELDB_DEMAND=0', 'MO2_VALIDATED=0', 'BSA_VALIDATED=0', 'GAME_RUNTIME_VALIDATED=0'
    ) -join "`n"
    [IO.File]::WriteAllText((Join-Path $out 'scope.txt'), $scope + "`n", $utf8)
    $artifacts = Get-ChildItem -LiteralPath $out -Recurse -File | Sort-Object FullName
    $hashes = (($artifacts | ForEach-Object {
        "$((Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash)  $($_.FullName.Substring($out.Length + 1))"
    }) -join "`n") + "`n"
    [IO.File]::WriteAllText((Join-Path $out 'artifacts.sha256.txt'), $hashes, $utf8)
}
if (!$passed) { throw "Mesh engine resource budget probe failed: $failure; evidence: $out" }
Write-Host "MESH_ENGINE_RESOURCE_BUDGET_EVIDENCE=$out"
exit 0
