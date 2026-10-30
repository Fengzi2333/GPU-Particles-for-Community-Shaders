# Writes the restored source files into the packaged shader trees, for the files
# the L3a work changed. The packaged copies are byte copies of the source files,
# so this is what the prepare step of the build does - without touching anything
# else in the trees.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'

$pairs = @(
	@('CommunityShaders\package\Shaders\Common\Spherical Harmonics\SphericalHarmonics.hlsli', 'Common\Spherical Harmonics\SphericalHarmonics.hlsli'),
	@('CommunityShaders\features\GPUParticles\Shaders\GPUParticles\ParticleLighting.hlsli', 'GPUParticles\ParticleLighting.hlsli'),
	@('CommunityShaders\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl', 'GPUParticles\RenderPS.hlsl')
)

$trees = @(
	'CommunityShaders\build\ALL\aio\Shaders',
	'CommunityShaders\build\ALL\aio-no-gpuparticles\Shaders',
	'CommunityShaders\build\ALL\zip\Shaders'
)

foreach ($tree in $trees) {
	$treePath = Join-Path $root $tree
	if (-not (Test-Path $treePath)) { continue }
	Write-Host "=== $tree ==="
	foreach ($pair in $pairs) {
		$source = Join-Path $root $pair[0]
		$target = Join-Path $treePath $pair[1]
		if (-not (Test-Path $source)) { continue }
		if (-not (Test-Path $target)) {
			Write-Host ("  {0,-52} not in this tree" -f $pair[1])
			continue
		}
		$sourceHash = (Get-FileHash $source -Algorithm SHA256).Hash
		$targetHash = (Get-FileHash $target -Algorithm SHA256).Hash
		if ($sourceHash -eq $targetHash) {
			Write-Host ("  {0,-52} already the restored version" -f $pair[1])
			continue
		}
		[System.IO.File]::WriteAllBytes($target, [System.IO.File]::ReadAllBytes($source))
		$nowHash = (Get-FileHash $target -Algorithm SHA256).Hash
		Write-Host ("  {0,-52} written, {1}" -f $pair[1], $nowHash)
	}
}
