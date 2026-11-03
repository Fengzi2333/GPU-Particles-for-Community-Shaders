#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <array>
#include <vector>
#include <memory>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <algorithm>
#include "ParticleLightState.h"
#include "ParticleShadowProduction.h"
#include "ParticleShadowRuntimeDiagnostics.h"
#include "ParticleShadowAtlasSnapshot.h"
using Microsoft::WRL::ComPtr;
// Only engine/environment types are fixtures; all admission/copy logic is production.
namespace winrt {
 template<class T> struct com_ptr {
  ComPtr<T> value;
  T* get() const { return value.Get(); }
  T* operator->() const { return get(); }
  explicit operator bool() const { return get()!=nullptr; }
  T** put() { return value.ReleaseAndGetAddressOf(); }
  void** put_void() { return reinterpret_cast<void**>(put()); }
 };
}
namespace RE {
 enum RENDER_TARGET_DEPTHSTENCIL { kNONE, kSHADOWMAPS };
 struct Rectangle {
  int32_t left=0,right=8,top=0,bottom=4;
  int32_t GetWidth() const { return std::abs(right-left); }
  int32_t GetHeight() const { return std::abs(bottom-top); }
 };
 struct Descriptor { DirectX::XMFLOAT4X4 lightTransform{}; bool isEnabled=true; RENDER_TARGET_DEPTHSTENCIL renderTarget=kSHADOWMAPS; uint32_t shadowmapIndex=0; Rectangle port; };
 struct Runtime { std::vector<Descriptor> shadowmapDescriptors; float shadowBiasScale=1; };
 struct NiLight { struct Data { struct { float x=10; } radius; } data; Data& GetLightRuntimeData() { return data; } };
 struct BSLight { bool shadow=true; bool IsShadowLight() const { return shadow; } virtual ~BSLight()=default; };
 struct BSShadowLight : BSLight {
  NiLight storage; NiLight* light=&storage; Runtime runtime; uint32_t shadowMapCount=2;
  bool GetIsDirectionalLight() const { return false; }
  bool GetIsParabolicLight() const { return true; }
  bool GetIsFrustumLight() const { return false; }
 };
}
struct Float4 { float x{},y{},z{},w{}; };
struct LightLimitFix {
 static constexpr uint32_t MAX_LIGHTS=8;
 struct ParticleShadow { DirectX::XMFLOAT4X4 transform{}; Float4 parameters; uint32_t metadata[4]{}; };
 struct Snapshot {
  std::vector<int> lights;
  std::vector<std::shared_ptr<RE::BSLight>> identities;
  ParticleLightState::Publication publication;
  uint64_t shadowEpoch{};
 } particleSnapshot;
 mutable ParticleShadowDiagnostics::State particleShadowDiagnostics;
 void GetFrozenParticleShadows(std::vector<ParticleShadow>& records, ID3D11ShaderResourceView*& view) const;
};
struct State { uint32_t frameCount=42; } state;
struct Renderer {
 struct Data { struct { ID3D11ShaderResourceView* depthSRV{}; } depthStencils[2]; } data;
 Data& GetDepthStencilData() { return data; }
} renderer;
namespace globals {
 auto* state=&::state;
 namespace game { auto* renderer=&::renderer; }
 namespace d3d { ID3D11Device* device{}; ID3D11DeviceContext* context{}; }
}
namespace ParticleShadowRuntime {
 namespace {
  ParticleShadowRuntime::Diagnostics diagnostics;
  ParticleShadowProduction::Tracker production;
  ParticleShadowAtlas::Snapshot atlas;
  struct Candidate { LightLimitFix::ParticleShadow record{}; std::shared_ptr<RE::BSLight> light; bool frozen{}; std::array<uint8_t,7> padding{}; };
  std::array<Candidate,LightLimitFix::MAX_LIGHTS> candidates;
  uint32_t candidateCount{};
  bool wanted=true;
  bool Wanted() { return wanted; }
 }
}
namespace ParticleShadowDiagnostics {
 // Diagnostic writes deliberately cannot grant/revoke admission.
 void RecordWriteLight(uint32_t, WriteKind, uintptr_t) noexcept {}
}
#include "l3b_frozen_helpers_under_test.h"
#include "l3b_frozen_consumer_under_test.h"
static unsigned checks,failures;
static void Expect(bool value,const char* label) { ++checks; if(!value) { ++failures; std::printf("FAIL %s\n",label); } }
static void Check(HRESULT hr) { if(FAILED(hr)) throw std::runtime_error("D3D setup/readback failed"); }
static void Name(ID3D11DeviceChild* object,const char* name) noexcept { object->SetPrivateData(WKPDID_D3DDebugObjectName,static_cast<UINT>(std::strlen(name)),name); }
static bool Equal(const LightLimitFix::ParticleShadow& a,const LightLimitFix::ParticleShadow& b) { return std::memcmp(&a,&b,sizeof(a))==0; }
static void Fill(ID3D11DeviceContext* context,ID3D11Texture2D* texture,float base) {
 std::array<float,32> pixels{};
 for(UINT slice=0;slice<2;++slice) {
  pixels.fill(base+static_cast<float>(slice)*0.25f);
  context->UpdateSubresource(texture,slice,nullptr,pixels.data(),8*sizeof(float),0);
 }
}
static bool Read(ID3D11Device* device,ID3D11DeviceContext* context,ID3D11ShaderResourceView* view,float base) {
 if(!view) return false;
 ComPtr<ID3D11Resource> resource; view->GetResource(&resource);
 ComPtr<ID3D11Texture2D> texture; Check(resource.As(&texture));
 D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
 desc.Usage=D3D11_USAGE_STAGING; desc.BindFlags=0; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
 ComPtr<ID3D11Texture2D> staging; Check(device->CreateTexture2D(&desc,nullptr,&staging)); context->CopyResource(staging.Get(),texture.Get());
 bool equal=true;
 for(UINT slice=0;slice<2;++slice) {
  D3D11_MAPPED_SUBRESOURCE map{}; Check(context->Map(staging.Get(),slice,D3D11_MAP_READ,0,&map));
  for(UINT y=0;y<4;++y) for(UINT x=0;x<8;++x) {
   auto* row=reinterpret_cast<const float*>(static_cast<const unsigned char*>(map.pData)+y*map.RowPitch);
   equal=equal && row[x]==base+static_cast<float>(slice)*0.25f;
  }
  context->Unmap(staging.Get(),slice);
 }
 return equal;
}
int main() {
 try {
  using namespace ParticleShadowRuntime;
  ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
  HRESULT hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);
  if(FAILED(hr)) Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
  globals::d3d::device=device.Get(); globals::d3d::context=context.Get();
  ComPtr<ID3D11InfoQueue> queue; device.As(&queue); std::printf("DEBUG_LAYER=%s\n",queue ? "yes":"unavailable");
  D3D11_TEXTURE2D_DESC td{}; td.Width=8; td.Height=4; td.ArraySize=2; td.MipLevels=1; td.Format=DXGI_FORMAT_R32_TYPELESS; td.SampleDesc.Count=1; td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> source; Check(device->CreateTexture2D(&td,nullptr,&source));
  D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; vd.Format=DXGI_FORMAT_R32_FLOAT; vd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY; vd.Texture2DArray.MipLevels=1; vd.Texture2DArray.ArraySize=2;
  ComPtr<ID3D11ShaderResourceView> sourceView; Check(device->CreateShaderResourceView(source.Get(),&vd,&sourceView));
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=sourceView.Get();
  auto a=std::make_shared<RE::BSShadowLight>(); auto b=std::make_shared<RE::BSShadowLight>();
  LightLimitFix feature; auto& snapshot=feature.particleSnapshot;
  std::array<LightLimitFix::ParticleShadow,2> expected{};
  auto publish=[&] {
   wanted=true; state.frameCount=42; candidateCount=2;
   production.Begin(42,reinterpret_cast<uintptr_t>(source.Get()),8,4,2,true);
   std::array<std::shared_ptr<RE::BSShadowLight>,2> lights{a,b};
   for(uint32_t i=0;i<2;++i) {
    auto& light=*lights[i]; light.shadow=true; light.runtime.shadowmapDescriptors.assign(2,{});
    for(auto& descriptor:light.runtime.shadowmapDescriptors) DirectX::XMStoreFloat4x4(&descriptor.lightTransform,DirectX::XMMatrixIdentity());
    light.runtime.shadowmapDescriptors[0].shadowmapIndex=i;
    light.runtime.shadowmapDescriptors[1].shadowmapIndex=0; // engine's non-authoritative second index
    light.storage.data.radius.x=10.f+static_cast<float>(i);
    for(uint32_t half=0;half<2;++half) production.Observe(reinterpret_cast<uintptr_t>(lights[i].get()),reinterpret_cast<uintptr_t>(source.Get()),0,i,1,0,static_cast<float>(half*2),8,2,0,1,false);
   }
   production.Seal();
   Expect(production.Ready(42,production.Epoch()),"real tracker sealed");
   for(uint32_t i=0;i<2;++i) {
    auto* proof=production.Find(reinterpret_cast<uintptr_t>(lights[i].get()));
    Expect(proof && proof->valid && proof->slice==i && proof->coverage==3,"actual slice and dual hemisphere proof");
    if(!proof) throw std::runtime_error("missing tracker proof");
    std::array<int32_t,8> ports{}; std::array<float,32> matrices{};
    auto& candidate=candidates[i]; candidate={}; candidate.light=lights[i];
    candidate.frozen=ParticleLightDetail::MakeShadow(lights[i].get(),lights[i]->runtime,0,2,candidate.record,ports,matrices,nullptr,proof->slice,proof->coverage);
    Expect(candidate.frozen && candidate.record.metadata[0]==i && candidate.record.parameters.w==1,"actual helper freezes DSV slice despite desc1 index zero");
    expected[i]=candidate.record;
   }
   Fill(context.Get(),source.Get(),0.125f);
   Expect(atlas.Capture(device.Get(),context.Get(),source.Get(),vd,42,production.Epoch(),Name),"real private atlas capture");
   snapshot.lights={1,2}; snapshot.identities={a,b}; snapshot.publication={42,2,true}; snapshot.shadowEpoch=production.Epoch();
  };
  std::vector<LightLimitFix::ParticleShadow> records;
  ID3D11ShaderResourceView* view=nullptr;
  auto consume=[&] { feature.GetFrozenParticleShadows(records,view); };
  auto neutral=[&](const char* label) {
   // Dirty caller outputs must be actively replaced, not merely left untouched.
   records.assign(3,expected[0]); view=sourceView.Get(); consume();
   Expect(view==nullptr && records.size()==snapshot.lights.size() && std::all_of(records.begin(),records.end(),[](const auto& record){ return Equal(record,{}); }),label);
  };
  publish(); consume();
  Expect(records.size()==2 && Equal(records[0],expected[0]) && Equal(records[1],expected[1]),"actual consumer returns both frozen records");
  Expect(view==atlas.View() && view!=sourceView.Get(),"consumer returns private SRV not engine SRV");
  ComPtr<ID3D11Resource> privateResource; if(view) view->GetResource(&privateResource);
  Expect(privateResource.Get()!=source.Get(),"private resource does not alias source"); privateResource.Reset();
  Fill(context.Get(),source.Get(),0.625f);
  for(auto light:{a,b}) {
   for(auto& descriptor:light->runtime.shadowmapDescriptors) { descriptor.renderTarget=RE::kNONE; descriptor.shadowmapIndex=777; descriptor.lightTransform={}; }
   light->runtime.shadowBiasScale=9000; light->light=nullptr;
  }
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=nullptr;
  consume();
  Expect(Equal(records[0],expected[0]) && Equal(records[1],expected[1]) && view==atlas.View(),"kNONE/invalid live fields and removed engine SRV cannot revalidate frozen records");
  Expect(Read(device.Get(),context.Get(),view,0.125f),"all private slice texels survive post-Capture source overwrite");
  std::swap(snapshot.identities[0],snapshot.identities[1]); consume();
  Expect(Equal(records[0],expected[1]) && Equal(records[1],expected[0]),"identity reorder maps correct records not array positions");
  snapshot.identities[0].reset(); consume();
  Expect(Equal(records[0],{}) && Equal(records[1],expected[0]),"missing identity neutral, other identity retained");
  auto replacement=std::make_shared<RE::BSShadowLight>(); snapshot.identities[1]=replacement; neutral("strong pointer address switch cannot inherit old light records");
  snapshot.identities.clear(); neutral("no identities produce only neutral records");
  snapshot.identities={a,b}; candidates[0].frozen=false; consume();
  Expect(Equal(records[0],{}) && Equal(records[1],expected[1]),"nonfrozen candidate stays neutral"); candidates[0].frozen=true;
  a->shadow=false; b->shadow=false; neutral("nonshadow identities neutral"); a->shadow=b->shadow=true;
  wanted=false; neutral("disabled consumer clears old outputs"); wanted=true;
  snapshot.publication.complete=false; neutral("incomplete publication clears old outputs"); snapshot.publication.complete=true;
  snapshot.publication.count=LightLimitFix::MAX_LIGHTS+1; neutral("oversized publication clears old outputs"); snapshot.publication.count=2;
  state.frameCount=43; neutral("wrong frame clears old outputs"); state.frameCount=42;
  ++snapshot.shadowEpoch; neutral("wrong shadow epoch clears old outputs"); --snapshot.shadowEpoch;
  atlas.Invalidate(); neutral("missing atlas publication clears old outputs");
  Expect(atlas.Capture(device.Get(),context.Get(),source.Get(),vd,42,production.Epoch(),Name),"restore atlas publication");
  Expect(!atlas.Capture(device.Get(),nullptr,source.Get(),vd,42,production.Epoch(),Name) && SUCCEEDED(device->GetDeviceRemovedReason()),"healthy-device capture failure invalidates atlas");
  neutral("failed capture on valid device cannot leak previous image");
  Expect(atlas.Capture(device.Get(),context.Get(),source.Get(),vd,42,production.Epoch(),Name),"restore atlas before tracker invalidation");
  production.Invalidate(); neutral("invalidated production cannot leak old image");
  // Restore live fixture fields only for publishing another independent epoch.
  a->light=&a->storage; b->light=&b->storage; a->runtime.shadowBiasScale=b->runtime.shadowBiasScale=1;
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=sourceView.Get(); publish();
  const auto oldEpoch=snapshot.shadowEpoch;
  production.Begin(42,reinterpret_cast<uintptr_t>(source.Get()),8,4,2,true); production.Seal();
  Expect(production.Ready(42,production.Epoch()) && production.Epoch()!=oldEpoch,"same-frame new epoch is independently ready");
  neutral("same-frame newer production rejects previous frozen publication");
  snapshot.shadowEpoch=production.Epoch(); neutral("new production epoch cannot reuse previous atlas epoch");
  std::weak_ptr<RE::BSLight> retained=a;
  snapshot.identities.clear(); a.reset();
  Expect(!retained.expired(),"candidate strong pointer keeps captured light alive after external address switch");
  candidates[0].light.reset();
  Expect(retained.expired(),"captured identity releases when candidate ownership ends");
  atlas.Reset(); candidates={};
  if(queue) {
   unsigned warnings=0;
   for(UINT64 i=0;i<queue->GetNumStoredMessages();++i) {
    SIZE_T bytes=0; Check(queue->GetMessage(i,nullptr,&bytes)); std::vector<unsigned char> storage(bytes);
    auto* message=reinterpret_cast<D3D11_MESSAGE*>(storage.data()); Check(queue->GetMessage(i,message,&bytes));
    if(message->Severity<=D3D11_MESSAGE_SEVERITY_WARNING) { ++warnings; std::printf("D3D: %s\n",message->pDescription); }
   }
   Expect(warnings==0,"D3D debug layer has no warnings or errors");
  }
 } catch(const std::exception& e) { ++failures; std::printf("ERROR %s\n",e.what()); }
 std::printf("FROZEN_CONSUMER_CHECKS=%u FAILURES=%u\n",checks,failures);
 return failures ? 1:0;
}
