param([string]$Mutation='')
$ErrorActionPreference='Stop';$dir=Split-Path -Parent $MyInvocation.MyCommand.Path;$root=(Resolve-Path "$dir\..\..").Path;$cs="$root\CommunityShaders";$e="$cs\build\ALL\l4-consumption";$build="$e\task-2b-dispatch-tests"
. "$dir\legacy_regression_paths.ps1"
$build=Resolve-LegacyRegressionBuildDirectory $build
New-Item -ItemType Directory -Force $build|Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem;$zip=[IO.Compression.ZipFile]::OpenRead("$e\task-2b-round0.zip")
function Old($p){$r=New-Object IO.StreamReader($zip.GetEntry($p).Open());try{$r.ReadToEnd()}finally{$r.Dispose()}}
function DispatchCode($s,$name){
 $a=$s.IndexOf('const uint32_t groupX =');$b=$s.IndexOf('context->CSSetShaderResources(17',$a);$decl=$s.Substring($a,$b-$a)
 $a=$s.IndexOf('context->CSSetShader(GetLightScatteringCS(), nullptr, 0);')+'context->CSSetShader(GetLightScatteringCS(), nullptr, 0);'.Length
 $b=$s.IndexOf('uavs[0] = nullptr;',$a);$call=$s.Substring($a,$b-$a)
 if($Mutation -eq 'missingSlices' -and $name -eq 'CurrentDispatch'){$call=$call.Replace('context->Dispatch(groupX, groupY, scatteringGroupZ);','context->Dispatch(groupX, groupY, groupZ); (void)scatteringGroupZ;')}
 $call=$call.Replace('context->Dispatch','recordingContext->Dispatch')
 "Recorded $name(DirectX::XMUINT4 currentGridSize){Recorder recorder;auto* recordingContext=&recorder; $decl $call recorder.result.materialZ=groupZ;return recorder.result;}"
}
try{$old=Old 'CommunityShaders/features/Exponential Height Fog/Shaders/ExponentialHeightFog/VolumetricFogLightScatteringCS.hlsl';$oldCpp=Old 'CommunityShaders/src/Features/ExponentialHeightFog.cpp'}finally{$zip.Dispose()}
$enc=New-Object Text.UTF8Encoding($false);[IO.File]::WriteAllText("$build\round0.hlsl",$old,$enc)
$cpp=[IO.File]::ReadAllText("$cs\src\Features\ExponentialHeightFog.cpp")
[IO.File]::WriteAllText("$build\dispatch-under-test.h",(DispatchCode $oldCpp 'OldDispatch')+(DispatchCode $cpp 'CurrentDispatch'),$enc)
$vs='C:\Program Files\Microsoft Visual Studio\18\Community';Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll";Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'|Out-Null
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$manifest=Get-Content "$e\baseline-task2a-manifest.json" -Raw|ConvertFrom-Json
$includes=@('/I',"$cs\package\Shaders");foreach($p in @($manifest.PSObject.Properties.Name|Where-Object {$_ -match '^CommunityShaders/features/.+/Shaders/'}|ForEach-Object{($_ -split '/Shaders/')[0]+'/Shaders'}|Sort-Object -Unique)){$includes+=@('/I',"$root\$p")}
Push-Location $build
try{
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$build" "$dir\transmittance_scattering_probe_dispatch.cpp" /Fe:"$build\dispatch.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib
 if($LASTEXITCODE -ne 0){throw 'dispatch host compile failed'};Write-Output 'DISPATCH_HOST_COMPILE_EXIT=0'
 foreach($flags in @('runtime','strict')){foreach($local in @(0,1)){
  foreach($version in @('old','current')){
   $file=if($version -eq 'old'){"$build\round0.hlsl"}else{"$cs\features\Exponential Height Fog\Shaders\ExponentialHeightFog\VolumetricFogLightScatteringCS.hlsl"}
   $args=@('/nologo','/Ges','/O3','/T','cs_5_0','/E','main','/D','COMPUTESHADER','/D','TERRAIN_SHADOWS','/D','CLOUD_SHADOWS','/D','VOLUMETRIC_SHADOWS','/D','IBL');if($flags -eq 'strict'){$args+='/Gis'};if($local){$args+=@('/D','LIGHT_LIMIT_FIX')}
   Write-Output "DISPATCH_SHADER=$version FLAGS=$($args -join ',') LOCAL=$local"
   $ErrorActionPreference='Continue';$result=@(& $fxc @args @includes /Fo "$build\$version.bin" $file 2>&1|ForEach-Object{"$_"});$exit=$LASTEXITCODE;$ErrorActionPreference='Stop';$result|Write-Output
   if($exit -ne 0){throw 'dispatch production shader compile failed'}
   if($version -eq 'current' -and ($result -join '') -match 'X4714'){throw '128-thread shader still exceeds recommended group register total'}
  }
  & "$build\dispatch.exe" "$build\old.bin" "$build\current.bin" $local
  Write-Output "DISPATCH_EXECUTION_EXIT=$LASTEXITCODE";if($LASTEXITCODE -ne 0){throw 'dispatch output/coverage equivalence failed'}
 }}
}finally{Pop-Location}
Write-Output 'FIX_DISPATCH_EQUIVALENCE=PASS'
