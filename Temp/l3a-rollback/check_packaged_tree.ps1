# Compares the packaged shader trees with the source trees, file by file.
# The packaged tree is a merge of package\Shaders and features\<Feature>\Shaders.
#
# The check is read only.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'

# The source file of every packaged file, by its path in the packaged tree.
$map = @{}

$packageRoot = Join-Path $root 'CommunityShaders\package\Shaders'
foreach ($file in (Get-ChildItem $packageRoot -Recurse -File)) {
	$rel = $file.FullName.Substring($packageRoot.Length).TrimStart('\')
	$map[$rel] = $file.FullName
}

$featuresRoot = Join-Path $root 'CommunityShaders\features'
foreach ($file in (Get-ChildItem $featuresRoot -Recurse -File)) {
	$rel = $file.FullName.Substring($featuresRoot.Length).TrimStart('\')
	$parts = $rel -split '\\'
	# features\<Feature>\Shaders\<rest>  ->  <Feature>\<rest>
	if ($parts.Count -ge 3 -and $parts[1] -eq 'Shaders') {
		$rest = ($parts[2..($parts.Count - 1)]) -join '\'
		$key = "$($parts[0])\$rest"
	} else {
		$key = $rel
	}
	if (-not $map.ContainsKey($key)) { $map[$key] = $file.FullName }
}

$trees = @(
	'CommunityShaders\build\ALL\aio\Shaders',
	'CommunityShaders\build\ALL\aio-no-gpuparticles\Shaders',
	'CommunityShaders\build\ALL\zip\Shaders'
)

foreach ($tree in $trees) {
	$treePath = Join-Path $root $tree
	if (-not (Test-Path $treePath)) { continue }
	Write-Host "=== $tree ==="
	$same = 0
	$diff = 0
	$noSource = 0
	foreach ($file in (Get-ChildItem $treePath -Recurse -File)) {
		$rel = $file.FullName.Substring($treePath.Length).TrimStart('\')
		if (-not $map.ContainsKey($rel)) {
			$noSource++
			continue
		}
		if ((Get-FileHash $file.FullName -Algorithm SHA256).Hash -ne (Get-FileHash $map[$rel] -Algorithm SHA256).Hash) {
			Write-Host "  DIFFER: $rel"
			$diff++
		} else {
			$same++
		}
	}
	Write-Host "  the same: $same | the different: $diff | without a source: $noSource"
}
