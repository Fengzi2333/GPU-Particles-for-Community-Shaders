# Checks whether the packaged copies of SphericalHarmonics.hlsli carry the L3a
# version: the L3a version is rebuilt by putting the L3a edit back into the
# restored source file, and its hash is compared with the packaged copies.
#
# The check is read only.

$ErrorActionPreference = 'Stop'

$root = 'D:\Documents\SSEMod\NewMod'
$sessionDir = 'C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh'
$round2 = Join-Path $sessionDir 'snapshots\g000000000001--ctx_345bbb95-15a5-44aa-8241-636bb131a5dd.jsonl'

# The edit call of the L3a work on the source file.
$calls = @{}
$lineNo = 0
foreach ($line in [System.IO.File]::ReadAllLines($round2)) {
	$lineNo++
	if ($lineNo -gt 300) { break }
	try { $obj = $line | ConvertFrom-Json } catch { continue }
	$message = $obj.message
	if (-not $message) { continue }
	foreach ($part in $message.content) {
		if ($part.type -ne 'toolCall' -or $part.name -ne 'edit') { continue }
		$calls[[string]$part.id] = [PSCustomObject]@{
			Line = $lineNo
			Path = [string]$part.arguments.file_path
			Old = [string]$part.arguments.old_string
			New = [string]$part.arguments.new_string
		}
	}
}

$source = Join-Path $root 'CommunityShaders\package\Shaders\Common\Spherical Harmonics\SphericalHarmonics.hlsli'
$bytes = [System.IO.File]::ReadAllBytes($source)
$text = [System.Text.Encoding]::UTF8.GetString($bytes)
if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) { $text = $text.Substring(1) }
$toCrlf = $text.Contains("`r`n")
function Convert-Eol {
	param([string]$Text, [bool]$ToCrlf)
	if (-not $ToCrlf) { return $Text }
	return $Text.Replace("`r`n", "`n").Replace("`n", "`r`n")
}

$rebuilt = $text
foreach ($call in $calls.Values) {
	if (-not $call.Path.ToLowerInvariant().EndsWith('sphericalharmonics.hlsli')) { continue }
	$oldText = Convert-Eol -Text $call.Old -ToCrlf $toCrlf
	$newText = Convert-Eol -Text $call.New -ToCrlf $toCrlf
	if ($rebuilt.Contains($oldText)) {
		$rebuilt = $rebuilt.Replace($oldText, $newText)
		Write-Host "  the L3a edit of L$($call.Line) was put back in"
	} else {
		Write-Host "  the L3a edit of L$($call.Line) does not fit into the restored source"
	}
}

$sha = [System.Security.Cryptography.SHA256]::Create()
$hash = ([BitConverter]::ToString($sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($rebuilt)))).Replace('-', '')
Write-Host ("  the L3a version rebuilt from the source : {0} ({1} chars)" -f $hash, $rebuilt.Length)

Write-Host ''
Write-Host '=== the packaged copies ==='
foreach ($tree in @('CommunityShaders\build\ALL\aio\Shaders', 'CommunityShaders\build\ALL\zip\Shaders')) {
	$path = Join-Path $root ($tree + '\Common\Spherical Harmonics\SphericalHarmonics.hlsli')
	if (-not (Test-Path $path)) { continue }
	$treeHash = (Get-FileHash $path -Algorithm SHA256).Hash
	Write-Host ("  {0,-72} {1} | the L3a version: {2}" -f $path, $treeHash, ($treeHash -eq $hash))
}
