#include <memory>
#include <cstdint>
#define main originalScatteringMain
#include "transmittance_scattering_probe.cpp"
#undef main
struct TestState{unsigned frameCount=1;}testState;
namespace globals {namespace d3d {static ID3D11Device* device=nullptr;static ID3D11DeviceContext* context=nullptr;}static TestState* state=&testState;namespace features {struct Loaded{bool loaded=false;};static Loaded lightLimitFix,terrainShadows,cloudShadows,ibl;}}
namespace winrt {template<class T>struct com_ptr:Ptr<T>{T* get()const{return this->Get();}T** put(){return this->ReleaseAndGetAddressOf();}};}
namespace Util {static unsigned calls=0;static bool fail=false;
// Explicit external SDK input: publication/retry fixture, not GPU temporal-copy coverage.
inline bool GetTemporal(){return false;}
static ID3D11DeviceChild* CompileShader(const wchar_t*,const std::vector<std::pair<const char*,const char*>>&,const char* profile){
 ++calls;const char* source=fail?"deliberately invalid shader":(profile[0]=='p'?"float4 main():SV_Target{return 1;}":"[numthreads(1,1,1)]void main(){}");Ptr<ID3DBlob> code,error;auto hr=D3DCompile(source,strlen(source),nullptr,nullptr,nullptr,"main",profile,0,0,&code,&error);if(FAILED(hr))return nullptr;
 if(profile[0]=='p'){ID3D11PixelShader* p=nullptr;HR(device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&p));return p;}ID3D11ComputeShader* p=nullptr;HR(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&p));return p;
}}
struct Texture{winrt::com_ptr<ID3D11ShaderResourceView> srv;winrt::com_ptr<ID3D11Resource> resource;};
struct Fog {
 std::unique_ptr<Texture> integratedLightScattering,lightScattering,lightScatteringHistory,conservativeDepth,conservativeDepthHistory;
 bool hasIntegratedLightScattering=false;unsigned integratedLightScatteringFrame=0;bool volumetricShadersFailed=false;
#include "fix-history-types.h"
 bool hasLightScatteringHistory=false,hasConservativeDepthHistory=false;unsigned lastPrepassFrame=UINT32_MAX;
 struct{float fogDensity=0;bool enabled=true,volumetricFogEnabled=true;float volumetricFogExtinctionScale=1;}settings;
 ID3D11ComputeShader *materialSetupCS=nullptr,*conservativeDepthCS=nullptr,*lightScatteringCS=nullptr,*integrationCS=nullptr;
 void InvalidateIntegratedLightScattering();void BindIntegratedLightScattering();void ClearShaderCache();void Fail();void Zero();void Publish(bool commitHistory=true);
#ifdef FIX_PENDING_HISTORY
 void ResetVolumetricHistory()noexcept;bool HasCurrentPendingSceneDepthHistory()const noexcept;void CommitSceneDepthHistory()noexcept;
#endif
 ID3D11ComputeShader* GetMaterialSetupCS();ID3D11ComputeShader* GetConservativeDepthCS();ID3D11ComputeShader* GetLightScatteringCS();ID3D11ComputeShader* GetIntegrationCS();
};
struct EffectManager{static EffectManager& GetSingleton(){static EffectManager m;return m;}void ReloadShaders(){}};
struct Rays{bool volumetricRaysShadersFailed=false;ID3D11PixelShader *raymarchVolumetricRaysPS=nullptr,*applyVolumetricRaysPS=nullptr;ID3D11ComputeShader *blurHCS=nullptr,*blurVCS=nullptr;void Prepare();void ClearShaderCache();};
#include "fix-under-test.h"
// Seed actual WARP owners at the completed-integration boundary, not an EHF simulation.
static void Attach(Fog& fog){std::array<float,4> value{.4f,.3f,.2f,.5f};std::vector<std::array<float,4>> pixels(64,value);D3D11_TEXTURE3D_DESC d{};d.Width=d.Height=d.Depth=4;d.MipLevels=1;d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA sd{pixels.data(),64,256};for(auto* owner:{&fog.integratedLightScattering,&fog.lightScattering,&fog.lightScatteringHistory,&fog.conservativeDepth,&fog.conservativeDepthHistory}){Ptr<ID3D11Texture3D> t;HR(device->CreateTexture3D(&d,&sd,&t));*owner=std::make_unique<Texture>();HR(device->CreateShaderResourceView(t.Get(),nullptr,(*owner)->srv.put()));HR(t->QueryInterface(IID_PPV_ARGS((*owner)->resource.put())));}}
static Ptr<ID3D11ShaderReflection> SetupDraw(const char* file){
 std::ifstream f(file,std::ios::binary);std::vector<char> c((std::istreambuf_iterator<char>(f)),{});Check(!c.empty(),"publication DXBC");Ptr<ID3D11PixelShader> ps;HR(device->CreatePixelShader(c.data(),c.size(),nullptr,&ps));context->PSSetShader(ps.Get(),nullptr,0);Ptr<ID3D11ShaderReflection> r;HR(D3DReflect(c.data(),c.size(),IID_PPV_ARGS(&r)));
 const char* vs="float4 main(uint i:SV_VertexID):SV_Position{return float4(i==1?3:-1,i==2?3:-1,.5,1);}";Ptr<ID3DBlob> b,err;HR(D3DCompile(vs,strlen(vs),nullptr,nullptr,nullptr,"main","vs_5_0",0,0,&b,&err));Ptr<ID3D11VertexShader> v;HR(device->CreateVertexShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&v));context->VSSetShader(v.Get(),nullptr,0);context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;Ptr<ID3D11RasterizerState> rs;HR(device->CreateRasterizerState(&rd,&rs));context->RSSetState(rs.Get());D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=4;d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.BindFlags=D3D11_BIND_RENDER_TARGET;Ptr<ID3D11Texture2D> a,t;HR(device->CreateTexture2D(&d,nullptr,&a));Ptr<ID3D11RenderTargetView> target;HR(device->CreateRenderTargetView(a.Get(),nullptr,&target));auto* p=target.Get();context->OMSetRenderTargets(1,&p,nullptr);HR(a.As(&output));d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;HR(device->CreateTexture2D(&d,nullptr,&t));HR(t.As(&staging));D3D11_VIEWPORT vp{0,0,4,4,0,1};context->RSSetViewports(1,&vp);publication=true;Textures(r.Get());Constants(r.Get());return r;
}
static std::array<float,4> SampleBound(){context->Draw(3,0);context->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE m{};HR(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));std::array<float,4> v;memcpy(v.data(),m.pData,16);context->Unmap(staging.Get(),0);return v;}
static void Neutral(const char* why){auto v=SampleBound();std::cout<<why<<" sampled="<<v[0]<<','<<v[1]<<','<<v[2]<<','<<v[3]<<'\n';Check(std::abs(v[0])+std::abs(v[1])+std::abs(v[2])<1e-6&&std::abs(v[3]-1)<1e-6,why);}
#ifdef FIX_PENDING_HISTORY
static void PublicationReadiness(){
 Fog fog;Attach(fog);fog.Publish();
 Check(fog.lastPrepassFrame==testState.frameCount&&!fog.pendingSceneDepthHistory.valid,"actual completed publication commits current scalar history identity");
 fog.Publish(false);Check(fog.HasCurrentPendingSceneDepthHistory(),"actual pending publication accepts current frame/device/context/generation/owners");
 ++fog.volumetricResourceGeneration;Check(!fog.HasCurrentPendingSceneDepthHistory(),"actual pending publication rejects changed resource generation");fog.CommitSceneDepthHistory();Neutral("changed generation commit must revoke integrated fog");
 fog.Publish(false);fog.lightScatteringHistory.reset();Check(!fog.HasCurrentPendingSceneDepthHistory(),"actual pending publication requires all EHF owners");fog.CommitSceneDepthHistory();Neutral("missing owner commit must revoke integrated fog");
 Attach(fog);fog.Publish(false);++testState.frameCount;Check(!fog.HasCurrentPendingSceneDepthHistory(),"actual pending publication rejects old frame");fog.CommitSceneDepthHistory();Neutral("old pending frame commit must revoke integrated fog");
 std::cout<<"FIX_PUBLICATION_READY=PASS checks=8 temporal=0 depth=absent GPU_HISTORY_COPY_TESTED=0 LATE_REFRESH_TESTED=0\n";
}
#endif
int main(int argc,char** argv){try{Check(argc>=3,"fix mode publication.bin");HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));globals::d3d::device=device.Get();globals::d3d::context=context.Get();std::string mode=argv[1];
 if(mode=="publish"){auto r=SetupDraw(argv[2]);(void)r;Fog fog;Attach(fog);fog.Publish();auto old=SampleBound();Check(old[0]>.1&&old[3]<.9,"old nonzero integrated fog really sampled");Util::fail=true;fog.Fail();Neutral("failed current integration must publish neutral RGBA");fog.ClearShaderCache();Attach(fog);fog.BindIntegratedLightScattering();Neutral("new texture without successful current integration must be neutral");Util::fail=false;fog.Publish();fog.Zero();Neutral("zero density must revoke old visible fog");fog.Publish();++testState.frameCount;fog.BindIntegratedLightScattering();Neutral("old frame output cannot be republished");std::cout<<"FIX_VISIBLE_OUTPUT=PASS\n";
#ifdef FIX_PENDING_HISTORY
 PublicationReadiness();
#endif
 }
 else if(mode=="retryFog"){using Getter=ID3D11ComputeShader*(Fog::*)();Getter getters[]{&Fog::GetMaterialSetupCS,&Fog::GetConservativeDepthCS,&Fog::GetLightScatteringCS,&Fog::GetIntegrationCS};for(auto getter:getters){Fog fog;Util::fail=true;unsigned start=Util::calls;for(int i=0;i<5;++i)(fog.*getter)();Check(Util::calls==start+1,"Fog failed getter must not recompile every frame");fog.ClearShaderCache();Util::fail=false;Check((fog.*getter)()!=nullptr,"explicit clear permits Fog retry");fog.ClearShaderCache();}std::cout<<"FIX_FOG_COMPILE_LATCH=PASS\n";}
 else if(mode=="retryEffects"){for(unsigned stage=0;stage<4;++stage){Rays rays;Util::fail=false;for(unsigned i=0;i<stage;++i){auto* p=Util::CompileShader(L"",{},i<2?"ps_5_0":"cs_5_0");if(i==0)rays.raymarchVolumetricRaysPS=static_cast<ID3D11PixelShader*>(p);if(i==1)rays.applyVolumetricRaysPS=static_cast<ID3D11PixelShader*>(p);if(i==2)rays.blurHCS=static_cast<ID3D11ComputeShader*>(p);}Util::fail=true;unsigned start=Util::calls;for(int i=0;i<5;++i)rays.Prepare();Check(Util::calls==start+1,"Effects failed preparation must not recompile every frame");rays.ClearShaderCache();Util::fail=false;rays.Prepare();Check(rays.applyVolumetricRaysPS&&rays.blurVCS,"explicit clear permits Effects retry");rays.ClearShaderCache();}std::cout<<"FIX_EFFECTS_COMPILE_LATCH=PASS\n";}
 return 0;}catch(const std::exception& e){std::cout<<"FAIL: "<<e.what()<<'\n';return 1;}}
