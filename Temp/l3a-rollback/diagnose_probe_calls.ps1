# Diagnostics for the probe host restore: walks the edit calls of the probe host
# in reverse order over the file as it was before the restore, and says for every
# call whether its new text and its old text are there.
#
# It only reads.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$snapshot = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'
$messages = Join-Path $sessionDir 'messages.jsonl'
$backup = Join-Path $root 'Temp\l3a-rollback\backup\tools__gpuparticles-regression__lighting_probe.cpp'

function Get-Calls {
	param([string]$Path)

	$failed = @{}
	foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message -or $message.role -ne 'toolResult') { continue }
		$text = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
		if ($message.isError -or $text -match 'Could not find the exact text') { $failed[[string]$message.toolCallId] = $true }
	}

	$out = @()
	$lineNo = 0
	foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
		$lineNo++
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message) { continue }
		foreach ($part in $message.content) {
			if ($part.type -ne 'toolCall' -or $part.name -ne 'edit') { continue }
			$filePath = [string]$part.arguments.file_path
			if (-not $filePath -or -not $filePath.ToLowerInvariant().EndsWith('lighting_probe.cpp')) { continue }
			$out += [PSCustomObject]@{
				Source = (Split-Path -Leaf $Path)
				Line = $lineNo
				Old = [string]$part.arguments.old_string
				New = [string]$part.arguments.new_string
				All = [bool]$part.arguments.replace_all
				Failed = $failed.ContainsKey([string]$part.id)
			}
		}
	}
	return $out
}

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

$text = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($backup))
$toCrlf = $text.Contains("`r`n")
function Convert-Eol {
	param([string]$Text, [bool]$ToCrlf)
	if (-not $ToCrlf) { return $Text }
	return $Text.Replace("`r`n", "`n").Replace("`n", "`r`n")
}
$calls = @(Get-Calls -Path $snapshot) + @(Get-Calls -Path $messages)

Write-Host "the edit calls for the probe host: $($calls.Count)"
Write-Host ''
Write-Host 'the reverse walk over the file as it was before the restore:'
for ($i = $calls.Count - 1; $i -ge 0; $i--) {
	$call = $calls[$i]
	$newText = Convert-Eol -Text $call.New -ToCrlf $toCrlf
	$oldText = Convert-Eol -Text $call.Old -ToCrlf $toCrlf
	$newFound = Count-Occurrences -Haystack $text -Needle $newText
	$oldFound = Count-Occurrences -Haystack $text -Needle $oldText
	$state = if ($call.Failed) { 'failed call' } elseif ($newFound -eq 1) { 'INVERT' } elseif ($newFound -gt 1) { "INVERT x$newFound" } elseif ($oldFound -ge 1) { 'OLD IS THERE (the text was overwritten)' } else { 'NEITHER' }
	Write-Host ("  {0}:{1,-4} new={2,-4} old={3,-4} {4}  | new {5} chars, old {6} chars" -f $call.Source.Substring(0,8), $call.Line, $newFound, $oldFound, $state, $call.New.Length, $call.Old.Length)
}
