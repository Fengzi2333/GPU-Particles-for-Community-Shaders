param([switch]$ReuseBase,[string]$Mutation='')
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$cs=(Resolve-Path "$dir\..\..\CommunityShaders").Path
$evidence="$cs\build\ALL\l4-consumption"
$base="$evidence\task-1-tests"
$build="$evidence\task-2b-tests"
if(!$ReuseBase){& "$dir\run_transmittance_consumer_probe.ps1" -SkipNegative}
$encoding=New-Object Text.UTF8Encoding($false)
$text=[IO.File]::ReadAllText("$cs\src\Features\ExponentialHeightFog.cpp")
$header=[IO.File]::ReadAllText("$cs\src\Features\ExponentialHeightFog.h")
function Slice($text,$start,$end){$a=$text.IndexOf($start,[StringComparison]::Ordinal);if($a -lt 0){throw "Missing $start"};$b=$text.IndexOf($end,$a+$start.Length,[StringComparison]::Ordinal);if($b -le $a){throw "Missing $end"};$text.Substring($a,$b-$a)}
$key=Slice $header "`tstruct SolarHistoryKey" "`tbool hasLightScatteringHistory"
$gate=Slice $text "`tconst bool temporalReprojection = Util::GetTemporal();" "`tVolumetricFogCB cb{};"
$block=Slice $text "`t`tauto& particles = globals::features::gpuParticles;" "`t`tID3D11ShaderResourceView* srvs[5]"
$reset=Slice $text "`tsolarHistoryKey = {};" "`tif (materialSetupCS)"
$preflight=Slice $text "`tif (!GetMaterialSetupCS()" "`tauto& ibl = globals::features::ibl;"
if($Mutation -eq 'neverClear'){$block=$block.Replace('temporalHistoryValid = temporalHistoryValid && currentSolarKey == solarHistoryKey;','temporalHistoryValid = temporalHistoryValid;')}
if($Mutation -eq 'alwaysClear'){$block=$block.Replace('temporalHistoryValid = temporalHistoryValid && currentSolarKey == solarHistoryKey;','temporalHistoryValid = false;')}
$fixture=@'
struct FogUnderTest {
KEY
 bool hasLightScatteringHistory=false,hasConservativeDepthHistory=false;
 uint32_t lastPrepassFrame=UINT32_MAX;
 struct {float volumetricHistoryWeight=.96f;}settings;
 struct FakeCB {DirectX::XMUINT4 gridSizeAndFlags{};DirectX::XMFLOAT4 historyParameters{};}cb;
 struct Uploader {void Update(const FakeCB&) {}}upload;
 Uploader* volumetricFogCB=&upload;
 void Reset(){RESET}
 bool compileFailure=false;
 void* GetMaterialSetupCS(){return compileFailure?nullptr:this;}
 void* GetLightScatteringCS(){return compileFailure?nullptr:this;}
 void* GetIntegrationCS(){return compileFailure?nullptr:this;}
 void* GetConservativeDepthCS(){return compileFailure?nullptr:this;}
 // Output publication is separately executed against real t19 in fix probe.
 void InvalidateIntegratedLightScattering(){}
 void BindIntegratedLightScattering(){}
 void Preflight(){ID3D11ShaderResourceView* depthSrv=nullptr;PREFLIGHT}
 bool Run(){
 auto* context=globals::d3d::context;
GATE
BLOCK
 return temporalHistoryValid;
 }
};
'@
$fixture=$fixture.Replace('KEY',$key).Replace('RESET',$reset).Replace('GATE',$gate).Replace('BLOCK',$block).Replace('PREFLIGHT',$preflight)
$effects=[IO.File]::ReadAllText("$cs\src\Features\Effects11.cpp")
$class=Slice $effects "`tclass ScopedVolumetricRaysBindings" "`n}"
$bindingStart=$effects.IndexOf("`t`tauto& particles = globals::features::gpuParticles;")
$samplerStart=$effects.LastIndexOf('context->PSSetSamplers(0, 1, &sampler);',$bindingStart)
$bindingEnd=$effects.IndexOf("`t`t// Half-res dimensions for the bilateral upsample.",$bindingStart)
$bindings=$effects.Substring($samplerStart,$bindingEnd-$samplerStart)
# External engine resource adapters only; retain all actual binding calls/guard logic.
$bindings=$bindings.Replace('globals::state->sharedDataCB->CB()','externalShared').Replace('globals::state->featureDataCB->CB()','externalFeature').Replace('*globals::game::perFrame.get()','externalFrame')
$bindings=$bindings.Replace('globals::features::terrainShadows','externalTerrainFeature').Replace('globals::features::cloudShadows','externalCloudFeature')
$fixture=$class+@'

struct ExternalShadowFeature {bool loaded=true;Buffer* texShadowHeight=nullptr;Buffer* texCubemapCloudOccCopy=nullptr;};
static void ProbeEffects(ID3D11Buffer* externalShared,ID3D11Buffer* externalFeature,ID3D11Buffer* externalFrame,Buffer* fixtureTerrain,Buffer* fixtureCloud,ID3D11SamplerState* sampler,void(*callback)()){
 auto* context=globals::d3d::context;
 ExternalShadowFeature externalTerrainFeature;externalTerrainFeature.texShadowHeight=fixtureTerrain;
 ExternalShadowFeature externalCloudFeature;externalCloudFeature.texCubemapCloudOccCopy=fixtureCloud;
 ScopedVolumetricRaysBindings sharedBindings(context);
BINDINGS
 callback();
}
'@.Replace('BINDINGS',$bindings)+$fixture
[IO.File]::WriteAllText("$build\task-2b-cpu-under-test.h",$fixture,$encoding)
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'|Out-Null
Push-Location $base
try{
 & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" /I "$base" /I "$cs\build\ALL\vcpkg_installed\x64-windows-static-md-release\include" /I "$dir" /I "$cs\src\Features" "$dir\transmittance_scattering_probe_cpu.cpp" "/Fe:$build\cpu-$Mutation.exe" /link d3d11.lib d3dcompiler.lib
 Write-Output "CPU_COMPILE_EXIT=$LASTEXITCODE"
 if($LASTEXITCODE -ne 0){throw 'CPU actual gate did not compile'}
 & "$build\cpu-$Mutation.exe"
 Write-Output "CPU_EXECUTION_EXIT=$LASTEXITCODE"
 if($LASTEXITCODE -ne 0){throw 'CPU actual gate failed'}
}finally{Pop-Location}
