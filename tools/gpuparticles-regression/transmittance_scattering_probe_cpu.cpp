// Real Task1 producer/binder plus source-extracted Task2B contiguous gates.
#include "task-1-production-helpers.h"
namespace Util {inline bool GetTemporal(){return true;}}
// The existing test-only winrt facade exposes WRL's address accessor.
#define put ReleaseAndGetAddressOf
#include "task-2b-cpu-under-test.h"
#undef put
static std::array<ID3D11Buffer*,3> expectedBuffers;
static std::array<ID3D11ShaderResourceView*,2> expectedViews;
static ID3D11SamplerState* expectedSampler;
static void CheckEffectsInside(){
 auto* c=globals::d3d::context;
 for(unsigned i=0;i<3;++i){Ptr<ID3D11Buffer> b;c->PSGetConstantBuffers(i<2?5+i:12,1,&b);Check(b.get()==expectedBuffers[i],"actual Apply b5 b6 b12 explicitly bound");}
 for(unsigned i=0;i<2;++i){Ptr<ID3D11ShaderResourceView> v;c->PSGetShaderResources(i?25:60,1,&v);Check(v.get()==expectedViews[i],"actual Apply native shadow t60 t25 explicitly bound");}
 Ptr<ID3D11SamplerState> sampler;c->PSGetSamplers(0,1,&sampler);Check(sampler.get()==expectedSampler,"actual Apply s0 explicitly bound");
 Ptr<ID3D11ShaderResourceView> solar;c->PSGetShaderResources(126,1,&solar);Check(bool(solar),"actual Apply strictly authorized field");
 globals::features::gpuParticles.settings.DirectionalTransmittance=false;
}
static void CpuEffects(Scene& scene){
 auto* c=globals::d3d::context;auto& p=globals::features::gpuParticles;p.settings.DirectionalTransmittance=true;Early(p,scene);
 auto sentinel=MakeCB(320),a=MakeCB(16),b=MakeCB(16),f=MakeCB(16);float data[4]{1,2,3,4};auto view=MakeBuffer(data,4,4),terrain=MakeBuffer(data,4,4),cloud=MakeBuffer(data,4,4);
 D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;Ptr<ID3D11SamplerState> oldSampler,newSampler;HR(globals::d3d::device->CreateSamplerState(&sd,&oldSampler));sd.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT;HR(globals::d3d::device->CreateSamplerState(&sd,&newSampler));auto* sampler=oldSampler.get();c->PSSetSamplers(0,1,&sampler);
 auto* old=sentinel->CB();for(unsigned slot:{5u,6u,12u,13u})c->PSSetConstantBuffers(slot,1,&old);c->CSSetConstantBuffers(13,1,&old);auto* oldView=view->srv.get();for(unsigned slot:{25u,60u,125u,126u})c->PSSetShaderResources(slot,1,&oldView);c->CSSetShaderResources(126,1,&oldView);
 expectedBuffers={a->CB(),b->CB(),f->CB()};expectedViews={terrain->srv.get(),cloud->srv.get()};expectedSampler=newSampler.get();
 ProbeEffects(a->CB(),b->CB(),f->CB(),terrain.get(),cloud.get(),newSampler.get(),CheckEffectsInside);
 for(unsigned slot:{5u,6u,12u,13u}){Ptr<ID3D11Buffer> result;c->PSGetConstantBuffers(slot,1,&result);Check(result.get()==old,"actual Apply RAII restores foreign CB");}
 for(unsigned slot:{25u,60u,125u,126u}){Ptr<ID3D11ShaderResourceView> result;c->PSGetShaderResources(slot,1,&result);Check(result.get()==oldView,"actual Apply RAII restores native/high/untouched foreign SRV");}
 Ptr<ID3D11SamplerState> restored;c->PSGetSamplers(0,1,&restored);Check(restored.get()==oldSampler.get(),"actual Apply RAII restores original sampler");
 Ptr<ID3D11ShaderResourceView> cs;c->CSGetShaderResources(126,1,&cs);Check(cs.get()==oldView,"owner-aware Apply guard restores foreign CS state after live gate revoke");
 std::cout<<"ACTUAL_APPLY_BINDING_RAII=PASS b5/b6/b12/t60/t25/s0/t126/b13 and non-target sentinels restored after exit revalidation\n";
 c->ClearState();
}
static void CpuHistory(Scene& scene){
 auto& p=globals::features::gpuParticles;Setup(p);FogUnderTest fog;
 auto frame=[&](){Next();scene.Upload();p.EarlyPrepass();};
 auto run=[&](bool expected,const char* why){bool result=fog.Run();Check(result==expected,why);fog.hasLightScatteringHistory=true;fog.lastPrepassFrame=globals::state->frameCount;};
 p.settings.DirectionalTransmittance=false;frame();run(false,"cold original history invalid");frame();run(true,"never enabled preserves original baseline");
 p.settings.DirectionalTransmittance=true;frame();run(false,"Off On clears first frame");
 for(unsigned i=0;i<4;++i){auto old=p.QueryTransmittance(globals::state->frameCount);frame();auto now=p.QueryTransmittance(globals::state->frameCount);Check(now.identity.material!=old.identity.material&&now.lightGeneration!=old.lightGeneration,"real per-frame material and light counters advance");run(true,"continuous effective L4 preserves original temporal weight");Check(std::abs(fog.cb.historyParameters.x-.96f)<1e-6f,"original user weight not suppressed");}
 p.settings.DirectionalTransmittance=false;run(false,"On Off clears");Check(bool(p.QueryTransmittance(globals::state->frameCount)),"diagnostic Query exists without scene authorization");
 frame();run(true,"stable diagnostic-only retains unattenuated original history");
 p.settings.DirectionalTransmittance=true;frame();run(false,"reenable clears");frame();run(true,"reenable second frame filters");
 globals::state->isMapMenuOpen=true;run(false,"menu invalidates actual authorization");globals::state->isMapMenuOpen=false;run(false,"menu recovery first frame clears");frame();run(true,"menu recovery second frame filters");
 p.transmittanceConsumer.Invalidate(globals::d3d::context);p.transmittanceConsumer.buffer.Reset();D3D11_BUFFER_DESC d{};d.ByteWidth=320;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;HR(globals::d3d::device->CreateBuffer(&d,nullptr,&p.transmittanceConsumer.buffer));run(false,"real consumer Map failure invalidates history");
 p.ClearTransmittanceShaders();frame();run(false,"Map recovery first frame clears");frame();run(true,"Map recovery second frame filters");
 p.ClearShaderCache();frame();run(false,"particle reload generation clears");frame();run(true,"reload second frame filters");
 p.ResetTransmittance();Util::failTransmittance=true;frame();run(false,"producer compile failure invalidates actual authorization");Util::failTransmittance=false;p.ClearTransmittanceShaders();frame();run(false,"producer failure recovery clears");frame();run(true,"producer recovery second frame filters");
 p.volumeRenderer.assets.Invalidate();frame();run(false,"asset generation change clears even without intermediate invalid frame");frame();run(true,"asset recovery second frame filters");
 p.settings.UseTextureColor=!p.settings.UseTextureColor;frame();run(false,"stable physical texture-color choice change clears");frame();run(true,"texture-color stable second frame filters");
 p.ResetTransmittance();frame();run(false,"successful L4 texture rebuild output generation clears");frame();run(true,"texture rebuild second frame filters");
 fog.compileFailure=true;fog.Preflight();Check(!fog.hasLightScatteringHistory&&fog.lastPrepassFrame==UINT32_MAX,"actual Fog shader compile preflight failure revokes history");fog.compileFailure=false;frame();run(false,"fog compile recovery first frame clears");frame();run(true,"fog compile recovery second frame filters");
 fog.Reset();frame();run(false,"fog resource/cache reset clears key with history");frame();run(true,"fog reset recovery second frame filters");
 Next();Next();scene.Upload();p.EarlyPrepass();run(false,"original noncontiguous frame remains invalid");
 std::cout<<"ACTUAL_BINDING_HISTORY_GATE=PASS never-on, Off/On, valid frames, material/light counters, menus, Map fail, reload, producer compile fail, reset, recovery, discontinuity\n";
}
int main(){try{Ptr<ID3D11Device> d;Ptr<ID3D11DeviceContext> c;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c));globals::d3d::device=d.get();globals::d3d::context=c.get();Asset();Scene scene;CpuHistory(scene);CpuEffects(scene);c->ClearState();return 0;}catch(const std::exception& e){std::cout<<"FAIL: "<<e.what()<<'\n';return 1;}}
