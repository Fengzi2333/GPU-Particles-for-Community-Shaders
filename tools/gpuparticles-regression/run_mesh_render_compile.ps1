param([Parameter(Mandatory=$true)][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$base=Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\render01'
if($Run -notmatch '^[A-Za-z0-9_-]+$'){throw 'Run must be a new simple directory name'}
$out=Join-Path $base $Run
if(Test-Path $out){throw 'Refusing to overwrite evidence'}
New-Item -ItemType Directory $out | Out-Null
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$feature=Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders'
$common=Join-Path $root 'CommunityShaders\package\Shaders'
$aio=Join-Path $root 'CommunityShaders\build\ALL\aio\Shaders'
Copy-Item $feature "$out\sources" -Recurse
Copy-Item "$common\Common" "$out\sources\Common" -Recurse
Copy-Item $aio "$out\sources\aio" -Recurse
foreach($name in @('Dynamic Cubemaps','Exponential Height Fog','IBL','Skylighting','Light Limit Fix','Inverse Square Lighting','Volumetric Shadows')){
 Copy-Item (Join-Path $root "CommunityShaders\features\$name\Shaders\*") "$out\sources" -Recurse -Force
}
$feature="$out\sources"; $common=$feature; $aio="$out\sources\aio"
$manifest=@()
function Compile([string]$Stage,[string]$Profile,[string[]]$Defines,[string]$Name){
 $args=@('/nologo','/T',$Profile,'/E','main','/I',$feature,'/I',$common,'/I',$aio,'/Fo',"$out\$Name.bin")
 foreach($d in $Defines){$args+=@('/D',$d)}
 $ErrorActionPreference='Continue'
 & $fxc @args "$feature\GPUParticles\$Stage.hlsl" 2>&1 | Tee-Object "$out\$Name.log" | Out-Host
 $ErrorActionPreference='Stop'
 if($LASTEXITCODE -ne 0){throw "FXC failed: $Name"}
}
foreach($stage in @('PointLightingCS','RibbonPointLightingCS')){
 foreach($inverse in @(0,1)){
  $defs=@('CSHADER=1');if($inverse){$defs+='INVERSE_SQUARE_LIGHTING=1'}
  $name="$stage-$inverse";Compile $stage 'cs_5_0' $defs $name
  $before=(Get-FileHash "$base\freeze01\$name.bin").Hash;$after=(Get-FileHash "$out\$name.bin").Hash
  if($before -ne $after){throw "Legacy DXBC changed: $name"}
  $manifest += "$name DXBC_IDENTICAL $after"
 }
}
foreach($variant in @('plain','sorted','cross','ribbon','mixed')){
 $defs=@();if($variant -ne 'plain'){$defs+='GPUPARTICLES_SORTED_LIST=1'}
 if($variant -in @('cross','mixed')){$defs+='GPUPARTICLES_CROSS_BILLBOARD=1'}
 if($variant -in @('ribbon','mixed')){$defs+='GPUPARTICLES_RIBBON_RENDER=1'}
 Compile 'MeshRenderVS' 'vs_5_0' $defs "vs-$variant"
 foreach($lighting in @('base','full')){
  $pd=@('PSHADER=1');if($variant -in @('ribbon','mixed')){$pd+='GPUPARTICLES_RIBBON_RENDER=1'}
  if($lighting -eq 'full'){$pd+=@('SKYLIGHTING=1','IBL=1','INVERSE_SQUARE_LIGHTING=1','DYNAMIC_CUBEMAPS=1')}
  Compile 'MeshRenderPS' 'ps_5_0' $pd "ps-$variant-$lighting"
 }
}
$manifest | Set-Content "$out\result.txt" -Encoding UTF8
Get-ChildItem "$out\sources" -Recurse -File | Get-FileHash -Algorithm SHA256 | Export-Csv "$out\source_sha256.csv" -NoTypeInformation -Encoding UTF8
Write-Host "MESH_RENDER_COMPILE=PASS $out"
