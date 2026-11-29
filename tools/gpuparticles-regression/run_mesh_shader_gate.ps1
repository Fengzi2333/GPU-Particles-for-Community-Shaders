param([Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\shader-gate01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite evidence'}
New-Item -ItemType Directory $out | Out-Null
$log=Join-Path $root '_shader-check.log'
if(Test-Path -LiteralPath $log){Copy-Item -LiteralPath $log -Destination "$out\previous-incomplete-or-old.log"}
$utf8=New-Object Text.UTF8Encoding($false)
function Snapshot([string]$Name){
 $paths=@((Join-Path $root 'tools\cs-check-shaders.bat'))
 foreach($directory in @('CommunityShaders\features','CommunityShaders\package\Shaders','CommunityShaders\build\ALL\aio\Shaders')){
  $paths+=Get-ChildItem -LiteralPath (Join-Path $root $directory) -Recurse -File | Where-Object {$_.Extension -in @('.hlsl','.hlsli','.ini')} | Select-Object -ExpandProperty FullName
 }
 $text=(($paths | Sort-Object -Unique | ForEach-Object {$hash=Get-FileHash -LiteralPath $_ -Algorithm SHA256; "$($hash.Hash)  $($hash.Path)"}) -join "`n")+"`n"
 [IO.File]::WriteAllText("$out\$Name.sha256.txt",$text,$utf8)
 return $text
}
$before=Snapshot 'before'
& (Join-Path $root 'tools\cs-check-shaders.bat')
$wrapper=$LASTEXITCODE
Copy-Item -LiteralPath $log -Destination "$out\shader-check.log"
$after=Snapshot 'after'
$text=[IO.File]::ReadAllText($log)
$markers=[regex]::Matches($text,'(?m)^\s*([A-Z0-9_a-z]+_EXIT)=(-?\d+)\s*$')
$errors=@($markers | Where-Object {$_.Groups[2].Value -ne '0'} | ForEach-Object {$_.Value.Trim()})
$mesh=@($markers | Where-Object {$_.Groups[1].Value.StartsWith('MESH_')})
$duplicates=@($markers | Group-Object {$_.Groups[1].Value} | Where-Object {$_.Count -ne 1} | ForEach-Object {$_.Name})
$result=[ordered]@{wrapperExit=$wrapper;sourceUnchanged=($before -eq $after);done=($text -match '=== DONE ===');markerCount=$markers.Count;meshMarkerCount=$mesh.Count;expectedMeshMarkerCount=527;failedMarkers=$errors;duplicateMarkers=$duplicates;warnings=[regex]::Matches($text,'warning X\d+').Count}
[IO.File]::WriteAllText("$out\result.json",($result | ConvertTo-Json -Depth 5),$utf8)
$result | ConvertTo-Json -Depth 5 | Write-Host
if($wrapper -ne 0 -or $before -ne $after -or -not $result.done -or $mesh.Count -ne 527 -or $errors.Count -or $duplicates.Count){throw 'Full project shader gate failed or incomplete; inspect retained real markers and source identities'}
Write-Host 'MESH_PROJECT_SHADER_GATE=PASS; warning count retained, no game/main build claim'
