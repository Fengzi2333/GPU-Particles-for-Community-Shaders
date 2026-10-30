# Extracts every edit call of the two L3a rounds, per target file, with the
# order and the failure flag. The output is a JSON file that the restore uses.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'
$round2 = Join-Path $sessionDir 'snapshots\g000000000001--ctx_345bbb95-15a5-44aa-8241-636bb131a5dd.jsonl'

# The second snapshot also holds the rollback work itself, which starts with the
# first edit of Temp\l3a-rollback\restore_l3a.ps1. Everything from there on is
# not L3a work and must not be inverted.
$rollbackStart = 300

function Get-FailedIds {
	param([string]$Path)

	$failed = @{}
	foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message -or $message.role -ne 'toolResult') { continue }
		$text = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
		if ($message.isError -or $text -match 'Could not find the exact text|File .* cannot be loaded|has not been read yet') {
			$failed[[string]$message.toolCallId] = $true
		}
	}
	return $failed
}

function Get-Calls {
	param([string]$Path, [int]$MaxLine)

	$failed = Get-FailedIds -Path $Path
	$out = @()
	$lineNo = 0
	foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
		$lineNo++
		if ($MaxLine -gt 0 -and $lineNo -gt $MaxLine) { break }
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message) { continue }
		foreach ($part in $message.content) {
			if ($part.type -ne 'toolCall') { continue }
			if ($part.name -ne 'edit' -and $part.name -ne 'write') { continue }
			$filePath = [string]$part.arguments.file_path
			if (-not $filePath) { $filePath = [string]$part.arguments.path }
			if (-not $filePath) { $filePath = [string]$part.arguments.target_file }
			$out += [PSCustomObject]@{
				Source = (Split-Path -Leaf $Path)
				Line = $lineNo
				Tool = $part.name
				FilePath = $filePath
				Old = [string]$part.arguments.old_string
				New = if ($part.name -eq 'write') { [string]$part.arguments.content } else { [string]$part.arguments.new_string }
				All = [bool]$part.arguments.replace_all
				Failed = $failed.ContainsKey([string]$part.id)
			}
		}
	}
	return $out
}

$calls = @()
$calls += Get-Calls -Path $round1 -MaxLine 0
$calls += Get-Calls -Path $round2 -MaxLine $rollbackStart

$relative = @()
foreach ($call in $calls) {
	$normalised = $call.FilePath.Replace('/', '\')
	if ($normalised.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
		$normalised = $normalised.Substring($root.Length).TrimStart('\')
	}
	$relative += [PSCustomObject]@{
		Source = $call.Source
		Line = $call.Line
		Tool = $call.Tool
		FilePath = $normalised
		Old = $call.Old
		New = $call.New
		All = $call.All
		Failed = $call.Failed
	}
}

$out = Join-Path $root 'Temp\l3a-rollback\l3a-edit-calls.json'
$relative | ConvertTo-Json -Depth 5 | Set-Content -Path $out -Encoding UTF8

Write-Host "the edit and write calls: $($relative.Count)"
$relative | Group-Object -Property FilePath | Sort-Object Count -Descending | ForEach-Object {
	$failedCount = @($_.Group | Where-Object { $_.Failed }).Count
	Write-Host ("  {0,-80} {1,3} calls, {2} failed" -f $_.Name, $_.Count, $failedCount)
}
