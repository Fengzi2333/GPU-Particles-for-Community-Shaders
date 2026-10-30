$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$zip = 'D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\GPUParticles-Addon-1-13-0.zip'
$aio = 'D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\aio'
$src = 'D:\Documents\SSEMod\NewMod\CommunityShaders'

Write-Output '=== the archive ==='
$info = Get-Item $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash
Write-Output ("path   : {0}" -f $info.FullName)
Write-Output ("bytes  : {0}" -f $info.Length)
Write-Output ("sha256 : {0}" -f $hash)

$archive = [System.IO.Compression.ZipFile]::OpenRead($zip)
$bad = @()
Write-Output ''
Write-Output '=== entry : size : source ==='
foreach ($entry in $archive.Entries) {
    $name = $entry.FullName
    $stream = $entry.Open()
    $ms = New-Object System.IO.MemoryStream
    $stream.CopyTo($ms)
    $stream.Close()
    $bytes = $ms.ToArray()
    $ms.Close()

    $sourcePath = Join-Path $aio $name
    $sourceLabel = 'aio'
    if ($name -like 'Shaders/GPUParticles/*') {
        $fileName = $name.Substring('Shaders/GPUParticles/'.Length)
        $sourcePath = Join-Path $src ('features\GPUParticles\Shaders\GPUParticles\' + $fileName)
        $sourceLabel = 'source'
    }
    $status = 'MISSING'
    if (Test-Path $sourcePath) {
        $sourceBytes = [System.IO.File]::ReadAllBytes($sourcePath)
        if ($sourceBytes.Length -eq $bytes.Length) {
            $same = $true
            for ($i = 0; $i -lt $bytes.Length; $i++) {
                if ($sourceBytes[$i] -ne $bytes[$i]) { $same = $false; break }
            }
            $status = if ($same) { 'identical' } else { 'DIFFERENT' }
        } else {
            $status = 'SIZE MISMATCH'
        }
        if ($status -ne 'identical') { $bad += $name }
    } else {
        $bad += $name
    }
    Write-Output ("{0,-58} {1,9}  {2}" -f $name, $bytes.Length, "$status ($sourceLabel)")
}

Write-Output ''
Write-Output '=== the feature version inside the archive ==='
$iniEntry = $archive.Entries | Where-Object { $_.FullName -eq 'Shaders/Features/GPUParticles.ini' }
$reader = New-Object System.IO.StreamReader($iniEntry.Open())
$iniText = $reader.ReadToEnd()
$reader.Close()
Write-Output ($iniText.Trim())
if ($iniText -notmatch 'Version\s*=\s*1-13-0') { $bad += 'ini version' }

Write-Output ''
Write-Output '=== the DLL ==='
$dllEntry = $archive.Entries | Where-Object { $_.FullName -eq 'SKSE/Plugins/CommunityShaders.dll' }
if ($dllEntry) {
    $dll = Join-Path $aio 'SKSE\Plugins\CommunityShaders.dll'
    $dllInfo = Get-Item $dll
    Write-Output ("bytes  : {0}" -f $dllInfo.Length)
    Write-Output ("sha256 : {0}" -f (Get-FileHash $dll -Algorithm SHA256).Hash)
    Write-Output ("version: {0}" -f $dllInfo.VersionInfo.FileVersion)
} else {
    $bad += 'dll'
}

$archive.Dispose()

Write-Output ''
if ($bad.Count -gt 0) {
    Write-Output ("VERIFICATION FAILED: {0}" -f ($bad -join ', '))
    exit 1
}
Write-Output 'VERIFICATION OK: every entry is byte identical to its source, the version is 1-13-0 and the DLL is there.'
exit 0
