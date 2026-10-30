# Lists the shell commands of the two L3a rounds that touch the target files, so
# that the changes that were made outside the edit tool can be inverted too.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round1 = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'
$round2 = Join-Path $sessionDir 'snapshots\g000000000001--ctx_345bbb95-15a5-44aa-8241-636bb131a5dd.jsonl'

$needles = @(
	'GPUParticles.cpp', 'GPUParticles.h', 'RenderPS.hlsl', 'ParticleLighting.hlsli',
	'en.json', 'cs-check-shaders.bat', 'lighting_probe.cpp', 'lighting_probe.hlsl',
	'run_lighting_probe.ps1', 'run_all_regressions.ps1'
)

function Get-ShellCalls {
	param([string]$Path, [int]$MaxLine)

	$out = @()
	$lineNo = 0
	foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
		$lineNo++
		if ($MaxLine -gt 0 -and $lineNo -gt $MaxLine) { break }
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message) { continue }
		foreach ($part in $message.content) {
			if ($part.type -ne 'toolCall' -or $part.name -ne 'bash') { continue }
			$command = [string]$part.arguments.command
			if (-not $command) { continue }
			$hit = $false
			foreach ($needle in $needles) {
				if ($command.Contains($needle)) { $hit = $true; break }
			}
			if (-not $hit) { continue }
			$out += [PSCustomObject]@{
				Source = (Split-Path -Leaf $Path)
				Line = $lineNo
				Command = $command
			}
		}
	}
	return $out
}

$calls = @()
$calls += Get-ShellCalls -Path $round1 -MaxLine 0
$calls += Get-ShellCalls -Path $round2 -MaxLine 300

Write-Host "the shell commands that touch a target file: $($calls.Count)"
$calls | ForEach-Object {
	Write-Host ("=== {0} L{1} ===" -f $_.Source, $_.Line)
	Write-Host $_.Command
	Write-Host ''
}
