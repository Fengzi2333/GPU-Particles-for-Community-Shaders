# Verifies the restore of the files that were already dirty or untracked.
#
# 1. The probe host is restored a second time, from an INDEPENDENT source: the
#    reviewer's own copy of the probe host (Temp/l3a-review/isotropic.cpp), which
#    is a byte level snapshot of the round one state with six harmonics lines
#    changed. The round one edits are then inverted on THAT file. The result has
#    to be the very same file the restore produced.
# 2. Every restored file is searched for the markers the L3a work left behind.
# 3. The byte order marks and the line endings are compared with the manifest
#    that was taken before the restore.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$snapshot = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'
$manifest = Join-Path $root 'Temp\l3a-rollback\manifest-current-bytes.txt'

$targets = @(
	'CommunityShaders\src\Features\GPUParticles.cpp',
	'CommunityShaders\src\Features\GPUParticles.h',
	'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl',
	'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\ParticleLighting.hlsli',
	'CommunityShaders\package\SKSE\Plugins\CommunityShaders\Translations\en.json',
	'tools\cs-check-shaders.bat',
	'tools\gpuparticles-regression\lighting_probe.cpp',
	'tools\gpuparticles-regression\lighting_probe.hlsl',
	'tools\gpuparticles-regression\run_lighting_probe.ps1',
	'tools\gpuparticles-regression\run_all_regressions.ps1'
)

# The markers the L3a work left behind. None of them may be in a restored file.
$markers = @(
	'GPUPARTICLES_FLAG_IBL_AVAILABLE',
	'kPerFrameFlagIblAvailable',
	'GPUParticles_IblRayDirection',
	'ambientVisibilityApplied',
	'GPUParticles_AmbientVisibility',
	'GetDiffuseIBLOccluded',
	'GetDiffuseIBL',
	'IBLAvailability',
	'publishedHarmonics',
	'lighting_off',
	'iblplain',
	'RENDER_PS_IBL_PLAIN_EXIT',
	'ibl-availability',
	'shCase',
	'twelve faults',
	'IBL_DEFERRED'
)

function Count-Occurrences {
	param([string]$Haystack, [string]$Needle)
	if (-not $Needle) { return 0 }
	$count = 0
	$index = 0
	while (($index = $Haystack.IndexOf($Needle, $index, [System.StringComparison]::Ordinal)) -ge 0) {
		$count++
		$index += $Needle.Length
	}
	return $count
}

# ---------------------------------------------------------------------------
# 1. The independent restore of the probe host.
# ---------------------------------------------------------------------------
Write-Host '=== the probe host: the independent restore from the reviewer''s copy ==='

$failed = @{}
foreach ($line in [System.IO.File]::ReadAllLines($snapshot)) {
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message -or $message.role -ne 'toolResult') { continue }
	$text = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
	if ($message.isError -or $text -match 'Could not find the exact text') { $failed[[string]$message.toolCallId] = $true }
}

$calls = @()
$lineNo = 0
foreach ($line in [System.IO.File]::ReadAllLines($snapshot)) {
	$lineNo++
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message) { continue }
	foreach ($part in $message.content) {
		if ($part.type -ne 'toolCall' -or $part.name -ne 'edit') { continue }
		$filePath = [string]$part.arguments.file_path
		if (-not $filePath -or $failed.ContainsKey([string]$part.id)) { continue }
		if (-not $filePath.ToLowerInvariant().EndsWith('lighting_probe.cpp')) { continue }
		$calls += [PSCustomObject]@{
			Line = $lineNo
			Old = [string]$part.arguments.old_string
			New = [string]$part.arguments.new_string
			All = [bool]$part.arguments.replace_all
		}
	}
}
Write-Host "the round one edit calls for the probe host: $($calls.Count)"

$isoPath = Join-Path $root 'Temp\l3a-review\isotropic.cpp'
$isoBytes = [System.IO.File]::ReadAllBytes($isoPath)
$isoText = [System.Text.Encoding]::UTF8.GetString($isoBytes)

# The six harmonics lines: the reviewer's copy carries the pure DC set, the round
# one state carried the asymmetric one. Those lines were already in the file
# before the L3a work, so they are the old text of the round two call that made
# the block selectable.
$roundOneSh = $null
foreach ($log in @($snapshot, (Join-Path $sessionDir 'messages.jsonl'))) {
	$logLineNo = 0
	foreach ($line in [System.IO.File]::ReadAllLines($log)) {
		$logLineNo++
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message) { continue }
		foreach ($part in $message.content) {
			if ($part.type -ne 'toolCall' -or $part.name -ne 'edit') { continue }
			$old = [string]$part.arguments.old_string
			if ($old -match 'const Vec4 kEnvShR' -and $old -match 'const Vec4 kSkyShB') { $roundOneSh = $old }
		}
	}
	if ($roundOneSh) { break }
}
if (-not $roundOneSh) { throw 'the harmonics lines of the round one state were not found in the logs' }

$isoLines = $isoText -split "`r`n"
$reviewerLines = @()
foreach ($line in $isoLines) {
	if ($line -match '^\s*const Vec4 k(Env|Sky)Sh[RGB] = ') { $reviewerLines += $line }
}
if ($reviewerLines.Count -ne 6) { throw "the reviewer's copy does not carry six harmonics lines ($($reviewerLines.Count))" }
$reviewerBlock = ($reviewerLines -join "`r`n")
$roundOneBlock = ($roundOneSh -replace "`n", "`r`n")
if (-not $isoText.Contains($reviewerBlock)) { throw "the reviewer's harmonics block was not found in its copy" }
$isoText = $isoText.Replace($reviewerBlock, $roundOneBlock)

# The round one edits, inverted on the reviewer's copy. The same rule as the
# restore: the exact match first, a call whose text a later edit replaced is
# retried in the next pass, and a short call whose old text is there counts as
# already undone.
$isoToCrlf = $isoText.Contains("`r`n")
function Convert-Eol {
	param([string]$Text, [bool]$ToCrlf)
	if (-not $ToCrlf) { return $Text }
	return $Text.Replace("`r`n", "`n").Replace("`n", "`r`n")
}
$pending = @()
for ($i = $calls.Count - 1; $i -ge 0; $i--) { $pending += $calls[$i] }
$pass = 0
while ($pending.Count -gt 0 -and $pass -lt 8) {
	$pass++
	$progress = 0
	$stillPending = @()
	foreach ($call in $pending) {
		$newText = Convert-Eol -Text $call.New -ToCrlf $isoToCrlf
		$oldText = Convert-Eol -Text $call.Old -ToCrlf $isoToCrlf
		$found = Count-Occurrences -Haystack $isoText -Needle $newText
		if ($found -ge 1 -and ($call.All -or $found -eq 1)) {
			$isoText = $isoText.Replace($newText, $oldText)
			$progress++
			continue
		}
		if ($oldText.Length -lt 40 -and (Count-Occurrences -Haystack $isoText -Needle $oldText) -ge 1) {
			$progress++
			continue
		}
		$stillPending += $call
	}
	if ($progress -eq 0) { break }
	$pending = $stillPending
}
foreach ($call in $pending) {
	Write-Host "  the reviewer's copy does not carry the text of the call at line $($call.Line)"
}

$restored = [System.IO.File]::ReadAllText((Join-Path $root 'tools\gpuparticles-regression\lighting_probe.cpp'))
$isoText = $isoText.Replace("`r`n", "`n")
$restoredNorm = $restored.Replace("`r`n", "`n")
if ($isoText -ceq $restoredNorm) {
	Write-Host '  the two independent restores are the same file: ok'
} else {
	Write-Host '  MISMATCH between the two independent restores'
	$isoLines = $isoText -split "`n"
	$restoredLines = $restoredNorm -split "`n"
	Write-Host "  the reviewer's copy: $($isoLines.Count) lines, the restored file: $($restoredLines.Count) lines"
	$shown = 0
	for ($i = 0; $i -lt [Math]::Max($isoLines.Count, $restoredLines.Count) -and $shown -lt 12; $i++) {
		$a = if ($i -lt $isoLines.Count) { $isoLines[$i] } else { '<none>' }
		$b = if ($i -lt $restoredLines.Count) { $restoredLines[$i] } else { '<none>' }
		if ($a -ne $b) {
			$shown++
			Write-Host "  L$($i + 1): REVIEW| $a"
			Write-Host "       RESTORED| $b"
		}
	}
}

# ---------------------------------------------------------------------------
# 2. The markers.
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== the markers of the L3a work ==='
$markerProblems = 0
foreach ($target in $targets) {
	$path = Join-Path $root $target
	$text = [System.IO.File]::ReadAllText($path)
	$found = @()
	foreach ($marker in $markers) {
		if ($text.Contains($marker)) { $found += $marker }
	}
	if ($found.Count -gt 0) {
		$markerProblems++
		Write-Host "  $target : STILL THERE: $($found -join ', ')"
	}
}
if ($markerProblems -eq 0) { Write-Host '  none of the markers is in any of the restored files: ok' }

# ---------------------------------------------------------------------------
# 3. The byte order marks and the line endings, against the manifest.
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== the byte order marks and the line endings ==='
foreach ($entry in [System.IO.File]::ReadAllLines($manifest)) {
	$parts = $entry -split '\|'
	$target = $parts[0]
	$path = Join-Path $root $target
	$bytes = [System.IO.File]::ReadAllBytes($path)
	$crlf = 0
	$lf = 0
	for ($i = 0; $i -lt $bytes.Length; $i++) {
		if ($bytes[$i] -eq 10) {
			if ($i -gt 0 -and $bytes[$i - 1] -eq 13) { $crlf++ } else { $lf++ }
		}
	}
	$bom = ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF)
	$same = ("CRLF=$crlf|LF=$lf|BOM=$bom" -eq ($parts[3] + '|' + $parts[4] + '|' + $parts[5]))
	Write-Host ("  {0,-92} {1,-40} {2} ({3} -> {4} bytes)" -f $target, "CRLF=$crlf LF=$lf BOM=$bom", $(if ($same) { 'same' } else { 'CHANGED' }), $parts[1], $bytes.Length)
}
