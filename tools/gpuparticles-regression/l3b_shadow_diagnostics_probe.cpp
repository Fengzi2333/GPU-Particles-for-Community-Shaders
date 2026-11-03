#define NOMINMAX
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <array>
#include <vector>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <functional>
#include <type_traits>
template<class T> struct TestPointer { T* pointer{}; T* get()const{return pointer;} T* operator->()const{return pointer;} explicit operator bool()const{return pointer!=nullptr;} void reset(T* p){pointer=p;} };
#include "ParticleLightState.h"
using Microsoft::WRL::ComPtr;
namespace winrt { template<class T> struct com_ptr { ComPtr<T> p; T* get()const{return p.Get();} T* operator->()const{return p.Get();} explicit operator bool()const{return p.Get()!=nullptr;} void copy_from(T* value){p=value;} T** put(){return p.ReleaseAndGetAddressOf();} void** put_void(){return reinterpret_cast<void**>(put());} }; }
namespace RE {
 enum RENDER_TARGET_DEPTHSTENCIL { kNONE, kSHADOWMAPS };
 struct Rectangle { int32_t left=0,right=16,top=0,bottom=16;int32_t GetWidth()const{return std::abs(right-left);}int32_t GetHeight()const{return std::abs(bottom-top);} };
 struct Descriptor { DirectX::XMFLOAT4X4 lightTransform;bool isEnabled=true;RENDER_TARGET_DEPTHSTENCIL renderTarget=kSHADOWMAPS;uint32_t shadowmapIndex=1;Rectangle port; };
 struct Runtime { std::vector<Descriptor> shadowmapDescriptors;float shadowBiasScale=1; };
 struct NiLight {struct {struct {float x=10;} radius;} data;auto& GetLightRuntimeData(){return data;} };
 struct BSShadowLight {NiLight storage;Runtime runtime;NiLight* light=&storage;bool directional=false,parabolic=true,frustum=false,shadow=true;uint32_t shadowMapCount=2;bool GetIsDirectionalLight(){return directional;}bool GetIsParabolicLight(){return parabolic;}bool GetIsFrustumLight(){return frustum;}bool IsShadowLight(){return shadow;}Runtime& GetRuntimeData(){return runtime;}Runtime& GetVRRuntimeData(){return runtime;} };
 struct SceneNode {struct {std::vector<TestPointer<BSShadowLight>> activeShadowLights;} data;auto& GetRuntimeData(){return data;} };
}
struct Float4 {float x{},y{},z{},w{};};
struct LightLimitFix {
 struct ParticleShadow {DirectX::XMFLOAT4X4 transform{};Float4 parameters;uint32_t metadata[4]{};};
 struct ParticleShadowCapture {ParticleLightState::ShadowOwnership ownership;TestPointer<RE::BSShadowLight> light;winrt::com_ptr<ID3D11ShaderResourceView> view;ParticleShadow data;std::array<int32_t,8> ports{};std::array<float,32> descriptorTransforms{};};
 struct {ParticleLightState::Publication publication;std::vector<int> lights;std::vector<TestPointer<RE::BSShadowLight>> identities;} particleSnapshot;
 std::vector<ParticleShadowCapture> particleShadowCaptures;
 mutable ParticleShadowDiagnostics::State particleShadowDiagnostics;
 bool loaded=true;
 void CaptureParticleShadow(RE::BSShadowLight*) noexcept;
 void EarlyPrepass();
 void GetParticleShadows(std::vector<ParticleShadow>&,ID3D11ShaderResourceView*&)const;
};
namespace REL {struct Module {static bool IsVR(){return false;}};}
RE::SceneNode scene;
struct SceneState {RE::SceneNode* shadowSceneNode[1]{&scene};} sceneState;
struct Renderer {struct Depth {struct {ID3D11ShaderResourceView* depthSRV{};} depthStencils[2];} data;auto& GetDepthStencilData(){return data;} } renderer;
struct State {uint32_t frameCount=42;} state;
namespace globals {namespace game {auto* renderer=&::renderer;auto* smState=&::sceneState;}auto* state=&::state;}
#include "l3b_shadow_helpers_under_test.h"
#include "l3b_shadow_policy_baseline.h"
static void Check(HRESULT h){if(FAILED(h))throw h;}
// Read-only API fixture: permits testing the engine's reported non-array SRV /
// array-resource combination without asking D3D to create an invalid new view.
struct ReportedView final:ID3D11ShaderResourceView {
 ULONG refs=1;ComPtr<ID3D11Resource> resource;D3D11_SHADER_RESOURCE_VIEW_DESC descriptor{};
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** result)override{*result=nullptr;return E_NOINTERFACE;}
 ULONG STDMETHODCALLTYPE AddRef()override{return ++refs;}
 ULONG STDMETHODCALLTYPE Release()override{auto n=--refs;if(!n)delete this;return n;}
 void STDMETHODCALLTYPE GetDevice(ID3D11Device** out)override{*out=nullptr;}
 HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT*,void*)override{return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void*)override{return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown*)override{return E_NOTIMPL;}
 void STDMETHODCALLTYPE GetResource(ID3D11Resource** out)override{*out=resource.Get();if(*out)(*out)->AddRef();}
 void STDMETHODCALLTYPE GetDesc(D3D11_SHADER_RESOURCE_VIEW_DESC* out)override{*out=descriptor;}
};
int main()try{
 using namespace ParticleShadowDiagnostics;
 ComPtr<ID3D11Device> device;Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,nullptr));
 D3D11_TEXTURE2D_DESC td{};td.Width=16;td.Height=16;td.ArraySize=3;td.MipLevels=2;td.Format=DXGI_FORMAT_R32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;ComPtr<ID3D11Texture2D> texture;Check(device->CreateTexture2D(&td,nullptr,&texture));
 auto view=[&](D3D11_SRV_DIMENSION dimension,uint32_t first=1,uint32_t count=2,uint32_t mip=0){ComPtr<ID3D11ShaderResourceView> out;auto* reported=new ReportedView;reported->resource=texture;reported->descriptor.Format=td.Format;reported->descriptor.ViewDimension=dimension;reported->descriptor.Texture2DArray={mip,1,first,count};out.Attach(reported);return out;};
 auto validView=view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY);renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=validView.Get();
 unsigned checks=0,failures=0;auto verify=[&](bool condition,const char* name){++checks;if(!condition){++failures;printf("FAIL %s\n",name);}};
 auto describe=[&](ID3D11ShaderResourceView* source,Reason reason){uintptr_t oldKey=123,newKey=123;uint32_t of=9,nf=9,oc=9,nc=9,ow=9,nw=9,oh=9,nh=9;Sample sample;bool legacy=LegacyParticleLightDetail::DescribeShadow(source,oldKey,of,oc,&ow,&oh);bool actual=ParticleLightDetail::DescribeShadow(source,newKey,nf,nc,&nw,&nh,&sample);verify(actual==legacy,"Describe acceptance unchanged");verify(oldKey==newKey&&of==nf&&oc==nc&&ow==nw&&oh==nh,"Describe output mutations unchanged");verify(sample.reason==reason,Name(reason));return sample;};
 describe(nullptr,Reason::ViewNull);auto raw=view(D3D11_SRV_DIMENSION_TEXTURE2D,0xfeed,0xbeef);auto sample=describe(raw.Get(),Reason::ViewDimension);
 verify(sample.view.dimension==D3D11_SRV_DIMENSION_TEXTURE2D&&!sample.view.arrayView,"raw non-array dimension recorded");
 verify(sample.view.texturePresent&&sample.view.width==16&&sample.view.height==16&&sample.view.textureSlices==3&&sample.view.textureMipLevels==2&&sample.view.sampleCount==1,"texture metadata survives dimension rejection");
 verify(sample.view.firstSlice==0&&sample.view.sliceCount==0,"non-array union must not be read");
 auto mip=view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY,1,2,1);describe(mip.Get(),Reason::ViewMip);auto empty=view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY,1,0);describe(empty.Get(),Reason::ViewEmptySlices);auto first=view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY,3,1);describe(first.Get(),Reason::ViewFirstSlice);auto range=view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY,2,2);describe(range.Get(),Reason::ViewSliceRange);describe(validView.Get(),Reason::None);
 D3D11_BUFFER_DESC bufferDescription{};bufferDescription.ByteWidth=16;ComPtr<ID3D11Buffer> buffer;Check(device->CreateBuffer(&bufferDescription,nullptr,&buffer));
 ComPtr<ID3D11ShaderResourceView> bufferView;auto* reportedBuffer=new ReportedView;reportedBuffer->resource=buffer;reportedBuffer->descriptor=static_cast<ReportedView*>(validView.Get())->descriptor;bufferView.Attach(reportedBuffer);describe(bufferView.Get(),Reason::ViewNotTexture2D);
 auto originalTexture=texture;
 for(unsigned fixture=0;fixture<3;++fixture){D3D11_TEXTURE2D_DESC description=td;Reason expected=Reason::ViewWidth;if(fixture==0)description.Width=1;else if(fixture==1){description.Height=3;expected=Reason::ViewHeight;}else{description.MipLevels=1;description.SampleDesc.Count=2;expected=Reason::ViewMultisampled;}Check(device->CreateTexture2D(&description,nullptr,texture.ReleaseAndGetAddressOf()));auto reported=view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY);describe(reported.Get(),expected);}
 texture=originalTexture;
 auto test=[&](Reason expected,const std::function<void(RE::BSShadowLight&,RE::Runtime&)>& mutate){RE::BSShadowLight light;RE::Runtime runtime;runtime.shadowmapDescriptors.resize(1);DirectX::XMStoreFloat4x4(&runtime.shadowmapDescriptors[0].lightTransform,DirectX::XMMatrixIdentity());mutate(light,runtime);LightLimitFix::ParticleShadow old{},actual{};std::array<int32_t,8> oldPorts{},ports{};std::array<float,32> oldMatrices{},matrices{};Sample diagnostic;bool baseline=LegacyParticleLightDetail::MakeShadow(&light,runtime,1,2,old,oldPorts,oldMatrices);bool result=ParticleLightDetail::MakeShadow(&light,runtime,1,2,actual,ports,matrices,&diagnostic);verify(result==baseline,"Make acceptance unchanged");verify(std::memcmp(&old,&actual,sizeof(old))==0&&oldPorts==ports&&std::memcmp(oldMatrices.data(),matrices.data(),sizeof(matrices))==0,"Make output mutations unchanged");verify(diagnostic.reason==expected,Name(expected));};
 test(Reason::None,[](auto&,auto&){});
 test(Reason::None,[](auto& l,auto&){l.parabolic=false;l.frustum=true;l.shadowMapCount=1;});
 test(Reason::None,[](auto& l,auto&){l.shadowMapCount=1;});
 test(Reason::None,[](auto&,auto& r){r.shadowmapDescriptors[0].port.bottom=8;});
 test(Reason::DescriptorsEmpty,[](auto&,auto& r){r.shadowmapDescriptors.clear();});
 test(Reason::DescriptorsTooMany,[](auto&,auto& r){r.shadowmapDescriptors.resize(3);});
 test(Reason::NiLightNull,[](auto& l,auto&){l.light=nullptr;});test(Reason::Directional,[](auto& l,auto&){l.directional=true;});
 test(Reason::DescriptorDisabled,[](auto&,auto& r){r.shadowmapDescriptors[0].isEnabled=false;});test(Reason::DescriptorTarget,[](auto&,auto& r){r.shadowmapDescriptors[0].renderTarget=RE::kNONE;});
 test(Reason::DescriptorSliceBefore,[](auto&,auto& r){r.shadowmapDescriptors[0].shadowmapIndex=0;});test(Reason::DescriptorSliceRange,[](auto&,auto& r){r.shadowmapDescriptors[0].shadowmapIndex=3;});
 test(Reason::LightType,[](auto& l,auto&){l.parabolic=false;});test(Reason::ShadowCountZero,[](auto& l,auto&){l.shadowMapCount=0;});test(Reason::ShadowCountTooMany,[](auto& l,auto&){l.shadowMapCount=3;});
 test(Reason::RadiusNonfinite,[](auto& l,auto&){l.storage.data.radius.x=NAN;});test(Reason::RadiusNonpositive,[](auto& l,auto&){l.storage.data.radius.x=0;});
 test(Reason::BiasNonfinite,[](auto&,auto& r){r.shadowBiasScale=NAN;});test(Reason::BiasNegative,[](auto&,auto& r){r.shadowBiasScale=-1;});test(Reason::BiasTooLarge,[](auto&,auto& r){r.shadowBiasScale=8000;});
 test(Reason::MatrixNonfinite,[](auto&,auto& r){r.shadowmapDescriptors[0].lightTransform._11=NAN;});test(Reason::MatrixDeterminant,[](auto&,auto& r){r.shadowmapDescriptors[0].lightTransform={};});
 auto part=[](auto& r){r.shadowmapDescriptors.push_back(r.shadowmapDescriptors[0]);};
 test(Reason::PartDisabled,[&](auto&,auto& r){part(r);r.shadowmapDescriptors[1].isEnabled=false;});test(Reason::PartSlice,[&](auto&,auto& r){part(r);r.shadowmapDescriptors[1].shadowmapIndex=2;});test(Reason::PartTarget,[&](auto&,auto& r){part(r);r.shadowmapDescriptors[1].renderTarget=RE::kNONE;});test(Reason::PartMatrixNonfinite,[&](auto&,auto& r){part(r);r.shadowmapDescriptors[1].lightTransform._11=NAN;});
 test(Reason::ViewportNegative,[](auto&,auto& r){r.shadowmapDescriptors[0].port.left=-1;});test(Reason::ViewportXOutside,[](auto&,auto& r){r.shadowmapDescriptors[0].port.right=17;});test(Reason::ViewportYOutside,[](auto&,auto& r){r.shadowmapDescriptors[0].port.bottom=17;});test(Reason::ViewportWidth,[](auto&,auto& r){r.shadowmapDescriptors[0].port.right=15;});test(Reason::ViewportHeight,[](auto&,auto& r){r.shadowmapDescriptors[0].port.bottom=7;});
 { // Actual DSV proof, not the second descriptor index, selects the frozen slice.
  RE::BSShadowLight light;RE::Runtime runtime;runtime.shadowmapDescriptors.resize(2);
  for(auto& descriptor:runtime.shadowmapDescriptors)DirectX::XMStoreFloat4x4(&descriptor.lightTransform,DirectX::XMMatrixIdentity());
  runtime.shadowmapDescriptors[0].port={0,16,16,8};runtime.shadowmapDescriptors[1].port={0,16,8,0};runtime.shadowmapDescriptors[1].shadowmapIndex=0;
  LightLimitFix::ParticleShadow output{};std::array<int32_t,8> ports{};std::array<float,32> matrices{};Sample diagnostic;
  verify(ParticleLightDetail::MakeShadow(&light,runtime,1,2,output,ports,matrices,&diagnostic,2,3)&&output.metadata[0]==1,"DSV-proven dual survives non-authoritative descriptor index and uses actual slice");
  verify(!ParticleLightDetail::MakeShadow(&light,runtime,1,2,output,ports,matrices,&diagnostic,2,1),"incomplete dual production coverage is rejected");
  verify(!ParticleLightDetail::MakeShadow(&light,runtime,1,2,output,ports,matrices,&diagnostic,3,3),"proven slice still checked against source view range");
 }
 static_assert(std::is_trivially_copyable_v<ParticleShadowDiagnostics::State>,"diagnostic storage is fixed-size POD");
 // Execute the actual production capture/consume methods with metadata fixtures.
 RE::BSShadowLight live;live.runtime.shadowmapDescriptors.resize(1);DirectX::XMStoreFloat4x4(&live.runtime.shadowmapDescriptors[0].lightTransform,DirectX::XMMatrixIdentity());
 LightLimitFix feature;feature.particleSnapshot.lights.resize(1);feature.particleSnapshot.identities.push_back({&live});
 auto reset=[&]{state.frameCount=42;renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=validView.Get();scene.data.activeShadowLights={{&live}};feature.EarlyPrepass();};
 std::vector<LightLimitFix::ParticleShadow> records;ID3D11ShaderResourceView* acceptedView=nullptr;
 auto consume=[&]{feature.GetParticleShadows(records,acceptedView);};
 auto rejectCount=[&](Reason reason){return feature.particleShadowDiagnostics.consume.reasons[static_cast<size_t>(reason)];};
 reset();consume();verify(feature.particleShadowDiagnostics.capture.called&&feature.particleShadowDiagnostics.capture.frame==42&&feature.particleShadowDiagnostics.capture.candidates==1&&feature.particleShadowDiagnostics.capture.captured==1,"actual capture counters");verify(acceptedView==validView.Get()&&records[0].parameters.w==1&&feature.particleShadowDiagnostics.consume.accepted==1,"actual consumer accepted counter");
 renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=raw.Get();feature.EarlyPrepass();
 writeTrace.Arm();writeTrace.Begin(42);writeTrace.EndProducer();consume();
 verify(writeTrace.count==1&&writeTrace.events[0].kind==WriteKind::Consume&&writeTrace.events[0].light.identity==reinterpret_cast<uintptr_t>(&live),"invalid SRV still records actual production Consume identity");
 verify(writeTrace.count==1&&writeTrace.events[0].light.descriptorCount==1&&writeTrace.events[0].light.descriptors[0].target==RE::kSHADOWMAPS&&writeTrace.events[0].light.descriptors[0].slice==1&&writeTrace.events[0].light.descriptors[0].port[1]==16,"invalid SRV still records current production Consume descriptor");
 verify(feature.particleShadowDiagnostics.consume.candidates==0&&feature.particleShadowDiagnostics.consume.accepted==0,"invalid SRV observer does not advance original consumer gate counters");
 writeTrace.Begin(43);
 verify(feature.particleShadowDiagnostics.capture.reasons[static_cast<size_t>(Reason::ViewDimension)]==1&&feature.particleShadowDiagnostics.capture.captured==0,"actual capture dimension rejection count");
 verify(feature.particleShadowDiagnostics.capture.first.lightPresent&&feature.particleShadowDiagnostics.capture.first.descriptorCount==1&&feature.particleShadowDiagnostics.capture.first.view.textureSlices==3,"actual first dimension failure includes light and raw texture");verify(rejectCount(Reason::ViewDimension)==1&&acceptedView==nullptr&&records[0].parameters.w==0,"actual consumer dimension rejection unchanged");
 reset();scene.data.activeShadowLights.push_back({&live});feature.EarlyPrepass();consume();verify(feature.particleShadowDiagnostics.capture.duplicateInvalidations==2&&feature.particleShadowDiagnostics.capture.captured==2,"duplicate invalidations counted per record");verify(rejectCount(Reason::OwnershipNotRendered)==2&&acceptedView==nullptr,"duplicate records still rejected");
 reset();renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=range.Get();consume();verify(rejectCount(Reason::ViewSliceRange)==1,"consumer preflight rejection taxonomy");
 reset();auto otherView=view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY);renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=otherView.Get();consume();verify(rejectCount(Reason::ViewChanged)==1&&acceptedView==nullptr,"view ownership mismatch");
 reset();state.frameCount=43;consume();verify(rejectCount(Reason::FrameChanged)==1&&feature.particleShadowDiagnostics.consume.frame==43,"stale capture frame rejected and shown");
 reset();feature.particleShadowCaptures[0].ownership.slice=0;consume();verify(rejectCount(Reason::SlotBefore)==1,"slot before SRV range");
 reset();feature.particleShadowCaptures[0].ownership.slice=3;consume();verify(rejectCount(Reason::SlotOutside)==1,"slot outside SRV range");
 reset();feature.particleShadowCaptures[0].ownership.resource=123;consume();verify(rejectCount(Reason::ResourceChanged)==1,"resource ownership mismatch");
 reset();feature.particleShadowCaptures[0].ownership.resource=0;consume();verify(rejectCount(Reason::OwnershipResourceNull)==1,"null resource ownership");
 reset();feature.particleShadowCaptures[0].ownership.identity=0;consume();verify(rejectCount(Reason::OwnershipIdentity)==1,"identity ownership mismatch");
 reset();feature.particleShadowCaptures.clear();consume();verify(rejectCount(Reason::IdentityMissing)==1&&feature.particleShadowDiagnostics.consume.first.lightPresent,"missing capture identity has relevant sample");
 reset();live.runtime.shadowmapDescriptors[0].isEnabled=false;consume();verify(rejectCount(Reason::DescriptorDisabled)==1&&rejectCount(Reason::RevalidationRejected)==1&&acceptedView==nullptr,"descriptor revalidation classification");live.runtime.shadowmapDescriptors[0].isEnabled=true;
 reset();live.runtime.shadowBiasScale=2;consume();verify(rejectCount(Reason::ContentChanged)==1&&acceptedView==nullptr,"changed descriptor content rejected");live.runtime.shadowBiasScale=1;
 reset();feature.particleSnapshot.identities[0].reset(nullptr);consume();verify(rejectCount(Reason::IdentityNull)==1&&!feature.particleShadowDiagnostics.consume.first.present,"irrelevant null identity counted without obscuring sample");feature.particleSnapshot.identities[0].reset(&live);
 reset();live.shadow=false;consume();verify(rejectCount(Reason::IdentityNotShadow)==1,"non-shadow identity counted");live.shadow=true;
 feature.loaded=false;feature.EarlyPrepass();verify(feature.particleShadowDiagnostics.capture.reasons[static_cast<size_t>(Reason::FeatureNotLoaded)]==1,"early invocation feature gate visible");feature.loaded=true;
 globals::game::smState=nullptr;feature.EarlyPrepass();verify(feature.particleShadowDiagnostics.capture.reasons[static_cast<size_t>(Reason::SceneStateNull)]==1,"early invocation scene-state gate visible");globals::game::smState=&sceneState;
 sceneState.shadowSceneNode[0]=nullptr;feature.EarlyPrepass();verify(feature.particleShadowDiagnostics.capture.reasons[static_cast<size_t>(Reason::SceneNodeNull)]==1,"early invocation scene-node gate visible");sceneState.shadowSceneNode[0]=&scene;
 scene.data.activeShadowLights={{nullptr},{&live}};live.shadow=false;feature.EarlyPrepass();verify(feature.particleShadowDiagnostics.capture.candidates==2&&feature.particleShadowDiagnostics.capture.reasons[static_cast<size_t>(Reason::CandidateNull)]==1&&feature.particleShadowDiagnostics.capture.reasons[static_cast<size_t>(Reason::CandidateNotShadow)]==1,"active list entries accounted without changing selection");live.shadow=true;
 RE::BSShadowLight sun;sun.directional=true;sun.runtime.shadowmapDescriptors.resize(3);
 reset();live.runtime.shadowmapDescriptors[0].isEnabled=false;scene.data.activeShadowLights={{&sun},{&live}};feature.EarlyPrepass();
 verify(feature.particleShadowDiagnostics.capture.first.identity==reinterpret_cast<uintptr_t>(&live)&&feature.particleShadowDiagnostics.capture.first.reason==Reason::DescriptorDisabled,"directional capture failure must not obscure local-light sample");
 feature.particleSnapshot.lights.resize(2);feature.particleSnapshot.identities={{&sun},{&live}};consume();
 verify(feature.particleShadowDiagnostics.consume.first.identity==reinterpret_cast<uintptr_t>(&live)&&feature.particleShadowDiagnostics.consume.first.reason==Reason::IdentityMissing,"directional missing identity must not obscure local-light sample");live.runtime.shadowmapDescriptors[0].isEnabled=true;
 live.runtime.shadowmapDescriptors.clear();reset();verify(feature.particleShadowDiagnostics.capture.first.reason==Reason::DescriptorsEmpty&&feature.particleShadowDiagnostics.capture.first.descriptorCount==0,"empty descriptor sample safe");
 printf("L3B_SHADOW_DIAGNOSTIC_CHECKS=%u FAILURES=%u\n",checks,failures);return failures?1:0;
}catch(HRESULT h){printf("HRESULT=%08x\n",unsigned(h));return 2;}
