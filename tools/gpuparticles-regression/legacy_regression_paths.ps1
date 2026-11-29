# Opt-in only. Default runner paths remain unchanged outside isolated aggregate runs.
function Assert-LegacyRegressionDirectory([string]$Path, [string]$AllowedRoot) {
    # GetFullPath can erase trailing dots/spaces; reject aliases before normalizing.
    $rawRoot = [IO.Path]::GetPathRoot($Path)
    foreach ($component in $Path.Substring($rawRoot.Length).Split([char[]]'\/', [StringSplitOptions]::RemoveEmptyEntries)) {
        if ($component -match '[:*?\[\]]|[. ]$') { throw 'Ambiguous raw evidence path component' }
        # Match MeshPaths: device stems remain reserved with extensions or spaces before a dot.
        $stem = $component.Split('.')[0].TrimEnd([char[]]' .')
        $stem = -join @($stem.ToCharArray() | ForEach-Object { if ([int]$_ -ge 97 -and [int]$_ -le 122) { [char]([int]$_ - 32) } else { $_ } })
        if ([regex]::IsMatch($stem, '\A(?:CON|PRN|AUX|NUL|CLOCK\$|CONIN\$|CONOUT\$|(?:COM|LPT)[0-9\u00B9\u00B2\u00B3])\z')) {
            throw 'Reserved Windows device evidence path component'
        }
    }
    $root = [IO.Path]::GetFullPath($AllowedRoot).TrimEnd([char[]]'\/')
    $full = [IO.Path]::GetFullPath($Path).TrimEnd([char[]]'\/')
    if (!$full.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) { throw "Evidence must be below $root" }
    $cursor = [IO.Path]::GetPathRoot($full)
    foreach ($part in $full.Substring($cursor.Length).Split('\')) {
        if ($part -match '[:*?\[\]]|[. ]$') { throw 'Ambiguous evidence path component' }
        $cursor = Join-Path $cursor $part
        try { $item = Get-Item -LiteralPath $cursor -Force -ErrorAction Stop }
        catch [System.Management.Automation.ItemNotFoundException] { continue }
        if (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Unsafe evidence ancestor: $cursor" }
    }
    return $full
}
function Resolve-LegacyRegressionBuildDirectory([string]$DefaultPath) {
    if (!$env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) { return $DefaultPath }
    $workspace = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..')).TrimEnd('\')
    $allowed = Join-Path $workspace 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01'
    $output = Assert-LegacyRegressionDirectory $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT $allowed
    $original = [IO.Path]::GetFullPath($DefaultPath)
    # Explicitly passed evidence directories (including derived hosts) are already isolated.
    if ($original.StartsWith($output + '\', [StringComparison]::OrdinalIgnoreCase)) { return (Assert-LegacyRegressionDirectory $original $output) }
    if (!$original.StartsWith($workspace + '\', [StringComparison]::OrdinalIgnoreCase)) { throw "Legacy default is outside workspace: $original" }
    return (Assert-LegacyRegressionDirectory (Join-Path $output $original.Substring($workspace.Length + 1)) $output)
}

# Own the complete child lifetime, including native compiler temp files and grandchildren.
function Invoke-LegacyRegressionEnvironment([string]$OutputDirectory, [scriptblock]$Action, [string]$TemporaryDirectory = '') {
    $names = @('TMP','TEMP','TMPDIR','PYTHONDONTWRITEBYTECODE','GPUPARTICLES_LEGACY_OUTPUT_ROOT')
    $saved = @{}
    foreach ($name in $names) { $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
    try {
        $workspace = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
        $allowed = Join-Path $workspace 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01'
        $root = Assert-LegacyRegressionDirectory $OutputDirectory $allowed
        $candidate = if ($TemporaryDirectory) { $TemporaryDirectory } else { Join-Path $root 'work-temp' }
        $temporary = Assert-LegacyRegressionDirectory $candidate $allowed
        New-Item -ItemType Directory -Path $temporary -Force | Out-Null
        $env:GPUPARTICLES_LEGACY_OUTPUT_ROOT = $root
        $env:TMP=$temporary; $env:TEMP=$temporary; $env:TMPDIR=$temporary; $env:PYTHONDONTWRITEBYTECODE='1'
        & $Action
    } finally {
        foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    }
}

function Invoke-LegacyRegressionChildProcess([string]$ScriptPath, [string[]]$ScriptArguments = @(), [string]$OutputDirectory = '', [string]$TemporaryDirectory = '') {
    $action = {
        $ErrorActionPreference = 'Continue'
        $text = @(& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $ScriptPath @ScriptArguments 2>&1)
        $code = $LASTEXITCODE
        [PSCustomObject]@{ Output=$text; Exit=$code }
    }
    if ($OutputDirectory) { Invoke-LegacyRegressionEnvironment $OutputDirectory $action $TemporaryDirectory }
    else { & $action }
}
