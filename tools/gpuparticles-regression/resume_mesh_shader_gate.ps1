param(
 [Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Run,
 [Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$ResumeFrom
)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$base=Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\shader-gate01'
$prior=Join-Path $base $ResumeFrom
$out=Join-Path $base $Run
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite evidence'}
New-Item -ItemType Directory $out | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
function Snapshot([string]$Name){
 $paths=@((Join-Path $root 'tools\cs-check-shaders.bat'))
 foreach($directory in @('CommunityShaders\features','CommunityShaders\package\Shaders','CommunityShaders\build\ALL\aio\Shaders')){
  $paths+=Get-ChildItem -LiteralPath (Join-Path $root $directory) -Recurse -File | Where-Object {$_.Extension -in @('.hlsl','.hlsli','.ini')} | Select-Object -ExpandProperty FullName
 }
 $text=(($paths | Sort-Object -Unique | ForEach-Object {$hash=Get-FileHash -LiteralPath $_ -Algorithm SHA256; "$($hash.Hash)  $($hash.Path)"}) -join "`n")+"`n"
 [IO.File]::WriteAllText("$out\$Name.sha256.txt",$text,$utf8);return $text
}
$before=Snapshot 'before'
if($before -ne [IO.File]::ReadAllText("$prior\before.sha256.txt")){throw 'Prior shader/compiler-input identities no longer match; full fresh gate required'}
# The owner must stop/observe termination of the prior process before invoking.
$priorLog=Join-Path $prior 'shader-check.log'
if(-not(Test-Path -LiteralPath $priorLog)){$priorLog=Join-Path $root '_shader-check.log'}
$priorText=[IO.File]::ReadAllText($priorLog)
$markers=[regex]::Matches($priorText,'(?m)^\s*([A-Z0-9_a-z]+_EXIT)=(-?\d+)\s*$')
$mesh=@($markers | Where-Object {$_.Groups[1].Value.StartsWith('MESH_')})
if(-not $mesh.Count){throw 'Prior run did not reach Mesh block; old stage completion cannot be reused'}
if(@($markers|Where-Object{$_.Groups[2].Value -ne '0'}).Count){throw 'Prior compile failure cannot be hidden by resume'}
if(@($markers|Group-Object{$_.Groups[1].Value}|Where-Object{$_.Count -ne 1}).Count){throw 'Duplicate prior stage markers'}
[IO.File]::WriteAllText("$out\prior-check.log",$priorText,$utf8)
$proofs=Join-Path $out 'completed'
New-Item -ItemType Directory $proofs | Out-Null
foreach($marker in $mesh){
 $name=$marker.Groups[1].Value
 if($name -notmatch '^MESH_[A-Za-z0-9_]+_EXIT$'){throw 'Unsafe prior marker identity'}
 [IO.File]::WriteAllText((Join-Path $proofs "$name.ok"),$marker.Value.Trim()+"`n",$utf8)
}
$source=Join-Path $root 'tools\cs-check-shaders.bat'
$batch=[IO.File]::ReadAllText($source)
$oldLog='set "LOG=d:\Documents\SSEMod\NewMod\_shader-check.log"'
if(-not $batch.Contains($oldLog)){throw 'Root checker LOG anchor changed'}
$batch=$batch.Replace($oldLog,'set "LOG='+$out+'\shader-check.log"'+"`r`n"+'set "RESUME_PROOFS='+$proofs+'"')
$anchor='echo === SHADER CHECK === > "%LOG%"'
if(-not $batch.Contains($anchor)){throw 'Root checker initialization anchor changed'}
$batch=$batch.Replace($anchor,'type "'+$out+'\prior-check.log" > "%LOG%"')
$anchor='echo FXC=%FXC% >> "%LOG%"'
if(-not $batch.Contains($anchor)){throw 'Root checker FXC anchor changed'}
$batch=$batch.Replace($anchor,$anchor+"`r`n"+'goto MESH_RESUME')
$anchor='rem Mesh compute variants and post-sort variable-triangle bridge.'
if(-not $batch.Contains($anchor)){throw 'Root Mesh block anchor changed'}
$batch=$batch.Replace($anchor,':MESH_RESUME'+"`r`n"+$anchor)
foreach($pair in @(@('CHECK_MESH_CS','MESH_%3_CS_EXIT'),@('CHECK_MESH_VS','MESH_VS_%1%2%3_EXIT'),@('CHECK_MESH_PS','MESH_PS_%1%2%3%4%5%6%7%8%9_EXIT'))){
 $anchor=':'+$pair[0]+"`r`n"
 if(-not $batch.Contains($anchor)){throw "Root subroutine changed: $($pair[0])"}
 $batch=$batch.Replace($anchor,$anchor+'if exist "%RESUME_PROOFS%\'+$pair[1]+'.ok" exit /b 0'+"`r`n")
}
# This copy changes only control-flow resumption and log location. Profiles,
# optimization flags, defines, include order, compiler and shader paths stay exact.
$copy=Join-Path $out 'checker-resume.bat'
[IO.File]::WriteAllText($copy,$batch,$utf8)
Copy-Item -LiteralPath $source,$MyInvocation.MyCommand.Path -Destination $out
& $copy
$wrapper=$LASTEXITCODE
$after=Snapshot 'after'
$text=[IO.File]::ReadAllText("$out\shader-check.log")
$markers=[regex]::Matches($text,'(?m)^\s*([A-Z0-9_a-z]+_EXIT)=(-?\d+)\s*$')
$errors=@($markers|Where-Object{$_.Groups[2].Value -ne '0'}|ForEach-Object{$_.Value.Trim()})
$meshFinal=@($markers|Where-Object{$_.Groups[1].Value.StartsWith('MESH_')})
$duplicates=@($markers|Group-Object{$_.Groups[1].Value}|Where-Object{$_.Count -ne 1}|ForEach-Object{$_.Name})
$result=[ordered]@{resumeFrom=$ResumeFrom;priorMeshMarkers=$mesh.Count;priorSourceIdentical=$true;wrapperExit=$wrapper;sourceUnchanged=($before -eq $after);done=($text -match '=== DONE ===');markerCount=$markers.Count;meshMarkerCount=$meshFinal.Count;expectedMeshMarkerCount=527;failedMarkers=$errors;duplicateMarkers=$duplicates;warnings=[regex]::Matches($text,'warning X\d+').Count;proof='Exact shader/include/ini/root checker identities; prior completed native stages plus unchanged remaining native compile commands. No optimization/coverage reduction.'}
[IO.File]::WriteAllText("$out\result.json",($result|ConvertTo-Json -Depth 5),$utf8)
$result|ConvertTo-Json -Depth 5|Write-Host
if($wrapper -ne 0 -or $before -ne $after -or -not $result.done -or $meshFinal.Count -ne 527 -or $errors.Count -or $duplicates.Count){throw 'Resumed gate failed/incomplete; prior and new evidence retained'}
Write-Host 'MESH_PROJECT_SHADER_GATE_RESUMED=PASS; exact-input combined stage evidence; warnings retained'
