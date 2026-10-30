# Prints the tool result that belongs to the tool call on the given lines of
# the first snapshot. The results sit on their own lines, right after the call.

$ErrorActionPreference = 'Stop'

$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'

$wanted = @(92, 94, 96, 98, 101, 103, 72, 74, 77, 80, 169, 325)

$lines = [System.IO.File]::ReadAllLines($round1)

# The id of every call, by the line it is on.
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

$lineNo = 0
foreach ($line in $lines) {
	$lineNo++
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message -or $message.role -ne 'toolResult') { continue }
	$id = [string]$message.toolCallId
	if (-not $ids.ContainsKey($id)) { continue }
	if ($wanted -notcontains $ids[$id]) { continue }
	$text = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
	Write-Host "=== the result of the call on L$($ids[$id]) ==="
	Write-Host $text
	Write-Host ''
}
