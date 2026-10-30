# Finds the readings of the target files that the L3a sessions made BEFORE they
# changed them: those readings carry the pre-L3a bytes and are the independent
# cross check of the restore.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'
$round2 = Join-Path $sessionDir 'snapshots\g000000000001--ctx_345bbb95-15a5-44aa-8241-636bb131a5dd.jsonl'

# The tool results, by the id of the call they belong to.
$results = @{}
foreach ($path in @($round1, $round2)) {
	$lineNo = 0
	foreach ($line in [System.IO.File]::ReadAllLines($path)) {
		$lineNo++
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message -or $message.role -ne 'toolResult') { continue }
		$text = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
		$results[[string]$message.toolCallId] = [PSCustomObject]@{
			Source = (Split-Path -Leaf $path)
			Line = $lineNo
			Text = $text
		}
	}
}

foreach ($path in @($round1, $round2)) {
	$lineNo = 0
	foreach ($line in [System.IO.File]::ReadAllLines($path)) {
		$lineNo++
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message) { continue }
		foreach ($part in $message.content) {
			if ($part.type -ne 'toolCall') { continue }
			if ($part.name -ne 'read' -and $part.name -ne 'grep') { continue }
			$filePath = [string]$part.arguments.file_path
			if (-not $filePath) { $filePath = [string]$part.arguments.path }
			if (-not $filePath) { continue }
			$result = $results[[string]$part.id]
			if (-not $result) { continue }
			$len = if ($result.Text) { $result.Text.Length } else { 0 }
			if ($len -lt 2000) { continue }
			Write-Host ("{0} L{1} {2,-6} {3,-72} result {4} chars" -f (Split-Path -Leaf $path), $lineNo, $part.name, (Split-Path -Leaf $filePath), $len)
		}
	}
}
