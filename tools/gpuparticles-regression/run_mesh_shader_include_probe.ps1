param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label = ('run-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$run = Join-Path $root "CommunityShaders\build\ALL\mesh-shader-include\$Label"
if (Test-Path -LiteralPath $run) { throw "New evidence run required; refusing overwrite: $run" }
for ($cursor = $run; $cursor.StartsWith($root, [StringComparison]::OrdinalIgnoreCase); $cursor = Split-Path -Parent $cursor) {
    if ((Test-Path -LiteralPath $cursor) -and ((Get-Item -LiteralPath $cursor).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Reparse output ancestor: $cursor" }
    if ($cursor -eq $root) { break }
}
New-Item -ItemType Directory -Path $run, "$run\tmp" | Out-Null
$utf8 = [Text.UTF8Encoding]::new($false, $true)
$initialLocation = (Get-Location).Path
$initialNativeDirectory = [IO.Directory]::GetCurrentDirectory()
$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$shaders = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles'
$d3d = Join-Path $root 'CommunityShaders\src\Utils\D3D.cpp'
$random = Join-Path $root 'CommunityShaders\package\Shaders\Common\Random.hlsli'
$probe = Join-Path $PSScriptRoot 'mesh_shader_include_probe.cpp'
$stages = @('MeshTriangleCountCS', 'MeshTriangleScanCS', 'MeshTriangleAddCS', 'MeshTriangleExpandCS', 'MeshTriangleArgsCS')
$oldHashes = @{
    MeshTriangleCountCS = '56227B3F2A21DFB1F48E7794BCF0B48D9C59BF5F837B3321C0E3783CDCFE90E2'
    MeshTriangleScanCS = 'D48922564A5ABB3C2F38A933C9077B1176E36014A87BD13109B48E9BEEBC5FCF'
    MeshTriangleAddCS = '97787A43023FD473B4A32501DAFD0D89FC7FE263D48009CD75E9777EADD43084'
    MeshTriangleExpandCS = 'D195F2059334F49BDAA19C541C5B7935590EC89CC1D25CAFD779AB97FFA7A101'
    MeshTriangleArgsCS = 'F2C4138020B0317E4B2A0FB57568D6C7688EF1F41F60909573F4FFC8EF4588A1'
}
$inputs = @($d3d, $random, "$shaders\GPUParticles.hlsli", "$shaders\MeshTriangleCommon.hlsli", $probe, $PSCommandPath,
    "$root\CommunityShaders\src\Features\GPUParticlesMeshGeometryRuntime.h")
$inputs += @($stages | ForEach-Object { "$shaders\$_.hlsl" })
function Snapshot([string[]]$Paths, [string]$Name) {
    $text = ($Paths | Sort-Object -Unique | ForEach-Object { (Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash + '  ' + $_ }) -join "`n"
    [IO.File]::WriteAllText("$run\$Name.sha256.txt", $text + "`n", $utf8)
    return $text
}
function Run-Native([string]$Program, [string[]]$Arguments, [string]$Stem, [string]$WorkingDirectory) {
    $quoted = ($Arguments | ForEach-Object { '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"' }) -join ' '
    [IO.File]::WriteAllText("$run\$Stem.command.txt", "PROGRAM=$Program`nWORKING_DIRECTORY=$WorkingDirectory`nARGUMENTS=$quoted`n", $utf8)
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Program
    $info.Arguments = $quoted
    $info.WorkingDirectory = $WorkingDirectory
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.EnvironmentVariables['TEMP'] = "$run\tmp"
    $info.EnvironmentVariables['TMP'] = "$run\tmp"
    $info.EnvironmentVariables['VSLANG'] = '1033'
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    try {
        if (-not $process.Start()) { throw "Cannot start $Program" }
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        [IO.File]::WriteAllText("$run\$Stem.stdout.log", $stdout.GetAwaiter().GetResult(), $utf8)
        [IO.File]::WriteAllText("$run\$Stem.stderr.log", $stderr.GetAwaiter().GetResult(), $utf8)
        $code = $process.ExitCode
        [IO.File]::AppendAllText("$run\native-exits.log", "$Stem=$code`n", $utf8)
        Write-Host "$Stem=$code"
        return $code
    } finally { $process.Dispose() }
}
$before = Snapshot $inputs 'sources-before'
$fixtureBefore = $null
$fixtureFiles = @()
try {
    $env:TEMP = "$run\tmp"
    $env:TMP = "$run\tmp"
    # Extract the entire production struct through the CompileShader boundary;
    # never copy or emulate its path lookup in this test.
    $d3dText = $utf8.GetString([IO.File]::ReadAllBytes($d3d))
    $includeMatches = [regex]::Matches($d3dText, '(?ms)^[\t ]*struct CustomInclude : public ID3DInclude\b.*?(?=^[\t ]*ID3D11DeviceChild\* CompileShader\()')
    if ($includeMatches.Count -ne 1 -or $includeMatches[0].Value.TrimEnd() -notmatch '\};\z') { throw 'Cannot extract complete unique production CustomInclude' }
    $header = "$run\mesh_shader_custom_include.h"
    [IO.File]::WriteAllText($header, $includeMatches[0].Value, $utf8)
    if ($utf8.GetString([IO.File]::ReadAllBytes($header)) -cne $includeMatches[0].Value) { throw 'Production include extraction changed bytes' }
    $startLine = 1 + [regex]::Matches($d3dText.Substring(0, $includeMatches[0].Index), "`n").Count
    [IO.File]::WriteAllText("$run\custom-include-origin.txt", "SOURCE=$d3d`nSTART_LINE=$startLine`nSHA256=$((Get-FileHash -LiteralPath $header -Algorithm SHA256).Hash)`nEXTRACTION=exact struct-to-CompileShader substring`n", $utf8)

    $restored = @()
    foreach ($mode in @('positive', 'negative', 'baseline')) {
        $fixture = "$run\$mode"
        $particleDirectory = "$fixture\Data\Shaders\GPUParticles"
        New-Item -ItemType Directory -Path $particleDirectory, "$fixture\Data\Shaders\Common" | Out-Null
        foreach ($name in @('GPUParticles.hlsli', 'MeshTriangleCommon.hlsli')) {
            [IO.File]::Copy("$shaders\$name", "$particleDirectory\$name")
            $fixtureFiles += "$particleDirectory\$name"
        }
        [IO.File]::Copy($random, "$fixture\Data\Shaders\Common\Random.hlsli")
        $fixtureFiles += "$fixture\Data\Shaders\Common\Random.hlsli"
        foreach ($stage in $stages) {
            $destination = "$particleDirectory\$stage.hlsl"
            if ($mode -eq 'positive') {
                [IO.File]::Copy("$shaders\$stage.hlsl", $destination)
            } else {
                # Change only the two repaired include prefixes in this isolated copy.
                $text = $utf8.GetString([IO.File]::ReadAllBytes("$shaders\$stage.hlsl"))
                $text = $text.Replace('#include "GPUParticles/GPUParticles.hlsli"', '#include "GPUParticles.hlsli"').Replace('#include "GPUParticles/MeshTriangleCommon.hlsli"', '#include "MeshTriangleCommon.hlsli"')
                [IO.File]::WriteAllText($destination, $text, $utf8)
                $hash = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash
                if ($hash -cne $oldHashes[$stage]) { throw "Old source reconstruction hash mismatch: $mode/$stage ($hash)" }
                $restored += "$mode`t$stage`t$hash`tPASS"
            }
            $fixtureFiles += $destination
        }
        foreach ($name in @('GPUParticles.hlsli', 'MeshTriangleCommon.hlsli')) {
            $alias = "$fixture\Data\Shaders\$name"
            # Baseline aliases are test inputs only, never a deployment fix.
            if ($mode -eq 'baseline') {
                [IO.File]::Copy("$particleDirectory\$name", $alias)
                $fixtureFiles += $alias
            } elseif (Test-Path -LiteralPath $alias) { throw "Forbidden root alias: $alias" }
        }
    }
    [IO.File]::WriteAllLines("$run\old-source-restoration.tsv", @("fixture`tstage`tsha256`tresult") + $restored, $utf8)
    $fixtureFiles += $header
    $fixtureBefore = Snapshot $fixtureFiles 'fixtures-before'
    # Pin every positive mirror to the source snapshot, including the include closure.
    foreach ($name in @('GPUParticles.hlsli', 'MeshTriangleCommon.hlsli') + @($stages | ForEach-Object { "$_.hlsl" })) {
        if ((Get-FileHash -LiteralPath "$shaders\$name").Hash -cne (Get-FileHash -LiteralPath "$run\positive\Data\Shaders\GPUParticles\$name").Hash) { throw "Positive mirror mismatch: $name" }
    }
    if ((Get-FileHash -LiteralPath $random).Hash -cne (Get-FileHash -LiteralPath "$run\positive\Data\Shaders\Common\Random.hlsli").Hash) { throw 'Random mirror mismatch' }

    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    if ((Get-Location).Path -cne $initialLocation -or [IO.Directory]::GetCurrentDirectory() -cne $initialNativeDirectory) { throw 'Developer shell changed CWD' }
    $exe = "$run\mesh_shader_include_probe.exe"
    $arguments = @('/nologo', '/std:c++17', '/EHsc', '/MD', '/O2', '/Zi', '/W4', '/WX', '/utf-8', '/DNOMINMAX', "/I$run", $probe,
        "/Fe:$exe", "/Fo:$run\mesh_shader_include_probe.obj", "/Fd:$run\mesh_shader_include_probe.compiler.pdb", '/link', '/DEBUG:FULL', '/INCREMENTAL:NO', "/PDB:$run\mesh_shader_include_probe.pdb", 'd3d11.lib', 'd3dcompiler.lib')
    if ((Run-Native (Get-Command cl.exe).Source $arguments 'host-compile' $run) -ne 0) { throw "Probe host compilation failed: $run\host-compile.stdout.log" }
    foreach ($mode in @('positive', 'negative', 'baseline')) {
        if ((Run-Native $exe @($mode, "$run\$mode") $mode "$run\$mode") -ne 0) { throw "Include regression failed: $run\$mode.stdout.log" }
        $rows = @(Import-Csv -LiteralPath "$run\$mode\results.tsv" -Delimiter "`t")
        if ($rows.Count -ne 5 -or @($rows | Where-Object { $_.pass -ne '1' }).Count) { throw "Incomplete five-stage result: $mode" }
        Write-Host ([IO.File]::ReadAllText("$run\$mode.stdout.log"))
    }
    $comparisons = @("stage`tpositive_sha256`tbaseline_sha256`tbytes`tbyte_for_byte_equal")
    foreach ($stage in $stages) {
        $positive = "$run\positive\$stage.dxbc"
        $baseline = "$run\baseline\$stage.dxbc"
        $left = [IO.File]::ReadAllBytes($positive)
        $right = [IO.File]::ReadAllBytes($baseline)
        $equal = $left.Length -gt 0 -and $left.Length -eq $right.Length
        if ($equal) { for ($i = 0; $i -lt $left.Length; ++$i) { if ($left[$i] -ne $right[$i]) { $equal = $false; break } } }
        $comparisons += "$stage`t$((Get-FileHash -LiteralPath $positive).Hash)`t$((Get-FileHash -LiteralPath $baseline).Hash)`t$($left.Length)`t$equal"
        if (-not $equal) { throw "DXBC changed versus exact old source baseline: $stage" }
    }
    [IO.File]::WriteAllLines("$run\dxbc-comparison.tsv", $comparisons, $utf8)
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    $after = Snapshot $inputs 'sources-after'
    if ($before -cne $after) { throw "Source drift invalidates evidence: $run" }
    if ($null -ne $fixtureBefore -and $fixtureBefore -cne (Snapshot $fixtureFiles 'fixtures-after')) { throw "Fixture drift invalidates evidence: $run" }
    if ((Get-Location).Path -cne $initialLocation -or [IO.Directory]::GetCurrentDirectory() -cne $initialNativeDirectory) { throw 'Runner changed CWD' }
    $fixtureProtection = if ($null -ne $fixtureBefore) { 'IDENTICAL' } else { 'NOT_SNAPSHOTTED' }
    [IO.File]::WriteAllText("$run\protection.txt", "SOURCE_SHA256_BEFORE_AFTER=IDENTICAL`nFIXTURE_SHA256_BEFORE_AFTER=$fixtureProtection`nRUNNER_CWD=UNCHANGED`nNO_SOURCE_OR_AIO_WRITES`n", $utf8)
}
[IO.File]::WriteAllText("$run\result.txt", "POSITIVE_COMPILE_AND_WARP_CREATE=5/5`nNEGATIVE_X1507_EXPECTED_BARE_INCLUDE=5/5`nBASELINE_COMPILE_AND_WARP_CREATE=5/5`nDXBC_BYTE_FOR_BYTE_IDENTICAL=5/5`n", $utf8)
Write-Host "MESH_SHADER_INCLUDE_EVIDENCE=$run"
Write-Host 'MESH_SHADER_INCLUDE_PROBE=PASS; 5 positive / 5 expected X1507 / 5 identical DXBC; no game or dispatch validation.'
exit 0
