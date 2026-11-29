param([string]$SourceRoot,[string]$Build,[string[]]$Includes,[string]$Fxc)
$ErrorActionPreference='Stop'
# ShaderCache.cpp: Lighting augments engine descriptors with DEFERRED/TRUE_PBR;
# Grass/Tree/Effect/Water/Particle use their own technique and feature defines.
# Runtime utility adds PSHADER for ps_5_0. Compile roots, never fixture functions here.
$cases=@(
 @('Lighting',''),@('Lighting','DEFERRED'),@('Lighting','LANDSCAPE'),@('Lighting','LANDSCAPE TRUE_PBR'),
 @('Lighting','LODLANDSCAPE'),@('Lighting','LODLANDNOISE'),@('Lighting','LODOBJECTS'),
 @('Lighting','FACEGEN SKINNED'),@('Lighting','FACEGEN_RGB_TINT SKINNED'),
 @('Lighting','TREE_ANIM VC'),@('Lighting','TRUE_PBR'),@('Lighting','SOFT_LIGHTING RIM_LIGHTING BACK_LIGHTING'),
 @('RunGrass',''),@('RunGrass','GRASS_OPTIMIZATIONS'),@('RunGrass','GRASS_LIGHTING'),
 @('RunGrass','GRASS_LIGHTING GRASS_OPTIMIZATIONS'),@('RunGrass','GRASS_LIGHTING TRUE_PBR'),@('RunGrass','GRASS_LIGHTING TRUE_PBR GRASS_OPTIMIZATIONS'),
 @('DistantTree',''),@('DistantTree','DEFERRED'),@('DistantTree','RENDER_DEPTH'),
 @('Effect','LIGHTING TEXTURE TEXCOORD VC'),@('Effect','SOFT NORMALS TEXTURE FALLOFF VC TEXCOORD'),@('Effect','TEXTURE TEXCOORD VC'),
 @('Water','SPECULAR NUM_SPECULAR_LIGHTS=0'),@('Water','SPECULAR NUM_SPECULAR_LIGHTS=0 REFRACTIONS'),
 @('Water','UNDERWATER NUM_SPECULAR_LIGHTS=0 REFRACTIONS'),@('Water','LOD NUM_SPECULAR_LIGHTS=0'),
 @('Water','SPECULAR NUM_SPECULAR_LIGHTS=2'),@('Particle',''),@('Particle','ENVCUBE RAIN'),@('Particle','ENVCUBE RAIN EFFECTS11 DYNAMIC_CUBEMAPS')
)
$count=0
function CompileRoot([string]$file,[string[]]$definitions,[string]$profile='ps_5_0'){
 $script:count++
 $args=@('/D',$(if($profile -eq 'vs_5_0'){'VSHADER'}else{'PSHADER'}))
 foreach($define in $definitions){if($define){$args+=@('/D',$define)}}
 Write-Output "ROOT_CASE=$script:count PROFILE=$profile ENTRY=main SOURCE=$file DEFINES=$($args -join ' ')"
 $ErrorActionPreference='Continue'
 & $Fxc /nologo /Gis /T $profile /E main @args @Includes /Fo "$Build\root-$script:count.bin" $file 2>&1 | ForEach-Object {"$_"}
 $result=$LASTEXITCODE;$ErrorActionPreference='Stop'
 Write-Output "ROOT_COMPILE_EXIT=$result"
 if($result -ne 0){throw "Actual root compile failed: $file [$definitions]"}
}
foreach($case in $cases){foreach($world in @('', 'TERRAIN_SHADOWS CLOUD_SHADOWS VOLUMETRIC_SHADOWS')){
 $definitions=(($case[1]+' '+$world).Trim() -split ' ' | Where-Object {$_})
 CompileRoot "$SourceRoot\package\Shaders\$($case[0]).hlsl" $definitions
}}
# The optimized grass vertex bridge is a distinct stage: validate all three routes.
foreach($d in @('GRASS_OPTIMIZATIONS','GRASS_OPTIMIZATIONS GRASS_LIGHTING','GRASS_OPTIMIZATIONS GRASS_LIGHTING TRUE_PBR')){CompileRoot "$SourceRoot\package\Shaders\RunGrass.hlsl" ($d -split ' ') 'vs_5_0'}
# Alpha aliases share RenderPS. Keep the UAV diagnostic and all lighting combinations.
foreach($probe in 0,1){foreach($sky in 0,1){foreach($ibl in 0,1){foreach($shadows in 0,1,2){
 $d=@();if($probe){$d+='GPUPARTICLES_CLIP_PROBE=1'};if($sky){$d+='SKYLIGHTING'};if($ibl){$d+='IBL'};if($shadows -ge 1){$d+='VOLUMETRIC_SHADOWS'};if($shadows -eq 2){$d+=@('TERRAIN_SHADOWS','CLOUD_SHADOWS')}
 CompileRoot "$SourceRoot\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" $d
}}}}
foreach($sky in 0,1){foreach($ibl in 0,1){foreach($vsm in 0,1){foreach($ssgi in 0,1){
 $d=@();if($sky){$d+='SKYLIGHTING'};if($ibl){$d+='IBL'};if($vsm){$d+='VOLUMETRIC_SHADOWS'};if($ssgi){$d+='SSGI'}
 CompileRoot "$SourceRoot\features\GPUParticles\Shaders\GPUParticles\VolumePS.hlsl" $d
}}}}
Write-Output "ACTUAL_ROOT_MATRIX_EXIT=0 COUNT=$count (compile-only; no execution claim)"
