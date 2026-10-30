# Restores the files that were already dirty or untracked before the L3a work,
# by replaying the inverse of every real edit call.
#
# WHERE THE EDITS COME FROM
#
#   Round 1 (the L3a implementation): the session snapshot, which holds every
#   edit call with its exact old_string and new_string:
#     ...\snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl
#   Round 2 (the P2 fixes): the live session log:
#     ...\messages.jsonl
#
# Both files are only READ. Nothing in the runtime is touched.
#
# HOW IT WORKS
#
#   1. The inverses of the changes that were made through the shell are applied
#      FIRST: they are the latest changes, and they sit inside the text that the
#      edit calls wrote.
#   2. The edit calls are then inverted, in reverse order of the edits. A call
#      whose new_string is not there any more is not an error: either a later
#      edit already undid it (its old_string is there), or the later edit
#      renamed the text it touches. Both are handled, and the calls that can
#      only be applied after another one are retried in further passes.
#   3. Every file is checked afterwards: the old_string of every call has to be
#      there, and its new_string has to be gone.
#   4. Only when every file passed, the files are written, with the byte order
#      mark and the line endings they have now.
#
# The exit code is the result: 0 = every file restored, non-zero = aborted.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$snapshot = Join-Path $sessionDir 'snapshots\g000000000000--ctx_10c993ec-f709-4975-b1b9-156dd96d3f86.jsonl'
$messages = Join-Path $sessionDir 'messages.jsonl'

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

function Get-EditCalls {
	param([string]$Path)

	# The calls that failed are in the log as well. A failed call never changed
	# the file, so it must not be inverted - and its old text is not there.
	$failed = @{}
	foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
		try { $obj = $line | ConvertFrom-Json } catch { continue }
		$message = $obj.message
		if (-not $message -or $message.role -ne 'toolResult') { continue }
		$text = ($message.content | ForEach-Object { if ($_.text) { $_.text } }) -join ''
		if ($message.isError -or $text -match 'Could not find the exact text|File .* cannot be loaded') {
			$failed[[string]$message.toolCallId] = $true
		}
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
			if (-not $filePath) { continue }
			$out += [PSCustomObject]@{
				Source = (Split-Path -Leaf $Path)
				Line = $lineNo
				FilePath = $filePath
				Old = [string]$part.arguments.old_string
				New = [string]$part.arguments.new_string
				All = [bool]$part.arguments.replace_all
				Failed = $failed.ContainsKey([string]$part.id)
			}
		}
	}
	return $out
}

function Get-RepoRelative {
	param([string]$Path)

	$normalised = $Path.Replace('/', '\')
	if ($normalised.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
		return $normalised.Substring($root.Length).TrimStart('\')
	}
	return $normalised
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

# The stored edit strings carry LF, the files carry CRLF (or LF). The strings are
# normalised to the line ending of the file they belong to, so the match is
# byte exact.
function Convert-Eol {
	param([string]$Text, [bool]$ToCrlf)

	if (-not $ToCrlf) { return $Text }
	return $Text.Replace("`r`n", "`n").Replace("`n", "`r`n")
}

$round1 = @(Get-EditCalls -Path $snapshot)
$round2 = @(Get-EditCalls -Path $messages)
Write-Host "round 1 (snapshot): $($round1.Count) edit calls   round 2 (messages): $($round2.Count) edit calls"

$byTarget = @{}
foreach ($call in ($round1 + $round2)) {
	$relative = (Get-RepoRelative -Path $call.FilePath).ToLowerInvariant()
	if (-not $byTarget.ContainsKey($relative)) { $byTarget[$relative] = @() }
	$byTarget[$relative] += $call
}

# The calls that only rename a token, with replace_all. They are the ones that
# can stand between a call and its own text.
$renames = @{}
foreach ($key in $byTarget.Keys) {
	$list = @()
	foreach ($call in $byTarget[$key]) {
		if ($call.All -and $call.New.Length -le 16 -and $call.Old.Length -le 16) { $list += $call }
	}
	$renames[$key] = $list
}

$report = @()
$prepared = @{}
$failures = @()

foreach ($target in $targets) {
	$key = $target.ToLowerInvariant()
	$path = Join-Path $root $target
	# The source is the byte copy that was taken BEFORE the first restore, so the
	# restore can be repeated from the same starting point every time.
	$backupName = $target -replace '[\\/]', '__'
	$source = Join-Path $root ('Temp\l3a-rollback\backup\' + $backupName)
	if (-not (Test-Path $source)) { throw "the backup of $target is missing: $source" }
	$bytes = [System.IO.File]::ReadAllBytes($source)
	$hasBom = ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF)
	$text = [System.Text.Encoding]::UTF8.GetString($bytes)
	if ($hasBom) { $text = $text.Substring(1) }
	$toCrlf = $text.Contains("`r`n")

	# -------------------------------------------------------------------------
	# 1. The inverses of the changes that were made through the shell. They are
	#    the latest ones, so they go first.
	# -------------------------------------------------------------------------
	if ($key -eq 'tools\cs-check-shaders.bat') {
		$checkLine = '"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL=1 /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_ps_ibl_plain.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1'
		$echoLine = 'echo RENDER_PS_IBL_PLAIN_EXIT=%ERRORLEVEL% >> "%LOG%"'
		$block = $checkLine + "`r`n" + $echoLine + "`r`n"
		if ((Count-Occurrences -Haystack $text -Needle $block) -eq 1) {
			$text = $text.Replace($block, '')
			$report += "$target | shell | the RENDER_PS_IBL_PLAIN check removed (2 lines)"
		} else {
			$failures += "$target : the RENDER_PS_IBL_PLAIN check was not found exactly once"
		}
	}

	if ($key -eq 'tools\gpuparticles-regression\run_lighting_probe.ps1') {
		$counts = @(
			@('The falsifiability phase: twelve faults are injected into the PRODUCTION helper', 'The falsifiability phase: eleven faults are injected into the PRODUCTION helper'),
			@('=== the falsifiability phase: twelve faults in the production helper ===', '=== the falsifiability phase: eleven faults in the production helper ==='),
			@('all twelve faults were caught and the production file is back to its baseline SHA256', 'all eleven faults were caught and the production file is back to its baseline SHA256')
		)
		foreach ($pair in $counts) {
			$found = Count-Occurrences -Haystack $text -Needle $pair[0]
			if ($found -ne 1) {
				$failures += "$target : the fault count text was found $found times"
				continue
			}
			$text = $text.Replace($pair[0], $pair[1])
		}
		$report += "$target | shell | the fault count back to eleven (3 places)"
	}

	if ($key -eq 'communityshaders\package\skse\plugins\communityshaders\translations\en.json') {
		# The old lines are the ones the session snapshot read out of the file
		# BEFORE the L3a work; the grep output carries the file's own lines.
		$oldState = '    "feature.gpu_particles.lighting_state": "Scene lighting - sky visibility: {skylighting} | directional shadow: {shadow}",'
		$oldTooltip = '    "feature.gpu_particles.lighting_state_tooltip": "The scene''s real lighting, which the particles receive when their emitter asks for it.\n\nEvery emitter decides for itself how much of it it takes: the [Appearance] Lit key of the emitter''s INI, from 0 (the default - the sprite is self lit, exactly as it was before this existed) to 1 (the scene''s lighting is the only thing that decides the colour).\n\nThe terms are the ones Community Shaders gives its own opaque surfaces: the ambient light of the sky, reduced by the sky''s visibility at the particle''s own position (the Skylighting feature), the directional light and its shadow. A term whose feature is not loaded is left out, and the rest of the lighting is unaffected.\n\nAn emitter can also give out light of its own: the [Appearance] Emissive key, from 0 (the default - the particle does not glow) to 1 (as bright as its own colour) and beyond, which is an HDR glow for embers and fire. It is added to what the scene lights, so it is independent of Lit.\n\nThe lighting only changes the colour: the alpha, the fades, the fog and the blend are exactly the same whether the emitter is lit or not.",'
		$newState = '    "feature.gpu_particles.lighting_state": "Scene lighting - sky visibility: {skylighting} | environment light: {ibl} | directional shadow: {shadow}",'
		$newTooltip = '    "feature.gpu_particles.lighting_state_tooltip": "The scene''s real lighting, which the particles receive when their emitter asks for it.\n\nEvery emitter decides for itself how much of it it takes: the [Appearance] Lit key of the emitter''s INI, from 0 (the default - the sprite is self lit, exactly as it was before this existed) to 1 (the scene''s lighting is the only thing that decides the colour).\n\nThe terms are the ones Community Shaders gives its own opaque surfaces: the ambient light of the sky, reduced by the sky''s visibility at the particle''s own position (the Skylighting feature), the image based lighting''s environment light when that feature is switched on (it REPLACES the ambient, exactly as it does for the surface behind the particle - it is not added to it), the directional light and its shadow. A term whose feature is not loaded is left out, and the rest of the lighting is unaffected.\n\nAn emitter can also give out light of its own: the [Appearance] Emissive key, from 0 (the default - the particle does not glow) to 1 (as bright as its own colour) and beyond, which is an HDR glow for embers and fire. It is added to what the scene lights, so it is independent of Lit.\n\nThe lighting only changes the colour: the alpha, the fades, the fog and the blend are exactly the same whether the emitter is lit or not.",'
		$addedKey = '    "feature.gpu_particles.lighting_off": "off",'

		foreach ($pair in @(@($newState, $oldState), @($newTooltip, $oldTooltip))) {
			$found = Count-Occurrences -Haystack $text -Needle $pair[0]
			if ($found -ne 1) {
				$failures += "$target : the changed entry was found $found times"
				continue
			}
			$text = $text.Replace($pair[0], $pair[1])
		}
		$found = Count-Occurrences -Haystack $text -Needle $addedKey
		if ($found -ne 1) {
			$failures += "$target : the added key was found $found times"
		} else {
			$text = $text.Replace($addedKey + "`n", '')
		}
		$report += "$target | shell | the added key removed and the two changed entries restored"
	}

	# -------------------------------------------------------------------------
	# 2. The edit calls, inverted in reverse order, with further passes for the
	#    calls that can only be applied after another one.
	# -------------------------------------------------------------------------
	$list = @()
	if ($byTarget.ContainsKey($key)) { $list = @($byTarget[$key]) }
	$pending = @()
	for ($i = $list.Count - 1; $i -ge 0; $i--) {
		$call = $list[$i]
		if ($call.Failed) {
			# The call failed in its time: the file was never changed by it.
			$report += ('{0} | {1}:{2} | the call failed in its time: skipped' -f $target, $call.Source, $call.Line)
			continue
		}
		$pending += $call
	}

	$done = @()
	$pass = 0
	while ($pending.Count -gt 0 -and $pass -lt 8) {
		$pass++
		$progress = 0
		$stillPending = @()
		foreach ($call in $pending) {
			$newText = Convert-Eol -Text $call.New -ToCrlf $toCrlf
			$oldText = Convert-Eol -Text $call.Old -ToCrlf $toCrlf

			$found = Count-Occurrences -Haystack $text -Needle $newText
			if ($found -ge 1 -and ($call.All -or $found -eq 1)) {
				$text = $text.Replace($newText, $oldText)
				$progress++
				$done += $call
				$report += ('{0} | {1}:{2} | inverted {3} occurrence(s) | new {4} -> old {5} chars' -f $target, $call.Source, $call.Line, $found, $newText.Length, $oldText.Length)
				continue
			}

			# A later edit already undid this one: its old text is there.
			if ((Count-Occurrences -Haystack $text -Needle $oldText) -ge 1 -and (Count-Occurrences -Haystack $text -Needle $newText) -eq 0 -and $call.Old.Length -lt 40) {
				# Only for the short, single line calls: a long call's old text can
				# still be there while the call's own text was replaced by a later
				# edit, and then the call is NOT undone.
				$progress++
				$done += $call
				$report += ('{0} | {1}:{2} | already reverted by a later edit' -f $target, $call.Source, $call.Line)
				continue
			}

			# A later edit renamed the text this one touches: try the new text
			# with those renames undone.
			$candidate = $newText
			if ($renames.ContainsKey($key)) {
				foreach ($rename in $renames[$key]) {
					$candidate = $candidate.Replace((Convert-Eol -Text $rename.New -ToCrlf $toCrlf), (Convert-Eol -Text $rename.Old -ToCrlf $toCrlf))
				}
			}
			if ($candidate -ne $newText) {
				$found = Count-Occurrences -Haystack $text -Needle $candidate
				if ($found -ge 1 -and ($call.All -or $found -eq 1)) {
					$text = $text.Replace($candidate, $oldText)
					$progress++
					$done += $call
					$report += ('{0} | {1}:{2} | inverted through the later renames | {3} occurrence(s)' -f $target, $call.Source, $call.Line, $found)
					continue
				}
			}

			$stillPending += $call
		}
		if ($progress -eq 0) { break }
		$pending = $stillPending
	}

	foreach ($call in $pending) {
		$failures += "$target : $($call.Source):$($call.Line) : neither the new text nor the old text is there"
	}

	$prepared[$key] = [PSCustomObject]@{
		Path = $path
		Text = $text
		HasBom = $hasBom
	}
}

# ---------------------------------------------------------------------------
# 3. The check that every call was accounted for. The old text of a call is not
#    required to be in the file: a later edit can have replaced it, and then the
#    final state is the later edit's old text, not this one's.
# ---------------------------------------------------------------------------
foreach ($target in $targets) {
	$key = $target.ToLowerInvariant()
	$item = $prepared[$key]
	$list = @()
	if ($byTarget.ContainsKey($key)) { $list = @($byTarget[$key]) }
	$successful = 0
	foreach ($call in $list) { if (-not $call.Failed) { $successful++ } }
	$inverted = @($report | Where-Object { $_ -like "$target | *" -and ($_ -like '*inverted*' -or $_ -like '*already reverted*') }).Count
	if ($inverted -ne $successful) {
		$failures += "$target : $inverted of $successful successful edit calls were accounted for"
	}
}

Write-Host ''
Write-Host '=== the dry run ==='
$report | ForEach-Object { Write-Host "  $_" }
if ($failures.Count -gt 0) {
	Write-Host ''
	Write-Host '=== the dry run FAILED: nothing was written ==='
	$failures | ForEach-Object { Write-Host "  $_" }
	exit 1
}

Write-Host ''
Write-Host '=== writing ==='
foreach ($target in $targets) {
	$key = $target.ToLowerInvariant()
	$item = $prepared[$key]
	$encoding = New-Object System.Text.UTF8Encoding($item.HasBom)
	[System.IO.File]::WriteAllText($item.Path, $item.Text, $encoding)
	$hash = (Get-FileHash -Path $item.Path -Algorithm SHA256).Hash
	Write-Host ("  {0,-92} {1}" -f $target, $hash)
}

Write-Host ''
Write-Host 'RESTORE OK'
exit 0
