#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <optional>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include "legacy_regression_mesh_boundary.h"
#include "legacy_regression_trace_observer.h"
#include "GPUParticlesRibbon.h"
#include "GPUParticlesCross.h"
#include "GPUParticlesFrameLifecycle.h"
#include "GPUParticlesUpdateBindings.h"
using Microsoft::WRL::ComPtr;
namespace winrt {template<class T>struct com_ptr:ComPtr<T>{using Base=ComPtr<T>;using Base::operator=;T* get()const{return this->Get();}T** put(){return this->ReleaseAndGetAddressOf();}void attach(T* p){this->Attach(p);}};}
static unsigned assertions=0;
static void Check(bool condition,const char* message){++assertions;if(!condition)throw std::runtime_error(message);}
namespace DX {inline void ThrowIfFailed(HRESULT value){if(FAILED(value))throw std::runtime_error("actual D3D failure "+std::to_string(static_cast<unsigned>(value)));}}
struct GameState {uint32_t frameCount=1;bool IsMainOrLoadingMenuOpen()const{return false;}};
struct UI {bool paused=false;bool GameIsPaused()const{return paused;}};
struct Menu {bool IsEnabled=false;};
namespace globals {inline GameState stateObject;inline GameState* state=&stateObject;inline Menu menuObject;inline Menu* menu=&menuObject;namespace d3d {inline ID3D11Device* device=nullptr;inline ID3D11DeviceContext* context=nullptr;}namespace game {inline UI uiObject;inline UI* ui=&uiObject;inline float delta=1.f/60;inline float* deltaTime=&delta;}}
namespace logger {template<class... T>void error(T&&...){}template<class...T>void warn(T&&...){} }
namespace RE {
 struct NiPoint3 {float x=0,y=0,z=0;NiPoint3()=default;NiPoint3(float a,float b,float c):x(a),y(b),z(c){}};
 struct NiAVObject {struct Rotation {NiPoint3 operator*(NiPoint3 p)const{return p;}};struct {NiPoint3 translate;Rotation rotate;}world;struct {NiPoint3 center;}worldBound;};
 template<class T>struct NiPointer {T* value=nullptr;T* get()const{return value;}void reset(T* p=nullptr){value=p;}};
 struct PlayerCharacter {static PlayerCharacter* GetSingleton(){return nullptr;}};
 struct Main {static void* WorldRootCamera(){return reinterpret_cast<void*>(1);}};
}
struct float2 {float x=0,y=0;float2()=default;float2(float a,float b):x(a),y(b){}};
using float3=GPUParticlesRibbon::Vector;
inline bool allocationFailure=false,mapFailure=false,shaderFailure=false;
inline unsigned shaderCompilations=0;
inline std::filesystem::path evidence;
struct Buffer {
 winrt::com_ptr<ID3D11Buffer> resource;winrt::com_ptr<ID3D11ShaderResourceView> srv;winrt::com_ptr<ID3D11UnorderedAccessView> uav;
 Buffer(const D3D11_BUFFER_DESC& desc,const D3D11_SUBRESOURCE_DATA* data,const char*){if(allocationFailure)throw std::bad_alloc();DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&desc,data,resource.put()));}
 void CreateSRV(const D3D11_SHADER_RESOURCE_VIEW_DESC& desc){DX::ThrowIfFailed(globals::d3d::device->CreateShaderResourceView(resource.get(),&desc,srv.put()));}
 void CreateUAV(const D3D11_UNORDERED_ACCESS_VIEW_DESC& desc){DX::ThrowIfFailed(globals::d3d::device->CreateUnorderedAccessView(resource.get(),&desc,uav.put()));}
};
template<class T>D3D11_BUFFER_DESC ConstantBufferDesc(){D3D11_BUFFER_DESC d{};d.ByteWidth=sizeof(T);d.Usage=D3D11_USAGE_DYNAMIC;d.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;return d;}
struct ConstantBuffer {
 winrt::com_ptr<ID3D11Buffer> resource;
 ConstantBuffer(const D3D11_BUFFER_DESC& desc,const char* =nullptr){DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&desc,nullptr,resource.put()));}
 ID3D11Buffer* CB(){return resource.get();}
 template<class T>void Update(const T& value){D3D11_MAPPED_SUBRESOURCE mapping{};if(mapFailure){D3D11_BUFFER_DESC desc{};desc.ByteWidth=192;desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ComPtr<ID3D11Buffer> wrong;DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&desc,nullptr,&wrong));DX::ThrowIfFailed(globals::d3d::context->Map(wrong.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapping));}DX::ThrowIfFailed(globals::d3d::context->Map(resource.get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapping));std::memcpy(mapping.pData,&value,sizeof(value));globals::d3d::context->Unmap(resource.get(),0);}
};
namespace Util {
 inline void SetResourceName(ID3D11DeviceChild*,const char*){}
 inline ID3D11DeviceChild* CompileShader(const wchar_t* path,const std::vector<std::pair<const char*,const char*>>& defines,const char*){
  ++shaderCompilations;if(shaderFailure)return nullptr;std::wstring name(path);std::string file=name.find(L"EmitCS")!=name.npos?"emit-green":name.find(L"RibbonPrepare")!=name.npos?"prepare":name.find(L"RibbonSegments")!=name.npos?"segments":defines.empty()?"chain":"chain-reset";
  std::ifstream input(evidence/(file+".dxbc"),std::ios::binary);if(!input)throw std::runtime_error("missing current producer bytecode");std::vector<char> bytes((std::istreambuf_iterator<char>(input)),{});ID3D11ComputeShader* shader=nullptr;DX::ThrowIfFailed(globals::d3d::device->CreateComputeShader(bytes.data(),bytes.size(),nullptr,&shader));return shader;
 }
}
struct GPUParticles {
 enum class RenderMode {Billboard,Volume,CrossBillboard,Ribbon,Mesh};enum class AttachAnchor {NodeOrigin,BoundsCentre};
 struct EmitterDefinition {RenderMode renderMode=RenderMode::Ribbon;GPUParticlesRibbon::Config ribbon;uint32_t ribbonDense=UINT32_MAX,quota=0,slotBase=0;std::string fileName="ribbon.ini";RE::NiPointer<RE::NiAVObject> attachNode;int attachAnchor=0,attachSource=0;bool attachRotateDirection=false;float3 position{10,0,0};};
 struct Spec {std::string emitterFile;int source=0;std::vector<int> path;int anchor=0;bool rotateDirection=false;};
 struct {bool Enabled=true,FollowPlayer=false;std::vector<Spec> Attachments;}settings;
 std::vector<EmitterDefinition> emitters{EmitterDefinition{}};
#include "legacy_regression_mesh_members.h"
 bool sourceOverride=false,loaded=true,particlePoolRebuildPending=false,sourcesWerePaused=false,updatePanelVisible=false,diagnosticsPanelVisible=false;
 GPUParticlesFrame::Lifecycle frameLifecycle;
 uint32_t updatedSlotCount=0,bufferCapacity=0,bufferEmitterCount=1,frameIndex=0;
 struct PerFrameData {float2 deltaTimeAndTime;uint32_t frameIndex=0,padding=0;float rest[72]{};}updateTiming;
 struct FrameState {uint32_t frame=0,slotCount=0;uint64_t generation=0;GPUParticlesFrame::Phase phase=GPUParticlesFrame::Phase::Early;bool advanced=false;winrt::com_ptr<ID3D11ShaderResourceView> particles;};
 std::unique_ptr<Buffer> particleBuffer,deadListBuffer,deadCountBuffer,crossStateBuffer;
 std::unique_ptr<ConstantBuffer> emitterCB,perFrameCB;
 winrt::com_ptr<ID3D11ComputeShader> simulateCS,emitCS;
 struct {struct {void Poll(ID3D11DeviceContext*,uint32_t){}}capture;}transmittance;
 unsigned oldShapeVisits=0;
 void LoadEmitters(bool){}void CreateParticleBuffer(){}void BuildRenderGroups(){}void CreateUpdateShaders(){}void CreateCrossShaders(){}void BuildCrossSnapshot(){}
 void SynchronizePausedSources(){}void PreparePhysicalInputs(){}void ProduceTransmittance(){}
 void AdvanceParticles(float){++oldShapeVisits;}
 uint32_t ComputeTotalSlots()const{return bufferCapacity;}
 float3 ResolveWorldOrigin(const EmitterDefinition& d)const{return d.position;}
 inline static RE::NiAVObject* resolvedNode=nullptr;
 RE::NiAVObject* GetSourceRoot(int){return resolvedNode;}
 RE::NiAVObject* FollowNodePath(RE::NiAVObject* root,const std::vector<int>&){return root;}
 bool PrepareParticleUpdate();void EnsureUpdatedForFrame(GPUParticlesFrame::Phase);void EarlyPrepass();bool QueryFrameState(uint32_t,bool,FrameState&)const;
#include "ribbon_producer_members.h"
};
#include "GPUParticlesRibbonRuntime.h"
#include "ribbon_producer_early.h"
static std::vector<char> Read(Buffer& buffer){D3D11_BUFFER_DESC desc{};buffer.resource->GetDesc(&desc);const auto size=desc.ByteWidth;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;desc.BindFlags=desc.MiscFlags=desc.StructureByteStride=0;ComPtr<ID3D11Buffer> staging;DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&desc,nullptr,&staging));globals::d3d::context->CopyResource(staging.Get(),buffer.resource.get());D3D11_MAPPED_SUBRESOURCE mapping{};DX::ThrowIfFailed(globals::d3d::context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapping));std::vector<char> bytes(size);std::memcpy(bytes.data(),mapping.pData,size);globals::d3d::context->Unmap(staging.Get(),0);return bytes;}
static void Init(GPUParticles& p){p.emitterCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticlesRibbon::EmitterData>());p.perFrameCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticles::PerFrameData>());}
static void InitOldBoundary(GPUParticles& p){Init(p);p.bufferCapacity=1;p.particleBuffer=RibbonProduction::MakeBuffer(1,64,false,"test-main");p.deadListBuffer=RibbonProduction::MakeBuffer(1,4,false,"test-free");p.deadCountBuffer=RibbonProduction::MakeBuffer(1,4,false,"test-count");p.emitCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"EmitCS",{},"cs_5_0")));p.simulateCS=p.emitCS;}
int main(int argc,char** argv)try{
 if(argc!=2)throw std::runtime_error("evidence directory required");evidence=argv[1];ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;DX::ThrowIfFailed(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));globals::d3d::device=device.Get();globals::d3d::context=context.Get();
 GPUParticles none;none.emitters[0].renderMode=GPUParticles::RenderMode::Billboard;auto compiledBefore=shaderCompilations;none.PrepareRibbonResources();Check(none.ribbonRuntime.flows.empty()&&!none.ribbonRuntime.endpoints&&!none.ribbonRuntime.slots&&shaderCompilations==compiledBefore,"no Ribbon means no private resources or shader compilation");
 GPUParticles p;Init(p);p.EarlyPrepass();GPUParticles::RibbonFrameState frame;
 Check(p.QueryRibbonFrameState(1,frame),"actual Early SourceHistory-only publication");Check(!p.particleBuffer&&p.oldShapeVisits==0,"history does not allocate/visit main pool");GPUParticles::FrameState mainFrame;Check(!p.QueryFrameState(1,true,mainFrame),"old main query remains strict");
 auto bytes=Read(*p.ribbonRuntime.endpoints);auto* points=reinterpret_cast<const GPUParticlesRibbon::Endpoint*>(bytes.data());bool found=false;for(size_t i=0;i<bytes.size()/64;++i)found|=points[i].valid&&points[i].position.x==10;Check(found,"actual source upload/Prepare uses nonzero origin");
 auto sequence=p.ribbonRuntime.flows[0].history.sequence;p.EarlyPrepass();p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::LateFallback);Check(p.ribbonRuntime.flows[0].history.sequence==sequence,"Early repeated/Late never advances twice");
 ++globals::state->frameCount;globals::game::ui->paused=true;p.emitters[0].position.x=100;p.EarlyPrepass();Check(p.QueryRibbonFrameState(2,frame)&&p.ribbonRuntime.flows[0].history.sequence==sequence,"paused publication freezes producer");globals::game::ui->paused=false;
 ++globals::state->frameCount;p.EarlyPrepass();Check(p.ribbonRuntime.flows[0].history.points.back().flags==0,"resume never creates pause debt head");
 RE::NiAVObject node;node.world.translate={50,0,0};p.settings.Attachments.push_back({"ribbon.ini",0,{}});GPUParticles::resolvedNode=&node;++globals::state->frameCount;p.EarlyPrepass();auto generation=p.ribbonRuntime.flows[0].history.generation;Check(p.ribbonRuntime.flows[0].data.sourceValid==1,"node resolves current full pose");Check(p.emitters[0].attachNode.get()==&node,"existing particle physics sees same freshly resolved node");
 GPUParticles::resolvedNode=nullptr;++globals::state->frameCount;p.EarlyPrepass();Check(p.ribbonRuntime.flows[0].data.sourceValid==0&&p.ribbonRuntime.flows[0].history.points.back().flags==0,"declared missing node never falls back to static origin");
 GPUParticles::resolvedNode=&node;++globals::state->frameCount;p.EarlyPrepass();Check(p.ribbonRuntime.flows[0].history.generation!=generation,"node recovery generation changes");
 GPUParticles failAllocation;InitOldBoundary(failAllocation);allocationFailure=true;++globals::state->frameCount;failAllocation.EarlyPrepass();allocationFailure=false;Check(!failAllocation.ribbonRuntime.available&&!failAllocation.ribbonRuntime.pending,"bad_alloc locally latched");Check(failAllocation.oldShapeVisits==1&&failAllocation.QueryFrameState(globals::state->frameCount,true,mainFrame),"bad_alloc retains old update boundary/publication");
 GPUParticles failShader;InitOldBoundary(failShader);shaderFailure=true;++globals::state->frameCount;failShader.EarlyPrepass();shaderFailure=false;Check(!failShader.ribbonRuntime.available&&!failShader.ribbonRuntime.pending,"null shader locally latched");Check(failShader.oldShapeVisits==1&&failShader.QueryFrameState(globals::state->frameCount,true,mainFrame),"private shader failure retains old update boundary/publication");
 GPUParticles failMap;InitOldBoundary(failMap);++globals::state->frameCount;failMap.EarlyPrepass();mapFailure=true;failMap.PublishRibbonFrame(true);mapFailure=false;Check(!failMap.ribbonRuntime.available&&failMap.QueryFrameState(globals::state->frameCount,true,mainFrame),"actual private invalid Map quarantines Ribbon but retains old publication");
 p.InvalidateRibbon(false);
 p.InvalidateRibbon(true);++globals::state->frameCount;p.EarlyPrepass();Check(p.QueryRibbonFrameState(globals::state->frameCount,frame),"explicit rebuild permits clean new generation");
 auto oldGeneration=frame.resourceGeneration;p.InvalidateRibbon(false);Check(!p.QueryRibbonFrameState(globals::state->frameCount,frame)&&oldGeneration!=0,"held COM does not imply publication valid");
 GPUParticles coreFailure;Init(coreFailure);++globals::state->frameCount;mapFailure=true;coreFailure.EarlyPrepass();mapFailure=false;auto attempts=coreFailure.frameIndex;coreFailure.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::LateFallback);Check(!coreFailure.QueryRibbonFrameState(globals::state->frameCount,frame)&&coreFailure.frameIndex==attempts&&!coreFailure.frameLifecycle.IsReady(globals::state->frameCount,false),"failed Early common upload never retries in Late");
 Check(!p.meshRuntime&&LegacyRegressionMesh::forbiddenOperations==0&&LegacyRegressionMesh::resourceVisits>0&&LegacyRegressionMesh::frameVisits>0,"Ribbon producer never creates or calls Mesh production");
 Check(GPUParticlesReloadTrace::observedMarks>0&&GPUParticlesReloadTrace::observedScopes>0&&GPUParticlesReloadTrace::activeScopes==0,"trace callsite observer balanced; not production logging validation");
 std::cout<<"PASS actual production Early/Prepare/Query and RibbonRuntime assertions="<<assertions<<'\n';return 0;
}catch(const std::exception& error){std::cout<<"ASSERTION: "<<error.what()<<'\n';return 1;}
