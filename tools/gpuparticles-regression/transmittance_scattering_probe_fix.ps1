param([switch]$Round0,[string]$Mode='publish',[string]$Mutation='')
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$root=(Resolve-Path "$dir\..\..").Path;$cs="$root\CommunityShaders";$e="$cs\build\ALL\l4-consumption";$build="$e\task-2b-fix-tests"
New-Item -ItemType Directory -Force $build|Out-Null
function Source($p){if($Round0){$r=New-Object IO.StreamReader($zip.GetEntry($p).Open());try{$r.ReadToEnd()}finally{$r.Dispose()}}else{[IO.File]::ReadAllText("$root\$p")}}
function Slice($s,$a,$b){$i=$s.IndexOf($a);if($i -lt 0){throw "missing $a"};$j=$s.IndexOf($b,$i+$a.Length);if($j -lt 0){throw "missing $b"};$s.Substring($i,$j-$i)}
if($Round0){Add-Type -AssemblyName System.IO.Compression.FileSystem;$zip=[IO.Compression.ZipFile]::OpenRead("$e\task-2b-round0.zip")}
try{
 $s=Source 'CommunityShaders/src/Features/ExponentialHeightFog.cpp';$fx=Source 'CommunityShaders/src/Features/Effects11.cpp'
 $methods=(Slice $s 'void ExponentialHeightFog::BindIntegratedLightScattering()' 'void ExponentialHeightFog::Prepass()')
 if($s.Contains('void ExponentialHeightFog::InvalidateIntegratedLightScattering()')){$methods=(Slice $s 'void ExponentialHeightFog::InvalidateIntegratedLightScattering()' 'void ExponentialHeightFog::BindIntegratedLightScattering()')+$methods}
 $clear=Slice $s 'void ExponentialHeightFog::ClearShaderCache()' 'void ExponentialHeightFog::CaptureDirectionalShadowMap()'
 $failure=Slice $s "`tif (!GetMaterialSetupCS()" "`tauto& ibl = globals::features::ibl;"
 $zero=Slice $s "`tif (settings.fogDensity <= 0.0f)" "`tID3D11ShaderResourceView* directionalShadowLightData"
 $tail=Slice $s "`tlastPrepassFrame = globals::state->frameCount;" 'void ExponentialHeightFog::RegisterWeatherVariables()'
 $tail=$tail.Substring(0,$tail.LastIndexOf('}'))
 $prepare=Slice $fx "`tif (!raymarchVolumetricRaysPS)" "`tif (!additiveBlendState)"
 if($fx.Contains("`tif (volumetricRaysShadersFailed)")){$prepare=Slice $fx "`tif (volumetricRaysShadersFailed)" "`tif (!additiveBlendState)"}
 $fxClear=Slice $fx 'void Effects11::ClearShaderCache()' 'void Effects11::Prepass()'
 $generated=$methods+$clear+"`nvoid Fog::Fail(){ID3D11ShaderResourceView* depthSrv=nullptr;"+$failure+"}`nvoid Fog::Zero(){"+$zero+"}`nvoid Fog::Publish(){"+$tail+"}`nvoid Rays::Prepare(){"+$prepare+"}`n"+$fxClear
 $generated=$generated.Replace('ExponentialHeightFog::','Fog::').Replace('Effects11::ClearShaderCache','Rays::ClearShaderCache')
 # Rename only the external context receiver to avoid the shared host global shadow warning.
 $generated=$generated.Replace('auto context = globals::d3d::context;','auto publicationContext = globals::d3d::context;').Replace('if (!context)','if (!publicationContext)').Replace("`tcontext->PSSetShaderResources(19", "`tpublicationContext->PSSetShaderResources(19")
 if($Mutation -eq 'staleOutput'){$generated=$generated.Replace('hasIntegratedLightScattering && globals::state && integratedLightScatteringFrame == globals::state->frameCount && integratedLightScattering','integratedLightScattering')}
 if($Mutation -eq 'repeatCompile'){$generated=$generated.Replace('!lightScatteringCS && !volumetricShadersFailed','!lightScatteringCS')}
 [IO.File]::WriteAllText("$build\fix-under-test.h",$generated,(New-Object Text.UTF8Encoding($false)))
}finally{if($zip){$zip.Dispose()}}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community';Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll";Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'|Out-Null
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$includes=@('/I',"$cs\package\Shaders",'/I',"$cs\features\Exponential Height Fog\Shaders")
& $fxc /nologo /Ges /O3 /T ps_5_0 /E probeMain /D PSHADER /D PROBE_PUBLICATION @includes /Fo "$build\publication.bin" "$dir\transmittance_scattering_probe.hlsl"
if($LASTEXITCODE -ne 0){throw 'publication production function compile failed'}
Push-Location $build
try{& cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$build" "$dir\transmittance_scattering_probe_fix.cpp" /Fe:"$build\fix.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib
 Write-Output "FIX_COMPILE_EXIT=$LASTEXITCODE";if($LASTEXITCODE -ne 0){throw 'fix host compile failed'}
 & "$build\fix.exe" $Mode "$build\publication.bin"
 Write-Output "FIX_EXECUTION_EXIT=$LASTEXITCODE";if($LASTEXITCODE -ne 0){throw 'fix behavior failed'}
}finally{Pop-Location}
