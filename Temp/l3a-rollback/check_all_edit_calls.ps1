# Verifies every restored file against EVERY edit call of the two L3a rounds:
# the new text of a call must be gone from the file, the old text must be there.
#
# The calls come from both snapshots:
#   round 1 : g000000000000 (the L3a implementation)
#   round 2 : g000000000001, up to the line where the rollback work starts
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

function Get-RepoRelative {
	param([string]$Path)
	$normalised = $Path.Replace('/', '\')
	if ($normalised.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
		return $normalised.Substring($root.Length).TrimStart('\')
	}
	return $normalised
}

function Get-Calls {
	param([string]$Path, [int]$MaxLine)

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

	$out = @()
	$lineNo = 0
	foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
		$lineNo++
		if ($MaxLine -gt 0 -and $lineNo -gt $MaxLine) { break }
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message) { continue }
		foreach ($part in $message.content) {
			if ($part.type -ne 'toolCall' -or $part.name -ne 'edit') { continue }
			$filePath = [string]$part.arguments.file_path
			if (-not $filePath) { continue }
			$out += [PSCustomObject]@{
				Source = (Split-Path -Leaf $Path)
				Line = $lineNo
				File = (Get-RepoRelative -Path $filePath).ToLowerInvariant()
				Old = [string]$part.arguments.old_string
				New = [string]$part.arguments.new_string
				All = [bool]$part.arguments.replace_all
				Failed = $failed.ContainsKey([string]$part.id)
			}
		}
	}
	return $out
}

$calls = @()
$calls += Get-Calls -Path $round1 -MaxLine 0
$calls += Get-Calls -Path $round2 -MaxLine 300

function Convert-Eol {
	param([string]$Text, [bool]$ToCrlf)
	if (-not $ToCrlf) { return $Text }
	return $Text.Replace("`r`n", "`n").Replace("`n", "`r`n")
}

$problems = 0

foreach ($target in $targets) {
	$key = $target.ToLowerInvariant()
	$list = @($calls | Where-Object { $_.File -eq $key })
	if ($list.Count -eq 0) {
		Write-Host "  $target : no edit call in the logs"
		continue
	}

	$path = Join-Path $root $target
	$bytes = [System.IO.File]::ReadAllBytes($path)
	$text = [System.Text.Encoding]::UTF8.GetString($bytes)
	if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) { $text = $text.Substring(1) }
	$toCrlf = $text.Contains("`r`n")

	$newGone = 0
	$newThere = @()
	$oldThere = 0
	$oldGone = @()
	foreach ($call in $list) {
		if ($call.Failed) { continue }
		$newText = Convert-Eol -Text $call.New -ToCrlf $toCrlf
		$oldText = Convert-Eol -Text $call.Old -ToCrlf $toCrlf
		if ($newText -and $text.Contains($newText)) {
			$newThere += "$($call.Source):$($call.Line)"
		} else {
			$newGone++
		}
		if ($oldText -and $text.Contains($oldText)) {
			$oldThere++
		} else {
			$oldGone += "$($call.Source):$($call.Line)"
		}
	}

	$ok = ($newThere.Count -eq 0)
	if (-not $ok) { $problems++ }
	Write-Host ("  {0,-70} {1,3} calls | the new text gone {2,3} | the old text there {3,3} {4}" -f `
		$target, $list.Count, $newGone, $oldThere, $(if ($ok) { 'ok' } else { 'NEW TEXT LEFT' }))
	foreach ($where in $newThere) { Write-Host "      the new text is still there: $where" }
	foreach ($where in $oldGone) { Write-Host "      the old text is not there (a later call replaced it): $where" }
}

Write-Host ''
if ($problems -eq 0) {
	Write-Host 'NO RESTORED FILE CARRIES THE TEXT THAT A L3a EDIT CALL WROTE'
} else {
	Write-Host "$problems FILES STILL CARRY THE TEXT OF A L3a EDIT CALL"
}
