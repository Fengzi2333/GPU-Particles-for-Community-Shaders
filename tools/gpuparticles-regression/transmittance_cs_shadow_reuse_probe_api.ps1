$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$root=(Resolve-Path "$dir\..\..").Path
$cs="$root\CommunityShaders"
$build="$cs\build\ALL\l4-cs-reuse-20261110\implementation\extended-v4"
New-Item -ItemType Directory -Force $build | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$manifest=Get-Content "$cs\build\ALL\l4-cs-reuse-20261110\baseline-sha256.json" -Raw | ConvertFrom-Json
$oldManifest=Get-Content "$cs\build\ALL\l4-consumption\baseline-task1-manifest.json" -Raw | ConvertFrom-Json
$featureIncludes=@();foreach($feature in @($oldManifest.PSObject.Properties.Name | Where-Object {$_ -match '^CommunityShaders/features/.+/Shaders/'} | ForEach-Object {($_ -split '/Shaders/')[0]+'/Shaders'} | Sort-Object -Unique)){$featureIncludes+=@('/I',"$root\$feature")}
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
if(!(Get-Command cl.exe -ErrorAction SilentlyContinue)){Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null}
$records=@()
function Run($name,$label,$overlay='',$gpu=$false,$reject=$false){
 $out="$build\$label";New-Item -ItemType Directory -Force $out | Out-Null
 $includes=@();if($overlay){$includes+=@('/I',"$overlay\package\Shaders",'/I',"$overlay\features\GPUParticles\Shaders")}
 $includes+=@('/I',"$cs\package\Shaders")+$featureIncludes
 $defines=@('/D','PSHADER','/D','VOLUMETRIC_SHADOWS');if($gpu){$defines+=@('/D','PROBE_GPU')}else{$defines+=@('/D','PROBE_API')};if($name -like '*large*'){$defines+=@('/D','PROBE_PRECISION')}
 $bin="$out\$name.bin"
 [IO.File]::WriteAllText("$out\$name-command.txt","fxc /nologo /T ps_5_0 /E probeMain $($defines -join ' ') $($includes -join ' ') /Fo $bin $dir\transmittance_cs_shadow_reuse_probe.hlsl`n$build\probe.exe $bin",$utf8)
 $ErrorActionPreference='Continue'
 $compile=@(& $fxc /nologo /T ps_5_0 /E probeMain @defines @includes /Fo $bin "$dir\transmittance_cs_shadow_reuse_probe.hlsl" 2>&1 | ForEach-Object {"$_"});$compileExit=$LASTEXITCODE
 $ErrorActionPreference='Stop'
 [IO.File]::WriteAllLines("$out\$name-compile.log",[string[]]$compile,$utf8)
 if($compileExit -ne 0){throw "compile $label/$name failed: $($compile -join ' ')"}
 $ErrorActionPreference='Continue'
 $output=@(& "$build\probe.exe" $bin 2>&1 | ForEach-Object {"$_"});$exit=$LASTEXITCODE
 $ErrorActionPreference='Stop'
 [IO.File]::WriteAllLines("$out\$name-execution.log",[string[]]$output,$utf8)
 if(($reject -and $exit -eq 0) -or (!$reject -and $exit -ne 0)){throw "behavior $label/$name failed: $($output -join ' ')"}
 Write-Host "$label/$name COMPILE=0 WARP=$exit REJECT_EXPECTED=$reject"
 return [pscustomobject]@{name=$name;label=$label;sha256=(Get-FileHash $bin -Algorithm SHA256).Hash;compileExit=$compileExit;executionExit=$exit;expectedRejection=$reject;output=$output}
}
Push-Location $build
try{
 [IO.File]::WriteAllText("$build\host-command.txt","cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 $dir\transmittance_cs_shadow_reuse_probe.cpp /Fe:$build\probe.exe /link d3d11.lib d3dcompiler.lib dxguid.lib",$utf8)
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 "$dir\transmittance_cs_shadow_reuse_probe.cpp" /Fe:"$build\probe.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib 2>&1 | ForEach-Object {"$_"} | Tee-Object -FilePath "$build\host-compile.log"
 if($LASTEXITCODE -ne 0){throw 'host compilation failed'}
 foreach($name in @('api-native-off','api-vsm','api-large-vsm','api-invalid-vsm','api-invalid-tau-vsm','api-invalid-nan-vsm')){$records+=Run $name 'positive'}
 $records+=Run 'gpu-center' 'positive' '' $true
 $mutants=@(
 @{name='missing-adapter-T';file='package/Shaders/Common/ShadowSampling.hlsli';old='return GPUParticlesTransmittanceAtWorldPosition(positionAbsoluteWS);';new='return 1.0;';case='api-vsm'},
 @{name='double-lighting-T';file='package/Shaders/Common/ShadowSampling.hlsli';old='return GetLightingShadow(positionWS, detailedShadow) * GetVolumeTransmittance(positionAbsoluteWS);';new='return GetLightingShadow(positionWS, detailedShadow) * pow(GetVolumeTransmittance(positionAbsoluteWS),2);';case='api-vsm'},
 @{name='detailed-leak';file='package/Shaders/Common/ShadowSampling.hlsli';old='return GetLightingShadow(positionWS, detailedShadow) * GetVolumeTransmittance(positionAbsoluteWS);';new='float shadow = GetLightingShadow(positionWS, detailedShadow); float volume = GetVolumeTransmittance(positionAbsoluteWS); detailedShadow *= volume; return shadow * volume;';case='api-vsm'},
 @{name='absolute-roundtrip';file='package/Shaders/Common/ShadowSampling.hlsli';old='return GetLightingShadow(positionWS, detailedShadow) * GetVolumeTransmittance(positionAbsoluteWS);';new='return GetLightingShadow(positionWS, detailedShadow) * GetVolumeTransmittance(positionWS + FrameBuffer::CameraPosAdjust.xyz);';case='api-large-vsm'},
 @{name='strength-gate';file='features/GPUParticles/Shaders/GPUParticles/ParticleDirectionalLighting.hlsli';old='if (a_shadowStrength > 0.0f)';new='if (true)';case='gpu-center'}
 )
 foreach($m in $mutants){
  $overlay="$build\mutants\$($m.name)\source"
  foreach($entry in $manifest|Where-Object role -eq 'mutable'){$relative=$entry.path.Substring('CommunityShaders/'.Length);$dest="$overlay\$relative";New-Item -ItemType Directory -Force (Split-Path -Parent $dest) | Out-Null;Copy-Item "$root\$($entry.path)" $dest}
  $file="$overlay\$($m.file)";$text=[IO.File]::ReadAllText($file);if(!$text.Contains($m.old)){throw "missing mutation anchor $($m.name)"};[IO.File]::WriteAllText($file,$text.Replace($m.old,$m.new),$utf8)
  $r=Run $m.case "mutants/$($m.name)" $overlay ($m.case -eq 'gpu-center') $true
  if($r.sha256 -eq ($records|Where-Object {$_.label -eq 'positive' -and $_.name -eq $m.case}).sha256){throw "mutant unchanged DXBC $($m.name)"}
  $records+=$r
 }
 [IO.File]::WriteAllText("$build\results.json",($records|ConvertTo-Json -Depth 8),$utf8)
}finally{Pop-Location}
$global:LASTEXITCODE=0
Write-Output 'EXTENDED_API_AND_MUTANTS_PASS'
