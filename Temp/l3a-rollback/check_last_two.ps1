# The last two checks:
#   en.json             : the lines the session read before the work (L169) against
#                         the restored file
#   ParticleLighting.hlsli : the reading before the work (L13), whose format is
#                         different, against the restored file
#
# The check is read only.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'

$lines = [System.IO.File]::ReadAllLines($round1)

$ids = @{}
$lineNo = 0
foreach ($line in $lines) {
	$lineNo++
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message -or $message.role -ne 'assistant') { continue }
	foreach ($part in $message.content) {
		if ($part.type -ne 'toolCall') { continue }
		$ids[[string]$part.id] = $lineNo
	}
}

$results = @{}
$lineNo = 0
foreach ($line in $lines) {
	$lineNo++
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message -or $message.role -ne 'toolResult') { continue }
	$id = [string]$message.toolCallId
	if (-not $ids.ContainsKey($id)) { continue }
	$results[$ids[$id]] = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
}

$problems = 0

# ---------------------------------------------------------------------------
# en.json: the grep before the work (L169) gave the lines of the file.
# ---------------------------------------------------------------------------
Write-Host '=== en.json : the lines of the grep from before the work ==='
$grep = $results[169]
$before = @{}
foreach ($grepLine in ($grep -split "`r?`n")) {
	if ($grepLine -match '^en\.json:(\d+)[:-](.*)$') {
		$before[[int]$Matches[1]] = $Matches[2]
	}
}
$enPath = Join-Path $root 'CommunityShaders\package\SKSE\Plugins\CommunityShaders\Translations\en.json'
$enLines = [System.IO.File]::ReadAllLines($enPath)
$checked = 0
$diff = 0
foreach ($number in ($before.Keys | Sort-Object)) {
	if ($number -lt 1 -or $number -gt $enLines.Count) { continue }
	$checked++
	if ($enLines[$number - 1] -cne $before[$number]) {
		$diff++
		Write-Host ("     L{0} before | {1}" -f $number, $before[$number])
		Write-Host ("     L{0} now    | {1}" -f $number, $enLines[$number - 1])
	}
}
if ($diff -gt 0) { $problems++ }
Write-Host ("  {0,4} lines checked, {1} differ {2}" -f $checked, $diff, $(if ($diff -eq 0) { 'ok' } else { 'MISMATCH' }))

# ---------------------------------------------------------------------------
# ParticleLighting.hlsli: the reading before the work (L13).
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== ParticleLighting.hlsli : the reading from before the work ==='
$read = $results[13]
$first = ($read -split "`r?`n")[0]
Write-Host ("  the first line of the reading: {0}" -f $first.Substring(0, [Math]::Min(120, $first.Length)))
$numbered = @{}
foreach ($readLine in ($read -split "`r?`n")) {
	if ($readLine -match '^\s*(\d+)→(.*)$') { $numbered[[int]$Matches[1]] = $Matches[2] }
}
Write-Host ("  the numbered lines in the reading: {0}" -f $numbered.Count)
if ($numbered.Count -gt 0) {
	$hlsliPath = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\ParticleLighting.hlsli'
	$hlsliLines = [System.IO.File]::ReadAllLines($hlsliPath)
	$checked = 0
	$diff = 0
	foreach ($number in ($numbered.Keys | Sort-Object)) {
		if ($number -lt 1 -or $number -gt $hlsliLines.Count) { continue }
		$checked++
		if ($hlsliLines[$number - 1] -cne $numbered[$number]) {
			$diff++
			if ($diff -le 4) {
				Write-Host ("     L{0} before | {1}" -f $number, $numbered[$number])
				Write-Host ("     L{0} now    | {1}" -f $number, $hlsliLines[$number - 1])
			}
		}
	}
	if ($diff -gt 0) { $problems++ }
	Write-Host ("  {0,4} lines checked, {1} differ {2}" -f $checked, $diff, $(if ($diff -eq 0) { 'ok' } else { 'MISMATCH' }))
}

Write-Host ''
if ($problems -eq 0) {
	Write-Host 'THE RESTORED FILES MATCH THE READINGS FROM BEFORE THE L3a WORK'
} else {
	Write-Host "$problems CHECKS FAILED"
}
