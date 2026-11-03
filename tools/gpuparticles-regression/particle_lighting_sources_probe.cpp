#include "ParticleLightingSources.h"
#include <d3d11sdklayers.h>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <stdexcept>
#include <memory>
using Microsoft::WRL::ComPtr;
using namespace ParticleLighting;
// Minimal producer fixture: the IBL API supplies its authoritative verdict, not a
// reimplementation of its readiness/brightness rules. Actual IBL tests run separately.
template<class T> struct Reference { ComPtr<T> value; T* get() const { return value.Get(); } };
struct FixtureBuffer { ComPtr<ID3D11Buffer> value; ID3D11Buffer* CB() const { return value.Get(); } };
struct FixtureTexture { Reference<ID3D11ShaderResourceView> srv; };
namespace globals {
 struct State { FixtureBuffer* sharedDataCB{}; FixtureBuffer* featureDataCB{}; };
 State* state{};
 struct Deferred { FixtureTexture* directionalShadowLights{}; }; Deferred* deferred{};
 namespace game { struct Relocation { ID3D11Buffer** pointer{}; uintptr_t address() const {return reinterpret_cast<uintptr_t>(pointer);}
 ID3D11Buffer* operator*() const {return *pointer;} Relocation& operator=(ID3D11Buffer** p){pointer=p;return *this;} } perFrame; }
 namespace features {
  struct Volumetric { bool loaded{}; uint64_t shadowMapGeneration=71; } volumetricShadows;
  struct Sky { bool loaded{}; FixtureTexture* texProbeArray{}; } skylighting;
  struct IBL { std::array<ID3D11ShaderResourceView*,2> result{}; int calls{};
   auto GetParticleDiffuseResources() { ++calls; return result; } } ibl;
  struct GI { ID3D11ShaderResourceView* first{}; ID3D11ShaderResourceView* second{};
   auto GetOutputTextures() { return std::make_tuple(nullptr,first,second,nullptr); } } screenSpaceGI;
 }
}
struct VolumetricShadows { static constexpr UINT kSharedShadowMapShaderSlot=18; };
#include "particle_lighting_sources_under_test.h"
int main()
{
 int checks=0,failed=0;
 auto check=[&](bool ok,const char* name){++checks; if(!ok){++failed;std::printf("FAIL %s\n",name);}};
 auto require=[](HRESULT hr){if(FAILED(hr))throw std::runtime_error("D3D call failed");};
 ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
 D3D_FEATURE_LEVEL level{};
 require(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context));
 ComPtr<ID3D11InfoQueue> info; require(device.As(&info)); info->ClearStoredMessages();
 auto cb=[&](){ComPtr<ID3D11Buffer> buffer; D3D11_BUFFER_DESC desc{};desc.ByteWidth=16;desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
  require(device->CreateBuffer(&desc,nullptr,&buffer));return buffer;};
 auto view=[&](){ComPtr<ID3D11Texture2D> texture;D3D11_TEXTURE2D_DESC desc{};desc.Width=desc.Height=1;desc.MipLevels=desc.ArraySize=1;
  desc.Format=DXGI_FORMAT_R32_FLOAT;desc.SampleDesc.Count=1;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  float black=0;D3D11_SUBRESOURCE_DATA data{&black,4,4};require(device->CreateTexture2D(&desc,&data,&texture));
  ComPtr<ID3D11ShaderResourceView> result;require(device->CreateShaderResourceView(texture.Get(),nullptr,&result));return result;};
 PixelInputs before,after;
 for(auto& buffer:before.constants)buffer=cb(); for(auto& buffer:after.constants)buffer=cb();
 for(auto& resource:before.resources)resource=view(); for(auto& resource:after.resources)resource=view();
 auto put=[&](const PixelInputs& inputs){for(size_t i=0;i<inputs.constants.size();++i){auto* p=inputs.constants[i].Get();context->PSSetConstantBuffers(inputs.constantSlots[i],1,&p);}
  for(size_t i=0;i<inputs.resources.size();++i){auto* p=inputs.resources[i].Get();context->PSSetShaderResources(inputs.resourceSlots[i],1,&p);}};
 auto matches=[&](const PixelInputs& inputs,const char* message){for(size_t i=0;i<inputs.constants.size();++i){ComPtr<ID3D11Buffer> p;context->PSGetConstantBuffers(inputs.constantSlots[i],1,&p);check(p==inputs.constants[i],message);}
  for(size_t i=0;i<inputs.resources.size();++i){ComPtr<ID3D11ShaderResourceView> p;context->PSGetShaderResources(inputs.resourceSlots[i],1,&p);check(p==inputs.resources[i],message);}};
 put(before);
 auto references=[](IUnknown* object){const ULONG count=object->AddRef();object->Release();return count;};
 std::array<ULONG,10> beforeCounts{},afterCounts{};
 for(size_t i=0;i<3;++i){beforeCounts[i]=references(before.constants[i].Get());afterCounts[i]=references(after.constants[i].Get());}
 for(size_t i=0;i<7;++i){beforeCounts[i+3]=references(before.resources[i].Get());afterCounts[i+3]=references(after.resources[i].Get());}
 {PixelBindings binding(context.Get(),after);matches(after,"normal bound");}
 matches(before,"normal restored");
 try {PixelBindings binding(context.Get(),after);matches(after,"exception bound");throw std::runtime_error("test");}catch(const std::runtime_error&){}
 matches(before,"exception restored");
 PixelInputs empty;
 {PixelBindings binding(context.Get(),empty);matches(empty,"explicit null");}
 matches(before,"null restored");
 {
  PixelInputs alias=after;for(auto& r:alias.resources)r=before.resources[0];for(auto& b:alias.constants)b=before.constants[0];
  {PixelBindings binding(context.Get(),alias);matches(alias,"read-only alias bound");}
  matches(before,"alias restored");
 }
 for(size_t i=0;i<3;++i){check(beforeCounts[i]==references(before.constants[i].Get()),"saved CB reference balance");check(afterCounts[i]==references(after.constants[i].Get()),"input CB reference balance");}
 for(size_t i=0;i<7;++i){check(beforeCounts[i+3]==references(before.resources[i].Get()),"saved SRV reference balance");check(afterCounts[i+3]==references(after.resources[i].Get()),"input SRV reference balance");}
 FixtureBuffer shared{after.constants[0]},feature{after.constants[1]};
 ID3D11Buffer* engineFrame=after.constants[2].Get();
 globals::State state{&shared,&feature};globals::state=&state;globals::game::perFrame=&engineFrame;
 FixtureTexture sky{{after.resources[3]}},lights{{after.resources[6]}};
 globals::Deferred deferred{&lights};globals::deferred=&deferred;
 globals::features::volumetricShadows.loaded=true;
 globals::features::skylighting={true,&sky};
 globals::features::ibl.result={after.resources[4].Get(),after.resources[5].Get()};
 globals::features::screenSpaceGI={after.resources[0].Get(),after.resources[1].Get()};
 Frame f(15);f.point={true,15,0,"available"};f.localShadow={false,15,42,"no_frozen_shadows"};
 {
  auto inputs=CapturePixelInputs(context.Get(),f);
  check(f.ibl.available && globals::features::ibl.calls==1,"authoritative API called, black IBL valid");
  check(f.core.available && f.ambient.available && f.directional.available,"shared context");
  check(f.point.available && !f.localShadow.available && f.localShadow.epoch==42,"pixel capture preserves point results");
  check(inputs.resources[2]==before.resources[2],"t18 formal publication");
  check(f.directionalShadow.epoch==71 && f.ibl.epoch==0,"only exported producer epochs recorded");
  check(inputs.constants[2].Get()==engineFrame,"frame constant captured");
  PixelBindings binding(context.Get(),inputs);matches(inputs,"captured actual bound");
 }
 matches(before,"captured restore");
 globals::features::ibl.result={};
 auto noIBL=CapturePixelInputs(context.Get(),f);
 check(!f.ibl.available && f.ambient.available && f.directional.available,"IBL absence preserves SH/directional");
 check(!noIBL.resources[4] && !noIBL.resources[5],"IBL null package");
 globals::features::volumetricShadows.loaded=false;
 auto noShadow=CapturePixelInputs(context.Get(),f);
 check(!std::strcmp(f.directionalShadow.reason,"no_feature") && f.directional.available,"feature precedence");
 check(!noShadow.resources[2] && !noShadow.resources[6],"invalid shadow explicitly null");
 globals::features::volumetricShadows.loaded=true;
 ID3D11ShaderResourceView* nullView{};context->PSSetShaderResources(18,1,&nullView);
 noShadow=CapturePixelInputs(context.Get(),f);
 check(!std::strcmp(f.directionalShadow.reason,"no_map"),"map precedence");
 put(before);globals::deferred=nullptr;
 noShadow=CapturePixelInputs(context.Get(),f);
 check(!std::strcmp(f.directionalShadow.reason,"no_light_data"),"light data precedence");
 state.sharedDataCB=nullptr;
 auto noCore=CapturePixelInputs(context.Get(),f);
 check(!f.core.available && f.EffectiveLit(1)==0 && !noCore.constants[0],"missing core neutral Lit and null binding");
 {PixelBindings binding(context.Get(),noCore);matches(noCore,"core missing actual bound");}
 matches(before,"core missing restored");
 globals::state=nullptr;globals::game::perFrame=nullptr;
 auto noContext=CapturePixelInputs(context.Get(),f);
 check(!noContext.constants[0] && !noContext.constants[1] && !noContext.constants[2],"all null constants safe");
 const auto count=info->GetNumStoredMessagesAllowedByRetrievalFilter();
 unsigned messages=0;
 for(UINT64 i=0;i<count;++i){SIZE_T bytes{};info->GetMessage(i,nullptr,&bytes);auto data=std::make_unique<unsigned char[]>(bytes);
  auto* message=reinterpret_cast<D3D11_MESSAGE*>(data.get());require(info->GetMessage(i,message,&bytes));
  if(message->Severity<=D3D11_MESSAGE_SEVERITY_WARNING){++messages;std::printf("D3D: %s\n",message->pDescription);}}
 check(messages==0,"debug layer warning/error free");
 context->ClearState();
 std::printf("SOURCES_BINDING_CHECKS=%d SOURCES_BINDING_FAILED=%d DEBUG_WARNINGS_ERRORS=%u\n",checks,failed,messages);
 return failed;
}
