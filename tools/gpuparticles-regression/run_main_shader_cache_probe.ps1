param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$')]
    [string]$Run,
    [switch]$CompileOnly
)
$ErrorActionPreference = 'Stop'
$workspace = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$evidenceRoot = Join-Path $workspace 'CommunityShaders\build\ALL\main-shader-cache-20261120\probe-worker'
$output = Join-Path $evidenceRoot $Run
if (Test-Path -LiteralPath $output) { throw "Refusing to overwrite evidence: $output" }
$baselineRoot = Join-Path $workspace 'CommunityShaders\build\ALL\main-shader-cache-20261120\baseline\files'
$baselineCache = Join-Path $baselineRoot 'CommunityShaders\src\ShaderCache.cpp'
if (-not (Test-Path -LiteralPath $baselineCache -PathType Leaf)) { throw 'The actual pre-fix baseline capture is required; HEAD is not a substitute' }
$watcherBaselineRoot = Join-Path $workspace 'CommunityShaders\build\ALL\main-shader-cache-20261120\baseline\watcher-fix'
$watcherBaselineCache = Join-Path $watcherBaselineRoot 'files\CommunityShaders\src\ShaderCache.cpp'
$watcherBaselineTracker = Join-Path $watcherBaselineRoot 'files\CommunityShaders\src\ShaderFileWatcher.h'
$watcherBaselineManifest = Join-Path $watcherBaselineRoot 'manifest.json'
foreach ($required in @($watcherBaselineCache, $watcherBaselineTracker, $watcherBaselineManifest)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Actual pre-watcher-fix baseline missing: $required; HEAD is not a substitute" }
}
$originalOracleRoot = Join-Path $evidenceRoot 'frozen02\positive'
$originalOracleFiles = @(Get-ChildItem -LiteralPath $originalOracleRoot -Filter '*.assertions.json' -File | ForEach-Object { $_.FullName })
if ($originalOracleFiles.Count -eq 0) { throw 'The preserved frozen02 original oracle is required' }
New-Item -ItemType Directory -Path $output | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
$records = New-Object Collections.Generic.List[object]
$failures = New-Object Collections.Generic.List[string]
$extractions = New-Object Collections.Generic.List[object]
$mutations = New-Object Collections.Generic.List[object]
$aioRoot = Join-Path $workspace 'CommunityShaders\build\ALL\aio\Shaders'
if (-not (Test-Path -LiteralPath (Join-Path $aioRoot 'Lighting.hlsl') -PathType Leaf)) { throw 'Current prepared AIO Lighting.hlsl is required' }
$aioSources = @(Get-ChildItem -LiteralPath $aioRoot -File -Recurse | ForEach-Object { $_.FullName })
$sourcePaths = @(
    (Join-Path $workspace 'CommunityShaders\src\ShaderCache.cpp'),
    (Join-Path $workspace 'CommunityShaders\src\ShaderCache.h'),
    (Join-Path $workspace 'CommunityShaders\src\ShaderFileWatcher.h'),
    (Join-Path $workspace 'CommunityShaders\src\Utils\ShaderBytecodeCache.h'),
    (Join-Path $workspace 'CommunityShaders\src\Utils\Format.cpp'),
    (Join-Path $workspace 'CommunityShaders\src\Feature.cpp'),
    (Join-Path $workspace 'CommunityShaders\src\State.cpp'),
    (Join-Path $PSScriptRoot 'main_shader_cache_probe.cpp'),
    $MyInvocation.MyCommand.Path,
    $baselineCache,
    $watcherBaselineCache,
    $watcherBaselineTracker,
    $watcherBaselineManifest
) + $aioSources + $originalOracleFiles
function Write-Json([string]$Path, $Value) {
    [IO.File]::WriteAllText($Path, (ConvertTo-Json -InputObject $Value -Depth 30), $utf8)
}
function Hash-Text([string]$Text) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try { ([BitConverter]::ToString($algorithm.ComputeHash($utf8.GetBytes($Text)))).Replace('-', '') } finally { $algorithm.Dispose() }
}
function Get-SourceHashes {
    @($sourcePaths | ForEach-Object {
        $item = Get-Item -LiteralPath $_
        [PSCustomObject]@{ Path = $item.FullName; Bytes = $item.Length; SHA256 = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash }
    })
}
function Quote-Native([string]$Text) { '"' + $Text + '"' }
function Start-ProbeProcess([string]$Program, [string[]]$Arguments, [string]$Stem, [bool]$ExpectedFailure = $false) {
    Write-Json (Join-Path $output ($Stem + '.command.json')) ([PSCustomObject]@{ Program = $Program; Arguments = $Arguments; WorkingDirectory = $output; ExpectedFailure = $ExpectedFailure })
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Program
    $info.Arguments = [string]::Join(' ', $Arguments)
    $info.WorkingDirectory = $output
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    # All native runtime scratch, including any compiler scratch, is confined to this run.
    $scratch = Join-Path $output 'scratch'
    if (-not (Test-Path -LiteralPath $scratch)) { New-Item -ItemType Directory -Path $scratch | Out-Null }
    $info.EnvironmentVariables['TEMP'] = $scratch
    $info.EnvironmentVariables['TMP'] = $scratch
    $process = New-Object Diagnostics.Process
    $process.StartInfo = $info
    if (-not $process.Start()) { throw "Could not start $Stem" }
    [PSCustomObject]@{ Native = $process; Stdout = $process.StandardOutput.ReadToEndAsync(); Stderr = $process.StandardError.ReadToEndAsync(); ExpectedFailure = $ExpectedFailure }
}
function Complete-ProbeProcess($Process, [string]$Stem) {
    $timedOut = -not $Process.Native.WaitForExit(180000)
    if ($timedOut) { $Process.Native.Kill(); $Process.Native.WaitForExit(); $failures.Add($Stem + ': timed out after 180 seconds') }
    $code = $Process.Native.ExitCode
    [IO.File]::WriteAllText((Join-Path $output ($Stem + '.stdout.txt')), $Process.Stdout.GetAwaiter().GetResult(), $utf8)
    [IO.File]::WriteAllText((Join-Path $output ($Stem + '.stderr.txt')), $Process.Stderr.GetAwaiter().GetResult(), $utf8)
    [IO.File]::WriteAllText((Join-Path $output ($Stem + '.exit.txt')), [string]$code, $utf8)
    $records.Add([PSCustomObject]@{ Process = $Stem; Exit = $code; ExpectedFailure = $Process.ExpectedFailure; TimedOut = $timedOut })
    if (-not $Process.ExpectedFailure -and $code -ne 0) { $failures.Add($Stem + ': exit=' + $code) }
    Write-Host "$Stem EXIT=$code EXPECTED_FAILURE=$($Process.ExpectedFailure)"
    return $code
}
function Run-ProbeProcess([string]$Program, [string[]]$Arguments, [string]$Stem, [bool]$ExpectedFailure = $false) {
    $process = Start-ProbeProcess $Program $Arguments $Stem $ExpectedFailure
    Complete-ProbeProcess $process $Stem
}
# Lexical brace matching, not a rewritten test implementation: ignore quoted
# strings/characters and comments while identifying the complete original body.
function Get-ExactBlock([string]$Path, [string]$Anchor, [bool]$Semicolon = $false) {
    $text = [IO.File]::ReadAllText($Path)
    $pattern = '(?m)^[ \t]*' + [Regex]::Escape($Anchor) + '(?=[ \t]*(?:\r?$|\{))'
    $matches = [Regex]::Matches($text, $pattern)
    if ($matches.Count -ne 1) { throw "Exact extraction anchor not unique ($($matches.Count)): $Anchor in $Path" }
    $start = $matches[0].Index
    $body = $text.IndexOf('{', $start)
    if ($body -lt 0) { throw "Opening brace missing: $Anchor" }
    $depth = 0
    $state = 'code'
    $end = -1
    for ($i = $body; $i -lt $text.Length; $i++) {
        $c = $text[$i]
        $next = if ($i + 1 -lt $text.Length) { $text[$i + 1] } else { [char]0 }
        if ($state -eq 'line') { if ($c -eq "`n") { $state = 'code' }; continue }
        if ($state -eq 'block') { if ($c -eq '*' -and $next -eq '/') { $state = 'code'; $i++ }; continue }
        if ($state -eq 'string' -or $state -eq 'char') {
            if ($c -eq '\') { $i++; continue }
            if (($state -eq 'string' -and $c -eq '"') -or ($state -eq 'char' -and $c -eq "'")) { $state = 'code' }
            continue
        }
        if ($c -eq '/' -and $next -eq '/') { $state = 'line'; $i++; continue }
        if ($c -eq '/' -and $next -eq '*') { $state = 'block'; $i++; continue }
        if ($c -eq '"') { $state = 'string'; continue }
        if ($c -eq "'") { $state = 'char'; continue }
        if ($c -eq '{') { $depth++ }
        elseif ($c -eq '}') { $depth--; if ($depth -eq 0) { $end = $i + 1; break } }
    }
    if ($end -lt 0) { throw "Closing brace missing: $Anchor" }
    if ($Semicolon) {
        while ($end -lt $text.Length -and [char]::IsWhiteSpace($text[$end])) { $end++ }
        if ($text[$end] -ne ';') { throw "Class/enum terminating semicolon missing: $Anchor" }
        $end++
    }
    $block = $text.Substring($start, $end - $start)
    $extractions.Add([PSCustomObject]@{
        Source = $Path; SourceSHA256 = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash; Anchor = $Anchor
        StartOffset = $start; EndOffsetExclusive = $end; StartLine = 1 + ([Regex]::Matches($text.Substring(0, $start), "`n").Count)
        EndLine = 1 + ([Regex]::Matches($text.Substring(0, $end), "`n").Count); UTF8TextSHA256 = (Hash-Text $block); ExactOriginalText = $true
    })
    return $block
}
function Save-Include([string]$Directory, [string]$Name, [string[]]$Blocks) {
    [IO.File]::WriteAllText((Join-Path $Directory $Name), [string]::Join("`n`n", $Blocks) + "`n", $utf8)
}
function Replace-Once([string]$Text, [string]$Old, [string]$New, [string]$Reason) {
    if ([Regex]::Matches($Text, [Regex]::Escape($Old)).Count -ne 1) { throw "Negative-control mutation is not unique: $Reason" }
    $changed = $Text.Replace($Old, $New)
    $mutations.Add([PSCustomObject]@{ Reason = $Reason; Before = $Old; After = $New; BeforeTextSHA256 = (Hash-Text $Text); AfterTextSHA256 = (Hash-Text $changed); EvidenceOnly = $true })
    return $changed
}
function Build-Host([string]$Directory, [string]$Stem, [string]$ActiveCodePage = 'UTF-8') {
    $exe = Join-Path $Directory 'main_shader_cache_probe.exe'
    $manifest = Join-Path $Directory 'process-codepage.manifest'
    # A process-only manifest, not a system codepage/locale change. The host also
    # asserts GetACP and the actual CJK path.string() bytes at runtime.
    if ($ActiveCodePage -notin @('UTF-8', 'zh-CN')) { throw "Unsupported process codepage fixture: $ActiveCodePage" }
    $manifestText = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?><assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0"><assemblyIdentity version="1.0.0.0" name="MainShaderCacheRegression" type="win32" processorArchitecture="amd64"/><application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings><activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">' + $ActiveCodePage + '</activeCodePage></windowsSettings></application></assembly>'
    [IO.File]::WriteAllText($manifest, $manifestText, $utf8)
    $arguments = @('/nologo', '/EHsc', '/std:c++latest', '/O2', '/W4', '/WX', '/MD', '/Zc:__cplusplus', '/D_WIN32_WINNT=0x0A00',
        ('/external:I' + (Quote-Native (Join-Path $dependencies 'include'))), '/external:W0', ('/I' + (Quote-Native $Directory)),
        (Quote-Native (Join-Path $snapshot 'tools\gpuparticles-regression\main_shader_cache_probe.cpp')),
        ('/Fe:' + (Quote-Native $exe)), ('/Fo:' + (Quote-Native (Join-Path $Directory 'main_shader_cache_probe.obj'))),
        ('/Fd:' + (Quote-Native (Join-Path $Directory 'main_shader_cache_probe.pdb'))),
        '/link', '/MANIFEST:EMBED', ('/MANIFESTINPUT:' + (Quote-Native $manifest)), 'd3d11.lib', 'd3dcompiler.lib', 'bcrypt.lib', 'windowsapp.lib', (Quote-Native (Join-Path $dependencies 'lib\fmt.lib')), (Quote-Native (Join-Path $dependencies 'lib\detours.lib')))
    if ((Run-ProbeProcess $cl $arguments $Stem) -ne 0) { throw "$Stem failed /W4 /WX compilation" }
    return $exe
}
function New-Variant([string]$Name) {
    $directory = Join-Path $output $Name
    New-Item -ItemType Directory -Path $directory | Out-Null
    Get-ChildItem -LiteralPath $positive -File | Where-Object { $_.Extension -in @('.inc', '.h') } | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $directory }
    return $directory
}
function Run-Mode([string]$Executable, [string]$Evidence, [string]$Mode, [string]$Stem, [bool]$ExpectedFailure = $false) {
    if (-not (Test-Path -LiteralPath $Evidence)) { New-Item -ItemType Directory -Path $Evidence | Out-Null }
    return Run-ProbeProcess $Executable @((Quote-Native $Evidence), $Mode) $Stem $ExpectedFailure
}
$before = Get-SourceHashes
Write-Json (Join-Path $output 'input-before.json') $before
$snapshot = Join-Path $output 'input-snapshot'
New-Item -ItemType Directory -Path $snapshot | Out-Null
foreach ($path in $sourcePaths) {
    $relative = if ($path -eq $baselineCache) { 'baseline\ShaderCache.cpp' }
        elseif ($path -eq $watcherBaselineCache) { 'watcher-baseline\ShaderCache.cpp' }
        elseif ($path -eq $watcherBaselineTracker) { 'watcher-baseline\ShaderFileWatcher.h' }
        elseif ($path -eq $watcherBaselineManifest) { 'watcher-baseline\manifest.json' }
        elseif ($path.StartsWith($originalOracleRoot + '\', [StringComparison]::OrdinalIgnoreCase)) { 'original-oracle\' + [IO.Path]::GetFileName($path) }
        else { $path.Substring($workspace.Length + 1) }
    $destination = Join-Path $snapshot $relative
    New-Item -ItemType Directory -Path ([IO.Path]::GetDirectoryName($destination)) -Force | Out-Null
    Copy-Item -LiteralPath $path -Destination $destination
}
$completed = $false
$negativeResults = New-Object Collections.Generic.List[object]
try {
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $cl = (Get-Command cl.exe -ErrorAction Stop).Source
    $dependencies = Join-Path $workspace 'CommunityShaders\build\ALL\vcpkg_installed\x64-windows-static-md-release'
    foreach ($required in @('lib\detours.lib', 'lib\fmt.lib', 'include\ClibUtil\detail\SimpleIni.h')) {
        if (-not (Test-Path -LiteralPath (Join-Path $dependencies $required) -PathType Leaf)) { throw "Existing project dependency missing: $required; no tools are installed" }
    }
    $cache = Join-Path $snapshot 'CommunityShaders\src\ShaderCache.cpp'
    $cacheHeader = Join-Path $snapshot 'CommunityShaders\src\ShaderCache.h'
    $shared = Join-Path $snapshot 'CommunityShaders\src\Utils\ShaderBytecodeCache.h'
    $format = Join-Path $snapshot 'CommunityShaders\src\Utils\Format.cpp'
    $feature = Join-Path $snapshot 'CommunityShaders\src\Feature.cpp'
    $state = Join-Path $snapshot 'CommunityShaders\src\State.cpp'
    $watcher = Join-Path $snapshot 'CommunityShaders\src\ShaderFileWatcher.h'
    $baseline = Join-Path $snapshot 'baseline\ShaderCache.cpp'
    $watcherBaselineSource = Join-Path $snapshot 'watcher-baseline\ShaderCache.cpp'
    $watcherBaselineHeader = Join-Path $snapshot 'watcher-baseline\ShaderFileWatcher.h'
    $capturedWatcherManifest = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText((Join-Path $snapshot 'watcher-baseline\manifest.json')))
    foreach ($record in $capturedWatcherManifest.files) {
        $captured = Join-Path (Join-Path $snapshot 'watcher-baseline') ([IO.Path]::GetFileName($record.path))
        if ((Get-FileHash -LiteralPath $captured -Algorithm SHA256).Hash -ine $record.sha256) { throw 'Captured watcher-fix baseline differs from its supplied SHA256 manifest' }
    }
    $positive = Join-Path $output 'positive-build'
    New-Item -ItemType Directory -Path $positive | Out-Null
    Copy-Item -LiteralPath $shared -Destination (Join-Path $positive 'main_shader_cache_shared.h')
    Save-Include $positive 'main_shader_cache_util.inc' @(
        (Get-ExactBlock $format 'std::string FixFilePath(const std::string& a_path)'),
        (Get-ExactBlock $format 'std::string WStringToString(const std::wstring& wideString)'),
        (Get-ExactBlock $format 'std::string GetShaderDefinesSuffix(const std::string& definesStr)')
    )
    Save-Include $positive 'main_shader_cache_tracker.inc' @((Get-ExactBlock $watcher 'class ShaderFileDependencyTracker' $true))
    Save-Include $positive 'main_shader_cache_shader_class.inc' @((Get-ExactBlock $cacheHeader 'enum class ShaderClass' $true))
    Save-Include $positive 'main_shader_cache_result.inc' @((Get-ExactBlock $cacheHeader 'struct ShaderCacheResult' $true))
    Save-Include $positive 'main_shader_cache_record.inc' @((Get-ExactBlock $cacheHeader 'struct hlslRecord' $true))
    Save-Include $positive 'main_shader_cache_helpers.inc' @(
        (Get-ExactBlock $cache 'static std::wstring GetShaderPath(const std::string_view& name)'),
        (Get-ExactBlock $cache 'static const char* GetShaderProfile(ShaderClass shaderClass)'),
        (Get-ExactBlock $cache 'static std::string MergeDefinesString(std::array<D3D_SHADER_MACRO, 64>& defines, bool a_sort = false)'),
        (Get-ExactBlock $cache 'std::wstring GetDiskPath(const std::string_view& name, uint32_t descriptor, ShaderClass shaderClass)'),
        (Get-ExactBlock $cache 'static std::string GetShaderString(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor, bool hashkey)'),
        (Get-ExactBlock $cache 'static bool ResolveImageSpaceDescriptor(const RE::BSShader& shader, uint32_t& descriptor)')
    )
    $mainCompile = Get-ExactBlock $cache 'static ID3DBlob* CompileShader(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor, bool useDiskCache, ShaderFileDependencyTracker* dependencyTracker)'
    Save-Include $positive 'main_shader_cache_compile.inc' @($mainCompile)
    $currentValidation = Get-ExactBlock $cache 'void ShaderCache::ValidateDiskCache()'
    $methods = @(
        (Get-ExactBlock $cache 'class TrackingIncludeHandler : public ID3DInclude' $true)
    )
    # TrackingIncludeHandler is in SIE and must precede the nested main function.
    Save-Include $positive 'main_shader_cache_tracker.inc' @((Get-ExactBlock $watcher 'class ShaderFileDependencyTracker' $true), $methods[0])
    $methods = @(
        (Get-ExactBlock $cache 'bool ShaderCache::AddCompletedShader(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor, ID3DBlob* a_blob, bool fromDisk)'),
        (Get-ExactBlock $cache 'std::pair<ShaderCache::ClaimResult, ID3DBlob*> ShaderCache::ClaimCompilation(const std::string& key)'),
        (Get-ExactBlock $cache 'void ShaderCache::ResolvePendingFailure(const std::string& key)'),
        (Get-ExactBlock $cache 'bool ShaderCache::IsShaderLoadedFromDisk(const std::string& a_key)'),
        (Get-ExactBlock $cache 'void ShaderCache::IncCacheHitTasks()'),
        (Get-ExactBlock $cache 'void ShaderCache::DeleteDiskCache()'),
        $currentValidation,
        (Get-ExactBlock $cache 'void ShaderCache::WriteDiskCacheInfo()'),
        (Get-ExactBlock $cache 'void CompilationSet::Complete(const ShaderCompilationTask& task)')
    )
    Save-Include $positive 'main_shader_cache_methods.inc' $methods
    Save-Include $positive 'main_shader_cache_metadata.inc' @(
        (Get-ExactBlock $feature 'bool Feature::ValidateCache(CSimpleIniA& a_ini)'),
        (Get-ExactBlock $feature 'void Feature::WriteDiskCacheInfo(CSimpleIniA& a_ini)'),
        (Get-ExactBlock $state 'bool State::ValidateCache(CSimpleIniA& a_ini)'),
        (Get-ExactBlock $state 'void State::WriteDiskCacheInfo(CSimpleIniA& a_ini)')
    )
    Write-Json (Join-Path $output 'production-extraction.json') @($extractions.ToArray())
    $exe = Build-Host $positive 'positive-host-compile'
    if (-not $CompileOnly) {
        $legacy = New-Variant 'legacy-reference-build'
        $baselineCompile = Get-ExactBlock $baseline 'static ID3DBlob* CompileShader(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor, bool useDiskCache, ShaderFileDependencyTracker* dependencyTracker)'
        Save-Include $legacy 'main_shader_cache_compile.inc' @($baselineCompile)
        $legacyExe = Build-Host $legacy 'legacy-reference-host-compile'
        $negativeVersion = New-Variant 'negative-version-build'
        $baselineValidation = Get-ExactBlock $baseline 'void ShaderCache::ValidateDiskCache()'
        $methodText = [IO.File]::ReadAllText((Join-Path $negativeVersion 'main_shader_cache_methods.inc'))
        $methodText = Replace-Once $methodText $currentValidation $baselineValidation 'Restore exact captured baseline full ValidateDiskCache, not HEAD'
        [IO.File]::WriteAllText((Join-Path $negativeVersion 'main_shader_cache_methods.inc'), $methodText, $utf8)
        $negativeVersionExe = Build-Host $negativeVersion 'negative-version-host-compile'
        $negativeDependency = New-Variant 'negative-dependency-build'
        $headerText = [IO.File]::ReadAllText((Join-Path $negativeDependency 'main_shader_cache_shared.h'))
        $oldHashCheck = 'Hash(dependencyFile.bytes.data(), dependencyFile.bytes.size()) != dependency.at("sha256").get<std::string>()'
        $headerText = Replace-Once $headerText $oldHashCheck 'false' 'Disable only active dependency content comparison in real cache Load'
        [IO.File]::WriteAllText((Join-Path $negativeDependency 'main_shader_cache_shared.h'), $headerText, $utf8)
        $negativeDependencyExe = Build-Host $negativeDependency 'negative-dependency-host-compile'
        $negativeBypass = New-Variant 'negative-bypass-build'
        $callStart = $mainCompile.IndexOf('Util::ShaderBytecodeCache::Compile(', [StringComparison]::Ordinal)
        if ($callStart -lt 0) { throw 'Main shared Compile call is not present; negative bypass cannot be constructed' }
        $callEnd = $mainCompile.IndexOf(';', $callStart)
        if ($callEnd -lt 0) { throw 'Main shared Compile call terminator absent' }
        $originalCall = $mainCompile.Substring($callStart, $callEnd - $callStart)
        $bypassedCall = Replace-Once $originalCall 'useDiskCache' 'false' 'Main call deliberately bypasses shared persistent cache'
        $bypassCompile = Replace-Once $mainCompile $originalCall $bypassedCall 'Apply bypass only to main production shared Compile call'
        Save-Include $negativeBypass 'main_shader_cache_compile.inc' @($bypassCompile)
        $negativeBypassExe = Build-Host $negativeBypass 'negative-bypass-host-compile'
        $acp936 = New-Variant 'positive-acp936-build'
        $acp936Exe = Build-Host $acp936 'positive-acp936-host-compile' 'zh-CN'
        $negativeVariant = New-Variant 'negative-variant-union-build'
        $currentTracker = Get-ExactBlock $watcher 'class ShaderFileDependencyTracker' $true
        $oldTracker = Get-ExactBlock $watcherBaselineHeader 'class ShaderFileDependencyTracker' $true
        $trackerText = [IO.File]::ReadAllText((Join-Path $negativeVariant 'main_shader_cache_tracker.inc'))
        $trackerText = Replace-Once $trackerText $currentTracker $oldTracker 'Restore complete captured pre-fix replacement tracker; keep current full main CompileShader'
        [IO.File]::WriteAllText((Join-Path $negativeVariant 'main_shader_cache_tracker.inc'), $trackerText, $utf8)
        $negativeVariantExe = Build-Host $negativeVariant 'negative-variant-union-host-compile'
        $negativeEncoding = New-Variant 'negative-encoding-build'
        $oldEncodingCompile = Get-ExactBlock $watcherBaselineSource 'static ID3DBlob* CompileShader(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor, bool useDiskCache, ShaderFileDependencyTracker* dependencyTracker)'
        $encodingCompile = Replace-Once $mainCompile $mainCompile $oldEncodingCompile 'Restore complete captured pre-fix main CompileShader UTF8-to-ACP boundary; keep current real tracker'
        Save-Include $negativeEncoding 'main_shader_cache_compile.inc' @($encodingCompile)
        $negativeEncodingExe = Build-Host $negativeEncoding 'negative-encoding-host-compile' 'zh-CN'
        Write-Json (Join-Path $output 'production-extraction.json') @($extractions.ToArray())
        Write-Json (Join-Path $output 'negative-control-mutations.json') @($mutations.ToArray())
        $positiveEvidence = Join-Path $output 'positive'
        [void](Run-Mode $exe $positiveEvidence 'compatibility-prepare' 'compatibility-prepare')
        [void](Run-Mode $legacyExe $positiveEvidence 'compatibility-legacy' 'compatibility-legacy')
        [void](Run-Mode $exe $positiveEvidence 'compatibility-current' 'compatibility-current')
        [void](Run-Mode $exe $positiveEvidence 'real-prepare' 'real-prepare')
        $aioCopies = @($aioSources | ForEach-Object {
            $relative = $_.Substring($aioRoot.Length + 1)
            $snapshotFile = Join-Path (Join-Path $snapshot 'CommunityShaders\build\ALL\aio\Shaders') $relative
            $destination = Join-Path (Join-Path $positiveEvidence 'fixtures\real-lighting\Data\Shaders') $relative
            New-Item -ItemType Directory -Path ([IO.Path]::GetDirectoryName($destination)) -Force | Out-Null
            Copy-Item -LiteralPath $snapshotFile -Destination $destination
            $snapshotHash = (Get-FileHash -LiteralPath $snapshotFile -Algorithm SHA256).Hash
            $copiedHash = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash
            if ($snapshotHash -ne $copiedHash) { throw "AIO copy bytes differ: $relative" }
            [PSCustomObject]@{ Relative = $relative; CurrentAIO = $_; SnapshotSHA256 = $snapshotHash; SandboxSHA256 = $copiedHash; ExactCopy = $true }
        })
        Write-Json (Join-Path $output 'real-lighting-aio-copy-manifest.json') $aioCopies
        [void](Run-Mode $legacyExe $positiveEvidence 'real-legacy' 'real-legacy')
        [void](Run-Mode $exe $positiveEvidence 'real-current' 'real-current')
        [void](Run-Mode $exe $positiveEvidence 'real-version' 'real-version')
        [void](Run-Mode $exe $positiveEvidence 'variant-union' 'variant-union')
        foreach ($mode in @('encoding-utf8-cold', 'encoding-utf8-warm')) {
            [void](Run-Mode $exe $positiveEvidence $mode $mode)
        }
        foreach ($mode in @('encoding-936-cold', 'encoding-936-warm')) {
            [void](Run-Mode $acp936Exe $positiveEvidence $mode $mode)
        }
        foreach ($mode in @('warm', 'version', 'dependency', 'inputs', 'corrupt', 'failure-disabled', 'threads',
            'cross-cold', 'cross-warm', 'cross-feature', 'cross-plugin', 'cross-missing', 'cross-corrupt',
            'interrupt-partial', 'interrupt-resume', 'interrupt-warm', 'process-prepare')) {
            [void](Run-Mode $exe $positiveEvidence $mode $mode)
        }
        $workers = @()
        foreach ($index in 0..3) {
            $stem = 'process-worker-' + $index
            $workers += [PSCustomObject]@{ Process = (Start-ProbeProcess $exe @((Quote-Native $positiveEvidence), $stem) $stem); Stem = $stem }
        }
        $deadline = [DateTime]::UtcNow.AddSeconds(60)
        while (@(Get-ChildItem -LiteralPath $positiveEvidence -Filter 'process-worker-*.ready' -File).Count -lt 4) {
            if ([DateTime]::UtcNow -gt $deadline) { throw 'Concurrent process readiness timed out' }
            Start-Sleep -Milliseconds 10
        }
        [IO.File]::WriteAllText((Join-Path $positiveEvidence 'process-start.gate'), 'release cold workers', $utf8)
        foreach ($worker in $workers) { [void](Complete-ProbeProcess $worker.Process $worker.Stem) }
        [void](Run-Mode $exe $positiveEvidence 'process-warm' 'process-warm')
        # The encoding negative warms the same CJK sandbox in a second real ACP936 process.
        [void](Run-Mode $negativeEncodingExe (Join-Path $output 'negative-encoding') 'encoding-936-cold' 'negative-encoding-cold')
        foreach ($negative in @(
            [PSCustomObject]@{ Name = 'negative-version'; Exe = $negativeVersionExe; Mode = 'version'; Assertion = 'version.feature.good-entries-survive' },
            [PSCustomObject]@{ Name = 'negative-dependency'; Exe = $negativeDependencyExe; Mode = 'dependency'; Assertion = 'dependency.branch.0.exact-real-compiler-calls' },
            [PSCustomObject]@{ Name = 'negative-bypass'; Exe = $negativeBypassExe; Mode = 'warm'; Assertion = 'warm.disk.zero-real-compiler-calls' },
            [PSCustomObject]@{ Name = 'negative-variant-union'; Exe = $negativeVariantExe; Mode = 'variant-union'; Assertion = 'variant-union.warm-b-preserves-resident-a-exclusive-dependency'; RequiredPasses = @('variant-union.seed-b.authenticated-entry-published-before-memory-reset', 'variant-union.warm-b.exact-real-compiler-calls', 'variant-union.warm-b.loadedFromDisk-contract') },
            [PSCustomObject]@{ Name = 'negative-encoding'; Exe = $negativeEncodingExe; Mode = 'encoding-936-warm'; Assertion = 'encoding.936.warm.watcher-matches-original-ACP-path'; RequiredPasses = @('encoding.936.actual-process-ACP', 'encoding.936.warm.exact-real-compiler-calls', 'encoding.936.warm.loadedFromDisk-contract', 'encoding.936.warm.cross-process-exact-DXBC', 'encoding.936.warm.query-bytes-identical-to-cold-process') }
        )) {
            $evidence = Join-Path $output $negative.Name
            $exit = Run-Mode $negative.Exe $evidence $negative.Mode $negative.Name $true
            $assertionsPath = Join-Path $evidence ($negative.Mode + '.assertions.json')
            $rejected = $false
            $assertions = @()
            if (Test-Path -LiteralPath $assertionsPath -PathType Leaf) {
                $assertions = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($assertionsPath))
                $rejected = @($assertions | Where-Object { $_.name -eq $negative.Assertion -and $_.pass -eq $false }).Count -eq 1
            }
            $prerequisitesPassed = $true
            foreach ($requiredAssertion in $negative.RequiredPasses) {
                if (@($assertions | Where-Object { $_.name -eq $requiredAssertion -and $_.pass -eq $true }).Count -ne 1) { $prerequisitesPassed = $false }
            }
            $accepted = ($exit -eq 2 -and $rejected -and $prerequisitesPassed)
            $negativeResults.Add([PSCustomObject]@{ Name = $negative.Name; BuildSucceeded = $true; Exit = $exit; OriginalBehaviorAssertion = $negative.Assertion; RejectedByOriginalAssertion = $rejected; RequiredPassingPrerequisites = @($negative.RequiredPasses); PrerequisitesPassed = $prerequisitesPassed; AcceptedNegativeControl = $accepted; Evidence = $evidence })
            if (-not $accepted) { $failures.Add($negative.Name + ': not rejected by its required original behavior assertion') }
        }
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
    if ($changed) { $failures.Add('Production/probe/baseline input changed during run; not frozen-source evidence') }
    $positivePath = Join-Path $output 'positive'
    $summaries = @()
    if (Test-Path -LiteralPath $positivePath) {
        $summaries = @(Get-ChildItem -LiteralPath $positivePath -Filter '*.summary.json' -File | ForEach-Object { ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($_.FullName)) })
    }
    $totalAssertions = ($summaries | Measure-Object -Property assertions -Sum).Sum
    $totalFailures = ($summaries | Measure-Object -Property failures -Sum).Sum
    $totalCalls = ($summaries | Measure-Object -Property compilerCalls -Sum).Sum
    $oracleRetention = [PSCustomObject]@{ Checked = $false; Expected = 933; ObservedBaseline = 0; Retained = 0; Missing = @() }
    if (-not $CompileOnly) {
        $oracleMissing = New-Object Collections.Generic.List[object]
        $baselineCount = 0
        $retainedCount = 0
        foreach ($originalFile in $originalOracleFiles) {
            $name = [IO.Path]::GetFileName($originalFile)
            $original = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText((Join-Path (Join-Path $snapshot 'original-oracle') $name)))
            $baselineCount += $original.Count
            $currentFile = Join-Path $positivePath $name
            $available = @{}
            if (Test-Path -LiteralPath $currentFile -PathType Leaf) {
                $currentAssertions = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($currentFile))
                foreach ($assertion in $currentAssertions) {
                    if (-not $available.ContainsKey($assertion.name)) { $available[$assertion.name] = 0 }
                    $available[$assertion.name] = [int]$available[$assertion.name] + 1
                }
            }
            foreach ($assertion in $original) {
                if ($available.ContainsKey($assertion.name) -and $available[$assertion.name] -gt 0) { $retainedCount++; $available[$assertion.name]-- }
                else { $oracleMissing.Add([PSCustomObject]@{ Mode = $name; Assertion = $assertion.name }) }
            }
        }
        $oracleRetention = [PSCustomObject]@{ Checked = $true; Expected = 933; ObservedBaseline = $baselineCount; Retained = $retainedCount; Missing = @($oracleMissing.ToArray()) }
        if ($baselineCount -ne 933 -or $retainedCount -ne $baselineCount -or $oracleMissing.Count -ne 0) { $failures.Add('Original frozen02 933-assertion oracle was not fully retained in this same new run') }
    }
    Write-Json (Join-Path $output 'original-oracle-retention.json') $oracleRetention
    Write-Json (Join-Path $output 'run-summary.json') ([PSCustomObject]@{
        Run = $Run; CompileOnly = [bool]$CompileOnly; Completed = $completed; InputChanged = $changed
        PositiveAssertions = $totalAssertions; PositiveAssertionFailures = $totalFailures; PositiveCompilerCalls = $totalCalls; OriginalOracleRetention = $oracleRetention
        Processes = @($records.ToArray()); Failures = @($failures.ToArray()); Modes = $summaries; NegativeControls = @($negativeResults.ToArray())
        Scope = 'Exact extracted production main CompileShader and cache lifecycle/accounting; real D3DCompile + D3DCompileFromFile DLL Detours; DXBC reflection and WARP; named RE/state/feature fields/descriptor macro registry/enqueue/lifetime fixtures. Entry point variation is explicitly shared API only because main fixes main. No game/MO2/runtime lifecycle.'
    })
    Write-Json (Join-Path $output 'production-extraction.json') @($extractions.ToArray())
    Write-Json (Join-Path $output 'negative-control-mutations.json') @($mutations.ToArray())
    $manifest = @(Get-ChildItem -LiteralPath $output -File -Recurse | Where-Object { $_.Name -ne 'artifact-sha256.json' } | ForEach-Object {
        [PSCustomObject]@{ Path = $_.FullName.Substring($output.Length + 1); Bytes = $_.Length; SHA256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
    })
    Write-Json (Join-Path $output 'artifact-sha256.json') $manifest
}
Write-Host "MAIN_SHADER_CACHE_EVIDENCE=$output"
Write-Host "ASSERTIONS=$totalAssertions ASSERTION_FAILURES=$totalFailures COMPILER_CALLS=$totalCalls RUNNER_FAILURES=$($failures.Count)"
if ($failures.Count -ne 0 -or $totalFailures -gt 0 -or -not $completed) { exit 2 }
Write-Host 'MAIN_SHADER_CACHE_PROBE=PASS'
exit 0
