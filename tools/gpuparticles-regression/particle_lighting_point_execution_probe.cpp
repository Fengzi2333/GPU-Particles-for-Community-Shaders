#define NOMINMAX
#include <DirectXMath.h>
#include <cmath>
#include "ParticleLightingFrame.h"
#include "ParticleLightState.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11sdklayers.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <vector>
#include <string>
#include <stdexcept>
#include <cstdio>
#include <cstring>
#include "legacy_regression_point_boundary.h"
#include "point_legacy_plans_under_test.h"
using Microsoft::WRL::ComPtr;
struct float4 {float x{},y{},z{},w{};};
struct float4x4 {float m[16]{};};
template<class T> struct Pointer { ComPtr<T> pointer; T* get() const {return pointer.Get();} void attach(T* p){pointer.Attach(p);} Pointer& operator=(std::nullptr_t){pointer.Reset();return *this;} explicit operator bool()const{return !!pointer;} };
namespace globals {
 namespace d3d { ID3D11Device* device{}; ID3D11DeviceContext* context{}; }
 struct State;
 extern State* state;
 struct Profiler {void BeginPass(const char*){} void EndPass(){}}; Profiler profilerObject;Profiler* profiler=&profilerObject;
}
namespace DX {void ThrowIfFailed(HRESULT hr){if(FAILED(hr))throw std::runtime_error("D3D failed");}}
static bool failAllocation=false,failUpload=false,failShadow=false;
static unsigned compileCalls=0;
struct Buffer {
 Pointer<ID3D11Buffer> resource;Pointer<ID3D11ShaderResourceView> srv;Pointer<ID3D11UnorderedAccessView> uav;
 Buffer(const D3D11_BUFFER_DESC& desc,const void*,const char*) {
  if(failAllocation)throw std::bad_alloc();
  DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&desc,nullptr,resource.pointer.GetAddressOf()));
 }
 void CreateSRV(const D3D11_SHADER_RESOURCE_VIEW_DESC& desc){DX::ThrowIfFailed(globals::d3d::device->CreateShaderResourceView(resource.get(),&desc,srv.pointer.GetAddressOf()));}
 void CreateUAV(const D3D11_UNORDERED_ACCESS_VIEW_DESC& desc){DX::ThrowIfFailed(globals::d3d::device->CreateUnorderedAccessView(resource.get(),&desc,uav.pointer.GetAddressOf()));}
};
template<class T> D3D11_BUFFER_DESC ConstantBufferDesc(){D3D11_BUFFER_DESC d{};d.ByteWidth=sizeof(T);d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;return d;}
struct ConstantBuffer {
 ComPtr<ID3D11Buffer> buffer;
 explicit ConstantBuffer(D3D11_BUFFER_DESC desc,const char* =nullptr){DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&desc,nullptr,&buffer));}
 ID3D11Buffer* CB(){return buffer.Get();}
 template<class T>void Update(const T& value){if(failUpload)throw std::runtime_error("upload");globals::d3d::context->UpdateSubresource(buffer.Get(),0,nullptr,&value,0,0);}
};
namespace globals {struct State {uint32_t frameCount=7;std::unique_ptr<ConstantBuffer> sharedDataCB,featureDataCB;};State* state{};}
struct LightLimitFix {
 static constexpr uint32_t MAX_LIGHTS=16;
 struct LightData {float4 value;}; struct ParticleShadow {float4 parameters;};struct ParticleRoom{float4 value;};
 struct Snapshot {ParticleLightState::Publication publication;std::vector<LightData> lights;std::vector<uintptr_t> identities;
 std::vector<ParticleRoom> rooms;float4x4 view,projection;float4 camera;float nearPlane=1,farPlane=1000;
 bool thirdPerson{},clusterCameraValid{};uint32_t clusterSize[3]{},clusteredCount{};Pointer<ID3D11Buffer> clusterCamera;uint64_t shadowEpoch=45;
 uint64_t generation = 1;
 }particleSnapshot;
 bool loaded=true;std::unique_ptr<Buffer> lights,lightTotalCount,lightGrid,lightIndexList;Pointer<ID3D11ShaderResourceView> map;
 uint32_t maxClusteredLightCount = 0;
 void GetFrozenParticleShadows(std::vector<ParticleShadow>& shadows,ID3D11ShaderResourceView*& view){if(failShadow)throw std::runtime_error("shadow");shadows.assign(particleSnapshot.lights.size(),{});view=map.get();if(view)for(auto& s:shadows)s.parameters.w=1;}
};
namespace globals::features {LightLimitFix lightLimitFix;struct Inverse{bool loaded{};}inverseSquareLighting;}
namespace Util {
 void SetResourceName(ID3D11DeviceChild*,const char*){}
 ID3D11ComputeShader* CompileShader(const wchar_t*,const std::vector<std::pair<const char*,const char*>>&,const char*){
  ++compileCalls;
  return nullptr;
 }
}
struct GPUParticles {
 enum class RenderMode {Billboard,Volume,CrossBillboard,Ribbon,Mesh};
 struct Emitter {float litAmount=1;RenderMode renderMode=RenderMode::Billboard;uint32_t slotBase=0,quota=64;};std::vector<Emitter>emitters{{}};
 struct DynamicParticipant {uint32_t renderMode=0,slotBase=0,quota=0,ribbonEntries=0;float litAmount=0.f;};std::vector<DynamicParticipant>dynamicRenderParticipants;
 unsigned meshDemandVisits=0,meshRevokeVisits=0,meshZeroAdmissionVisits=0,meshPublishVisits=0;
 mutable unsigned meshReuseVisits=0;
 void ObserveNoMesh()const{for(const auto& e:emitters)if(e.renderMode==RenderMode::Mesh)LegacyRegressionMesh::Reject();}
 bool TryReuseMeshPointInputs(ParticleLighting::Frame&,ID3D11ShaderResourceView*& result)const{++meshReuseVisits;ObserveNoMesh();result=nullptr;return false;}
 bool MeshWantsPointLighting(){++meshDemandVisits;ObserveNoMesh();return false;}
 bool LegacyWantsPointLighting()const;
 uint32_t LegacyPointSlotCount()const;
 void RevokeMeshPointInputs(){++meshRevokeVisits;ObserveNoMesh();}
 bool AdmitMeshPointAllocation(uint64_t bytes,uint64_t cpuBytes=0){ObserveNoMesh();if(bytes||cpuBytes)LegacyRegressionMesh::Reject();++meshZeroAdmissionVisits;return true;}
 void PublishMeshPointInputs(ID3D11Buffer*,std::span<ID3D11ShaderResourceView* const,9>,ID3D11SamplerState*,uint32_t){++meshPublishVisits;LegacyRegressionMesh::Reject();}
 std::unique_ptr<Buffer>particleBuffer,emitterRenderDataBuffer;uint32_t bufferCapacity=64;
 struct SceneLightInject {std::unique_ptr<Buffer> owners;uint32_t lastFrame=0,lastCpuBase=0,lastMaxTotal=0;bool valid=false;} sceneLightInject;
 struct FrozenPointInputs {
  bool ready=false;uint32_t frame=UINT32_MAX;uint64_t snapshotGeneration=0;uint64_t shadowEpoch=0;
  float4x4 view{},projection{},invViewProj{};float4 camera{},depth{};
  uint32_t clusterSize[3]{};uint32_t clusteredCount=0,extraCount=0,roomCount=0,maxGpuClustered=0,ownerCapacity=0;
  bool thirdPerson=false;ID3D11Buffer* constants=nullptr;ID3D11Buffer* clusterCamera=nullptr;
  std::array<ID3D11ShaderResourceView*,9> srvs{};ID3D11SamplerState* sampler=nullptr;
  ParticleLighting::TermState pointVerdict{},localShadowVerdict{};
 };
 struct Resources {std::unique_ptr<Buffer>extraLights,shadows,rooms;std::unique_ptr<ConstantBuffer>constants;
  uint32_t extraCapacity{},roomCapacity{},shadowCount{};std::shared_ptr<GPUParticlesMesh::Integration::PointLedger> meshLedger;ID3D11ShaderResourceView* activeShadowMap=nullptr;FrozenPointInputs frozen;}pointLighting;
 Pointer<ID3D11SamplerState>linearClampSampler;
 struct { bool available=false,pointReady=false;uint32_t pointCount=0; } ribbonConsumer;
 bool PrepareFrozenPointInputs(ParticleLighting::Frame& frame, bool wanted, bool publishMesh = false);
};
#include "particle_lighting_point_execution_under_test.h"
int main()
{
 int checks=0,failed=0;auto check=[&](bool ok,const char* name){++checks;if(!ok){++failed;std::printf("FAIL %s\n",name);}};
 ComPtr<ID3D11Device>device;ComPtr<ID3D11DeviceContext>context;
 DX::ThrowIfFailed(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 globals::d3d::device=device.Get();globals::d3d::context=context.Get();
 globals::State state;globals::state=&state;
 state.sharedDataCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>());state.featureDataCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>());
 auto& producer=globals::features::lightLimitFix;auto& snapshot=producer.particleSnapshot;
 snapshot.publication={7,1,true};snapshot.lights.resize(1);snapshot.identities.resize(1);
 snapshot.view.m[0]=snapshot.view.m[5]=snapshot.view.m[10]=snapshot.view.m[15]=1.f;
 snapshot.projection.m[0]=snapshot.projection.m[5]=snapshot.projection.m[10]=snapshot.projection.m[15]=1.f;
 producer.lights=ParticlePointDetail::MakeBuffer(16,80,false,"lights");producer.lightTotalCount=ParticlePointDetail::MakeBuffer(1,4,false,"total");
 producer.lightGrid=ParticlePointDetail::MakeBuffer(1,16,false,"grid");producer.lightIndexList=ParticlePointDetail::MakeBuffer(1,16,false,"list");
 GPUParticles particles;particles.particleBuffer=ParticlePointDetail::MakeBuffer(64,64,false,"particles"); particles.emitterRenderDataBuffer=ParticlePointDetail::MakeBuffer(1,272,false,"erd");
 D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
 DX::ThrowIfFailed(device->CreateSamplerState(&sampler,particles.linearClampSampler.pointer.GetAddressOf()));
 ComPtr<ID3D11InfoQueue>info;DX::ThrowIfFailed(device.As(&info));info->ClearStoredMessages();
 auto invoke=[&](bool wanted = true){ParticleLighting::Frame frame(7);bool ok=particles.PrepareFrozenPointInputs(frame, wanted, false);return std::make_pair(ok,frame);};
 auto result=invoke();check(result.first && result.second.point.available && particles.pointLighting.frozen.ready,"frozen point preparation succeeds");
 check(compileCalls==0,"PrepareFrozenPointInputs compiles zero compute shaders");
 check(!result.second.localShadow.available && result.second.point.available,"no shadow keeps frozen point inputs");
 auto result2=invoke();check(result2.first && result2.second.point.available,"idempotent same-frame reuse hits frozen inputs");
 particles.pointLighting.frozen={};
 snapshot.publication.frame=6;result=invoke();check(!result.first && !result.second.point.available && !std::strcmp(result.second.point.reason,"publication_not_ready"),"old publication rejected");snapshot.publication.frame=7;
 failShadow=true;result=invoke();check(result.first && result.second.point.available && !result.second.localShadow.available && !std::strcmp(result.second.localShadow.reason,"shadow_capture_failed"),"shadow exception retains ordinary point");failShadow=false;
 particles.pointLighting.frozen={};
 failUpload=true;result=invoke();check(!result.first && !result.second.point.available && !std::strcmp(result.second.point.reason,"upload_failed"),"upload exception null verdict");failUpload=false;
 particles.pointLighting.extraLights.reset();failAllocation=true;result=invoke();check(!result.first && !std::strcmp(result.second.point.reason,"allocation_failed"),"allocation failure actual verdict");failAllocation=false;
 result=invoke();check(result.first && result.second.point.available,"recovery after failed allocation");
 particles.pointLighting.frozen={};
 state.sharedDataCB.reset();result=invoke();check(!result.first && !std::strcmp(result.second.point.reason,"missing_core_constants"),"missing shared constants");
 state.sharedDataCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>());
 result=invoke(false);check(!result.first && !std::strcmp(result.second.point.reason,"not_wanted"),"unlit/not_wanted skipped");
 unsigned messages=0;const auto count=info->GetNumStoredMessagesAllowedByRetrievalFilter();
 for(UINT64 i=0;i<count;++i){SIZE_T bytes{};info->GetMessage(i,nullptr,&bytes);auto data=std::make_unique<unsigned char[]>(bytes);auto* msg=reinterpret_cast<D3D11_MESSAGE*>(data.get());DX::ThrowIfFailed(info->GetMessage(i,msg,&bytes));if(msg->Severity<=D3D11_MESSAGE_SEVERITY_WARNING){++messages;std::printf("D3D %s\n",msg->pDescription);}}
 check(messages==0,"debug layer clean");context->ClearState();
 check(!particles.pointLighting.meshLedger&&LegacyRegressionMesh::forbiddenOperations==0&&particles.meshDemandVisits>0&&particles.meshRevokeVisits>=particles.meshDemandVisits&&particles.meshZeroAdmissionVisits>0,"legacy freeze has zero Mesh allocation/publication/ledger side effects");
 std::printf("POINT_EXECUTION_CHECKS=%d POINT_EXECUTION_FAILED=%d DEBUG_WARNINGS_ERRORS=%u\n",checks,failed,messages);return failed;
}