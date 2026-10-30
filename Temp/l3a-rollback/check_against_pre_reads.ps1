# Cross checks the restored files against the file contents the L3a session READ
# BEFORE it changed them. The read results of the first snapshot carry the
# pre-L3a lines with their numbers, so the restored files can be compared line
# by line with them.
#
# The check is read only.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'

# The calls whose result holds the file: line number of the call, and the file.
$readings = @(
	@{ Line = 72; File = 'tools\cs-check-shaders.bat' }
	@{ Line = 74; File = 'tools\gpuparticles-regression\run_all_regressions.ps1' }
	@{ Line = 77; File = 'tools\gpuparticles-regression\run_lighting_probe.ps1' }
	@{ Line = 80; File = 'tools\gpuparticles-regression\lighting_probe.hlsl' }
	@{ Line = 94; File = 'tools\gpuparticles-regression\lighting_probe.cpp' }
	@{ Line = 13; File = 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\ParticleLighting.hlsli' }
	@{ Line = 43; File = 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl' }
	@{ Line = 41; File = 'CommunityShaders\src\Features\GPUParticles.cpp' }
)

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

foreach ($reading in $readings) {
	$file = $reading.File
	$callLine = $reading.Line
	$text = $results[$callLine]
	if (-not $text) {
		Write-Host "  $file : the result of the call on L$callLine was not found"
		$problems++
		continue
	}

	# The read result lines look like "   123→the line".
	$expected = @{}
	foreach ($readLine in ($text -split "`r?`n")) {
		if ($readLine -match '^\s*(\d+)→(.*)$') {
			$expected[[int]$Matches[1]] = $Matches[2]
		}
	}
	if ($expected.Count -eq 0) {
		Write-Host "  $file : the result of L$callLine carries no numbered lines"
		$problems++
		continue
	}

	$path = Join-Path $root $file
	$actual = [System.IO.File]::ReadAllLines($path)
	$checked = 0
	$mismatch = 0
	$firstBad = $null
	foreach ($number in ($expected.Keys | Sort-Object)) {
		if ($number -lt 1 -or $number -gt $actual.Count) { continue }
		$checked++
		if ($actual[$number - 1] -cne $expected[$number]) {
			$mismatch++
			if (-not $firstBad) {
				$firstBad = [PSCustomObject]@{
					Number = $number
					Before = $expected[$number]
					Now = $actual[$number - 1]
				}
			}
		}
	}
	$ok = ($mismatch -eq 0)
	if (-not $ok) { $problems++ }
	Write-Host ("  {0,-70} {1,5} lines checked, {2} differ {3}" -f $file, $checked, $mismatch, $(if ($ok) { 'ok' } else { 'MISMATCH' }))
	if ($firstBad) {
		Write-Host ("     L{0} before | {1}" -f $firstBad.Number, $firstBad.Before)
		Write-Host ("     L{0} now    | {1}" -f $firstBad.Number, $firstBad.Now)
	}
}

Write-Host ''
if ($problems -eq 0) {
	Write-Host 'EVERY READ BEFORE THE L3a WORK MATCHES THE RESTORED FILES'
} else {
	Write-Host "$problems FILES DIFFER FROM THE READING BEFORE THE L3a WORK"
}
