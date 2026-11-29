#define NOMINMAX
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11sdklayers.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "GPUParticlesFrameLifecycle.h"
#include "GPUParticlesUpdateBindings.h"
#include "GPUParticlesDrawGate.h"
#include "GPUParticlesCross.h"
#include "GPUParticlesRibbon.h"
#include "GPUParticlesRibbonBindings.h"
#include <optional>
#include "GPUParticlesShadowRoute.h"
#include "legacy_regression_mesh_boundary.h"
#define TKEY(key) key
static const char* T(const char*, const char* text){return text;}
namespace ImGui {inline std::string last;template<class... Args>void Text(const char* format,Args...args){char text[1024];std::snprintf(text,sizeof(text),format,args...);last=text;}inline void TextWrapped(const char*){}template<class... Args>void TextWrapped(const char*,Args&&...){} }
using uint = uint32_t;
struct float2 { float x=0,y=0; float2()=default; float2(float x,float y):x(x),y(y){} };
struct float3 { float x=0,y=0,z=0; float3()=default; float3(float x,float y,float z):x(x),y(y),z(z){} float3 operator-(const float3& v) const {return {x-v.x,y-v.y,z-v.z};} float Length()const{return std::sqrt(x*x+y*y+z*z);} };
struct float4 {float x=0,y=0,z=0,w=0;};
struct uint4 {uint x=0,y=0,z=0,w=0;};
struct float4x4 {float values[16]{};};
namespace winrt { template<class T> struct com_ptr : Microsoft::WRL::ComPtr<T> { using Base=Microsoft::WRL::ComPtr<T>; using Base::operator=; T* get()const{return this->Get();} void attach(T* p){this->Attach(p);} }; }
template<class T> using Ptr=winrt::com_ptr<T>;
static unsigned assertions=0,unexpectedCrossCalls=0,crossShaderVisits=0,crossSnapshotVisits=0,capturePollVisits=0;
static unsigned unexpectedRibbonCalls=0,ribbonPrepareVisits=0,ribbonPublishVisits=0,ribbonInvalidateVisits=0,ribbonQueryVisits=0;
[[noreturn]] static void RejectRibbon(){++unexpectedRibbonCalls;throw std::runtime_error("Ribbon-only operation outside Billboard fixture scope");}
static void Check(bool condition,const char* message){++assertions;if(!condition)throw std::runtime_error(message);}
static void HR(HRESULT hr){if(FAILED(hr))throw std::runtime_error("D3D failure "+std::to_string(static_cast<unsigned>(hr)));}
namespace logger { inline unsigned diagnosticLogs=0;template<class...T> void info(const char* format,T&&...){if(std::strstr(format,"DIAGE"))++diagnosticLogs;} template<class...T> void error(T&&...){} template<class...T> void warn(T&&...){} }
struct State {uint32_t frameCount=1;bool menu=false;bool IsMainOrLoadingMenuOpen()const{return menu;}};
struct UI {bool paused=false;bool GameIsPaused()const{return paused;}};
struct Menu {bool IsEnabled=false;};
struct Profiler {unsigned emits=0,simulates=0;void BeginPass(const char* n){if(std::strstr(n,"Emit"))++emits;else ++simulates;} void EndPass(){}};
namespace globals {inline State storage;inline State* state=&storage;inline Menu menuStorage;inline Menu* menu=&menuStorage;inline Profiler profilerStorage;inline Profiler* profiler=&profilerStorage;namespace d3d{inline ID3D11Device* device=nullptr;inline ID3D11DeviceContext* context=nullptr;} namespace game{inline UI uiStorage;inline UI* ui=&uiStorage;inline float dt=0.25f;inline float* deltaTime=&dt;struct Renderer{bool main=true;struct Texture{void GetDesc(D3D11_TEXTURE2D_DESC* d){*d={};d->Width=d->Height=1024;}}texture;struct Target{void* RTV=nullptr;Texture* texture=nullptr;};struct Runtime{Target renderTargets[1];}runtime;Runtime& GetRuntimeData(){runtime.renderTargets[0]={main?this:nullptr,main?&texture:nullptr};return runtime;}}rendererStorage;inline Renderer* renderer=&rendererStorage;}}
namespace RE {enum RENDER_TARGET {MainTarget=0};enum RENDER_TARGETS {kMAIN=0};struct NiPoint3{float x=0,y=0,z=0;};struct Node {struct {NiPoint3 translate;}world;struct Name{const char* c_str()const{return "node";}}name;struct RTTI{const char* GetName()const{return "node";}};const RTTI* GetRTTI()const{static RTTI v;return &v;}};struct Main{inline static bool camera=true;static void* WorldRootCamera(){return camera?&camera:nullptr;}};}
struct Buffer {Ptr<ID3D11Buffer> resource;Ptr<ID3D11ShaderResourceView> srv;Ptr<ID3D11UnorderedAccessView> uav;};
// These helpers are reachable only with Ribbon active; record even caught mistakes.
namespace RibbonProduction {
    inline ID3D11Resource* Resource(const std::unique_ptr<Buffer>&){RejectRibbon();}
    inline void Unbind(ID3D11DeviceContext*){RejectRibbon();}
}
struct ConstantBuffer {ConstantBuffer()=default;ConstantBuffer(D3D11_BUFFER_DESC,const char*);Ptr<ID3D11Buffer> resource;bool fail=false;unsigned uploads=0,failAt=0;ID3D11Buffer* CB(){return resource.get();}template<class T>void Update(const T& value){if(fail||(failAt&&uploads+1==failAt))throw std::runtime_error("injected upload failure");++uploads;globals::d3d::context->UpdateSubresource(resource.get(),0,nullptr,&value,0,0);}};
#include "legacy_transmittance_host_support.h"
inline ConstantBuffer::ConstantBuffer(D3D11_BUFFER_DESC,const char*){LegacyTransmittanceHost::RejectNative();}
template<class T> D3D11_BUFFER_DESC ConstantBufferDesc(){LegacyTransmittanceHost::RejectNative();}
namespace Util {inline bool failCompute=false;inline unsigned compileCalls=0;ID3D11DeviceChild* CompileShader(const wchar_t* path,int,const char*) {++compileCalls;if(failCompute)return nullptr;const wchar_t* file=std::wcsstr(path,L"Simulate")?L"SimulateCS.hlsl":L"EmitCS.hlsl";Ptr<ID3DBlob> blob,errors;auto hr=D3DCompileFromFile(file,nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,"main","cs_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&blob,&errors);if(errors)std::cerr<<(const char*)errors->GetBufferPointer();HR(hr);ID3D11ComputeShader* shader=nullptr;HR(globals::d3d::device->CreateComputeShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&shader));return shader;}}
struct GPUParticles : LegacyTransmittanceHost::NativeBoundary {
    static constexpr uint32_t kThreadGroupSize = 64;
#include "particle_frame_types.h"
    enum class RenderMode { Billboard, Volume, CrossBillboard, Ribbon, Mesh };
    enum class BlendMode { Additive, Premultiplied, Alpha, Opaque };
    struct EmitterDefinition : LegacyTransmittanceHost::EmitterBoundary {
        RenderMode renderMode=RenderMode::Billboard;
        BlendMode blendMode=BlendMode::Additive;
        GPUParticlesRibbon::Config ribbon;
        uint32_t ribbonDense=UINT32_MAX;
        uint32_t maxParticles=8,quota=8,slotBase=0,pendingManualBursts=0,burstCount=1,lastSpawnCount=0,maxSpawnPerFrame=8;
        int burstCycles=0,burstsFired=0;float burstTimer=0,burstInterval=1,spawnRate=0,spawnRateDistance=0,emissionAccumulator=0;
        bool emitterInitialized=false;float3 previousWorldPosition{},origin{10,20,30};
        const char* name="fixture";const char* fileName="fixture.ini";bool attachRotateDirection=false;int attachSource=0;RE::Node* attachNode=nullptr;
        struct {std::shared_ptr<Buffer> pointCloud;}shape;
    };
    bool loaded=true,particlePoolRebuildPending=false,updateShaderCompilationAttempted=false,sourcesWerePaused=false,diagnosticsPanelVisible=false;
    bool failCreate=false,failCompile=false;unsigned rebuilds=0,groups=0,drawVisits=0,loads=0;
    struct {bool Enabled=true;}settings;
    GPUParticlesFrame::Lifecycle frameLifecycle;PerFrameData updateTiming{};uint32_t updatedSlotCount=0,frameIndex=0,bufferCapacity=8,bufferEmitterCount=1,poolLimit=8;
    std::vector<EmitterDefinition> emitters{EmitterDefinition{}};
#include "legacy_regression_mesh_members.h"
    std::unique_ptr<Buffer>particleBuffer,deadListBuffer,deadCountBuffer;
    std::unique_ptr<ConstantBuffer>emitterCB,perFrameCB;
    Ptr<ID3D11ComputeShader>simulateCS,emitCS;
    // Optional subsystem boundary only: these tests keep every emitter Billboard.
    // Shared Cross metadata is real; Cross GPU production is tested independently.
    bool crossAvailable=false;
    std::unique_ptr<Buffer> crossStateBuffer;
    std::unique_ptr<ConstantBuffer> crossEmitterCB;
    std::vector<GPUParticlesCross::EmitterData> crossSnapshot;
    Ptr<ID3D11ComputeShader> crossEmitCS,crossSimulateCS;
    void ObserveNoCross()const{
        if(crossAvailable||crossStateBuffer||std::any_of(emitters.begin(),emitters.end(),[](const auto& e){return e.renderMode==RenderMode::CrossBillboard;})){
            ++unexpectedCrossCalls;throw std::runtime_error("Cross subsystem outside Billboard fixture scope");
        }
    }
    void CreateCrossShaders(){++crossShaderVisits;ObserveNoCross();}
    void BuildCrossSnapshot(){++crossSnapshotVisits;ObserveNoCross();}
#ifndef TRANSMITTANCE_PRODUCTION_PROBE
    bool CrossReady()const{++unexpectedCrossCalls;throw std::runtime_error("Billboard must not query Cross readiness");}
#else
    // Real cache clearing queries optional readiness unconditionally; no Cross is owned.
    bool CrossReady()const{ObserveNoCross();return false;}
#endif
    uint64_t crossSnapshotGeneration=0;
    bool crossSnapshotValid=false,crossShaderCompilationAttempted=false;
    Ptr<ID3D11VertexShader> crossRenderVS,crossRenderVSSorted;
    // Empty optional state only; no Ribbon allocation, emission, history or publication
    // is emulated. Dedicated ribbon_producer_runtime exercises the real subsystem.
    struct RibbonFlow {GPUParticlesRibbon::EmitterData data;};
    struct {
        bool available=false;
        std::vector<RibbonFlow> flows;
        std::unique_ptr<Buffer> slots,streams,receipts,endpoints,segments,counters;
        Ptr<ID3D11ComputeShader> emit;
    } ribbonRuntime;
    // Only these flags are touched by the extracted Draw prefix. No owning
    // consumer members or consumer methods are extracted/emulated here.
    struct {bool ready=false,pointReady=false;} ribbonConsumer;
    void ObserveNoRibbon()const{
        if(ribbonConsumer.ready||ribbonConsumer.pointReady||ribbonRuntime.available||!ribbonRuntime.flows.empty()||ribbonRuntime.slots||ribbonRuntime.streams||
            ribbonRuntime.receipts||ribbonRuntime.endpoints||ribbonRuntime.segments||ribbonRuntime.counters||ribbonRuntime.emit||
            std::any_of(emitters.begin(),emitters.end(),[](const auto& e){return e.renderMode==RenderMode::Ribbon;}))RejectRibbon();
    }
    void PrepareRibbonResources(){++ribbonPrepareVisits;ObserveNoRibbon();}
    void PublishRibbonFrame(bool){++ribbonPublishVisits;ObserveNoRibbon();}
    void InvalidateRibbon(bool){++ribbonInvalidateVisits;ObserveNoRibbon();}
    void AdvanceRibbonSources(float,bool){RejectRibbon();}
    bool BeginRibbonBirths(EmitterDefinition&,uint64_t,uint32_t&){RejectRibbon();}
    void FinishRibbonChain(EmitterDefinition&){RejectRibbon();}
    // Production Draw may ask this after old publication fails. Billboard-only
    // fixtures have no Ribbon publication: never manufacture a fallback success.
    bool QueryRibbonFrameState(uint32_t,RibbonFrameState& result)const{
        ++ribbonQueryVisits;ObserveNoRibbon();result={};return false;
    }
    // Observe the real callsite, without inventing L4 capture/readback behavior.
#ifndef TRANSMITTANCE_PRODUCTION_PROBE
    struct {struct {void Poll(ID3D11DeviceContext* context,uint32_t frame){++capturePollVisits;Check(context&&frame==globals::state->frameCount,"capture polling receives current context/frame");}}capture;}transmittance;
#endif
    bool updatePanelVisible=false,countReadbackRequested=false;unsigned readbackVisits=0;
    GPUParticlesUtil::PostProcessDrawGate drawGate;
    RE::RENDER_TARGET lastPostProcessTarget=RE::MainTarget;bool lastPostProcessTargetReady=false;
    GPUParticlesUtil::PostProcessDrawGate::Decision lastPostProcessDecision=GPUParticlesUtil::PostProcessDrawGate::Decision::NoTarget;
    void DrawForPostProcess(RE::RENDER_TARGET);
    void DrawLifecyclePanel();
    bool renderVS=true,renderPS=true,additiveBlendState=true,linearClampSampler=true;
    struct {bool valid=false;uint32_t frame=0;}volumeVisibilityAttempt;
    void CreateShaders(){};
    uint32_t GetParticleCapacity()const{return poolLimit;}
    uint32_t quotaCapacity=0;
    void AdmitFixtureRanges(){
        quotaCapacity=GetParticleCapacity();
        uint32_t admitted=0;
        for(auto& e:emitters){e.slotBase=admitted;e.quota=std::min(e.maxParticles,quotaCapacity-admitted);admitted+=e.quota;}
    }
    uint32_t ComputeTotalSlots()const;
    void LoadEmitters(bool);
    void CreateParticleBuffer();
    void CreateUpdateShaders();
    void BuildRenderGroups(){++groups;}
    bool PrepareParticleUpdate();void AdvanceParticles(float);void SynchronizePausedSources();
    void EnsureUpdatedForFrame(GPUParticlesFrame::Phase);void EarlyPrepass();void Draw();
    std::optional<uint32_t> earlyConsumersFrame;
    std::shared_ptr<LegacyTransmittanceHost::AbsentSunShadow> meshSunShadow;
    void RetireMeshSunShadowDiagnostics() noexcept { if(meshSunShadow) std::terminate(); }
    std::atomic<bool> shaderCacheClearRequested{};
#ifndef TRANSMITTANCE_PRODUCTION_PROBE
    void ApplyShaderCacheClear(){throw std::runtime_error("Shader cache clearing is covered by the production probe");}
#endif
    unsigned physicalPrepares=0,transmittanceProduces=0;
#ifndef TRANSMITTANCE_INPUTS_PROBE
    struct {} physicalInputs;
    void PreparePhysicalInputs(){++physicalPrepares;} // The real body runs in the dedicated inputs probe.
#else
#include "inputs_members.h"
#endif
#ifndef TRANSMITTANCE_PRODUCTION_PROBE
    void ProduceTransmittance(){++transmittanceProduces;} // Actual L4 executes in its dedicated production probe.
    void InvalidateTransmittance(){}
    void DrawTransmittanceDiagnostic(void*){} // Independent consumer executed by dedicated production probe.
#endif
    bool QueryFrameState(uint32_t,bool,FrameState&)const;
    uint32_t ComputeSpawnCount(EmitterDefinition&,float,float,uint32_t)const;
    uint32_t UpdateBurst(EmitterDefinition&,float)const;
    float3 ResolveWorldOrigin(const EmitterDefinition& e)const{return e.origin;}
    RE::ObjectRefHandle NativeEmitterSource(const EmitterDefinition&)const{LegacyTransmittanceHost::RejectNative();}
    static const char* NodeSourceName(int){return "fixture";}
    EmitterData BuildEmitterData(const EmitterDefinition& e,const float3& origin,uint32_t index,uint32_t slot,uint32_t count)const{
        Check(groups>0,"production groups must precede BuildEmitterData");EmitterData data{};
        data.position=origin;data.prevPosition=e.previousWorldPosition;data.direction={1,0,0};data.lifeMin=data.lifeMax=10;
        data.speedMinMax={2,2};data.gravity={0,0,0};data.maxParticles=e.quota;data.spawnCount=count;data.slotBase=slot;data.emitterIndex=index;data.maxSpawnPerFrame=8;
        for(auto& v:data.sizeKeys)v.x=1;for(auto& v:data.colorKeys)v={1,1,1,1};return data;
    }
};
static std::unique_ptr<Buffer> MakeBuffer(const void* data,UINT stride,UINT count){
    auto value=std::make_unique<Buffer>();D3D11_BUFFER_DESC d{};d.ByteWidth=stride*count;d.StructureByteStride=stride;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=data;HR(globals::d3d::device->CreateBuffer(&d,&initial,&value->resource));
    HR(globals::d3d::device->CreateShaderResourceView(value->resource.get(),nullptr,&value->srv));HR(globals::d3d::device->CreateUnorderedAccessView(value->resource.get(),nullptr,&value->uav));return value;
}
static std::unique_ptr<ConstantBuffer> MakeCB(UINT bytes){auto value=std::make_unique<ConstantBuffer>();D3D11_BUFFER_DESC d{};d.ByteWidth=bytes;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;HR(globals::d3d::device->CreateBuffer(&d,nullptr,&value->resource));return value;}
void GPUParticles::CreateParticleBuffer(){
    frameLifecycle.Invalidate();particlePoolRebuildPending=true;if(failCreate)throw std::runtime_error("injected create failure");++rebuilds;
    AdmitFixtureRanges();bufferCapacity=ComputeTotalSlots();bufferEmitterCount=static_cast<uint32_t>(emitters.size());
    if(bufferCapacity){std::vector<ParticleData> particles(bufferCapacity);std::vector<uint32_t> free(bufferCapacity),heads(emitters.size());for(size_t e=0;e<emitters.size();++e){const auto& definition=emitters[e];heads[e]=definition.quota;for(uint32_t i=0;i<definition.quota;++i)free[definition.slotBase+i]=i;}particleBuffer=MakeBuffer(particles.data(),sizeof(ParticleData),bufferCapacity);deadListBuffer=MakeBuffer(free.data(),4,bufferCapacity);deadCountBuffer=MakeBuffer(heads.data(),4,static_cast<UINT>(heads.size()));}else{particleBuffer.reset();deadListBuffer.reset();deadCountBuffer.reset();}
    particlePoolRebuildPending=false;
}
#include "particle_frame_under_test.h"
static std::vector<GPUParticles::ParticleData> ReadParticles(GPUParticles& p){
    D3D11_BUFFER_DESC d{};p.particleBuffer->resource->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.BindFlags=0;Ptr<ID3D11Buffer> staging;HR(globals::d3d::device->CreateBuffer(&d,nullptr,&staging));globals::d3d::context->CopyResource(staging.get(),p.particleBuffer->resource.get());D3D11_MAPPED_SUBRESOURCE mapped{};HR(globals::d3d::context->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));std::vector<GPUParticles::ParticleData> result(p.bufferCapacity);std::memcpy(result.data(),mapped.pData,result.size()*sizeof(result[0]));globals::d3d::context->Unmap(staging.get(),0);return result;
}
static void Init(GPUParticles& p){p.emitterCB=MakeCB(sizeof(GPUParticles::EmitterData));p.perFrameCB=MakeCB(sizeof(GPUParticles::PerFrameData));p.CreateParticleBuffer();}
static bool Ready(GPUParticles& p,bool early=false){GPUParticles::FrameState state;return p.QueryFrameState(globals::state->frameCount,early,state);}
static void Next(){++globals::state->frameCount;}
static void PureLifecycle(){using namespace GPUParticlesFrame;Lifecycle p;p.Publish(1,true);Check(!p.IsReady(1,false),"publish without attempt rejected");Check(p.TryBegin(1,Phase::Early),"initial attempt");p.Publish(2,true);Check(!p.IsReady(2,false),"mismatched publish rejected");p.Invalidate();p.Publish(1,true);Check(p.IsReady(1,true),"prepare invalidation can publish new generation");Check(!p.TryBegin(1,Phase::Early)&&!p.TryBegin(1,Phase::LateFallback),"once attempt gate");Check(!p.IsReady(2,false),"stale frame rejected");auto generation=p.Generation();p.Invalidate();Check(p.Generation()!=generation&&!p.IsReady(1,false),"invalidation revokes publication");Check(!p.TryBegin(1,Phase::LateFallback),"invalidate keeps attempt gate");Check(p.TryBegin(2,Phase::LateFallback),"next frame recovers");p.Publish(2,false);Check(p.IsReady(2,false)&&!p.IsReady(2,true)&&!p.Advanced(),"late frozen publication is not Early");Check(!p.TryBegin(2,Phase::Early),"late cannot upgrade to Early");Check(p.TryBegin(3,Phase::Early),"new attempt");p.Fail();p.Publish(3,true);Check(!p.IsReady(3,false)&&!p.TryBegin(3,Phase::LateFallback),"failure cannot publish or retry");std::cout<<"PASS: pure lifecycle all branches\n";}
static void Production(){
    GPUParticles p;Init(p);p.emitters[0].pendingManualBursts=1;p.renderPS=false;globals::game::renderer->main=false;
    // The native shadow producer calls the same core method before the old EarlyPrepass boundary.
    p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
    Check(Ready(p,true)&&!p.earlyConsumersFrame&&p.physicalPrepares==0&&p.transmittanceProduces==0,"pre-sun core publication cannot run the post-shadow consumers");
    auto emit=globals::profiler->emits,sim=globals::profiler->simulates;
    Check(emit>0&&sim>0&&p.emitters[0].pendingManualBursts==0,"real Emit/Simulate consumes burst");
    p.EarlyPrepass();p.EarlyPrepass();p.Draw();Check(globals::profiler->emits==emit&&globals::profiler->simulates==sim,"pre-sun Early Early Late must not dispatch twice");Check(p.frameIndex==1&&p.perFrameCB->uploads==1,"unique core attempt uploads timing and advances simulation frameIndex once");
#ifndef TRANSMITTANCE_INPUTS_PROBE
    Check(p.physicalPrepares==1&&p.transmittanceProduces==1&&p.earlyConsumersFrame==globals::state->frameCount,"post-shadow boundary publishes physical and L4 exactly once");
#else
    // The derived hosts execute the real physical/L4 paths and check their publication identities separately.
    Check(p.earlyConsumersFrame==globals::state->frameCount,"post-shadow boundary recorded the current frame");
#endif
    auto values=ReadParticles(p);unsigned alive=0;for(auto& v:values)if(v.maxLife>0){++alive;Check(v.life>=.125f&&v.life<=.625f&&std::abs(v.position.x-10.5f)<.0001f,"real simulation position/life advance once");}Check(alive==1,"burst emits one live particle only");
    Next();p.EarlyPrepass();auto nextValues=ReadParticles(p);for(size_t i=0;i<values.size();++i)if(values[i].maxLife>0)Check(std::abs(nextValues[i].life-values[i].life-.25f)<.0001f&&std::abs(nextValues[i].position.x-values[i].position.x-.5f)<.0001f,"unchanged real SimulateCS integrates lifetime and position by one dt");sim=globals::profiler->simulates;
    GPUParticles::FrameState held;Check(p.QueryFrameState(globals::state->frameCount,true,held)&&held.particles&&held.slotCount==8&&held.advanced,"held readonly publication metadata");
    p.LoadEmitters(false);Check(!Ready(p)&&held.particles,"reload revokes even a held SRV");p.Draw();p.EarlyPrepass();Check(globals::profiler->simulates==sim,"same-frame reload cannot simulate again");Next();p.EarlyPrepass();Check(Ready(p,true)&&p.frameLifecycle.Generation()!=held.generation,"reload prepare publishes latest generation next frame");
    Next();p.renderPS=true;globals::game::renderer->main=true;p.Draw();Check(Ready(p)&&!Ready(p,true),"actual Draw late fallback publication rejected by Early-only");sim=globals::profiler->simulates;p.EarlyPrepass();Check(globals::profiler->simulates==sim&&!Ready(p,true),"late then Early cannot upgrade");
    Next();p.perFrameCB->fail=true;p.EarlyPrepass();p.perFrameCB->fail=false;p.Draw();Check(!Ready(p)&&globals::profiler->simulates==sim,"failed early upload not retried late");Next();p.EarlyPrepass();Check(Ready(p,true),"failed upload recovers next frame");
    auto& e=p.emitters[0];e.spawnRateDistance=1;e.pendingManualBursts=1;e.emissionAccumulator=.5f;auto burst=e.burstsFired;auto timer=e.burstTimer;
    Next();globals::game::ui->paused=true;e.origin.x=100;p.EarlyPrepass();Check(Ready(p)&&!p.frameLifecycle.Advanced()&&e.pendingManualBursts==1&&e.emissionAccumulator==.5f&&e.burstsFired==burst&&e.burstTimer==timer,"paused publication does not consume rates/bursts");
    Next();e.origin.x=200;p.EarlyPrepass();Next();e.origin.x=300;globals::game::ui->paused=false;p.EarlyPrepass();Check(e.lastSpawnCount==1&&e.emissionAccumulator==.5f,"paused source movement must not charge distance on resume");Next();e.origin.x=302;p.EarlyPrepass();Check(e.lastSpawnCount==2,"post-resume distance emission remains enabled");
    Next();globals::state->menu=true;p.EarlyPrepass();Check(!Ready(p),"main/loading menu cannot publish");globals::state->menu=false;p.Draw();Check(!Ready(p),"menu failed attempt remains closed");Next();RE::Main::camera=false;p.EarlyPrepass();Check(!Ready(p),"world camera absent cannot publish");RE::Main::camera=true;Next();p.settings.Enabled=false;p.EarlyPrepass();Check(!Ready(p),"disabled cannot publish");p.settings.Enabled=true;Next();p.EarlyPrepass();Check(Ready(p),"enabled next frame recovers");
    Next();p.poolLimit=4;p.EarlyPrepass();Check(Ready(p)&&p.bufferCapacity==4,"resize prepares and publishes current generation");Next();p.LoadEmitters(false);p.failCreate=true;p.EarlyPrepass();Check(!Ready(p),"failed pool creation fail-closed");p.failCreate=false;p.Draw();Check(!Ready(p),"pool failure cannot retry same frame");Next();p.EarlyPrepass();Check(Ready(p),"pool creation retry next frame");
    Next();p.frameLifecycle.Invalidate();p.emitCS=nullptr;p.simulateCS=nullptr;p.updateShaderCompilationAttempted=true;p.EarlyPrepass();Check(!Ready(p),"failed compute generation stays unavailable");Next();p.updateShaderCompilationAttempted=false;p.EarlyPrepass();Check(Ready(p),"shader invalidation permits retry");
    Next();p.emitters.clear();p.particlePoolRebuildPending=true;p.EarlyPrepass();Check(!Ready(p),"empty pool cannot publish");
    GPUParticles shaderFailure;Init(shaderFailure);Util::failCompute=true;auto compileCalls=Util::compileCalls;Next();shaderFailure.EarlyPrepass();Check(!Ready(shaderFailure)&&Util::compileCalls==compileCalls+2,"actual Early Ensure Prepare compile failure latches two compute stages");Next();shaderFailure.EarlyPrepass();shaderFailure.DrawForPostProcess(RE::MainTarget);Check(!Ready(shaderFailure)&&Util::compileCalls==compileCalls+2,"actual failed compute generation does not recompile on next Early or Late");Util::failCompute=false;
    std::cout<<"PASS: extracted production Early/Ensure/Prepare/Advance/Query/Draw; WARP Emit+Simulate once, reload, failure, pause movement, empty/disabled/resize; real compute failure latches across Early/Late frames (real clear/recovery chain in shader_retry_probe); camera matrices/viewport never supplied\n";
}
static void PresentPanel(){
    GPUParticles p;Init(p);p.EarlyPrepass();auto frame=p.frameLifecycle.Frame();auto generation=p.frameLifecycle.PublishedGeneration();Next();
    p.DrawLifecyclePanel();Check(!Ready(p)&&ImGui::last.find("Last CPU update:")!=std::string::npos&&ImGui::last.find("age=1;")!=std::string::npos&&ImGui::last.find("source=Early; Advanced")!=std::string::npos,"Present frame++ displays previous Early Advanced at age one while strict current-frame query rejects");
    p.LoadEmitters(false);p.DrawLifecyclePanel();Check(!Ready(p)&&ImGui::last.find("Invalidated")!=std::string::npos&&p.frameLifecycle.Frame()==frame&&p.frameLifecycle.PublishedGeneration()==generation&&p.frameLifecycle.Generation()!=generation,"reload UI invalidates last submission without erasing its published frame/generation");
    Next();globals::game::ui->paused=true;p.EarlyPrepass();Next();p.DrawLifecyclePanel();Check(!Ready(p)&&ImGui::last.find("age=1;")!=std::string::npos&&ImGui::last.find("Frozen")!=std::string::npos,"Present frame++ displays last Frozen independently of current readiness");globals::game::ui->paused=false;
    std::cout<<"PASS: extracted real lifecycle UI after Present frame increment, last frame/age/generation/source/Advanced/Frozen/Invalidated; strict consumer query unchanged\n";
}
static void OuterEntryAndPulse(){
    GPUParticles p;Init(p);p.emitters[0].pendingManualBursts=1;globals::menu->IsEnabled=true;p.diagnosticsPanelVisible=true;p.countReadbackRequested=true;globals::game::renderer->main=false;
    auto logs=logger::diagnosticLogs;p.DrawForPostProcess(RE::MainTarget);
    Check(Ready(p)&&!Ready(p,true)&&p.updatePanelVisible&&!p.diagnosticsPanelVisible&&p.drawVisits==0&&p.readbackVisits==0,"real outer entry updates Late without MAIN or viewport and snapshots panel once");
    Check(logger::diagnosticLogs==logs+1,"visible snapshot permits existing throttled emitter diagnostics");auto sim=globals::profiler->simulates;p.DrawForPostProcess(RE::MainTarget);Check(globals::profiler->simulates==sim,"repeated outer entry without display cannot repeat simulation");
    globals::game::renderer->main=true;p.DrawForPostProcess(RE::MainTarget);Check(Ready(p)&&p.drawVisits==0&&globals::profiler->simulates==sim,"MAIN recovery without viewport retains same late state");
    Next();p.frameIndex=30;p.DrawForPostProcess(RE::MainTarget);Check(!p.updatePanelVisible&&!p.diagnosticsPanelVisible&&logger::diagnosticLogs==logs+1&&p.readbackVisits==0,"no Draw expires panel snapshot even on next diagnostic cadence");
    Next();globals::menu->IsEnabled=false;p.diagnosticsPanelVisible=true;p.DrawForPostProcess(RE::MainTarget);Check(!p.updatePanelVisible&&p.readbackVisits==0,"closed menu cannot arm stale panel diagnostics");
    Next();auto* renderer=globals::game::renderer;globals::game::renderer=nullptr;p.DrawForPostProcess(RE::MainTarget);Check(Ready(p)&&!Ready(p,true),"real outer entry updates without renderer");sim=globals::profiler->simulates;globals::game::renderer=renderer;p.drawGate.CaptureViewport({0,0,512,512,0,1},globals::state->frameCount);p.DrawForPostProcess(RE::MainTarget);Check(p.drawVisits==1&&globals::profiler->simulates==sim&&p.readbackVisits==0,"same-frame renderer and viewport recovery consumes without repeat update");
    Next();p.frameIndex=60;globals::menu->IsEnabled=true;p.diagnosticsPanelVisible=true;p.countReadbackRequested=true;p.EarlyPrepass();Check(p.updatePanelVisible&&!p.diagnosticsPanelVisible,"Early owns one pulse snapshot");p.drawGate.CaptureViewport({0,0,512,512,0,1},globals::state->frameCount);p.DrawForPostProcess(RE::MainTarget);Check(p.readbackVisits==1&&!p.countReadbackRequested,"late diagnostic count request uses Early snapshot rather than consuming pulse twice");p.DrawForPostProcess(RE::MainTarget);Check(p.readbackVisits==1,"same-frame outer repeat cannot consume diagnostic request twice");
    globals::menu->IsEnabled=false;std::cout<<"PASS: full production DrawForPostProcess before renderer/MAIN/viewport gates, repeated entry/recovery, shared panel snapshot expiry/no extra readback/1-in-30 cadence\n";
}
static void Bindings(){
    GPUParticles p;p.emitters.push_back({});p.poolLimit=16;Init(p);p.CreateUpdateShaders();auto* c=globals::d3d::context;
    const char* dynamic="interface IValue { float Get(); }; class Value : IValue { float amount; float Get() { return amount; } }; Value value; IValue chosen = value; RWStructuredBuffer<float> result : register(u7); [numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID) { result[id.x] = chosen.Get(); }";
    Ptr<ID3DBlob> code,errors;auto hr=D3DCompile(dynamic,std::strlen(dynamic),nullptr,nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_SKIP_OPTIMIZATION,0,&code,&errors);if(errors)std::cerr<<(char*)errors->GetBufferPointer();HR(hr);
    Ptr<ID3D11ClassLinkage> linkage;HR(globals::d3d::device->CreateClassLinkage(&linkage));Ptr<ID3D11ComputeShader> shader;HR(globals::d3d::device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),linkage.get(),&shader));Ptr<ID3D11ClassInstance> instance;HR(linkage->GetClassInstance("value",0,&instance));ID3D11ClassInstance* rawInstance=instance.get();c->CSSetShader(shader.get(),&rawInstance,1);
    { Ptr<ID3D11ComputeShader> before;ID3D11ClassInstance* classes[256]{};UINT count=256;c->CSGetShader(&before,classes,&count);std::cerr<<"CS before guard: shader="<<before.get()<<" count="<<count<<'\n';for(UINT i=0;i<count;++i)classes[i]->Release();Check(before.get()==shader.get()&&count==1,"WARP accepts nondefault CS class instance before guard");}
    auto cb0=MakeCB(16),cb1=MakeCB(16);ID3D11Buffer* cb[]{cb0->CB(),cb1->CB()};c->CSSetConstantBuffers(0,2,cb);
    std::array<uint32_t,16> zero{};std::array<std::unique_ptr<Buffer>,3> prior;
    ID3D11UnorderedAccessView* priorUavs[3]{};const UINT initialCounts[]{3,5,7};
    for(UINT i=0;i<3;++i){prior[i]=MakeBuffer(zero.data(),4,16);D3D11_UNORDERED_ACCESS_VIEW_DESC d{};d.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;d.Buffer.NumElements=16;d.Buffer.Flags=i==1?D3D11_BUFFER_UAV_FLAG_COUNTER:D3D11_BUFFER_UAV_FLAG_APPEND;prior[i]->uav=nullptr;HR(globals::d3d::device->CreateUnorderedAccessView(prior[i]->resource.get(),&d,&prior[i]->uav));priorUavs[i]=prior[i]->uav.get();}
    c->CSSetUnorderedAccessViews(0,3,priorUavs,initialCounts);
    D3D11_BUFFER_DESC counterDesc{};counterDesc.ByteWidth=16;Ptr<ID3D11Buffer>counterCopy;HR(globals::d3d::device->CreateBuffer(&counterDesc,nullptr,&counterCopy));counterDesc.Usage=D3D11_USAGE_STAGING;counterDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Ptr<ID3D11Buffer>counterRead;HR(globals::d3d::device->CreateBuffer(&counterDesc,nullptr,&counterRead));
    ID3D11ShaderResourceView* input=p.deadListBuffer->srv.get();c->CSSetShaderResources(0,1,&input);
    ID3D11ShaderResourceView* alias=p.particleBuffer->srv.get();c->VSSetShaderResources(127,1,&alias);c->HSSetShaderResources(90,1,&alias);c->DSSetShaderResources(91,1,&alias);c->GSSetShaderResources(92,1,&alias);c->PSSetShaderResources(100,1,&alias);c->CSSetShaderResources(99,1,&alias);
    auto checkRestored=[&](){
        Ptr<ID3D11ComputeShader> restored;ID3D11ClassInstance* classes[D3D11_SHADER_MAX_INTERFACES]{};UINT count=D3D11_SHADER_MAX_INTERFACES;c->CSGetShader(&restored,classes,&count);if(restored.get()!=shader.get()||count!=1||classes[0]!=instance.get())std::cerr<<"CS state: shader="<<restored.get()<<" expected="<<shader.get()<<" count="<<count<<" instance="<<classes[0]<<" expected="<<instance.get()<<'\n';Check(restored.get()==shader.get()&&count==1&&classes[0]==instance.get(),"nondefault CS and class instance restored");for(UINT i=0;i<count;++i)classes[i]->Release();
        ID3D11Buffer* gotCB[2]{};c->CSGetConstantBuffers(0,2,gotCB);Check(gotCB[0]==cb[0]&&gotCB[1]==cb[1],"update b0/b1 restored");for(auto* v:gotCB)if(v)v->Release();
        Ptr<ID3D11ShaderResourceView> got;c->CSGetShaderResources(0,1,&got);Check(got.get()==input,"CS t0 alias restored");
        for(UINT i=0;i<3;++i){Ptr<ID3D11UnorderedAccessView>gotUav;c->CSGetUnorderedAccessViews(i,1,&gotUav);Check(gotUav.get()==priorUavs[i],"all three previous UAV views restored");c->CopyStructureCount(counterCopy.get(),i*4,gotUav.get());}
        c->CopyResource(counterRead.get(),counterCopy.get());D3D11_MAPPED_SUBRESOURCE mapped{};HR(c->Map(counterRead.get(),0,D3D11_MAP_READ,0,&mapped));std::array<UINT,3>counts{};std::memcpy(counts.data(),mapped.pData,sizeof(counts));c->Unmap(counterRead.get(),0);for(UINT i=0;i<3;++i)Check(counts[i]==initialCounts[i],"all three nonzero APPEND/COUNTER hidden counts preserved");
        auto checkAlias=[&](auto getter,UINT slot){Ptr<ID3D11ShaderResourceView> view;(c->*getter)(slot,1,&view);Check(view.get()==alias,"cross-stage SRV auto-unbind restored");};checkAlias(&ID3D11DeviceContext::VSGetShaderResources,127);checkAlias(&ID3D11DeviceContext::HSGetShaderResources,90);checkAlias(&ID3D11DeviceContext::DSGetShaderResources,91);checkAlias(&ID3D11DeviceContext::GSGetShaderResources,92);checkAlias(&ID3D11DeviceContext::PSGetShaderResources,100);checkAlias(&ID3D11DeviceContext::CSGetShaderResources,99);
    };
    for(bool fail:{false,true}){
        try{GPUParticlesFrame::UpdateBindings guard(c,{p.particleBuffer->resource.get(),p.deadListBuffer->resource.get(),p.deadCountBuffer->resource.get()});ID3D11UnorderedAccessView* out[]{p.particleBuffer->uav.get(),p.deadListBuffer->uav.get(),p.deadCountBuffer->uav.get()};c->CSSetUnorderedAccessViews(0,3,out,nullptr);c->CSSetShader(p.emitCS.get(),nullptr,0);ID3D11Buffer* nullCB[2]{};c->CSSetConstantBuffers(0,2,nullCB);if(fail)throw std::runtime_error("injected");}catch(const std::runtime_error&){}
        checkRestored();
    }
    // Fail inside the actual production Advance loop, after emitter zero has submitted both dispatches.
    Next();p.emitters[0].pendingManualBursts=1;p.emitters[1].pendingManualBursts=1;p.emitterCB->failAt=p.emitterCB->uploads+2;
    auto emitted=globals::profiler->emits,simulated=globals::profiler->simulates;p.EarlyPrepass();
    Check(!Ready(p)&&globals::profiler->emits==emitted+1&&globals::profiler->simulates==simulated+1,"second emitter upload failure follows first real Emit/Simulate and withdraws publication");checkRestored();
    auto values=ReadParticles(p);unsigned firstAlive=0,secondAlive=0;for(size_t i=0;i<values.size();++i)if(values[i].maxLife>0){if(i<8){++firstAlive;Check(std::abs(values[i].position.x-10.5f)<.0001f,"partial submission really integrated first emitter");}else ++secondAlive;}Check(firstAlive==1&&secondAlive==0,"failed second upload cannot fake successful whole-frame update");
    p.emitterCB->failAt=0;p.Draw();p.EarlyPrepass();Check(!Ready(p)&&globals::profiler->simulates==simulated+1&&globals::profiler->emits==emitted+1,"partial failure same-frame late/early cannot repeat GPU work");checkRestored();
    Next();p.EarlyPrepass();Check(Ready(p,true)&&globals::profiler->simulates==simulated+3,"partial failure next frame resumes both emitters exactly once");checkRestored();
    c->ClearState();std::cout<<"PASS: WARP non-default CS/class instance, b0/b1, t0, all u0..2 views + APPEND/COUNTER counts 3/5/7, six-stage high-slot aliases; normal/manual throw and real second-emitter failure; partial dispatch fail-closed/once/next-frame recovery\n";
}
int main(){try{PureLifecycle();Ptr<ID3D11Device> device;Ptr<ID3D11DeviceContext> context;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));globals::d3d::device=device.get();globals::d3d::context=context.get();Production();context->ClearState();PresentPanel();context->ClearState();OuterEntryAndPulse();context->ClearState();Bindings();Check(unexpectedCrossCalls==0&&crossShaderVisits>0&&crossSnapshotVisits>0&&capturePollVisits>0,"Billboard production reaches optional boundaries without entering Cross-only functions");std::cout<<"ASSERTIONS="<<assertions<<"; UNEXPECTED_CROSS_CALLS="<<unexpectedCrossCalls<<"; CROSS_SHADER_VISITS="<<crossShaderVisits<<"; CROSS_SNAPSHOT_VISITS="<<crossSnapshotVisits<<"; CAPTURE_POLL_VISITS="<<capturePollVisits<<'\n';Check(unexpectedRibbonCalls==0&&ribbonPrepareVisits>0&&ribbonPublishVisits>0&&ribbonInvalidateVisits>0&&ribbonQueryVisits>0,"Billboard retains optional Ribbon gates without entering Ribbon-only operations");std::cout<<"FINAL_ASSERTIONS="<<assertions<<"; UNEXPECTED_RIBBON_CALLS="<<unexpectedRibbonCalls<<"; RIBBON_PREPARE_VISITS="<<ribbonPrepareVisits<<"; RIBBON_PUBLISH_VISITS="<<ribbonPublishVisits<<"; RIBBON_INVALIDATE_VISITS="<<ribbonInvalidateVisits<<"; RIBBON_QUERY_VISITS="<<ribbonQueryVisits<<'\n';Check(LegacyRegressionMesh::forbiddenOperations==0&&LegacyRegressionMesh::resourceVisits>0&&LegacyRegressionMesh::frameVisits>0&&LegacyRegressionMesh::assetVisits>0&&LegacyRegressionMesh::readinessVisits==0,"Billboard lifecycle keeps Mesh absent and never queries/executes Mesh production");Check(LegacyRegressionMesh::motionVisits==0&&LegacyRegressionMesh::surfaceVisits==0,"Billboard lifecycle never enters native Mesh motion/surface operations");std::cout<<"LEGACY_MESH_BOUNDARY=PASS (inert fake only; not Mesh coverage)\n";std::cout<<"PARTICLE_FRAME_LIFECYCLE=PASS\n";return 0;}catch(const std::exception& e){std::cout<<"FAIL: "<<e.what()<<'\n';return 1;}}
