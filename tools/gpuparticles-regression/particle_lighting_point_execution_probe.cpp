#define NOMINMAX
#include "ParticleLightingFrame.h"
#include "ParticleLightState.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11sdklayers.h>
#include <wrl/client.h>
#include <algorithm>
#include <memory>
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
static bool failAllocation=false,failUpload=false,failCompile=false,failShadow=false;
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
 }particleSnapshot;
 bool loaded=true;std::unique_ptr<Buffer> lightGrid,lightIndexList;Pointer<ID3D11ShaderResourceView> map;
 void GetFrozenParticleShadows(std::vector<ParticleShadow>& shadows,ID3D11ShaderResourceView*& view){if(failShadow)throw std::runtime_error("shadow");shadows.assign(particleSnapshot.lights.size(),{});view=map.get();if(view)for(auto& s:shadows)s.parameters.w=1;}
};
namespace globals::features {LightLimitFix lightLimitFix;struct Inverse{bool loaded{};}inverseSquareLighting;}
namespace Util {
 void SetResourceName(ID3D11DeviceChild*,const char*){}
 ID3D11ComputeShader* CompileShader(const wchar_t*,const std::vector<std::pair<const char*,const char*>>&,const char*){
  ++compileCalls;
  if(failCompile)return nullptr;
  const char* code="RWStructuredBuffer<float4> Output:register(u0);[numthreads(64,1,1)]void main(uint3 id:SV_DispatchThreadID){if(id.x<64)Output[id.x]=float4(1,2,3,0);}";
  ComPtr<ID3DBlob> shader,errors;DX::ThrowIfFailed(D3DCompile(code,std::strlen(code),nullptr,nullptr,nullptr,"main","cs_5_0",0,0,&shader,&errors));
  ID3D11ComputeShader* result{};DX::ThrowIfFailed(globals::d3d::device->CreateComputeShader(shader->GetBufferPointer(),shader->GetBufferSize(),nullptr,&result));return result;
 }
}
struct GPUParticles {
 enum class RenderMode {Billboard,Volume,CrossBillboard,Ribbon,Mesh};
 struct Emitter {float litAmount=1;RenderMode renderMode=RenderMode::Billboard;uint32_t slotBase=0,quota=64;};std::vector<Emitter>emitters{{}};
 unsigned meshDemandVisits=0,meshRevokeVisits=0,meshZeroAdmissionVisits=0;
 mutable unsigned meshReuseVisits=0;
 void ObserveNoMesh()const{for(const auto& e:emitters)if(e.renderMode==RenderMode::Mesh)LegacyRegressionMesh::Reject();}
 // No native Mesh owner/cache exists: observe the absent fast path, never reuse or publish.
 bool TryReuseMeshPointInputs(ParticleLighting::Frame&,ID3D11ShaderResourceView*& result)const{++meshReuseVisits;ObserveNoMesh();result=nullptr;return false;}
 bool MeshWantsPointLighting(){++meshDemandVisits;ObserveNoMesh();return false;}
 bool LegacyWantsPointLighting()const;
 uint32_t LegacyPointSlotCount()const;
 void RevokeMeshPointInputs(){++meshRevokeVisits;ObserveNoMesh();}
 bool AdmitMeshPointAllocation(uint64_t bytes,uint64_t cpuBytes=0){ObserveNoMesh();if(bytes||cpuBytes)LegacyRegressionMesh::Reject();++meshZeroAdmissionVisits;return true;}
 void PublishMeshPointInputs(ID3D11Buffer*,ID3D11ShaderResourceView* const*,ID3D11SamplerState*,uint32_t){LegacyRegressionMesh::Reject();}
 std::unique_ptr<Buffer>particleBuffer;uint32_t bufferCapacity=64;
 struct Resources {Pointer<ID3D11ComputeShader>shader;bool inverseSquare{},compilationAttempted{};std::unique_ptr<ConstantBuffer>constants;
 std::unique_ptr<Buffer>lights,shadows,rooms,results;uint32_t capacity{},roomCapacity{},shadowCount{};std::shared_ptr<GPUParticlesMesh::Integration::PointLedger> meshLedger;}pointLighting;
 Pointer<ID3D11SamplerState>linearClampSampler;
 // Non-Ribbon fixture: observe the optional boundary, never emulate endpoint lighting.
 struct { bool available=false,pointReady=false;uint32_t pointCount=0; } ribbonConsumer;
 unsigned ribbonPointBoundaryVisits=0;
 void EvaluateRibbonPointLighting(ID3D11ShaderResourceView* const*,ID3D11Buffer*) {
  ++ribbonPointBoundaryVisits;
  if(ribbonConsumer.available||ribbonConsumer.pointReady||ribbonConsumer.pointCount)throw std::runtime_error("Ribbon endpoint execution outside legacy point fixture scope");
 }
 ID3D11ShaderResourceView* UpdatePointLighting(ParticleLighting::Frame& frame);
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
 producer.lightGrid=ParticlePointDetail::MakeBuffer(1,16,false,"grid");producer.lightIndexList=ParticlePointDetail::MakeBuffer(1,16,false,"list");
 GPUParticles particles;particles.particleBuffer=ParticlePointDetail::MakeBuffer(64,64,false,"particles");
 D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
 DX::ThrowIfFailed(device->CreateSamplerState(&sampler,particles.linearClampSampler.pointer.GetAddressOf()));
 ComPtr<ID3D11InfoQueue>info;DX::ThrowIfFailed(device.As(&info));info->ClearStoredMessages();
 auto invoke=[&](){ParticleLighting::Frame frame(7);auto* result=particles.UpdatePointLighting(frame);return std::make_pair(result,frame);};
 auto result=invoke();check(result.first && result.second.point.available,"actual dispatch available");
 check(!result.second.localShadow.available && result.second.point.available,"no shadow keeps point");
 snapshot.publication.frame=6;result=invoke();check(!result.first && !result.second.point.available && !std::strcmp(result.second.point.reason,"publication_not_ready"),"old publication returns null not previous result");snapshot.publication.frame=7;
 failShadow=true;result=invoke();check(result.first && result.second.point.available && !result.second.localShadow.available && !std::strcmp(result.second.localShadow.reason,"shadow_capture_failed"),"shadow exception retains ordinary point");failShadow=false;
 failUpload=true;result=invoke();check(!result.first && !result.second.point.available && !std::strcmp(result.second.point.reason,"upload_failed"),"upload exception null verdict");failUpload=false;
 particles.pointLighting.shader.pointer.Reset();particles.pointLighting.compilationAttempted=false;failCompile=true;result=invoke();check(!result.first && !std::strcmp(result.second.point.reason,"shader_failed"),"shader failure actual verdict");
 const auto failedCalls=compileCalls;for(unsigned i=0;i<60;++i)result=invoke();
 check(compileCalls==failedCalls && !result.first,"point compile failure never retries per frame");
 globals::features::inverseSquareLighting.loaded=true;result=invoke();
 check(compileCalls==failedCalls+1 && !result.first,"point define change permits one new attempt");
 const auto changedCalls=compileCalls;result=invoke();check(compileCalls==changedCalls,"point changed-define failure latches");
 failCompile=false;particles.pointLighting.compilationAttempted=false;
 particles.pointLighting.results.reset();failAllocation=true;result=invoke();check(!result.first && !std::strcmp(result.second.point.reason,"allocation_failed"),"allocation failure actual verdict");failAllocation=false;
 result=invoke();check(result.first && result.second.point.available,"recovery after failed allocation");
 state.sharedDataCB.reset();result=invoke();check(!result.first && !std::strcmp(result.second.point.reason,"missing_core_constants"),"missing shared constants");
 state.sharedDataCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>());
 particles.emitters[0].litAmount=0;result=invoke();check(!result.first && !std::strcmp(result.second.point.reason,"not_wanted"),"unlit not evaluated");
 unsigned messages=0;const auto count=info->GetNumStoredMessagesAllowedByRetrievalFilter();
 for(UINT64 i=0;i<count;++i){SIZE_T bytes{};info->GetMessage(i,nullptr,&bytes);auto data=std::make_unique<unsigned char[]>(bytes);auto* msg=reinterpret_cast<D3D11_MESSAGE*>(data.get());DX::ThrowIfFailed(info->GetMessage(i,msg,&bytes));if(msg->Severity<=D3D11_MESSAGE_SEVERITY_WARNING){++messages;std::printf("D3D %s\n",msg->pDescription);}}
 check(messages==0,"debug layer clean");context->ClearState();
 check(particles.ribbonPointBoundaryVisits>0&&!particles.ribbonConsumer.available&&!particles.ribbonConsumer.pointReady&&!particles.ribbonConsumer.pointCount,"legacy point execution keeps Ribbon endpoint production absent");
 check(!particles.pointLighting.meshLedger&&LegacyRegressionMesh::forbiddenOperations==0&&particles.meshDemandVisits>0&&particles.meshRevokeVisits>=particles.meshDemandVisits&&particles.meshZeroAdmissionVisits>0,"legacy point has zero Mesh allocation/publication/ledger side effects");
 check(particles.meshReuseVisits==particles.meshDemandVisits&&particles.meshReuseVisits>0,"absent native Mesh point cache never skips legacy evaluation");
 std::printf("POINT_EXECUTION_CHECKS=%d POINT_EXECUTION_FAILED=%d DEBUG_WARNINGS_ERRORS=%u MESH_REUSE_MISSES=%u\n",checks,failed,messages,particles.meshReuseVisits);return failed;
}
