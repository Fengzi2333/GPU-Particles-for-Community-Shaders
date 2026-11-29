param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$')]
    [string]$Run,
    [switch]$CompileOnly,
    [switch]$CompatibilityOnly
)
$ErrorActionPreference = 'Stop'
$workspace = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$allowed = Join-Path $workspace 'CommunityShaders\build\ALL\shader-cache-improvement'
$output = Join-Path $allowed ('runtime-' + $Run)
if (Test-Path -LiteralPath $output) { throw "Refusing to overwrite evidence: $output" }
$productionHeader = Join-Path $workspace 'CommunityShaders\src\Utils\ShaderBytecodeCache.h'
if (-not (Test-Path -LiteralPath $productionHeader -PathType Leaf)) { throw 'Production ShaderBytecodeCache.h is not present yet' }
New-Item -ItemType Directory -Path $output | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
$records = New-Object Collections.Generic.List[object]
$failures = New-Object Collections.Generic.List[string]
$sourcePaths = @(
    $productionHeader,
    (Join-Path $workspace 'CommunityShaders\src\Utils\D3D.cpp'),
    (Join-Path $workspace 'CommunityShaders\src\Utils\D3D.h'),
    (Join-Path $PSScriptRoot 'shader_bytecode_cache_probe.cpp'),
    $MyInvocation.MyCommand.Path
)
function Get-SourceHashes {
    @($sourcePaths | ForEach-Object {
        $file = Get-Item -LiteralPath $_
        [PSCustomObject]@{ Path = $file.FullName; Bytes = $file.Length; SHA256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $file.FullName).Hash }
    })
}
function Write-Json([string]$Path, $Value) {
    [IO.File]::WriteAllText($Path, (ConvertTo-Json -InputObject $Value -Depth 12), $utf8)
}
function Quote-Native([string]$Value) { '"' + $Value + '"' }
function Start-ProbeProcess([string]$Program, [string[]]$Arguments, [string]$Stem) {
    Write-Json (Join-Path $output ($Stem + '.command.json')) ([PSCustomObject]@{ Program = $Program; Arguments = $Arguments; WorkingDirectory = $output })
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Program
    $info.Arguments = [string]::Join(' ', $Arguments)
    $info.WorkingDirectory = $output
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $native = New-Object Diagnostics.Process
    $native.StartInfo = $info
    if (-not $native.Start()) { throw "Could not start $Stem" }
    [PSCustomObject]@{ Native = $native; Stdout = $native.StandardOutput.ReadToEndAsync(); Stderr = $native.StandardError.ReadToEndAsync() }
}
function Complete-ProbeProcess($Process, [string]$Stem) {
    $Process.Native.WaitForExit()
    $code = $Process.Native.ExitCode
    [IO.File]::WriteAllText((Join-Path $output ($Stem + '.stdout.txt')), $Process.Stdout.GetAwaiter().GetResult(), $utf8)
    [IO.File]::WriteAllText((Join-Path $output ($Stem + '.stderr.txt')), $Process.Stderr.GetAwaiter().GetResult(), $utf8)
    [IO.File]::WriteAllText((Join-Path $output ($Stem + '.exit.txt')), [string]$code, $utf8)
    $records.Add([PSCustomObject]@{ Process = $Stem; Exit = $code })
    if ($code -ne 0) { $failures.Add($Stem + ': exit=' + $code) }
    Write-Host "$Stem EXIT=$code"
    return $code
}
function Run-ProbeProcess([string]$Program, [string[]]$Arguments, [string]$Stem) {
    $process = Start-ProbeProcess $Program $Arguments $Stem
    Complete-ProbeProcess $process $Stem
}
$before = Get-SourceHashes
Write-Json (Join-Path $output 'input-before.json') $before
$snapshot = Join-Path $output 'input-snapshot'
New-Item -ItemType Directory -Path $snapshot | Out-Null
foreach ($path in $sourcePaths) { Copy-Item -LiteralPath $path -Destination (Join-Path $snapshot ([IO.Path]::GetFileName($path))) }
$completed = $false
try {
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $cl = (Get-Command cl.exe -ErrorAction Stop).Source
    $dependencies = Join-Path $workspace 'CommunityShaders\build\ALL\vcpkg_installed\x64-windows-static-md-release'
    $detours = Join-Path $dependencies 'lib\detours.lib'
    if (-not (Test-Path -LiteralPath $detours -PathType Leaf)) { throw 'Existing project Detours dependency is required; no dependency installation is performed' }
    $d3dText = [IO.File]::ReadAllText((Join-Path $workspace 'CommunityShaders\src\Utils\D3D.cpp'))
    $begin = $d3dText.IndexOf('struct CustomInclude : public ID3DInclude', [StringComparison]::Ordinal)
    $end = $d3dText.IndexOf('// RAII wrapper for D3D mapped resources', [StringComparison]::Ordinal)
    if ($begin -lt 0 -or $end -le $begin) { throw 'Production CustomInclude/CompileShader extraction anchors changed' }
    $extracted = $d3dText.Substring($begin, $end - $begin)
    if (($extracted.Split(@('ID3D11DeviceChild* CompileShader('), [StringSplitOptions]::None).Count - 1) -ne 1) { throw 'Production CompileShader extraction is ambiguous' }
    [IO.File]::WriteAllText((Join-Path $output 'shader_bytecode_cache_production_wiring.inc'), $extracted, $utf8)
    Write-Json (Join-Path $output 'production-wiring-extraction.json') ([PSCustomObject]@{
        Source = 'CommunityShaders/src/Utils/D3D.cpp'; StartOffset = $begin; EndOffset = $end
        ExactOriginalText = $true; FixtureOnly = @('globals::state', 'globals::shaderCache', 'globals::d3d::device', 'logger', 'DX::ThrowIfFailed', 'Util::WStringToString', 'Util::DefinesToString')
    })
    $headerInclude = $productionHeader.Replace('\', '/')
    $win7Source = Join-Path $output 'shader_bytecode_cache_win7_header_probe.cpp'
    $win7Text = '#define NOMINMAX' + "`n" + '#define WIN32_LEAN_AND_MEAN' + "`n" + '#include "' + $headerInclude + '"' + "`n" +
        'Util::ShaderBytecodeCache::Compilation ShaderBytecodeCacheWin7Compile(ID3DInclude& include)' + "`n" +
        '{ return Util::ShaderBytecodeCache::Compile(L"Data\\Shaders\\not-executed.hlsl", nullptr, "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, include, true); }' + "`n"
    [IO.File]::WriteAllText($win7Source, $win7Text, $utf8)
    $win7Arguments = @('/nologo', '/c', '/EHsc', '/std:c++latest', '/O2', '/W4', '/WX', '/MD', '/Zc:__cplusplus', '/D_WIN32_WINNT=0x0601', '/DWINVER=0x0601', '/DNTDDI_VERSION=0x06010000',
        ('/external:I' + (Quote-Native (Join-Path $dependencies 'include'))), '/external:W0', (Quote-Native $win7Source),
        ('/Fo:' + (Quote-Native (Join-Path $output 'shader_bytecode_cache_win7_header_probe.obj'))))
    if ((Run-ProbeProcess $cl $win7Arguments 'win7-header-compile') -ne 0) { throw 'W4/WX production-header compile under _WIN32_WINNT=0x0601 failed' }
    $executable = Join-Path $output 'shader_bytecode_cache_probe.exe'
    $arguments = @(
        '/nologo', '/EHsc', '/std:c++latest', '/O2', '/W4', '/WX', '/MD', '/Zc:__cplusplus', '/D_WIN32_WINNT=0x0A00',
        ('/external:I' + (Quote-Native (Join-Path $dependencies 'include'))), '/external:W0', ('/I' + (Quote-Native $output)),
        (Quote-Native (Join-Path $PSScriptRoot 'shader_bytecode_cache_probe.cpp')),
        ('/Fe:' + (Quote-Native $executable)),
        ('/Fo:' + (Quote-Native (Join-Path $output 'shader_bytecode_cache_probe.obj'))),
        ('/Fd:' + (Quote-Native (Join-Path $output 'shader_bytecode_cache_probe.pdb'))),
        '/link', 'd3d11.lib', 'd3dcompiler.lib', 'bcrypt.lib', 'windowsapp.lib', (Quote-Native $detours)
    )
    if ((Run-ProbeProcess $cl $arguments 'host-compile') -ne 0) { throw 'W4/WX standalone host/production-header build failed; see host-compile stdout/stderr' }
    if ($CompatibilityOnly) {
        [void](Run-ProbeProcess $executable @((Quote-Native $output), 'identity-unobserved') 'identity-unobserved')
        [void](Run-ProbeProcess $executable @((Quote-Native $output), 'sdk-compatibility') 'sdk-compatibility')
    } elseif (-not $CompileOnly) {
        foreach ($mode in @('identity-unobserved', 'sdk-compatibility', 'suite', 'wiring', 'cross-cold', 'cross-warm', 'process-prepare')) {
            [void](Run-ProbeProcess $executable @((Quote-Native $output), $mode) $mode)
        }
        # Distinct host processes race the same originally cold entry. No source or
        # production cache implementation is copied into the host executable.
        $workers = @()
        foreach ($index in 0..3) {
            $stem = 'process-worker-' + $index
            $workers += [PSCustomObject]@{ Process = (Start-ProbeProcess $executable @((Quote-Native $output), $stem) $stem); Stem = $stem }
        }
        $deadline = [DateTime]::UtcNow.AddSeconds(60)
        while (@(Get-ChildItem -LiteralPath $output -Filter 'process-worker-*.ready' -File).Count -lt 4) {
            if ([DateTime]::UtcNow -gt $deadline) { throw 'Concurrent worker readiness timed out' }
            Start-Sleep -Milliseconds 10
        }
        [IO.File]::WriteAllText((Join-Path $output 'process-start.gate'), 'release all cold workers', $utf8)
        foreach ($worker in $workers) { [void](Complete-ProbeProcess $worker.Process $worker.Stem) }
        [void](Run-ProbeProcess $executable @((Quote-Native $output), 'process-warm') 'process-warm')

        # Keep executable path, compiler path, source and request IDENTICAL across
        # two processes, changing only the real compiler DLL's file bytes. A trailing
        # PE overlay leaves compiler code intact but changes its SHA256 identity.
        $compilerPath = [IO.File]::ReadAllText((Join-Path $output 'cross-cold.compiler-module-path.txt')).Trim()
        if (-not (Test-Path -LiteralPath $compilerPath -PathType Leaf)) { throw 'Loaded compiler module was not recorded' }
        $alternate = Join-Path $output 'compiler-alternate-host'
        New-Item -ItemType Directory -Path $alternate | Out-Null
        $alternateExecutable = Join-Path $alternate 'shader_bytecode_cache_probe.exe'
        Copy-Item -LiteralPath $executable -Destination $alternateExecutable
        $alternateCompiler = Join-Path $alternate ([IO.Path]::GetFileName($compilerPath))
        if ([IO.Path]::GetExtension($compilerPath) -ine '.dll') { throw 'Resolved compiler export is not in a DLL' }
        Copy-Item -LiteralPath $compilerPath -Destination $alternateCompiler
        $baselineCompilerHash = (Get-FileHash -LiteralPath $alternateCompiler -Algorithm SHA256).Hash
        [void](Run-ProbeProcess $alternateExecutable @((Quote-Native $output), 'compiler-cold') 'compiler-cold')
        $overlay = [Text.Encoding]::ASCII.GetBytes('shader_bytecode_cache_compiler_identity_fixture')
        $stream = [IO.File]::Open($alternateCompiler, [IO.FileMode]::Append, [IO.FileAccess]::Write, [IO.FileShare]::Read)
        try { $stream.Write($overlay, 0, $overlay.Length) } finally { $stream.Dispose() }
        Write-Json (Join-Path $output 'compiler-identity-fixture.json') ([PSCustomObject]@{
            OriginalPath = $compilerPath; OriginalSHA256 = (Get-FileHash -LiteralPath $compilerPath -Algorithm SHA256).Hash
            AlternatePath = $alternateCompiler; BaselineLocalSHA256 = $baselineCompilerHash; AlternateSHA256 = (Get-FileHash -LiteralPath $alternateCompiler -Algorithm SHA256).Hash
        })
        [void](Run-ProbeProcess $alternateExecutable @((Quote-Native $output), 'compiler-alternate') 'compiler-alternate')
        [void](Run-ProbeProcess $alternateExecutable @((Quote-Native $output), 'compiler-alternate-warm') 'compiler-alternate-warm')
        $loadedAlternate = [IO.File]::ReadAllText((Join-Path $output 'compiler-alternate.compiler-module-path.txt')).Trim()
        if (-not [string]::Equals($loadedAlternate, $alternateCompiler, [StringComparison]::OrdinalIgnoreCase)) { throw 'Alternate host did not load the fixture compiler; identity test is invalid' }
    }
    $completed = $true
} catch {
    $failures.Add($_.Exception.Message)
    [IO.File]::WriteAllText((Join-Path $output 'runner-error.txt'), $_.ToString(), $utf8)
    Write-Host ('RUNNER_ERROR=' + $_.Exception.Message)
} finally {
    $after = Get-SourceHashes
    Write-Json (Join-Path $output 'input-after.json') $after
    $changed = (ConvertTo-Json -InputObject $before -Compress) -ne (ConvertTo-Json -InputObject $after -Compress)
    if ($changed) { $failures.Add('Production/probe input changed during run; this is not frozen-source evidence') }
    $summaries = @(Get-ChildItem -LiteralPath $output -Filter '*.summary.json' -File | ForEach-Object {
        ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($_.FullName))
    })
    $totalAssertions = ($summaries | Measure-Object -Property assertions -Sum).Sum
    $totalFailures = ($summaries | Measure-Object -Property failures -Sum).Sum
    Write-Json (Join-Path $output 'run-summary.json') ([PSCustomObject]@{
        Run = $Run; CompileOnly = [bool]$CompileOnly; CompatibilityOnly = [bool]$CompatibilityOnly; Completed = $completed; InputChanged = $changed
        Assertions = $totalAssertions; AssertionFailures = $totalFailures; Processes = @($records.ToArray())
        Failures = @($failures.ToArray()); Modes = $summaries
        Scope = 'Production ShaderBytecodeCache::Compile + exact extracted Util::CompileShader/CustomInclude + real D3DCompileFromFile boundary + WARP; engine state/logger are named fixtures, no game lifecycle'
    })
    $manifest = @(Get-ChildItem -LiteralPath $output -File -Recurse | Where-Object { $_.Name -ne 'artifact-sha256.json' } | ForEach-Object {
        [PSCustomObject]@{ Path = $_.FullName.Substring($output.Length + 1); Bytes = $_.Length; SHA256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash }
    })
    Write-Json (Join-Path $output 'artifact-sha256.json') $manifest
}
Write-Host "RUNTIME_CACHE_EVIDENCE=$output"
Write-Host "ASSERTIONS=$totalAssertions ASSERTION_FAILURES=$totalFailures RUNNER_FAILURES=$($failures.Count)"
if ($failures.Count -ne 0 -or $totalFailures -gt 0 -or -not $completed) { exit 2 }
Write-Host 'RUNTIME_SHADER_BYTECODE_CACHE_PROBE=PASS'
exit 0
