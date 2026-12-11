#define main unused_mesh_render_entry
#include "mesh_render_probe.cpp"
#undef main
#include <atomic>
#include <memory>
#include <algorithm>
#include <string_view>
namespace DX {inline void ThrowIfFailed(HRESULT result){hr(result);}}
namespace Util {inline void SetResourceName(ID3D11DeviceChild*,const char*){}}
#include "../../CommunityShaders/src/Features/GPUParticlesMeshIntegrationPoint.h"
#include "snapshot-under-test.h"
namespace globals {namespace d3d{inline ID3D11Device* device{};}struct State{uint32_t frameCount=1;};inline State stateObject;inline State* state=&stateObject;}
namespace logger {template<class... Args>void warn(const char*,Args&&...){} }
struct FrozenPoint {ComPtr<ID3D11Buffer> constants;ComPtr<ID3D11SamplerState> sampler;uint32_t frame=0;std::array<ComPtr<ID3D11ShaderResourceView>,6> resources;bool uploaded=false;};
struct RuntimeProbe {
 bool committed=true,frameReady=false,pointShadowBudgetWarning=false;uint64_t mainGeneration=0x100000001ull;
 winrt::com_ptr<ID3D11Device> resourceDevice;std::vector<bool> admitted{true},pointEmitterPBR{true};
 struct{uint64_t gpuPeakBytes=192;}limits;ComPtr<ID3D11Buffer> privateBuffer;FrozenPoint point;uint32_t pointShadowFailureFrame=UINT32_MAX;
 uint64_t ActualGpuBytes()const{D3D11_BUFFER_DESC d{};privateBuffer->GetDesc(&d);return d.ByteWidth;}uint64_t RetainedBytes()const{return 0;}
};
struct GPUParticles {
 enum class RenderMode{Billboard,Mesh};enum class BlendMode{Additive,Alpha,Opaque};
 struct Emitter{RenderMode renderMode=RenderMode::Mesh;BlendMode blendMode=BlendMode::Additive;uint32_t quota=1;float litAmount=0;};
 bool loaded=true;struct{bool Enabled=true,DepthSort=true;}settings;std::vector<Emitter> emitters{Emitter{}};
 std::shared_ptr<RuntimeProbe> meshRuntime=std::make_shared<RuntimeProbe>();uint64_t meshMainGeneration=0x100000001ull;
 bool sortBuildCS=true,sortHistogramCS=true,sortScanCS=true,sortScatterCS=true,renderVSSorted=true,renderPS=true,premultipliedBlendState=true;
 bool MeshReady(uint32_t)const{return meshRuntime->frameReady;}
 bool NeedsPointShadows()const;bool NeedsLegacyPointShadows()const;bool NeedsMeshPointShadows()const;bool LegacyWantsPointLighting()const;bool MeshWantsPointLighting()const;
 bool AdmitMeshPointShadowSnapshot(uint64_t,uint64_t)noexcept;void InvalidateMeshPointShadowPublication(bool)noexcept;
 void PublishMeshPointInputs(ID3D11Buffer*,std::span<ID3D11ShaderResourceView* const,9>,ID3D11SamplerState*,uint32_t);
};
#include "extracted-gp-shadow.h"
namespace ParticleShadowRuntime {
 ParticleShadowAtlas::Snapshot atlas;
 std::atomic<uint64_t> meshSnapshotBytes{0},residentSnapshotBytes{0};
 #include "extracted-shadow-counters.h"
}
struct BudgetOwner {GPUParticles* particles;uint32_t calls=0;uint64_t resident=0,candidate=0;};
static bool authorize(void* raw,uint64_t resident,uint64_t candidate)noexcept{auto& owner=*static_cast<BudgetOwner*>(raw);++owner.calls;owner.resident=resident;owner.candidate=candidate;return owner.particles->AdmitMeshPointShadowSnapshot(resident,candidate);}
static uint32_t textures=0,views=0,copies=0;static const char* failOperation=nullptr;
static bool checkpoint(const char* operation)noexcept{if(std::string_view(operation)=="texture")++textures;if(std::string_view(operation)=="view")++views;if(std::string_view(operation)=="copy")++copies;return !failOperation||std::string_view(operation)!=failOperation;}
static void name(ID3D11DeviceChild*,const char*)noexcept{} // Canonical production naming is syntax-checked, not claimed by this fixture.
static void check(bool value,const char* message){++assertions;if(!value)throw std::runtime_error(message);}
struct Source{ComPtr<ID3D11Texture2D> texture;D3D11_SHADER_RESOURCE_VIEW_DESC view{};uint64_t bytes=0;};
static Source source(D3D& gpu,unsigned width,float value){Source result;D3D11_TEXTURE2D_DESC d{};d.Width=width;d.Height=4;d.ArraySize=2;d.MipLevels=1;d.Format=DXGI_FORMAT_R32_TYPELESS;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE;std::vector<float> pixels(width*4*2);std::fill_n(pixels.begin(),width*4,value);std::fill(pixels.begin()+width*4,pixels.end(),value+.1f);D3D11_SUBRESOURCE_DATA data[2]{{pixels.data(),width*4,width*16},{pixels.data()+width*4,width*4,width*16}};hr(gpu.d->CreateTexture2D(&d,data,&result.texture));result.view.Format=DXGI_FORMAT_R32_FLOAT;result.view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;result.view.Texture2DArray.MipLevels=1;result.view.Texture2DArray.ArraySize=2;result.bytes=uint64_t(width)*4*2*4;return result;}
static float read(D3D& gpu,ID3D11ShaderResourceView* view,unsigned slice){ComPtr<ID3D11Resource> resource;view->GetResource(&resource);ComPtr<ID3D11Texture2D> texture;hr(resource.As(&texture));D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);d.BindFlags=d.MiscFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> staging;hr(gpu.d->CreateTexture2D(&d,nullptr,&staging));gpu.c->CopyResource(staging.Get(),texture.Get());D3D11_MAPPED_SUBRESOURCE mapped{};hr(gpu.c->Map(staging.Get(),slice,D3D11_MAP_READ,0,&mapped));float value=*static_cast<float*>(mapped.pData);gpu.c->Unmap(staging.Get(),slice);return value;}
static void drain(D3D& gpu,uint64_t expected){gpu.c->Flush();for(unsigned i=0;i<2000&&ParticleShadowRuntime::atlas.ResidentBytes()!=expected;++i){ParticleShadowRuntime::PollSnapshotRetirement();Sleep(1);}check(ParticleShadowRuntime::atlas.ResidentBytes()==expected,"actual EVENT retirement reached expected residency");}
int main()try{
 D3D gpu;globals::d3d::device=gpu.d.Get();GPUParticles particles;particles.meshRuntime->resourceDevice.copy_from(gpu.d.Get());particles.meshRuntime->privateBuffer=gpu.buffer(nullptr,64,D3D11_BIND_CONSTANT_BUFFER);
 auto& snapshot=ParticleShadowRuntime::atlas;auto a=source(gpu,4,.25f),b=source(gpu,8,.75f);BudgetOwner owner{&particles};ParticleShadowAtlas::CaptureBudget budget{true,&owner,authorize,checkpoint};
 check(particles.NeedsMeshPointShadows()&&particles.NeedsPointShadows(),"admitted Mesh PBR requests producer before current Early Ready");check(!particles.MeshWantsPointLighting(),"late pixel demand still requires current-frame Ready");
 globals::state->frameCount=2;check(particles.NeedsMeshPointShadows(),"producer demand does not depend on current frame identity");particles.meshRuntime->admitted[0]=false;check(!particles.NeedsMeshPointShadows(),"unadmitted Mesh cannot demand snapshots");particles.meshRuntime->admitted[0]=true;
 particles.meshRuntime->pointEmitterPBR[0]=false;check(!particles.NeedsMeshPointShadows(),"all-used-Unlit does not request snapshot");particles.meshRuntime->pointEmitterPBR[0]=true;
 particles.meshMainGeneration^=1ull<<32;check(!particles.NeedsMeshPointShadows(),"full main generation64 mismatch rejects producer demand");particles.meshMainGeneration^=1ull<<32;
 particles.emitters[0].blendMode=GPUParticles::BlendMode::Alpha;particles.settings.DepthSort=false;check(!particles.NeedsMeshPointShadows(),"disabled transparent sorting excludes Mesh producer demand");particles.settings.DepthSort=true;particles.emitters[0].blendMode=GPUParticles::BlendMode::Additive;
 uint64_t epoch=1;auto capture=[&](Source& input){++globals::state->frameCount;particles.InvalidateMeshPointShadowPublication(false);const bool accepted=snapshot.Capture(gpu.d.Get(),gpu.c.Get(),input.texture.Get(),input.view,globals::state->frameCount,epoch++,name,budget);if(!accepted)particles.InvalidateMeshPointShadowPublication(true);ParticleShadowRuntime::PublishSnapshotBudget();return accepted;};
 particles.meshRuntime->limits.gpuPeakBytes=64+a.bytes-1;textures=views=copies=0;
 check(!capture(a),"under-budget candidate rejected");check(textures==0&&views==0&&copies==0,"denied budget precedes all candidate creation and copy");check(snapshot.MeshBytes()==0,"denied first candidate owns no GPU bytes");
 particles.meshRuntime->limits.gpuPeakBytes=64+a.bytes;check(capture(a),"exact first-candidate boundary accepted");check(snapshot.MeshBytes()==a.bytes&&ParticleShadowRuntime::MeshSnapshotBytes()==a.bytes,"actual Mesh snapshot published once in global ledger");close(read(gpu,snapshot.View(),0),.25f);close(read(gpu,snapshot.View(),1),.35f);
 const auto allocations=textures;check(capture(a)&&textures==allocations&&owner.candidate==0,"same-key reuse validates budget without reallocating");
 particles.meshRuntime->limits.gpuPeakBytes=64+a.bytes+b.bytes-1;textures=views=copies=0;check(!capture(b),"replacement accounts old plus new before candidate creation");check(!textures&&!copies&&snapshot.MeshBytes()==a.bytes,"denied replacement retains submitted old allocation and invalidates publication");check(!snapshot.View(),"failed replacement cannot expose last-frame SRV");
 particles.meshRuntime->limits.gpuPeakBytes=64+a.bytes+b.bytes;check(capture(b),"exact replacement overlap boundary accepted");check(snapshot.MeshBytes()==a.bytes+b.bytes,"old allocation remains charged before any retirement poll");close(read(gpu,snapshot.View(),0),.75f);drain(gpu,b.bytes);check(snapshot.MeshBytes()==b.bytes,"completed old snapshot no longer charged");
 particles.meshRuntime->limits.gpuPeakBytes=4096;failOperation="view";copies=0;check(!capture(a),"fault after candidate texture creation fails before submission");check(copies==0&&snapshot.MeshBytes()==b.bytes,"failed candidate cannot discard or uncharge submitted old snapshot");failOperation="copy";copies=0;check(!capture(a)&&snapshot.MeshBytes()==b.bytes,"all candidate objects prepared but pre-copy fault retains old resource");failOperation=nullptr;check(capture(a),"fault recovery can really capture Mesh snapshot");drain(gpu,a.bytes);
 // Failure clears a real frozen COM publication and blocks re-publication for only that frame.
 particles.meshRuntime->frameReady=true;ComPtr<ID3D11SamplerState> sampler;D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;hr(gpu.d->CreateSamplerState(&sd,&sampler));ID3D11ShaderResourceView* inputViews[9]{};for(unsigned i=0;i<6;++i)inputViews[i]=snapshot.View();
 particles.PublishMeshPointInputs(particles.meshRuntime->privateBuffer.Get(),inputViews,sampler.Get(),globals::state->frameCount);check(particles.meshRuntime->point.uploaded,"successful real input publication is enabled");particles.InvalidateMeshPointShadowPublication(true);particles.PublishMeshPointInputs(particles.meshRuntime->privateBuffer.Get(),inputViews,sampler.Get(),globals::state->frameCount);check(!particles.meshRuntime->point.uploaded&&!particles.MeshWantsPointLighting(),"failed producer revokes and blocks later same-frame Mesh light publication");
 ++globals::state->frameCount;check(particles.MeshWantsPointLighting(),"following healthy frame is not permanently disabled");particles.PublishMeshPointInputs(particles.meshRuntime->privateBuffer.Get(),inputViews,sampler.Get(),globals::state->frameCount);check(particles.meshRuntime->point.uploaded,"next frame can republish actual frozen inputs");particles.InvalidateMeshPointShadowPublication(false);
 snapshot.Reset();ParticleShadowRuntime::PublishSnapshotBudget();check(snapshot.Bytes()==0&&snapshot.MeshBytes()==a.bytes,"Reset retires submitted storage without silently zeroing Mesh ledger");drain(gpu,0);check(ParticleShadowRuntime::MeshSnapshotBytes()==0,"global budget release follows real EVENT completion");
 // Legacy independently needs storage: no Mesh authorization/charge, even with a deliberately tiny Mesh budget.
 particles.emitters.push_back({GPUParticles::RenderMode::Billboard,GPUParticles::BlendMode::Additive,1,1});check(particles.NeedsLegacyPointShadows(),"original legacy Lit demand preserved");particles.meshRuntime->limits.gpuPeakBytes=1;auto legacy=budget;legacy.meshOnly=false;const auto authCalls=owner.calls;
 check(snapshot.Capture(gpu.d.Get(),gpu.c.Get(),a.texture.Get(),a.view,99,epoch++,name,legacy),"legacy snapshot not blocked by unrelated Mesh budget");ParticleShadowRuntime::PublishSnapshotBudget();check(owner.calls==authCalls&&snapshot.MeshBytes()==0&&snapshot.Bytes()==a.bytes,"legacy-required allocation is not charged twice");
 particles.emitters.pop_back();particles.meshRuntime->limits.gpuPeakBytes=64+a.bytes-1;textures=0;check(!capture(a)&&textures==0,"Mesh-only retention takeover is authorized even without a new texture");drain(gpu,0);
 particles.meshRuntime->limits.gpuPeakBytes=64+a.bytes;check(capture(a)&&snapshot.MeshBytes()==a.bytes,"formerly-legacy storage becomes charged when retained solely for Mesh");snapshot.Reset();drain(gpu,0);
 std::cout<<"MESH_SHADOW_BUDGET_WARP=PASS assertions="<<assertions<<" real snapshots/events/pre-Early demand/legacy isolation/failure publication\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 2;}
