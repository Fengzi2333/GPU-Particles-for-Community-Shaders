param([switch]$ExpectRed)
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$cs=(Resolve-Path "$dir\..\..\CommunityShaders").Path
. "$dir\legacy_regression_paths.ps1"
$build=Resolve-LegacyRegressionBuildDirectory "$cs\build\ALL\l4-input-tests"
New-Item -ItemType Directory -Force $build | Out-Null
if($ExpectRed){
 $encoding=New-Object Text.UTF8Encoding($false)
 Add-Type -AssemblyName System.IO.Compression.FileSystem
 $zip=[IO.Compression.ZipFile]::OpenRead("$cs\build\ALL\l4-production\baseline-1-16-4-before-l4.zip")
 try {
  $paths=@('CommunityShaders/src/Features/GPUParticles.cpp','CommunityShaders/src/Features/GPUParticles.h','CommunityShaders/src/Features/GPUParticlesVolumeRenderer.h','tools/gpuparticles-regression/particle_frame_lifecycle_probe.cpp','tools/gpuparticles-regression/run_particle_frame_lifecycle_probe.ps1')
  foreach($path in $paths){$entry=$zip.GetEntry($path);if(!$entry){throw "Baseline missing $path"};[IO.Compression.ZipFileExtensions]::ExtractToFile($entry,"$build\baseline-$(Split-Path $path -Leaf)",$true)}
 }finally{$zip.Dispose()}
 # The baseline owner is executed unchanged except test-only public visibility of its read-only observation.
 $oldRenderer=[IO.File]::ReadAllText("$build\baseline-GPUParticlesVolumeRenderer.h").Replace('class Renderer','struct Renderer')
 [IO.File]::WriteAllText("$build\baseline-GPUParticlesVolumeRenderer.h",$oldRenderer,$encoding)
 $oldHost=[IO.File]::ReadAllText("$build\baseline-particle_frame_lifecycle_probe.cpp")
 $oldHost=$oldHost.Replace('struct GPUParticles {',"#include `"baseline-GPUParticlesVolumeRenderer.h`"`r`nstruct GPUParticles {`r`n GPUParticlesVolume::Renderer volumeRenderer;")
 $oldHost=$oldHost.Replace('struct EmitterDefinition {','struct EmitterDefinition { bool volume=true;std::string volumeAsset="Volumes/baseline.vdb";')
 $oldHost=$oldHost.Replace('template<class...T> void error(T&&...){}','template<class...T> void error(T&&...){} template<class...T> void warn(T&&...){}')
 [IO.File]::WriteAllText("$build\baseline-particle_frame_lifecycle_probe.cpp",$oldHost,$encoding)
 New-Item -ItemType Directory -Force "$build\Utils","$build\Data\Volumes" | Out-Null
 [IO.File]::WriteAllText("$build\Utils\D3D.h",'namespace Util {template<class T>void SetResourceName(T*,const char*){}}',$encoding)
 $bytes=New-Object byte[] 144
 [Array]::Copy([Text.Encoding]::ASCII.GetBytes('GPVOL'),0,$bytes,0,5)
 foreach($pair in @(@(8,1),@(12,128),@(16,1),@(24,2),@(28,2),@(32,2),@(48,16))){[Array]::Copy([BitConverter]::GetBytes([uint32]$pair[1]),0,$bytes,$pair[0],4)}
 foreach($offset in @(56,76,96,116)){[Array]::Copy([BitConverter]::GetBytes([single]1),0,$bytes,$offset,4)}
 for($i=0;$i -lt 8;++$i){$bytes[129+2*$i]=0x3c}
 [IO.File]::WriteAllBytes("$build\Data\Volumes\baseline.vdb.gpvol",$bytes)
 $red=[IO.File]::ReadAllText("$build\baseline-run_particle_frame_lifecycle_probe.ps1")
 $red=$red.Replace('$dir = Split-Path -Parent $MyInvocation.MyCommand.Path',"$"+"dir = '$dir'")
 $red=$red.Replace("'build\ALL\particle-frame-tests'","'build\ALL\l4-input-tests'")
 $red=$red.Replace('[IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")','[IO.File]::ReadAllText("$build\baseline-GPUParticles.cpp")')
 $red=$red.Replace('[IO.File]::ReadAllText("$cs\src\Features\GPUParticles.h")','[IO.File]::ReadAllText("$build\baseline-GPUParticles.h")')
 $red=$red.Replace('"$dir\particle_frame_lifecycle_probe.cpp"','"$build\baseline-red.cpp"')
 $a=$red.IndexOf('    # Persist executable fault-injection controls.');$b=$red.IndexOf('} finally {',$a)
 if($a -lt 0 -or $b -le $a){throw 'Baseline runner anchors changed'}
 $red=$red.Remove($a,$b-$a)
 $start=$red.IndexOf('    & .\particle-frame.exe');$end=$red.IndexOf('} finally {',$start)
 $red=$red.Remove($start,$end-$start).Insert($start,@'
    $output=& .\particle-frame.exe
    $exit=$LASTEXITCODE;$output | Write-Output
    if($exit -eq 0 -or ($output -join "`n") -notmatch 'FAIL: Early alone must publish density/material inputs without Draw'){throw 'Baseline RED was not the expected executable behavior'}
    Write-Output 'BASELINE_EARLY_INPUTS_RED=PASS (compiled exact pre-task production; missing Early inputs assertion fails)'
'@+"`r`n")
 [IO.File]::WriteAllText("$build\baseline-red.cpp",@'
#define main old_lifecycle_main
#include "baseline-particle_frame_lifecycle_probe.cpp"
#undef main
int main(){try{Ptr<ID3D11Device> device;Ptr<ID3D11DeviceContext> context;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));globals::d3d::device=device.get();globals::d3d::context=context.get();Production();context->ClearState();GPUParticles p;Init(p);Next();globals::game::renderer->old_lifecycle_main=false;p.EarlyPrepass();Check(Ready(p,true),"baseline Early core publishes without Draw");const bool densityPrepared=bool(p.volumeRenderer.atlasView);p.volumeRenderer.LoadAssets(device.get(),{{p.emitters[0].volumeAsset,0,0,8,true}});Check(bool(p.volumeRenderer.atlasView),"baseline actual late loader accepts valid density fixture");std::cout<<"BASELINE_LATE_ASSET_LOAD=PASS (valid WARP atlas; absent immediately after actual Early)\n";Check(densityPrepared,"Early alone must publish density/material inputs without Draw");return 0;}catch(const std::exception& e){std::cout<<"FAIL: "<<e.what()<<'\n';return 1;}}
'@,$encoding)
 [IO.File]::WriteAllText("$build\run-baseline-red.ps1",$red,$encoding)
 & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$build\run-baseline-red.ps1"
 exit $LASTEXITCODE
}
# Reuse the existing production lifecycle extraction and all its assertions, not a model scheduler.
$runner=[IO.File]::ReadAllText("$dir\run_particle_frame_lifecycle_probe.ps1")
$runner=$runner.Replace("$"+'dir = Split-Path -Parent $MyInvocation.MyCommand.Path',"$"+"dir = '$dir'")
$buildAnchor="ResolveFixtureBuildDirectory `$cs `$BuildDirectory 'particle-frame-tests'"
if (!$runner.Contains($buildAnchor)) { throw 'Lifecycle BuildDirectory contract changed' }
$runner=$runner.Replace($buildAnchor, "ResolveFixtureBuildDirectory `$cs '$build' 'particle-frame-tests'")
$runner=$runner.Replace('"$dir\particle_frame_lifecycle_probe.cpp"','"$dir\transmittance_inputs_probe.cpp"')
# Only the positive executable is needed here; original runner retains all fault controls.
$a=$runner.IndexOf('    # Persist executable fault-injection controls.')
$b=$runner.IndexOf('} finally {',$a)
if($a -lt 0 -or $b -lt $a){throw 'Lifecycle extraction runner anchors changed'}
$runner=$runner.Remove($a,$b-$a)
$encoding=New-Object Text.UTF8Encoding($false)
$text=[IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")
$header=[IO.File]::ReadAllText("$cs\src\Features\GPUParticles.h")
function SliceText([string]$value,[string]$start,[string]$end){$a=$value.IndexOf($start);$b=$value.IndexOf($end,$a+$start.Length);if($a -lt 0 -or $b -le $a){throw "Missing extraction $start"};$value.Substring($a,$b-$a)}
$members=(SliceText $header 'struct EmitterRenderData' 'static_assert(sizeof(EmitterRenderData)')
# Remove the alignment macro between the declaration and its layout assertions.
$members=$members.Substring(0,$members.IndexOf('};')+2)
$members+=(SliceText $header 'struct PhysicalInputs' '/** @brief Rejects stale')
$members+=@'
    void BuildEmitterRenderData(); void PreparePhysicalInputs();
    bool QueryPhysicalInputs(uint32_t,PhysicalInputs&)const;
    bool IsPhysicalInputsCurrent(const PhysicalInputs&)const;
    void UploadEmitterRenderData(const ParticleLighting::Frame&);
#ifndef TRANSMITTANCE_PRODUCTION_PROBE
    GPUParticlesTransmittance::Mode transmittanceMode=GPUParticlesTransmittance::Mode::Off;
#endif
    bool EmitterOccluded(const EmitterDefinition&)const{return true;}
    static constexpr uint32_t kNoTexture=UINT32_MAX;
    std::vector<EmitterRenderData> emitterRenderDataScratch,physicalMaterialScratch;
    std::unique_ptr<StructuredBuffer> physicalMaterialBuffer,emitterRenderDataBuffer;
    uint32_t physicalMaterialCapacity=0,renderDataCapacity=0;
    uint64_t physicalMaterialGeneration=0;
    PhysicalInputs physicalInputs;
    GPUParticlesVolume::Renderer volumeRenderer;
    std::shared_ptr<Texture2D> emitterTextureArray;
    std::array<std::shared_ptr<Texture2D>,4> materialTextureArrays;
'@
[IO.File]::WriteAllText("$build\inputs_members.h",$members,$encoding)
$fixtureHost=[IO.File]::ReadAllText("$dir\particle_frame_lifecycle_probe.cpp")
$fixtureHost=$fixtureHost.Replace('struct GPUParticles : LegacyTransmittanceHost::NativeBoundary {',"#include `"inputs_support.h`"`r`nstruct GPUParticles : LegacyTransmittanceHost::NativeBoundary {")
$fixtureHost=$fixtureHost.Replace('struct float4 {float x=0,y=0,z=0,w=0;};','struct float4 {float x=0,y=0,z=0,w=0; float4()=default; float4(float a,float b,float c,float d):x(a),y(b),z(c),w(d){} };')
$fixtureHost=$fixtureHost.Replace('struct float4x4 {float values[16]{};};',"#include <DirectXMath.h>`r`nusing float4x4=DirectX::XMFLOAT4X4;")
# Production headers own winrt::com_ptr; retain the old host's out-parameter
# syntax with a fixture-local adapter, not a competing definition of that type.
$pointerAdapter=@'
#include <winrt/base.h>
template<class T> struct LegacyTransmittancePtr : winrt::com_ptr<T> {
    using Base=winrt::com_ptr<T>;
    using Base::operator=;
    T* Get() const noexcept { return this->get(); }
    void Reset() noexcept { Base::operator=(nullptr); }
    T** operator&() noexcept { Reset(); return this->put(); }
    template<class U> HRESULT As(U** out) const noexcept {
        return this->get()->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out));
    }
};
template<class T> using Ptr=LegacyTransmittancePtr<T>;
'@
$pointerAnchor='(?m)^namespace winrt \{ template<class T> struct com_ptr[^\r\n]+\r?\n^template<class T> using Ptr=winrt::com_ptr<T>;'
if($fixtureHost -notmatch $pointerAnchor){throw 'Lifecycle COM adapter anchor missing'}
$fixtureHost=[regex]::Replace($fixtureHost,$pointerAnchor,$pointerAdapter)
$fixtureHost=$fixtureHost.Replace('struct {bool Enabled=true;}settings;','struct {bool Enabled=true;float Scale=2;bool UseTextureColor=true;bool DirectionalTransmittance=false,FollowPlayer=false;}settings;')
$fixtureHost=$fixtureHost.Replace('struct EmitterDefinition : LegacyTransmittanceHost::EmitterBoundary {',@'
struct EmitterDefinition : LegacyTransmittanceHost::EmitterBoundary {
        bool volume=false,castShadows=false; std::string volumeAsset="Volumes/inputs.vdb";
        float sizeKeys[4]{1,2,3,4}; float4 colorKeys[4]{{.1f,.2f,.3f,.4f},{.2f,.3f,.4f,.5f},{.3f,.4f,.5f,.6f},{.4f,.5f,.6f,.7f}};
        uint32_t textureIndex=UINT32_MAX;float softness=3,softenNearFade=4,litAmount=.5f;float2 uvScale{2,3};
        GPUParticlesMaterial::Definition material;
        std::array<uint32_t,4> materialTextureIndices{UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX};
'@)
[IO.File]::WriteAllText("$build\particle_frame_inputs_host.cpp",$fixtureHost,$encoding)
New-Item -ItemType Directory -Force "$build\Utils" | Out-Null
[IO.File]::WriteAllText("$build\Utils\D3D.h",@'
#pragma once
namespace Util { template<class T,class... Args>void SetResourceName(T*,const char*,Args&&...){} }
'@,$encoding)
[IO.File]::WriteAllText("$build\inputs_support.h",@'
#pragma once
#include "GPUParticlesMaterial.h"
#include "GPUParticlesVolumeRenderer.h"
#include "GPUParticlesTransmittanceData.h"
namespace eastl {using std::make_unique;}
struct Texture2D {Ptr<ID3D11ShaderResourceView> srv;};
namespace ParticleLighting {struct Frame { struct {bool available=false;}directionalShadow;float EffectiveLit(float v)const{return v;}};}
struct StructuredBuffer {
    inline static bool fail=false;
    Ptr<ID3D11Buffer> resource; Ptr<ID3D11ShaderResourceView> srv;
    StructuredBuffer(D3D11_BUFFER_DESC desc,uint32_t,const char*){HR(globals::d3d::device->CreateBuffer(&desc,nullptr,&resource));}
    void CreateSRV(){HR(globals::d3d::device->CreateShaderResourceView(resource.get(),nullptr,&srv));}
    ID3D11ShaderResourceView* SRV(){return srv.get();}
    void Update(const void* data,size_t size){if(fail)throw std::runtime_error("injected material upload failure");D3D11_MAPPED_SUBRESOURCE m{};HR(globals::d3d::context->Map(resource.get(),0,D3D11_MAP_WRITE_DISCARD,0,&m));std::memcpy(m.pData,data,size);globals::d3d::context->Unmap(resource.get(),0);}
};
'@,$encoding)
$deferred=[IO.File]::ReadAllText("$cs\src\Deferred.cpp")
$deferredHeader=[IO.File]::ReadAllText("$cs\src\Deferred.h")
$shadowTypes=SliceText $deferredHeader 'struct alignas(16) DirectionalShadowLightData' '/** @brief Creates render targets'
$shadowTypes=$shadowTypes.Replace('STATIC_ASSERT_ALIGNAS_16(DirectionalShadowLightData);','')
$shadowSupport=@'
#define ZoneScoped
#define TracyD3D11Zone(...)
namespace DX {inline void ThrowIfFailed(HRESULT h){HR(h);}}
namespace Util {inline bool interior=false;inline bool IsInterior(){return interior;}}
struct ShadowDescriptor {DirectX::XMFLOAT4X4 lightTransform;};
struct ShadowDescriptors {std::vector<ShadowDescriptor> values;uint32_t size()const{return static_cast<uint32_t>(values.size());}auto& operator[](uint32_t i){return values[i];}};
struct Sun {struct Runtime {ShadowDescriptors shadowmapDescriptors;}runtime;struct Directional {float endSplitDistances[2]{20,40},startSplitDistances[2]{0,20};}directional;Runtime& GetRuntimeData(){return runtime;}Directional& GetShadowDirectionalLightRuntimeData(){return directional;}};
struct ShadowNode {struct Runtime {Sun* sunShadowDirLight=nullptr;}runtime;Runtime& GetRuntimeData(){return runtime;}};
struct ShadowScene {ShadowNode* shadowSceneNode[1]{};};
namespace globals::game {inline ShadowScene scene;inline ShadowScene* smState=&scene;}
class Deferred {public:
'@
$shadowSupport+=$shadowTypes
$shadowSupport+=@'
    Buffer* directionalShadowLights=nullptr;
    uint32_t directionalShadowLightFrame=0;
    ShadowMatrixSnapshot shadowMatrixSnapshot;
    uint64_t shadowMatrixGeneration=0;
    template<class T>void SetShadowCascadeParameters(T&,DirectionalShadowLightData&);
    void CopyShadowLightData();
    void ResetSnapshotForFixture();
};
'@
$shadowSupport+=SliceText $deferred 'template <typename T>' 'void Deferred::ClearShaderCache()'
$reset=SliceText $deferred 'void Deferred::SetupResources()' 'auto renderer = globals::game::renderer;'
$shadowSupport+=$reset.Replace('SetupResources()','ResetSnapshotForFixture()')+"`r`n}`r`n"
[IO.File]::AppendAllText("$build\inputs_support.h","`r`n"+$shadowSupport,$encoding)
$extra=SliceText $text 'void GPUParticles::BuildEmitterRenderData()' 'bool GPUParticles::ResolveCameraMatrices('
$runner=$runner.Replace('$fixturePath=', '$fixture+=[IO.File]::ReadAllText("$build\inputs_physical_under_test.h")' + "`r`n"+'$fixturePath=')
[IO.File]::WriteAllText("$build\inputs_physical_under_test.h",$extra,$encoding)
$runner=$runner.Replace('/I "$build"','/I "$build" /I "$dir"')
$negative=@'
    $originalFixture=[IO.File]::ReadAllText($fixturePath)
    $originalSupport=[IO.File]::ReadAllText("$build\inputs_support.h")
    $originalDensity=[IO.File]::ReadAllText("$build\GPUParticles\VolumeDensity.hlsli")
    foreach($mode in @('early','consumer','shadow','physical','identity','late')) {
        $mutated=$originalFixture;$support=$originalSupport;$density=$originalDensity
        switch($mode){
            'late' {$mutated=$mutated.Replace('emitterRenderDataScratch = physicalMaterialScratch;','BuildEmitterRenderData();');$expected='late supplements only lightParams; physical material bytes identical'}
            'early' {$mutated=$mutated.Replace("`tPreparePhysicalInputs();","`t(void)0;");$expected='Early alone must publish density/material inputs without Draw'}
            'consumer' {$mutated=$mutated.Replace('// Consumer preparation failure cannot revoke','frameLifecycle.Fail(); // injected consumer failure revokes');$expected='consumer upload failure preserves successful core publication'}
            'shadow' {$support=$support.Replace('shadowMatrixSnapshot = {};','/* injected omitted invalidation */');$expected='actual failed Map revokes previous same-frame shadow snapshot'}
            'physical' {$density=$density.Replace('return max(0,density)*','return 2*max(0,density)*');$expected='real owner atlas/material SRVs execute shared affine/density/sigma helper'}
            'identity' {$a=$mutated.IndexOf('bool GPUParticles::IsPhysicalInputsCurrent(');$b=$mutated.IndexOf('void GPUParticles::UploadEmitterRenderData(',$a);$mutated=$mutated.Remove($a,$b-$a).Insert($a,"bool GPUParticles::IsPhysicalInputsCurrent(const PhysicalInputs& inputs) const { PhysicalInputs current; return QueryPhysicalInputs(inputs.frame,current); }`r`n");$expected='same-frame new owner does not revive old identity'}
        }
        if($mutated -eq $originalFixture -and $support -eq $originalSupport -and $density -eq $originalDensity){throw "Missing mutation $mode"}
        [IO.File]::WriteAllText($fixturePath,$mutated,$encoding)
        [IO.File]::WriteAllText("$build\inputs_support.h",$support,$encoding)
        [IO.File]::WriteAllText("$build\GPUParticles\VolumeDensity.hlsli",$density,$encoding)
        Compile "inputs-negative-$mode"
        $output=& ".\inputs-negative-$mode.exe"
        $exit=$LASTEXITCODE;$output | Write-Output
        if($exit -eq 0 -or ($output -join "`n") -notmatch [regex]::Escape("FAIL: $expected")){throw "Negative control not rejected by expected assertion: $mode"}
        Write-Output "INPUTS_NEGATIVE_${mode}=PASS (executable behavior rejects mutation)"
    }
    [IO.File]::WriteAllText($fixturePath,$originalFixture,$encoding)
    [IO.File]::WriteAllText("$build\inputs_support.h",$originalSupport,$encoding)
    [IO.File]::WriteAllText("$build\GPUParticles\VolumeDensity.hlsli",$originalDensity,$encoding)
'@
$runner=$runner.Replace('} finally {',$negative+"`r`n"+'} finally {')
[IO.File]::WriteAllText("$build\run-inputs-extracted.ps1",$runner,$encoding)
New-Item -ItemType Directory -Force "$build\GPUParticles" | Out-Null
foreach($file in @('VolumeDensity.hlsli','VolumeCommon.hlsli','VolumeIntegration.hlsli','MaterialInputs.hlsli')){Copy-Item "$cs\features\GPUParticles\Shaders\GPUParticles\$file" "$build\GPUParticles\$file"}
[IO.File]::WriteAllText("$build\physical-helper.hlsl",@'
#include "GPUParticles/GPUParticles.hlsli"
#define GPUPARTICLES_MATERIAL_SAMPLE(tex, coordinates) tex.SampleLevel(GPUParticles_MaterialSampler, coordinates, 0)
#include "GPUParticles/MaterialInputs.hlsli"
#include "GPUParticles/VolumeDensity.hlsli"
StructuredBuffer<EmitterRenderData> materials : register(t1);
StructuredBuffer<GPUParticlesVolumeMetadata> metadata : register(t2);
Texture3D<float> density : register(t3);
RWStructuredBuffer<float4> result : register(u0);
[numthreads(1,1,1)]void main(uint3 id:SV_DispatchThreadID){
 EmitterRenderData r=materials[0];GPUParticlesVolumeMetadata m=metadata[0];
 ParticleData p=(ParticleData)0;p.maxLife=10;p.size=1;
 float L=GPUParticles_SampleCurve4(r.sizeKeys,0).x;
 float3 uvw=GPUParticles_VolumeUVW(0.0f.xxx,p,L,m);
 float d=density.SampleLevel(GPUParticles_MaterialSampler,GPUParticles_VolumeAtlasUVW(uvw,m),0);
 float4 tint=GPUParticles_SampleCurve4(r.colorKeys,0);
 GPUParticlesMaterialInputs material=GPUParticles_SampleMaterial(r.materialBaseOpacity,r.materialEmission,r.materialParams.x,r.materialTextureIndices,uvw.xy,tint,true,uint(r.materialParams.y),0);
 result[0]=float4(GPUParticles_PhysicalVolumeSigma(d,material,tint.a,L),d,uvw.xy);
}
'@,$encoding)
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$build\run-inputs-extracted.ps1"
$code=$LASTEXITCODE
if($ExpectRed){if($code -eq 0){throw 'Expected behavioral RED did not fail'};Write-Output 'RED: compiled old-production Early cannot publish density/material inputs';exit 0}
if($code -ne 0){throw 'Physical input executable failed'}
Write-Output 'PASS: transmittance inputs production extraction'
$displayRunner=@'
$ErrorActionPreference='Stop'
$dir='__DIR__';$cs='__CS__';$build='__BUILD__'
$encoding=New-Object Text.UTF8Encoding($false)
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip=[IO.Compression.ZipFile]::OpenRead("$cs\build\ALL\l4-production\baseline-1-16-4-before-l4.zip")
try {
 $entry=$zip.GetEntry('CommunityShaders/features/GPUParticles/Shaders/GPUParticles/VolumePS.hlsl')
 if(!$entry){throw 'Exact shader baseline missing'}
 [IO.Compression.ZipFileExtensions]::ExtractToFile($entry,"$build\baseline-volume-PS.hlsl",$true)
} finally {$zip.Dispose()}
$manifest=Get-FileHash "$build\baseline-volume-PS.hlsl" -Algorithm SHA256
if($manifest.Hash.ToLower() -ne 'f7d2684a0fc520cd80ae6493718569c8f01dc03495279f31caa8abc59b2101ab'){throw 'Shader baseline manifest mismatch'}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$shader="$cs\features\GPUParticles\Shaders"
& $fxc /nologo /T vs_5_0 /E main /I $shader /I "$cs\build\ALL\aio\Shaders" /Fo "$build\display-VS.bin" "$shader\GPUParticles\VolumeVS.hlsl"
if($LASTEXITCODE -ne 0){throw 'Volume VS failed'}
& $fxc /nologo /T vs_5_0 /E main /I $shader /Fo "$build\display-layout.bin" "$dir\volume_draw_probe.hlsl"
if($LASTEXITCODE -ne 0){throw 'Volume layout failed'}
foreach($mode in @('baseline','current')){
 $source=if($mode -eq 'baseline'){"$build\baseline-volume-PS.hlsl"}else{"$shader\GPUParticles\VolumePS.hlsl"}
 & $fxc /nologo /T ps_5_0 /E main /D PSHADER /I $shader /I "$cs\build\ALL\aio\Shaders" /Fo "$build\display-$mode-PS.bin" $source
 if($LASTEXITCODE -ne 0){throw "Volume $mode PS failed"}
}
$fixture=[IO.File]::ReadAllText("$dir\volume_draw_probe.cpp")
$fixture="#include <string>`r`n"+$fixture
$anchor='auto draw = [&](V expected, const char* name) {'
if(!$fixture.Contains($anchor)){throw 'Numerical capture anchor changed'}
$fixture=$fixture.Replace($anchor,'std::ofstream numerical(std::string(argv[2])+".samples",std::ios::binary); '+$anchor)
$fixture=$fixture.Replace('c->Unmap(staging.Get(), 0);','c->Unmap(staging.Get(), 0); numerical.write(reinterpret_cast<const char*>(&got),sizeof(got));')
[IO.File]::WriteAllText("$build\display-equivalence-host.cpp",$fixture,$encoding)
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$cs\src\Features" display-equivalence-host.cpp /Fe:display-equivalence.exe /link d3d11.lib d3dcompiler.lib dxguid.lib
 if($LASTEXITCODE -ne 0){throw 'Display oracle host did not compile'}
 foreach($mode in @('baseline','current')){
  & .\display-equivalence.exe "$build\display-VS.bin" "$build\display-$mode-PS.bin" "$build\display-layout.bin"
  if($LASTEXITCODE -ne 0){throw "Display $mode independent numerical oracle failed"}
 }
 $a=[IO.File]::ReadAllBytes("$build\display-baseline-PS.bin.samples")
 $b=[IO.File]::ReadAllBytes("$build\display-current-PS.bin.samples")
 if($a.Length -eq 0 -or $a.Length -ne $b.Length){throw 'Missing/mismatched WARP capture'}
 $maximum=0.0
 for($i=0;$i -lt $a.Length;$i+=4){$difference=[Math]::Abs([BitConverter]::ToSingle($a,$i)-[BitConverter]::ToSingle($b,$i));$maximum=[Math]::Max($maximum,$difference)}
 if([double]::IsNaN($maximum) -or $maximum -gt 1e-6){throw "Display refactor differs: max=$maximum"}
 Write-Output "DISPLAY_BASELINE_EQUIVALENCE=PASS samples=$($a.Length/4) max_absolute_delta=$maximum (exact pre-task baseline, both independent WARP oracles pass)"
} finally {Pop-Location}
'@
$displayRunner=$displayRunner.Replace('__DIR__',$dir).Replace('__CS__',$cs).Replace('__BUILD__',$build)
[IO.File]::WriteAllText("$build\run-display-equivalence.ps1",$displayRunner,$encoding)
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$build\run-display-equivalence.ps1"
if($LASTEXITCODE -ne 0){throw 'Display baseline equivalence failed'}
