# Checks the restored files against the facts the L3a session recorded BEFORE it
# changed them:
#
#   L92  : the byte size and the line count of lighting_probe.cpp and
#          lighting_probe.hlsl
#   L103 : the line ending counts of all eleven files
#
# The check is read only.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'

# The facts of L92: the size in bytes and the number of lines.
$beforeSizes = @{
	'tools\gpuparticles-regression\lighting_probe.cpp' = @(87146, 1716)
	'tools\gpuparticles-regression\lighting_probe.hlsl' = @(16395, 304)
}

# The facts of L103: CRLF count and LF only count.
$beforeEndings = @{
	'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\ParticleLighting.hlsli' = @(359, 0)
	'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl' = @(644, 0)
	'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\GPUParticles.hlsli' = @(160, 0)
	'CommunityShaders\src\Features\GPUParticles.cpp' = @(7689, 0)
	'CommunityShaders\src\Features\GPUParticles.h' = @(2776, 0)
	'tools\cs-check-shaders.bat' = @(137, 0)
	'tools\gpuparticles-regression\lighting_probe.hlsl' = @(304, 0)
	'tools\gpuparticles-regression\lighting_probe.cpp' = @(1716, 0)
	'tools\gpuparticles-regression\run_lighting_probe.ps1' = @(300, 0)
	'tools\gpuparticles-regression\run_all_regressions.ps1' = @(0, 94)
	'CommunityShaders\package\SKSE\Plugins\CommunityShaders\Translations\en.json' = @(0, 2492)
}

$problems = 0

Write-Host '=== the byte size and the line count of L92 ==='
foreach ($target in $beforeSizes.Keys | Sort-Object) {
	$path = Join-Path $root $target
	$bytes = [System.IO.File]::ReadAllBytes($path)
	$text = [System.Text.Encoding]::UTF8.GetString($bytes)
	$lines = ($text -split "`r?`n").Count
	$expectedBytes = $beforeSizes[$target][0]
	$expectedLines = $beforeSizes[$target][1]
	$ok = ($bytes.Length -eq $expectedBytes -and $lines -eq $expectedLines)
	if (-not $ok) { $problems++ }
	Write-Host ("  {0,-58} {1,7} bytes (expected {2,7}), {3,5} lines (expected {4,5}) {5}" -f `
		$target, $bytes.Length, $expectedBytes, $lines, $expectedLines, $(if ($ok) { 'ok' } else { 'MISMATCH' }))
}

Write-Host ''
Write-Host '=== the line endings of L103 ==='
foreach ($target in $beforeEndings.Keys | Sort-Object) {
	$path = Join-Path $root $target
	if (-not (Test-Path $path)) {
		Write-Host "  $target : MISSING"
		$problems++
		continue
	}
	$bytes = [System.IO.File]::ReadAllBytes($path)
	$crlf = 0
	$lf = 0
	for ($i = 0; $i -lt $bytes.Length; $i++) {
		if ($bytes[$i] -eq 10) {
			if ($i -gt 0 -and $bytes[$i - 1] -eq 13) { $crlf++ } else { $lf++ }
		}
	}
	$expectedCrlf = $beforeEndings[$target][0]
	$expectedLf = $beforeEndings[$target][1]
	$ok = ($crlf -eq $expectedCrlf -and $lf -eq $expectedLf)
	if (-not $ok) { $problems++ }
	Write-Host ("  {0,-90} CRLF={1,-6} LF={2,-6} expected CRLF={3,-6} LF={4,-6} {5}" -f `
		$target, $crlf, $lf, $expectedCrlf, $expectedLf, $(if ($ok) { 'ok' } else { 'MISMATCH' }))
}

Write-Host ''
if ($problems -eq 0) {
	Write-Host 'ALL FACTS OF THE SESSION MATCH THE RESTORED FILES'
} else {
	Write-Host "$problems MISMATCHES"
}
