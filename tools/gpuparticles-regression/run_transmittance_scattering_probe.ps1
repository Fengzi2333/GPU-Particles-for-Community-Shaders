param([switch]$ExpectRed,[switch]$SkipRoots,[string]$Mutation='')
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$root=(Resolve-Path "$dir\..\..").Path
$evidence="$root\CommunityShaders\build\ALL\l4-consumption"
. "$dir\legacy_regression_paths.ps1"
. "$dir\legacy_regression_scattering_paths.ps1"
$build=Resolve-LegacyScatteringBuildDirectory "$evidence\task-2b-tests"
New-Item -ItemType Directory -Force $build | Out-Null
$source=$root
$manifest=Get-Content "$evidence\baseline-task2a-manifest.json" -Raw | ConvertFrom-Json
if($ExpectRed){
 $source="$build\baseline"
 Add-Type -AssemblyName System.IO.Compression.FileSystem
 $zip=[IO.Compression.ZipFile]::OpenRead("$evidence\baseline-task2a-before-scattering.zip")
 try{foreach($entry in $zip.Entries){if(!$entry.Name){continue};$destination=Join-Path $source $entry.FullName;New-Item -ItemType Directory -Force (Split-Path -Parent $destination)|Out-Null;[IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$destination,$true)}}finally{$zip.Dispose()}
}
$cs="$source\CommunityShaders"
$includes=@('/I',"$cs\package\Shaders")
$features=@($manifest.PSObject.Properties.Name | Where-Object {$_ -match '^CommunityShaders/features/.+/Shaders/'} | ForEach-Object {($_ -split '/Shaders/')[0]+'/Shaders'} | Sort-Object -Unique)
foreach($f in $features){$includes+=@('/I',(Join-Path $source $f))}
if($Mutation){
 $overlay="$build\mutation-$Mutation";New-Item -ItemType Directory -Force $overlay | Out-Null
 $target='';$old='';$new=''
 switch($Mutation){
  'squareT' {$target='features/Exponential Height Fog/Shaders/ExponentialHeightFog/VolumetricFogLightScatteringCS.hlsl';$old='directionalScattering *= GPUParticlesTransmittanceAtWorldPosition(positionWS + FrameBuffer::CameraPosAdjust.xyz);';$new='directionalScattering *= pow(GPUParticlesTransmittanceAtWorldPosition(positionWS + FrameBuffer::CameraPosAdjust.xyz), 2);'}
  'wrongOffset' {$target='package/Shaders/ISVolumetricLightingGenerateCS.hlsl';$old='GPUParticlesTransmittanceAtWorldPosition(positionWS.xyz + PosAdjust)';$new='GPUParticlesTransmittanceAtWorldPosition(positionWS.xyz - PosAdjust)'}
  'iblLeak' {$target='features/Effects11/Shaders/Effects11/ApplyVolumetricRaysPS.hlsl';$old='lightColor += ibl *';$new='lightColor += (1.0 - SolarLossFraction(positionMS.xyz, input.pos.xy)) * ibl *'}
  'subtractD' {$target='features/Effects11/Shaders/Effects11/ApplyVolumetricRaysPS.hlsl';$old='lightColor *= 1.0 - SolarLossFraction(positionMS.xyz, input.pos.xy);';$new='lightColor *= max(volumetricShadow - .503414696209 * SolarLossFraction(positionMS.xyz, input.pos.xy), 0.0) / volumetricShadow;'}
  'flatWeights' {$target='features/Exponential Height Fog/Shaders/ExponentialHeightFog/ExponentialHeightFog.hlsli';$old='AnalyticalSegmentTransmission(density, rayLength, falloff, float(i + 1) / 16.0f)';$new='AnalyticalSegmentTransmission(density, rayLength, 0.0f, float(i + 1) / 16.0f)'}
  'endpoint' {$target='features/Exponential Height Fog/Shaders/ExponentialHeightFog/ExponentialHeightFog.hlsli';$old='GPUParticlesTransmittanceAtWorldPosition(samplePosition)';$new='GPUParticlesTransmittanceAtWorldPosition(cameraWS + (excludedLength + rayLength) * direction)'}
  default {throw "Unknown mutation $Mutation"}
 }
 $text=[IO.File]::ReadAllText("$cs\$target");if(!$text.Contains($old)){throw "Mutation anchor missing $Mutation"}
 $relative=if($target -match '/Shaders/(.+)$'){$Matches[1]}else{throw 'missing shader path'}
 $destination=Join-Path $overlay $relative;New-Item -ItemType Directory -Force (Split-Path -Parent $destination)|Out-Null
 [IO.File]::WriteAllText($destination,$text.Replace($old,$new),(New-Object Text.UTF8Encoding($false)))
 $includes=@('/I',$overlay)+$includes
}
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'|Out-Null
function Compile($name,$file,$profile,$entry,$defines){
 $defines=@($defines)+$(if($profile -eq 'cs_5_0'){if($file -match 'ISVolumetricLightingGenerateCS'){'CSHADER'}else{'COMPUTESHADER'}}else{'PSHADER'})
 $args=@('/nologo','/Ges','/O3','/Gis','/T',$profile,'/E',$entry)+$includes
 foreach($d in $defines){$args+=@('/D',$d)}
 Write-Output "COMPILE=$name PROFILE=$profile ENTRY=$entry DEFINES=$($defines -join ',') SOURCE=$file"
 $ErrorActionPreference='Continue'
 & $fxc @args /Fo "$build\$name.bin" $file 2>&1 | ForEach-Object {"$_"}
 $ErrorActionPreference='Stop'
 Write-Output "COMPILE_EXIT=$LASTEXITCODE"
 if($LASTEXITCODE -ne 0){throw "compile failed $name"}
}
Push-Location $build
try{
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 "$dir\transmittance_scattering_probe.cpp" /Fe:"$build\scattering.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib
 if($LASTEXITCODE -ne 0){throw 'host compile failed'}
 foreach($mode in @('engine','apply','apply-ibl','apply-edge','apply-spatial','raymarch','analytic','froxel','froxel-local','history','math')){
  if($ExpectRed -and $mode -in @('apply-ibl','apply-edge','apply-spatial','raymarch','froxel-local','history','math')){continue}
  if($Mutation){$selected=@{squareT='froxel';wrongOffset='engine';iblLeak='apply-ibl';subtractD='apply';endpoint='analytic';flatWeights='math'}[$Mutation];if($mode -ne $selected){continue}}
  if($mode -eq 'engine'){$engineSource=if($Mutation -eq 'wrongOffset'){"$overlay\ISVolumetricLightingGenerateCS.hlsl"}else{"$cs\package\Shaders\ISVolumetricLightingGenerateCS.hlsl"};Compile $mode $engineSource 'cs_5_0' 'main' @('CSHADER')}
  elseif($mode -eq 'history'){Compile $mode "$cs\features\Exponential Height Fog\Shaders\ExponentialHeightFog\VolumetricFogLightScatteringCS.hlsl" 'cs_5_0' 'main' @('COMPUTESHADER')}
  else{$profile=if($mode -like 'froxel*'){'cs_5_0'}else{'ps_5_0'};$d=@("PROBE_$(($mode -split '-')[0].ToUpper())");if($mode -eq 'apply-ibl'){$d+='IBL'};if($mode -in @('raymarch','apply-spatial')){$d+='CLOUD_SHADOWS'};if($mode -eq 'froxel-local'){$d+='LIGHT_LIMIT_FIX'};Compile $mode "$dir\transmittance_scattering_probe.hlsl" $profile 'probeMain' $d}
  $arguments=@("$build\$mode.bin",$mode);if($ExpectRed){$arguments+='red'}
  & "$build\scattering.exe" @arguments
  Write-Output "EXECUTION_EXIT=$LASTEXITCODE"
  if($LASTEXITCODE -ne 0){throw "behavior failed $mode"}
 }
 if(!$SkipRoots){
  foreach($native in @(0,1)) {foreach($vsm in @(0,1)) {foreach($ibl in @(0,1)) {
   $d=@();if($native){$d+=@('TERRAIN_SHADOWS','CLOUD_SHADOWS')};if($vsm){$d+='VOLUMETRIC_SHADOWS'};if($ibl){$d+='IBL'}
   Compile "root-engine-$native-$vsm-$ibl" "$cs\package\Shaders\ISVolumetricLightingGenerateCS.hlsl" 'cs_5_0' 'main' (@('CSHADER')+$d)
   Compile "root-apply-$native-$vsm-$ibl" "$cs\features\Effects11\Shaders\Effects11\ApplyVolumetricRaysPS.hlsl" 'ps_5_0' 'main' $d
   Compile "root-raymarch-$native-$vsm-$ibl" "$cs\features\Effects11\Shaders\Effects11\RaymarchVolumetricRaysPS.hlsl" 'ps_5_0' 'main' $d
   Compile "root-froxel-$native-$vsm-$ibl" "$cs\features\Exponential Height Fog\Shaders\ExponentialHeightFog\VolumetricFogLightScatteringCS.hlsl" 'cs_5_0' 'main' $d
  }}}
  $fogRoots=@(
   @('Lighting',''),@('DistantTree',''),@('Effect','LIGHTING TEXTURE TEXCOORD VC'),
   @('Water','SPECULAR NUM_SPECULAR_LIGHTS=0'),@('Sky','TEX'),@('ISSAOComposite','')
  )
  foreach($case in $fogRoots){foreach($native in @(0,1)){
   $d=@('EXP_HEIGHT_FOG')+@($case[1] -split ' ' | Where-Object {$_});if($native){$d+=@('TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS','DYNAMIC_CUBEMAPS')}
   Compile "root-fog-$($case[0])-$native" "$cs\package\Shaders\$($case[0]).hlsl" 'ps_5_0' 'main' $d
  }}
  foreach($shader in @('RenderPS','VolumePS')){foreach($native in @(0,1)){
   $d=@('EXP_HEIGHT_FOG');if($native){$d+=@('TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS','IBL')}
   Compile "root-fog-$shader-$native" "$cs\features\GPUParticles\Shaders\GPUParticles\$shader.hlsl" 'ps_5_0' 'main' $d
  }}
  Compile 'root-froxel-local' "$cs\features\Exponential Height Fog\Shaders\ExponentialHeightFog\VolumetricFogLightScatteringCS.hlsl" 'cs_5_0' 'main' @('LIGHT_LIMIT_FIX','TERRAIN_SHADOWS','CLOUD_SHADOWS')
 }
}finally{Pop-Location}
if(!$ExpectRed -and !$Mutation){
 & "$dir\transmittance_scattering_probe_cpu.ps1"
 & "$dir\transmittance_scattering_probe_negative.ps1"
 & "$dir\transmittance_scattering_probe_fix_suite.ps1"
}
Write-Output 'TRANSMITTANCE_SCATTERING_PROBE_EXIT=0'
