# The final verification of the rollback.
#
# It uses the facts the L3a sessions themselves recorded BEFORE they changed
# anything:
#
#   1. the readings of the files (the tool results of the read calls that come
#      before the first edit of that file): every line of them is compared with
#      the restored file
#   2. the byte size and the line count of L92
#   3. the line ending counts of L103
#   4. every edit call of both rounds: the text it wrote must be gone, the text
#      it replaced must be there
#
# The check is read only.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'
$round2 = Join-Path $sessionDir 'snapshots\g000000000001--ctx_345bbb95-15a5-44aa-8241-636bb131a5dd.jsonl'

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

# The first edit of each file, per round: the readings before it are pre-L3a.
$firstEdit = @{
	'communityshaders\features\gpuparticles\shaders\gpuparticles\particlelighting.hlsli' = 105
	'communityshaders\features\gpuparticles\shaders\gpuparticles\renderps.hlsl' = 133
	'communityshaders\src\features\gpuparticles.cpp' = 147
	'communityshaders\src\features\gpuparticles.h' = 167
	'tools\cs-check-shaders.bat' = 184
	'tools\gpuparticles-regression\lighting_probe.hlsl' = 219
	'tools\gpuparticles-regression\lighting_probe.cpp' = 233
	'tools\gpuparticles-regression\run_lighting_probe.ps1' = 299
	'tools\gpuparticles-regression\run_all_regressions.ps1' = 244
}

# L92: the byte size and the line count, before the work.
$beforeSizes = @{
	'tools\gpuparticles-regression\lighting_probe.cpp' = @(87146, 1716)
	'tools\gpuparticles-regression\lighting_probe.hlsl' = @(16395, 304)
}

# L103: the line ending counts, before the work.
$beforeEndings = @{
	'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\ParticleLighting.hlsli' = @(359, 0)
	'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl' = @(644, 0)
	'CommunityShaders\src\Features\GPUParticles.cpp' = @(7689, 0)
	'CommunityShaders\src\Features\GPUParticles.h' = @(2776, 0)
	'tools\cs-check-shaders.bat' = @(137, 0)
	'tools\gpuparticles-regression\lighting_probe.hlsl' = @(304, 0)
	'tools\gpuparticles-regression\lighting_probe.cpp' = @(1716, 0)
	'tools\gpuparticles-regression\run_lighting_probe.ps1' = @(300, 0)
	'tools\gpuparticles-regression\run_all_regressions.ps1' = @(0, 94)
	'CommunityShaders\package\SKSE\Plugins\CommunityShaders\Translations\en.json' = @(0, 2492)
}

function Get-RepoRelative {
	param([string]$Path)
	$normalised = $Path.Replace('/', '\')
	if ($normalised.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
		return $normalised.Substring($root.Length).TrimStart('\')
	}
	return $normalised
}

function Convert-Eol {
	param([string]$Text, [bool]$ToCrlf)
	if (-not $ToCrlf) { return $Text }
	return $Text.Replace("`r`n", "`n").Replace("`n", "`r`n")
}

$problems = 0

# ---------------------------------------------------------------------------
# The calls and the results of the first snapshot.
# ---------------------------------------------------------------------------
$lines = [System.IO.File]::ReadAllLines($round1)

$readCalls = @{}
$editCalls = @()
$lineNo = 0
foreach ($line in $lines) {
	$lineNo++
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message -or $message.role -ne 'assistant') { continue }
	foreach ($part in $message.content) {
		if ($part.type -ne 'toolCall') { continue }
		if ($part.name -eq 'read') {
			$path = [string]$part.arguments.path
			if (-not $path) { continue }
			$readCalls[[string]$part.id] = [PSCustomObject]@{
				Line = $lineNo
				File = (Get-RepoRelative -Path $path)
			}
		} elseif ($part.name -eq 'edit') {
			$editCalls += [PSCustomObject]@{
				Line = $lineNo
				File = (Get-RepoRelative -Path ([string]$part.arguments.file_path)).ToLowerInvariant()
				Old = [string]$part.arguments.old_string
				New = [string]$part.arguments.new_string
			}
		}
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
	if (-not $readCalls.ContainsKey($id)) { continue }
	$results[$id] = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
}

# ---------------------------------------------------------------------------
# 1. The readings from before the work.
# ---------------------------------------------------------------------------
Write-Host '=== 1. the readings from before the L3a work ==='
$byFile = @{}
foreach ($id in $readCalls.Keys) {
	$call = $readCalls[$id]
	if (-not $results.ContainsKey($id)) { continue }
	$key = $call.File.ToLowerInvariant()
	if (-not $byFile.ContainsKey($key)) { $byFile[$key] = @() }
	$byFile[$key] += [PSCustomObject]@{ Call = $call; Text = $results[$id] }
}

foreach ($target in $targets) {
	$key = $target.ToLowerInvariant()
	if (-not $byFile.ContainsKey($key)) {
		Write-Host "  $target : no reading in the log"
		continue
	}
	$path = Join-Path $root $target
	$now = [System.IO.File]::ReadAllLines($path)
	$checked = 0
	$diff = 0
	$before = $null
	foreach ($entry in $byFile[$key]) {
		# Only the readings that come before the first edit of the file.
		if ($firstEdit.ContainsKey($key) -and $entry.Call.Line -gt $firstEdit[$key]) { continue }
		$numbered = @{}
		foreach ($readLine in ($entry.Text -split "`r?`n")) {
			if ($readLine -match '^\s*(\d+)→(.*)$') { $numbered[[int]$Matches[1]] = $Matches[2] }
		}
		if ($numbered.Count -eq 0) { continue }
		foreach ($number in ($numbered.Keys | Sort-Object)) {
			if ($number -lt 1 -or $number -gt $now.Count) { continue }
			$checked++
			if ($now[$number - 1] -cne $numbered[$number]) {
				$diff++
				if (-not $before) {
					$before = [PSCustomObject]@{ Number = $number; Was = $numbered[$number]; Now = $now[$number - 1] }
				}
			}
		}
	}
	if ($checked -eq 0) {
		Write-Host "  $target : no line of the reading could be compared"
		continue
	}
	if ($diff -gt 0) { $problems++ }
	Write-Host ("  {0,-70} {1,5} lines compared, {2} differ {3}" -f $target, $checked, $diff, $(if ($diff -eq 0) { 'ok' } else { 'MISMATCH' }))
	if ($before) {
		Write-Host ("     L{0} before | {1}" -f $before.Number, $before.Was)
		Write-Host ("     L{0} now    | {1}" -f $before.Number, $before.Now)
	}
}

# ---------------------------------------------------------------------------
# 2. The byte size and the line count of L92.
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== 2. the byte size and the line count from before the work ==='
foreach ($target in ($beforeSizes.Keys | Sort-Object)) {
	$path = Join-Path $root $target
	$bytes = [System.IO.File]::ReadAllBytes($path)
	$text = [System.Text.Encoding]::UTF8.GetString($bytes)
	$lines2 = ($text -split "`r`n").Count - 1
	$expectedBytes = $beforeSizes[$target][0]
	$expectedLines = $beforeSizes[$target][1]
	$ok = ($bytes.Length -eq $expectedBytes -and $lines2 -eq $expectedLines)
	if (-not $ok) { $problems++ }
	Write-Host ("  {0,-58} {1,7} bytes (expected {2,7}), {3,5} lines (expected {4,5}) {5}" -f `
		$target, $bytes.Length, $expectedBytes, $lines2, $expectedLines, $(if ($ok) { 'ok' } else { 'MISMATCH' }))
}

# ---------------------------------------------------------------------------
# 3. The line endings of L103.
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== 3. the line endings from before the work ==='
foreach ($target in ($beforeEndings.Keys | Sort-Object)) {
	$path = Join-Path $root $target
	$bytes = [System.IO.File]::ReadAllBytes($path)
	$crlf = 0
	$lf = 0
	for ($i = 0; $i -lt $bytes.Length; $i++) {
		if ($bytes[$i] -eq 10) {
			if ($i -gt 0 -and $bytes[$i - 1] -eq 13) { $crlf++ } else { $lf++ }
		}
	}
	$ok = ($crlf -eq $beforeEndings[$target][0] -and $lf -eq $beforeEndings[$target][1])
	if (-not $ok) { $problems++ }
	Write-Host ("  {0,-90} CRLF={1,-6} LF={2,-6} expected CRLF={3,-6} LF={4,-6} {5}" -f `
		$target, $crlf, $lf, $beforeEndings[$target][0], $beforeEndings[$target][1], $(if ($ok) { 'ok' } else { 'MISMATCH' }))
}

# ---------------------------------------------------------------------------
# 4. Every edit call of both rounds.
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== 4. the edit calls of both rounds ==='

# The failed calls are in the log as well: they never changed the file.
$failed = @{}
foreach ($path in @($round1, $round2)) {
	foreach ($line in [System.IO.File]::ReadAllLines($path)) {
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message -or $message.role -ne 'toolResult') { continue }
		$text = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
		if ($message.isError -or $text -match 'Could not find the exact text|File .* cannot be loaded|has not been read yet') {
			$failed[[string]$message.toolCallId] = $true
		}
	}
}

$allEdits = @()
$lineNo = 0
foreach ($line in [System.IO.File]::ReadAllLines($round1)) {
	$lineNo++
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message) { continue }
	foreach ($part in $message.content) {
		if ($part.type -ne 'toolCall' -or $part.name -ne 'edit') { continue }
		$filePath = [string]$part.arguments.file_path
		if (-not $filePath) { continue }
		$allEdits += [PSCustomObject]@{
			Where = "round1:$lineNo"
			File = (Get-RepoRelative -Path $filePath).ToLowerInvariant()
			Old = [string]$part.arguments.old_string
			New = [string]$part.arguments.new_string
			Failed = $failed.ContainsKey([string]$part.id)
		}
	}
}
$lineNo = 0
foreach ($line in [System.IO.File]::ReadAllLines($round2)) {
	$lineNo++
	if ($lineNo -gt 300) { break }
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message) { continue }
	foreach ($part in $message.content) {
		if ($part.type -ne 'toolCall' -or $part.name -ne 'edit') { continue }
		$filePath = [string]$part.arguments.file_path
		if (-not $filePath) { continue }
		$allEdits += [PSCustomObject]@{
			Where = "round2:$lineNo"
			File = (Get-RepoRelative -Path $filePath).ToLowerInvariant()
			Old = [string]$part.arguments.old_string
			New = [string]$part.arguments.new_string
			Failed = $failed.ContainsKey([string]$part.id)
		}
	}
}

foreach ($target in $targets) {
	$key = $target.ToLowerInvariant()
	$list = @($allEdits | Where-Object { $_.File -eq $key })
	if ($list.Count -eq 0) { continue }
	$path = Join-Path $root $target
	$bytes = [System.IO.File]::ReadAllBytes($path)
	$text = [System.Text.Encoding]::UTF8.GetString($bytes)
	if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) { $text = $text.Substring(1) }
	$toCrlf = $text.Contains("`r`n")
	$newGone = 0
	$newLeft = @()
	foreach ($call in $list) {
		if ($call.Failed) { continue }
		$newText = Convert-Eol -Text $call.New -ToCrlf $toCrlf
		$oldText = Convert-Eol -Text $call.Old -ToCrlf $toCrlf
		# A call whose old text is there has been undone. Its new text can still be
		# found in the file: a call that only dropped a line ending has a new text
		# that is a part of its old text.
		if ($oldText -and $text.Contains($oldText)) { $newGone++; continue }
		if ($newText -and $text.Contains($newText)) { $newLeft += $call.Where } else { $newGone++ }
	}
	if ($newLeft.Count -gt 0) { $problems++ }
	Write-Host ("  {0,-70} {1,3} calls, the text they wrote is gone {2,3} {3}" -f `
		$target, $list.Count, $newGone, $(if ($newLeft.Count -eq 0) { 'ok' } else { 'LEFT: ' + ($newLeft -join ', ') }))
}

Write-Host ''
if ($problems -eq 0) {
	Write-Host 'EVERY CHECK PASSED: THE RESTORED FILES ARE THE STATE FROM BEFORE THE L3a WORK'
} else {
	Write-Host "$problems CHECKS FAILED"
}
