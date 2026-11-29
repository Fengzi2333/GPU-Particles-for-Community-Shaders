param([switch]$ExpectRed,[switch]$CompileOnly,[string]$CaseFilter='',[switch]$MatrixOnly,[ValidateSet('','wrongOffset','duplicateT','ambientLeak','grassMissing','vsmGate','nativeGate','pathEndpoint','waterSunEndpoint')][string]$Mutation='')
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$root=(Resolve-Path "$dir\..\..").Path
$cs="$root\CommunityShaders"
. "$dir\legacy_regression_paths.ps1"
$build=Resolve-LegacyRegressionBuildDirectory "$cs\build\ALL\l4-consumption\task-2a-tests"
New-Item -ItemType Directory -Force $build | Out-Null
$encoding=New-Object Text.UTF8Encoding($false)
$manifest=Get-Content "$cs\build\ALL\l4-consumption\baseline-task1-manifest.json" -Raw | ConvertFrom-Json
$source=$root
if($ExpectRed){
 $source="$build\baseline"
 Add-Type -AssemblyName System.IO.Compression.FileSystem
 $zip=[IO.Compression.ZipFile]::OpenRead("$cs\build\ALL\l4-consumption\baseline-task1-before-surfaces.zip")
 try{foreach($entry in $zip.Entries){if(!$entry.Name){continue};$destination=Join-Path $source $entry.FullName;New-Item -ItemType Directory -Force (Split-Path -Parent $destination)|Out-Null;[IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$destination,$true)}}finally{$zip.Dispose()}
}
$sourceCS="$source\CommunityShaders"
$includes=@('/I',"$sourceCS\package\Shaders")
$featureRoots=@($manifest.PSObject.Properties.Name | Where-Object {$_ -match '^CommunityShaders/features/.+/Shaders/'} | ForEach-Object {($_ -split '/Shaders/')[0]+'/Shaders'} | Sort-Object -Unique)
foreach($feature in $featureRoots){$includes+=@('/I',(Join-Path $source $feature))}
if($Mutation){
 $overlay="$build\mutation-$Mutation"
 New-Item -ItemType Directory -Force $overlay | Out-Null
 foreach($rootShader in @('Lighting','RunGrass','DistantTree','Effect','Water','Particle')){Copy-Item "$sourceCS\package\Shaders\$rootShader.hlsl" "$overlay\$rootShader.hlsl" -Force}
 switch($Mutation){
  'wrongOffset' {$file='DistantTree.hlsl';$old='input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz';$new='input.WorldPosition.xyz - FrameBuffer::CameraPosAdjust.xyz';$CaseFilter='tree-forward'}
  'duplicateT' {$file='Lighting.hlsl';$old='dirLightColor *= ShadowSampling::GetWorldShadowWithVolume(input.WorldPosition.xyz, FrameBuffer::CameraPosAdjust.xyz);';$new='dirLightColor *= ShadowSampling::GetWorldShadowWithVolume(input.WorldPosition.xyz, FrameBuffer::CameraPosAdjust.xyz) * ShadowSampling::GetVolumeTransmittance(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz);';$CaseFilter='lighting-forward'}
  'ambientLeak' {$file='DistantTree.hlsl';$old='diffuseColor += directionalAmbientColor;';$new='diffuseColor += directionalAmbientColor * ShadowSampling::GetVolumeTransmittance(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz);';$CaseFilter='tree-forward'}
  'grassMissing' {$file='RunGrass.hlsl';$old='float3 dirLightColor = Color::DirectionalLight(DirLightColor.xyz / max(llDirLightMult, 1e-5), SharedData::linearLightingSettings.isDirLightLinear) * llDirLightMult;'+"`n"+"`tdirLightColor *= ShadowSampling::GetVolumeTransmittance(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz);";$new='float3 dirLightColor = Color::DirectionalLight(DirLightColor.xyz / max(llDirLightMult, 1e-5), SharedData::linearLightingSettings.isDirLightLinear) * llDirLightMult;';$CaseFilter='grass-original'}
  'vsmGate' {$file='Effect.hlsl';$old='ShadowSampling::HasDirectionalShadows() || GPUParticlesTransmittanceIsEnabled()';$new='ShadowSampling::HasDirectionalShadows()';$CaseFilter='effect-lighting'}
  'nativeGate' {$file='Effect.hlsl';$old='unusedSurfaceShadow, true, ShadowSampling::HasDirectionalShadows()';$new='unusedSurfaceShadow, true, true';$CaseFilter='effect-mixed-native-off'}
  'pathEndpoint' {$file='Common/ShadowSampling.hlsli';$old='GetVolumeTransmittance(sampledPositionWS + FrameBuffer::CameraPosAdjust.xyz)';$new='GetVolumeTransmittance(positionWS + FrameBuffer::CameraPosAdjust.xyz)';$CaseFilter='water-spatial-function'}
  'waterSunEndpoint' {$file='Water.hlsl';$old='ShadowSampling::GetVolumeTransmittance(worldPosition + FrameBuffer::CameraPosAdjust.xyz)';$new='ShadowSampling::GetVolumeTransmittance(worldPosition + float3(128,0,0) + FrameBuffer::CameraPosAdjust.xyz)';$CaseFilter='water-spatial-function'}
 }
 $text=[IO.File]::ReadAllText("$sourceCS\package\Shaders\$file")
 if(!$text.Contains($old)){throw "Missing mutation anchor: $Mutation"}
 New-Item -ItemType Directory -Force (Split-Path -Parent "$overlay\$file") | Out-Null
 [IO.File]::WriteAllText("$overlay\$file",$text.Replace($old,$new),$encoding)
 $includes=@('/I',$overlay)+$includes
}
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'|Out-Null
Write-Output "INCLUDE_ROOTS=$($includes -join ';')"
if($MatrixOnly){& "$dir\transmittance_surface_probe_matrix.ps1" -SourceRoot $sourceCS -Build $build -Includes $includes -Fxc $fxc;return}
Push-Location $build
try{
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 "$dir\transmittance_surface_probe.cpp" /Fe:"$build\surface.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib
 if($LASTEXITCODE -ne 0){throw 'surface host compilation failed'}
 $cases=@(
  @{name='tree-forward';file='DistantTree';probe='TREE';defines=@()},
  @{name='tree-deferred';file='DistantTree';probe='TREE';defines=@('DEFERRED')},
  @{name='lighting-forward';file='Lighting';probe='LIGHTING';defines=@()},
  @{name='lighting-deferred';file='Lighting';probe='LIGHTING';defines=@('DEFERRED')},
  @{name='grass-original';file='RunGrass';probe='GRASS';defines=@()},
  @{name='grass-enhanced';file='RunGrass';probe='GRASS';defines=@('GRASS_LIGHTING')},
  @{name='grass-pbr';file='RunGrass';probe='GRASS';defines=@('GRASS_LIGHTING','TRUE_PBR')},
  @{name='particle';file='Particle';probe='PARTICLE';defines=@()},
  @{name='effect-lighting';file='Effect';probe='EFFECT';defines=@('LIGHTING','TEXTURE','TEXCOORD','VC')},
  @{name='effect-eight-tap-function';file='Effect';probe='EFFECT';defines=@('PROBE_EFFECT_FILTER','TEXTURE','TEXCOORD','VC')},
  @{name='water-sun-function';file='Water';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0','PROBE_WATER_SUN')},
  @{name='water-root';file='Water';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0')},
  @{name='gpu-center';file='GPU';probe='GPU';defines=@()},
  @{name='gpu-vsm-center';file='GPU';probe='GPU';defines=@('VOLUMETRIC_SHADOWS')},
  @{name='effect-mixed-native-off';file='Effect';probe='EFFECT';defines=@('LIGHTING','TEXTURE','TEXCOORD','VC','TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='grass-original-optimized';file='RunGrass';probe='GRASS';defines=@('GRASS_OPTIMIZATIONS')},
  @{name='grass-enhanced-optimized';file='RunGrass';probe='GRASS';defines=@('GRASS_LIGHTING','GRASS_OPTIMIZATIONS')},
  @{name='grass-pbr-optimized';file='RunGrass';probe='GRASS';defines=@('GRASS_LIGHTING','TRUE_PBR','GRASS_OPTIMIZATIONS')},
  @{name='effect-all-vsm';file='Effect';probe='EFFECT';defines=@('LIGHTING','TEXTURE','TEXCOORD','VC','TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='lighting-all-vsm';file='Lighting';probe='LIGHTING';defines=@('TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='water-all-vsm';file='Water';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0','TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='water-spatial-function';file='Water';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0','PROBE_SPATIAL')},
  @{name='effect-spatial-function';file='Effect';probe='EFFECT';defines=@('PROBE_EFFECT_FILTER','PROBE_SPATIAL','TEXTURE','TEXCOORD','VC')},
  @{name='effect-unlit';file='Effect';probe='EFFECT';defines=@('TEXTURE','TEXCOORD','VC')},
  @{name='particle-unlit';file='Particle';probe='PARTICLE';defines=@('ENVCUBE','RAIN','EFFECTS11','DYNAMIC_CUBEMAPS')},
  @{name='tree-all-vsm';file='DistantTree';probe='TREE';defines=@('TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='grass-original-all-vsm';file='RunGrass';probe='GRASS';defines=@('TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='grass-enhanced-all-vsm';file='RunGrass';probe='GRASS';defines=@('GRASS_LIGHTING','TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='grass-pbr-all-vsm';file='RunGrass';probe='GRASS';defines=@('GRASS_LIGHTING','TRUE_PBR','TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='particle-all-vsm';file='Particle';probe='PARTICLE';defines=@('TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
  @{name='lighting-pbr';file='Lighting';probe='LIGHTING';defines=@('TRUE_PBR')},
  @{name='lighting-skin';file='Lighting';probe='LIGHTING';defines=@('FACEGEN','SKINNED')},
  @{name='lighting-soft-rim-back';file='Lighting';probe='LIGHTING';defines=@('SOFT_LIGHTING','RIM_LIGHTING','BACK_LIGHTING')},
  @{name='lighting-vegetation';file='Lighting';probe='LIGHTING';defines=@('TREE_ANIM','VC')},
  @{name='lighting-reflection';file='Lighting';probe='LIGHTING';defines=@()},
  @{name='lighting-preview';file='Lighting';probe='LIGHTING';defines=@()},
  @{name='water-refraction';file='Water';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0','REFRACTIONS')},
  @{name='water-unlit-points';file='Water';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=2')},
  @{name='water-unlit-underwater-sun';file='Water';probe='WATER';defines=@('UNDERWATER','NUM_SPECULAR_LIGHTS=0','PROBE_WATER_SUN')}
 )
 foreach($case in $cases){
  if($ExpectRed -and $case.name -notin @('tree-forward','tree-deferred')){continue}
  if($CaseFilter -and $case.name -ne $CaseFilter){continue}
  $defines=@('/D','PSHADER','/D',('PROBE_'+$case.probe))
  foreach($d in $case.defines){$defines+=@('/D',$d)}
  $output="$build\$($case.name).bin"
  Write-Output "CASE=$($case.name) PROFILE=ps_5_0 DEFINES=$($defines -join ' ') SOURCE=$sourceCS ENTRY=probeMain"
  $ErrorActionPreference='Continue'
  & $fxc /nologo /T ps_5_0 /E probeMain @defines @includes /Fo $output "$dir\transmittance_surface_probe.hlsl" 2>&1 | ForEach-Object {"$_"}
  $ErrorActionPreference='Stop'
  Write-Output "COMPILE_EXIT=$LASTEXITCODE"
  if($LASTEXITCODE -ne 0){throw "fixture compile failed: $($case.name)"}
  if(!$CompileOnly){$ErrorActionPreference='Continue';if($ExpectRed){& "$build\surface.exe" $output red 2>&1 | ForEach-Object {"$_"}}else{& "$build\surface.exe" $output 2>&1 | ForEach-Object {"$_"}};$ErrorActionPreference='Stop';Write-Output "EXECUTION_EXIT=$LASTEXITCODE";if($LASTEXITCODE -ne 0){throw "fixture behavior failed: $($case.name)"}}
 }
}finally{Pop-Location}
Write-Output 'TRANSMITTANCE_SURFACE_PROBE_EXIT=0'
