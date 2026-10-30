# Rebuilds the pre-L3a content of EVERY file that the L3a session read in full
# before it changed it, and compares it with the restored file.
#
# The tool results are keyed by the id of the call they belong to, because one
# assistant line can carry more than one call.
#
# The check is read only.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'

# The call line, the file it read, and the line ending the file had before the
# work (the counts of L103).
$full = @(
	@{ Line = 13; File = 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\ParticleLighting.hlsli'; Eol = "`r`n" }
	@{ Line = 43; File = 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl'; Eol = "`r`n" }
	@{ Line = 72; File = 'tools\cs-check-shaders.bat'; Eol = "`r`n" }
	@{ Line = 74; File = 'tools\gpuparticles-regression\run_all_regressions.ps1'; Eol = "`n" }
	@{ Line = 77; File = 'tools\gpuparticles-regression\run_lighting_probe.ps1'; Eol = "`r`n" }
	@{ Line = 80; File = 'tools\gpuparticles-regression\lighting_probe.hlsl'; Eol = "`r`n" }
	@{ Line = 94; File = 'tools\gpuparticles-regression\lighting_probe.cpp'; Eol = "`r`n" }
	@{ Line = 41; File = 'CommunityShaders\src\Features\GPUParticles.cpp'; Eol = "`r`n" }
)

$lines = [System.IO.File]::ReadAllLines($round1)

# The calls: by their id, with the line they are on and the file they read.
$calls = @{}
$lineNo = 0
foreach ($line in $lines) {
	$lineNo++
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message -or $message.role -ne 'assistant') { continue }
	foreach ($part in $message.content) {
		if ($part.type -ne 'toolCall' -or $part.name -ne 'read') { continue }
		$filePath = [string]$part.arguments.file_path
		if (-not $filePath) { continue }
		$relative = $filePath.Replace('/', '\')
		if ($relative.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
			$relative = $relative.Substring($root.Length).TrimStart('\')
		}
		$calls[[string]$part.id] = [PSCustomObject]@{
			Line = $lineNo
			File = $relative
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
	if (-not $calls.ContainsKey($id)) { continue }
	$results[$id] = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
}

$problems = 0

foreach ($entry in $full) {
	$file = $entry.File
	$callLine = $entry.Line

	# The reading of that file, on that line.
	$text = $null
	foreach ($id in $calls.Keys) {
		if ($calls[$id].Line -eq $callLine -and $calls[$id].File -eq $file) {
			$text = $results[$id]
			break
		}
	}
	if (-not $text) {
		Write-Host "  $file : the reading on L$callLine was not found"
		$problems++
		continue
	}

	$numbered = @{}
	$maxNumber = 0
	foreach ($readLine in ($text -split "`r?`n")) {
		if ($readLine -match '^\s*(\d+)→(.*)$') {
			$number = [int]$Matches[1]
			$numbered[$number] = $Matches[2]
			if ($number -gt $maxNumber) { $maxNumber = $number }
		}
	}
	if ($numbered.Count -eq 0) {
		Write-Host "  $file : the reading on L$callLine carries no numbered lines"
		$problems++
		continue
	}
	if ($numbered.Count -ne $maxNumber) {
		Write-Host "  $file : the reading is partial ($($numbered.Count) of $maxNumber lines)"
		continue
	}

	$rebuilt = ''
	for ($i = 1; $i -le $maxNumber; $i++) { $rebuilt += $numbered[$i] + $entry.Eol }

	$path = Join-Path $root $file
	$now = [System.IO.File]::ReadAllText($path)
	$now = $now.Replace("`r`n", "`n")
	$rebuilt = $rebuilt.Replace("`r`n", "`n")

	if ($now -ceq $rebuilt) {
		Write-Host ("  {0,-72} {1,5} lines rebuilt, identical to the restored file: ok" -f $file, $maxNumber)
	} else {
		$problems++
		$nowLines = $now -split "`n"
		$rebuiltLines = $rebuilt -split "`n"
		Write-Host ("  {0,-72} {1,5} lines rebuilt, DIFFERS" -f $file, $maxNumber)
		$shown = 0
		for ($i = 0; $i -lt [Math]::Max($nowLines.Count, $rebuiltLines.Count) -and $shown -lt 5; $i++) {
			$a = if ($i -lt $rebuiltLines.Count) { $rebuiltLines[$i] } else { '<none>' }
			$b = if ($i -lt $nowLines.Count) { $nowLines[$i] } else { '<none>' }
			if ($a -cne $b) {
				$shown++
				Write-Host ("     L{0} before | {1}" -f ($i + 1), $a)
				Write-Host ("     L{0} now    | {1}" -f ($i + 1), $b)
			}
		}
	}
}

Write-Host ''
if ($problems -eq 0) {
	Write-Host 'EVERY RESTORED FILE IS IDENTICAL TO THE READING FROM BEFORE THE L3a WORK'
} else {
	Write-Host "$problems FILES ARE NOT THE READING FROM BEFORE THE L3a WORK"
}
