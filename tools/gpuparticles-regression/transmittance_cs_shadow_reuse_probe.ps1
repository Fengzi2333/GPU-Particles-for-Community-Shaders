param([ValidateSet('baseline','candidate','mutants','api-red')][string]$Phase='baseline')
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$root=(Resolve-Path "$dir\..\..").Path
$cs="$root\CommunityShaders"
$evidence="$cs\build\ALL\l4-cs-reuse-20261110"
$build="$evidence\implementation"
New-Item -ItemType Directory -Force $build | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
if(!(Get-Command cl.exe -ErrorAction SilentlyContinue)){Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null}
$manifest=Get-Content "$evidence\baseline-sha256.json" -Raw | ConvertFrom-Json
$featureIncludes=@(Get-ChildItem "$cs\features" -Directory | ForEach-Object {if(Test-Path "$($_.FullName)\Shaders"){ '/I'; "$($_.FullName)\Shaders" }})
$base="$evidence\baseline\CommunityShaders"
$cases=@(
 @{name='tree-forward';probe='TREE';defines=@()},
 @{name='tree-deferred';probe='TREE';defines=@('DEFERRED')},
 @{name='lighting-forward';probe='LIGHTING';defines=@()},
 @{name='lighting-all-vsm';probe='LIGHTING';defines=@('TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
 @{name='lighting-deferred';probe='LIGHTING';defines=@('DEFERRED')},
 @{name='grass-original';probe='GRASS';defines=@()},
 @{name='grass-enhanced';probe='GRASS';defines=@('GRASS_LIGHTING')},
 @{name='grass-pbr';probe='GRASS';defines=@('GRASS_LIGHTING','TRUE_PBR')},
 @{name='particle';probe='PARTICLE';defines=@()},
 @{name='effect-lighting';probe='EFFECT';defines=@('LIGHTING','TEXTURE','TEXCOORD','VC')},
 @{name='effect-mixed-native-off';probe='EFFECT';defines=@('LIGHTING','TEXTURE','TEXCOORD','VC','TERRAIN_SHADOWS','CLOUD_SHADOWS','VOLUMETRIC_SHADOWS')},
 @{name='water-root';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0')},
 @{name='water-sun-function';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0','PROBE_WATER_SUN')},
 @{name='water-spatial-function';probe='WATER';defines=@('SPECULAR','NUM_SPECULAR_LIGHTS=0','PROBE_SPATIAL')},
 @{name='effect-spatial-function';probe='EFFECT';defines=@('PROBE_EFFECT_FILTER','PROBE_SPATIAL','TEXTURE','TEXCOORD','VC')},
 @{name='gpu-center';probe='GPU';defines=@()},
 @{name='gpu-vsm-center';probe='GPU';defines=@('VOLUMETRIC_SHADOWS')},
 @{name='effect-unlit';probe='EFFECT';defines=@('TEXTURE','TEXCOORD','VC')},
 @{name='particle-unlit';probe='PARTICLE';defines=@('ENVCUBE','RAIN','EFFECTS11','DYNAMIC_CUBEMAPS')}
)
$runLabel=if($Phase -eq 'baseline'){'baseline-v4'}elseif($Phase -eq 'candidate'){'candidate-v3'}elseif($Phase -eq 'mutants'){'mutants-v4'}else{'api-red-v3'}
$hostBuild="$build\$runLabel";New-Item -ItemType Directory -Force $hostBuild | Out-Null
$records=@()
function Invoke-Fixture($case,$label,$overlay,$expectReject=$false){
 $out="$build\$label";New-Item -ItemType Directory -Force $out | Out-Null
 $includes=@();if($overlay){$includes+=@('/I',"$overlay\package\Shaders",'/I',"$overlay\features\GPUParticles\Shaders")}
 if($Phase -ne 'candidate'){$includes+=@('/I',"$base\package\Shaders",'/I',"$base\features\GPUParticles\Shaders")}
 $includes+=@('/I',"$cs\package\Shaders")+$featureIncludes
 $defines=@('/D','PSHADER','/D',('PROBE_'+$case.probe));foreach($d in $case.defines){$defines+=@('/D',$d)}
 $bin="$out\$($case.name).bin"
 $command="fxc /nologo /T ps_5_0 /E probeMain $($defines -join ' ') $($includes -join ' ') /Fo $bin $dir\transmittance_cs_shadow_reuse_probe.hlsl"
 [IO.File]::WriteAllText("$out\$($case.name)-command.txt",$command,$utf8)
 $ErrorActionPreference='Continue'
 $compile=@(& $fxc /nologo /T ps_5_0 /E probeMain @defines @includes /Fo $bin "$dir\transmittance_cs_shadow_reuse_probe.hlsl" 2>&1 | ForEach-Object {"$_"});$compileExit=$LASTEXITCODE
 $ErrorActionPreference='Stop'
 [IO.File]::WriteAllLines("$out\$($case.name)-compile.log",[string[]]$compile,$utf8)
 if($compileExit -ne 0){if($Phase -eq 'api-red'){Write-Output 'API_COMPILE_MISSING_RED=PASS';$global:LASTEXITCODE=0;return};throw "compile failed $label/$($case.name): $($compile -join ' ')"}
 $ErrorActionPreference='Continue'
 $result=@(& "$hostBuild\probe.exe" $bin 2>&1 | ForEach-Object {"$_"});$exit=$LASTEXITCODE
 $ErrorActionPreference='Stop'
 [IO.File]::WriteAllLines("$out\$($case.name)-execution.log",[string[]]$result,$utf8)
 Write-Host "$label/$($case.name) WARP_EXIT=$exit DXBC_SHA256=$((Get-FileHash $bin -Algorithm SHA256).Hash)"
 if(($expectReject -and $exit -eq 0) -or (!$expectReject -and $exit -ne 0)){throw "unexpected behavior $label/$($case.name): $($result -join ' ')"}
 return [pscustomobject]@{label=$label;name=$case.name;compileExit=$compileExit;executionExit=$exit;rejected=$expectReject;sha256=(Get-FileHash $bin -Algorithm SHA256).Hash;output=$result}
}
Push-Location $hostBuild
try{
 [IO.File]::WriteAllText("$hostBuild\host-command.txt","cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 $dir\transmittance_cs_shadow_reuse_probe.cpp /Fe:$hostBuild\probe.exe /link d3d11.lib d3dcompiler.lib dxguid.lib",$utf8)
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 "$dir\transmittance_cs_shadow_reuse_probe.cpp" /Fe:"$hostBuild\probe.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib 2>&1 | ForEach-Object {"$_"} | Tee-Object -FilePath "$hostBuild\host-compile.log"
 if($LASTEXITCODE -ne 0){throw 'host compilation failed'}
 if($Phase -eq 'api-red'){$null=Invoke-Fixture @{name='api-vsm';probe='API';defines=@('VOLUMETRIC_SHADOWS')} 'api-red-v3' '';return}
 if($Phase -eq 'mutants'){
 $mutations=@(
 @{name='missingT';file='package/Shaders/RunGrass.hlsl';old='dirLightColor *= GPUParticlesTransmittanceAtWorldPosition(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz);';new='dirLightColor *= 1.0;';case='grass-original'},
 @{name='doubleT';file='package/Shaders/Lighting.hlsl';old='* GPUParticlesTransmittanceAtWorldPosition(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz);';new='* pow(GPUParticlesTransmittanceAtWorldPosition(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz), 2);';case='lighting-forward'},
 @{name='wrongOffset';file='package/Shaders/DistantTree.hlsl';old='input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz';new='input.WorldPosition.xyz - FrameBuffer::CameraPosAdjust.xyz';case='tree-forward'},
 @{name='ambientLeak';file='package/Shaders/DistantTree.hlsl';old='diffuseColor += directionalAmbientColor;';new='diffuseColor += directionalAmbientColor * GPUParticlesTransmittanceAtWorldPosition(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz);';case='tree-forward'},
 @{name='nativeGate';file='package/Shaders/Effect.hlsl';old='unusedSurfaceShadow, true, ShadowSampling::HasDirectionalShadows()';new='unusedSurfaceShadow, true, true';case='effect-mixed-native-off'},
 @{name='l4OnlyGate';file='package/Shaders/Effect.hlsl';old='ShadowSampling::HasDirectionalShadows() || GPUParticlesTransmittanceIsEnabled()';new='ShadowSampling::HasDirectionalShadows()';case='effect-lighting'},
 @{name='pathEndpoint';file='package/Shaders/Common/ShadowSampling.hlsli';old='GPUParticlesTransmittanceAtWorldPosition(sampledPositionWS + FrameBuffer::CameraPosAdjust.xyz)';new='GPUParticlesTransmittanceAtWorldPosition(positionWS + FrameBuffer::CameraPosAdjust.xyz)';case='water-spatial-function'},
 @{name='waterSunPoint';file='package/Shaders/Water.hlsl';old='GPUParticlesTransmittanceAtWorldPosition(worldPosition + FrameBuffer::CameraPosAdjust.xyz)';new='GPUParticlesTransmittanceAtWorldPosition(worldPosition + float3(128,0,0) + FrameBuffer::CameraPosAdjust.xyz)';case='water-spatial-function'}
 )
 foreach($m in $mutations){
  $overlay="$build\mutants-v4\$($m.name)\source"
  foreach($entry in $manifest | Where-Object role -eq 'mutable'){
   $relative=$entry.path.Substring('CommunityShaders/'.Length);$copy="$overlay\$relative"
   New-Item -ItemType Directory -Force (Split-Path -Parent $copy) | Out-Null
   Copy-Item "$base\$relative" $copy
  }
  $destination="$overlay\$($m.file)";New-Item -ItemType Directory -Force (Split-Path -Parent $destination) | Out-Null
  $text=[IO.File]::ReadAllText("$base\$($m.file)");if(!$text.Contains($m.old)){throw "missing mutation anchor $($m.name)"};[IO.File]::WriteAllText($destination,$text.Replace($m.old,$m.new),$utf8)
  $records+=Invoke-Fixture ($cases|Where-Object name -eq $m.case) "mutants-v4/$($m.name)" $overlay $true
 }
 }else{
 foreach($case in $cases){$records+=Invoke-Fixture $case $runLabel ''}
 if($Phase -eq 'candidate'){
  foreach($suffix in @('native-off','vsm','large-vsm','invalid-vsm')){
   $apiDefines=@('VOLUMETRIC_SHADOWS');if($suffix -eq 'large-vsm'){$apiDefines+='PROBE_PRECISION'}
   $records+=Invoke-Fixture @{name="api-$suffix";probe='API';defines=$apiDefines} $runLabel ''
  }
  $baseline=Get-Content "$build\baseline-v4-results.json" -Raw | ConvertFrom-Json
  foreach($r in $records|Where-Object {$_.name -notlike 'api-*'}){
   $old=$baseline|Where-Object name -eq $r.name
   $a=($r.output -replace [regex]::Escape("$build\candidate-v3"),'FIXTURE') -join "`n"
   $b=($old.output -replace [regex]::Escape("$build\baseline-v4"),'FIXTURE') -join "`n"
   if($a -ne $b){throw "baseline/candidate output mismatch $($r.name)"}
  }
 }
 }
 $records | ConvertTo-Json -Depth 8 | ForEach-Object {[IO.File]::WriteAllText("$build\$runLabel-results.json",$_,$utf8)}
 if($Phase -eq 'mutants'){
  $baseline=Get-Content "$build\baseline-v4-results.json" -Raw | ConvertFrom-Json
  foreach($r in $records){if($r.sha256 -eq ($baseline|Where-Object name -eq $r.name).sha256){throw "mutant unchanged DXBC $($r.label)"}}
 }
}finally{Pop-Location}
$global:LASTEXITCODE=0
Write-Output "PHASE=$Phase PASS"
