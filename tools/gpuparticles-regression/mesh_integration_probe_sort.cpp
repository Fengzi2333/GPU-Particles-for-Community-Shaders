// Actual BuildRenderGroups/SortRenderGroup (and, after the fix, packet preparation) are extracted verbatim by the runner.
#define main mesh_render_unused_entry
#include "mesh_render_probe.cpp"
#undef main
#include <memory>
#include <optional>
#include <algorithm>
#include <cctype>
#include <set>
#include <string_view>
#include <winrt/base.h>
#include <cstdlib>
static thread_local bool failNextAllocation=false;
static thread_local size_t allocationCalls=0,allocationFailureCall=0;
void* operator new(size_t bytes){++allocationCalls;if(failNextAllocation){failNextAllocation=false;allocationFailureCall=allocationCalls;throw std::bad_alloc();}if(auto* memory=std::malloc(bytes?bytes:1))return memory;throw std::bad_alloc();}
void operator delete(void* pointer)noexcept{std::free(pointer);}
void operator delete(void* pointer,size_t)noexcept{std::free(pointer);}
namespace eastl {template<class T>using unique_ptr=std::unique_ptr<T>;using std::make_unique;}
namespace globals {namespace d3d {inline ID3D11Device* device{};inline ID3D11DeviceContext* context{};}struct State{uint32_t frameCount=7;};inline State stateStorage;inline State* state=&stateStorage;}
namespace DX {inline void ThrowIfFailed(HRESULT result){hr(result);}}
// Only diagnostic/resource names are shimmed; all buffers, CB updates, shaders and dispatches below are real WARP.
namespace Util {inline void SetResourceName(ID3D11DeviceChild*,const char*,...) {}}
namespace logger {template<class... T>void warn(const char*,T&&...){} }
#include "../../CommunityShaders/src/Buffer.h"
#include "../../CommunityShaders/src/Features/GPUParticlesRibbonBindings.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshIntegrationSort.h"
struct Vec3 {float x{},y{},z{};};
struct EmitterPacket {
 F prefix[12]{};float speed[2]{};uint32_t maxParticles{},texture{};F previous{};U slots{};F shape[3]{};U groupParams{};
};static_assert(sizeof(EmitterPacket)==304&&offsetof(EmitterPacket,groupParams)==288);
struct SortPacket {uint32_t base{},entries{};std::unique_ptr<ConstantBuffer> emitter,output;};
struct ProbeFlow {struct{U ranges{},render{};}data;};
struct ProbeMesh {void (*beforeSortUpload)(uint32_t)=nullptr;bool groupAdmission=false,committed=true,sortPacketsReady=false;uint32_t sortPacketsFrame=UINT32_MAX,sortPacketsAttempt=UINT32_MAX,groupsAttempt=UINT32_MAX;std::vector<U> drawRows;std::vector<SortPacket> sortPackets;uint64_t sortOverlapBytes=0;winrt::com_ptr<ID3D11Query> sortRetirement;winrt::com_ptr<ID3D11DeviceContext> resourceContext;bool sortRetirementSubmitted=false;};
struct GPUParticles {
 #include "extracted-sort-modes.h"
 struct EmitterDefinition {
  RenderMode renderMode=RenderMode::Billboard;BlendMode blendMode=BlendMode::Alpha;DepthTest depthTest=DepthTest::Inherit;
  uint32_t quota=0,slotBase=0,groupEntryBase=0,ribbonDense=0;bool volume=false;
  struct{uint32_t planeCount=1;}cross;struct{uint32_t subdivisions=2;}ribbon;Vec3 previousWorldPosition;
  std::string name="sort-fixture",fileName="sort-fixture.ini";
 };
 struct RenderGroup {bool occlude=false;std::vector<uint32_t> emitters;uint32_t totalEntries=0,planeBudget=1;uint64_t effectivePlanes=0,meshTriangles=0;bool hasCross=false,hasRibbon=false,hasMesh=false;};
 using EmitterData=EmitterPacket;using RibbonSortOutput=U;
 struct{bool DepthSort=true,DepthOcclusion=true;}settings;
 struct{std::vector<ProbeFlow> flows;std::unique_ptr<Buffer> endpoints,segments;}ribbonRuntime;
 struct{bool ready=true;std::vector<std::unique_ptr<ConstantBuffer>> emitters,configurations,outputs;winrt::com_ptr<ID3D11ComputeShader> sort;}ribbonConsumer;
 std::shared_ptr<ProbeMesh> meshRuntime=std::make_shared<ProbeMesh>();
 std::vector<EmitterDefinition> emitters;std::vector<RenderGroup> renderGroups;
 winrt::com_ptr<ID3D11ComputeShader> sortBuildCS,sortHistogramCS,sortScanCS,sortScatterCS;
 bool renderPS=true,premultipliedBlendState=true;
 std::unique_ptr<Buffer> sortSlotBuffer,sortKeyBuffer,sortSortedSlotBuffer,sortBinBuffer,sortRankBuffer,particleBuffer;
 std::unique_ptr<ConstantBuffer> emitterCB,perFrameCB;static constexpr uint32_t kSortThreadGroupSize=256,kSortBinCount=32768;uint32_t sortCapacity=5;
 bool MeshReady(uint32_t)const{return true;}bool CrossReady()const{return true;}bool EmitterOccluded(const EmitterDefinition&)const;
 EmitterData BuildEmitterData(const EmitterDefinition& e,Vec3,uint32_t index,uint32_t base,uint32_t)const{EmitterData p;p.maxParticles=e.quota;p.slots={base,0,0,index};p.groupParams={e.groupEntryBase,0,0,0};return p;}
 void BuildRenderGroups();void SortRenderGroup(const RenderGroup&);void CreateSortResources();bool PrepareMeshGroups();
 bool PrepareMeshSortPackets();ID3D11Buffer* MeshSortEmitterCB(uint32_t)const;ID3D11Buffer* MeshSortRibbonOutputCB(uint32_t)const;
};
#include "extracted-sort.h"
namespace {
using BlendMode=GPUParticles::BlendMode;using RenderMode=GPUParticles::RenderMode;using DepthTest=GPUParticles::DepthTest;
struct FixtureIni {const char* blend;const char* geometry;};
std::string GetIniString(const FixtureIni& ini,const char*,const char* key,const char*){return std::string_view(key)=="BlendMode"?ini.blend:ini.geometry;}
bool EqualsIgnoreCase(std::string_view a,std::string_view b){return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](unsigned char x,unsigned char y){return std::tolower(x)==std::tolower(y);});}
template<class... T>void WarnUnimplementedValue(T&&...){throw std::runtime_error("Unexpected fallback for the existing INI spelling");}
bool parse(const FixtureIni& ini,GPUParticles::EmitterDefinition& parsed){
#include "extracted-sort-ini.inl"
 return true;
}
}
static std::unique_ptr<Buffer> makeBuffer(unsigned count,unsigned stride,const void* data=nullptr){D3D11_BUFFER_DESC desc{};desc.ByteWidth=count*stride;desc.StructureByteStride=stride;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=data;auto b=std::make_unique<Buffer>(desc,data?&initial:nullptr,"integration sort");D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;s.Buffer.NumElements=count;b->CreateSRV(s);D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;u.Buffer.NumElements=count;b->CreateUAV(u);return b;}
template<class T>static std::unique_ptr<ConstantBuffer> cb(const T& value){auto desc=ConstantBufferDesc<T>();desc.ByteWidth=sizeof(T);auto c=std::make_unique<ConstantBuffer>(desc,"integration CB");c->Update(value);return c;}
template<class T>static T read(ID3D11Buffer* source){D3D11_BUFFER_DESC desc{};source->GetDesc(&desc);desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;desc.BindFlags=desc.MiscFlags=desc.StructureByteStride=0;winrt::com_ptr<ID3D11Buffer> staging;hr(globals::d3d::device->CreateBuffer(&desc,nullptr,staging.put()));globals::d3d::context->CopyResource(staging.get(),source);D3D11_MAPPED_SUBRESOURCE mapped{};hr(globals::d3d::context->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));T result{};std::memcpy(&result,mapped.pData,sizeof(result));globals::d3d::context->Unmap(staging.get(),0);return result;}
static void check(bool value,const char* name){++assertions;if(!value)throw std::runtime_error(name);}
int main(int argc,char**argv)try{
 if(argc!=2)throw std::runtime_error("new evidence directory required");const std::string directory=argv[1];D3D gpu;globals::d3d::device=gpu.d.Get();globals::d3d::context=gpu.c.Get();GPUParticles p;
 auto shader=[&](const char* name,winrt::com_ptr<ID3D11ComputeShader>& output){auto bytes=load(directory+"/"+name+".bin");hr(gpu.d->CreateComputeShader(bytes.data(),bytes.size(),nullptr,output.put()));};
 shader("SortBuildCS",p.sortBuildCS);shader("SortHistogramCS",p.sortHistogramCS);shader("SortScanCS",p.sortScanCS);shader("SortScatterCS",p.sortScatterCS);shader("RibbonSortBuildCS",p.ribbonConsumer.sort);
 const FixtureIni definitions[]={{"Alpha","Mesh"},{"Premultiplied","Ribbon"},{"Alpha","Billboard"},{"Premult","CrossBillboard"},
  {"Premult","Billboard"},{"Opaque","Mesh"},{"Additive","Billboard"}};
 p.emitters.resize(std::size(definitions));
 for (size_t i=0;i<std::size(definitions);++i) {
  auto& e=p.emitters[i];check(parse(definitions[i],e),"verbatim production BlendMode/RenderMode parse");
  check(e.blendMode==(i==5?BlendMode::Opaque:i==6?BlendMode::Additive:BlendMode::Alpha),"actual alias semantic identity");
  e.quota=1;
 }
 p.emitters[0].quota=1;p.emitters[0].slotBase=1;p.emitters[0].depthTest=DepthTest::On;
 p.emitters[1].quota=0;p.emitters[2].slotBase=0;p.emitters[2].depthTest=DepthTest::On;
 p.emitters[3].slotBase=2;p.emitters[3].cross.planeCount=3;
 p.emitters[4].slotBase=3;p.emitters[4].depthTest=DepthTest::Off;
 p.meshRuntime->drawRows.resize(p.emitters.size());p.meshRuntime->drawRows[0]={0,1,0,1};p.ribbonRuntime.flows.resize(1);p.ribbonRuntime.flows[0].data.ranges.y=1;p.ribbonRuntime.flows[0].data.render={0,0,2,1};
 const std::vector<uint32_t> nativeOn{1,2,3},mixedOn{0,1,2,3},off{4};
 const auto checkGroups=[&](const std::vector<uint32_t>& on,uint32_t entries,const char* message){
  check(p.renderGroups.size()==2&&p.renderGroups[0].occlude&&!p.renderGroups[1].occlude&&
       p.renderGroups[0].emitters==on&&p.renderGroups[0].totalEntries==entries&&
       p.renderGroups[1].emitters==off&&p.renderGroups[1].totalEntries==1,message);
 };
 p.BuildRenderGroups();checkGroups(nativeOn,4,"production native group plan (On/Inherit merge, Off separate; Opaque/Additive omitted)");
 p.ribbonConsumer.emitters.resize(p.emitters.size());
 for(uint32_t index=0;index<p.emitters.size();++index){auto data=p.BuildEmitterData(p.emitters[index],{},index,p.emitters[index].slotBase,0);if(index==1)data.maxParticles=2;p.ribbonConsumer.emitters[index]=cb(data);}
 p.ribbonConsumer.outputs.push_back(cb(U{p.emitters[1].groupEntryBase,0,2,0}));
 const auto nativeRibbon=read<U>(p.ribbonConsumer.outputs[0]->CB());const auto nativeBillboard=read<EmitterPacket>(p.ribbonConsumer.emitters[2]->CB());
 p.meshRuntime->groupAdmission=true;p.BuildRenderGroups();checkGroups(mixedOn,5,"production mixed group plan for all Alpha spellings");
 check(p.emitters[1].groupEntryBase==1&&p.emitters[2].groupEntryBase==3&&p.emitters[3].groupEntryBase==4&&p.emitters[4].groupEntryBase==0,"production mixed bases shift cached consumers only in the matching depth group");
 const auto& group=p.renderGroups[0];
 check(group.hasMesh&&group.hasRibbon&&group.hasCross&&group.planeBudget==3&&group.effectivePlanes==7&&group.meshTriangles==13,"merged Mesh/Ribbon/Cross geometry and triangle budget");
#ifdef GP_MESH_PACKET_PROBE
 p.meshRuntime->sortPackets.resize(p.emitters.size());for(auto index:mixedOn){p.meshRuntime->sortPackets[index].emitter=cb(EmitterPacket{});if(index==1)p.meshRuntime->sortPackets[index].output=cb(U{});}
 check(p.PrepareMeshSortPackets(),"production final packet preparation");
 const auto finalRibbon=read<U>(p.MeshSortRibbonOutputCB(1));const auto finalBillboard=read<EmitterPacket>(p.MeshSortEmitterCB(2));
 const auto finalCross=read<EmitterPacket>(p.MeshSortEmitterCB(3));
 check(finalRibbon.x==1&&finalBillboard.groupParams.x==3&&finalCross.groupParams.x==4,"actual final GPU CBs contain newly published bases");
 check(read<U>(p.ribbonConsumer.outputs[0]->CB()).x==nativeRibbon.x&&read<EmitterPacket>(p.ribbonConsumer.emitters[2]->CB()).groupParams.x==nativeBillboard.groupParams.x,"legacy-only rollback CBs remain byte-contract intact");
#endif
 p.emitterCB=cb(EmitterPacket{});Frame frame{};reinterpret_cast<unsigned*>(&frame.timing)[2]=7;p.perFrameCB=cb(frame);
 Particle particles[4]{};
 const float distances[]{100,200,350,900};const uint32_t owners[]{2,0,3,4};
 for (size_t i=0;i<std::size(particles);++i) {
  particles[i].maxLife=1;particles[i].size=1;particles[i].position[2]=distances[i];particles[i].emitter=owners[i];
 }
 p.particleBuffer=makeBuffer(4,64,particles);
 struct Endpoint{float position[3],age,tangent[3],length,arc[2],twist;uint32_t valid,dense,previous,next,connected;};static_assert(sizeof(Endpoint)==64);
 Endpoint endpoints[2]{};endpoints[0].position[2]=300;endpoints[1].position[2]=400;endpoints[0].valid=endpoints[1].valid=1;endpoints[0].next=1;endpoints[1].previous=0;endpoints[1].connected=1;p.ribbonRuntime.endpoints=makeBuffer(2,64,endpoints);U segments[2]{{0,1,0,2},{0,1,1,2}};p.ribbonRuntime.segments=makeBuffer(2,16,segments);
 std::array<F,12> config{};reinterpret_cast<U&>(config[0])={0,1,0,0};reinterpret_cast<U&>(config[1])={0,1,0,0};reinterpret_cast<U&>(config[2])={0,0,2,1};reinterpret_cast<U&>(config[11])={7,1,1,1};p.ribbonConsumer.configurations.push_back(cb(config));
 std::array<uint32_t,5> sentinel;sentinel.fill(UINT32_MAX);
 p.sortSlotBuffer=makeBuffer(5,4,sentinel.data());p.sortKeyBuffer=makeBuffer(5,4,sentinel.data());p.sortSortedSlotBuffer=makeBuffer(5,4,sentinel.data());p.sortBinBuffer=makeBuffer(32768,4);p.sortRankBuffer=makeBuffer(32768,4);
 check(GPUParticlesMesh::Integration::FixedSortBuffersReusable(gpu.d.Get(),p.sortBinBuffer.get(),p.sortRankBuffer.get(),32768),"exact compatible fixed buffers reusable even without Ribbon gate");auto wrong=makeBuffer(32767,4);check(!GPUParticlesMesh::Integration::FixedSortBuffersReusable(gpu.d.Get(),p.sortBinBuffer.get(),wrong.get(),32768),"incompatible fixed buffer is not reused");
 p.SortRenderGroup(group);const auto result=read<std::array<uint32_t,5>>(p.sortSortedSlotBuffer->resource.get());std::ofstream log(directory+"/sort-values.txt");for(auto reference:result)log<<reference<<'\n';
 check(std::set<uint32_t>(result.begin(),result.end())==std::set<uint32_t>{0,1,2,0x80000000u,0x80000001u},"real production sort must contain Mesh, Cross, Billboard, both Ribbon references exactly once");
 check(result==std::array<uint32_t,5>{0x80000001u,2,0x80000000u,1,0},"back-to-front shared WARP list interleaves Ribbon/Cross/Ribbon/Mesh/Billboard");
 p.SortRenderGroup(p.renderGroups[1]);const auto offSlot=read<uint32_t>(p.sortSortedSlotBuffer->resource.get());
 log<<"DepthOff="<<offSlot<<'\n';check(offSlot==3,"DepthOff emitter gets its own WARP sort despite being farther than every DepthOn particle");
#ifdef GP_MESH_PACKET_PROBE
 auto* bins=p.sortBinBuffer->resource.get();auto* ranks=p.sortRankBuffer->resource.get();p.ribbonConsumer.ready=false;p.renderGroups[0].totalEntries=6;p.CreateSortResources();
 check(p.sortCapacity==6&&p.sortBinBuffer->resource.get()==bins&&p.sortRankBuffer->resource.get()==ranks,"actual no-Ribbon growth reuses compatible fixed bins/ranks");
 p.ribbonConsumer.ready=true;globals::state->frameCount=8;p.meshRuntime->groupAdmission=false;p.BuildRenderGroups();
 p.meshRuntime->beforeSortUpload=[](uint32_t index){if(index==2)throw std::bad_alloc();};
 const bool mapPrepared=p.PrepareMeshGroups();
 check(!mapPrepared,"injected upload exception rejects the entire mixed preparation");
 checkGroups(nativeOn,4,"upload failure restores intact native groups in both depth states");
 check(!p.renderGroups[0].hasMesh&&p.emitters[1].groupEntryBase==0&&p.emitters[2].groupEntryBase==2&&p.emitters[3].groupEntryBase==3,"upload failure restores native emitter bases");
 check(read<U>(p.ribbonConsumer.outputs[0]->CB()).x==nativeRibbon.x&&read<EmitterPacket>(p.ribbonConsumer.emitters[2]->CB()).groupParams.x==nativeBillboard.groupParams.x,"upload failure preserves actual rollback GPU packets");
 globals::state->frameCount=9;auto* nativeStorage=p.renderGroups.data();auto* nativeMembers=p.renderGroups[0].emitters.data();failNextAllocation=true;
 const bool prepared=p.PrepareMeshGroups();const bool noRollbackAllocation=allocationCalls==allocationFailureCall;
 check(!prepared&&!failNextAllocation,"actual final group allocation failure caught");check(noRollbackAllocation,"rollback performs no new allocation");
 check(p.renderGroups.data()==nativeStorage&&p.renderGroups[0].emitters.data()==nativeMembers,"rollback restores native vector ownership without rebuilding");
 check(p.emitters[1].groupEntryBase==0&&p.emitters[2].groupEntryBase==2&&p.emitters[3].groupEntryBase==3,"allocation failure restores native bases");
 check(!p.PrepareMeshGroups()&&p.renderGroups.data()==nativeStorage,"same-frame failure is not retried");
#endif
 // Push the admission/fallback checks down into the real group planner: no
 // EarlyPrepass, engine state, or test-local reimplementation of the limits.
 p.meshRuntime->groupAdmission=false;p.ribbonConsumer.ready=true;
 const std::vector<uint32_t> nativeWithoutRibbon{2,3};
 p.settings.DepthSort=false;p.BuildRenderGroups();
 checkGroups(nativeWithoutRibbon,2,"DepthSort off preserves native Alpha emitters and omits optional sorted geometry");
 check(!p.renderGroups[0].hasRibbon&&p.renderGroups[0].hasCross&&p.emitters[3].blendMode==BlendMode::Alpha,"DepthSort fallback leaves Cross and its canonical mode intact");
 p.settings.DepthSort=true;p.renderPS=false;p.BuildRenderGroups();
 checkGroups(nativeWithoutRibbon,2,"missing shared RenderPS rejects Ribbon admission without losing the native plan");
 p.renderPS=true;p.emitters[3].quota=600000;p.emitters[3].cross.planeCount=32;p.BuildRenderGroups();
 checkGroups(nativeWithoutRibbon,600001,"Ribbon instance over-budget removes only Ribbon, not Cross/Billboard or DepthOff");
 check(!p.renderGroups[0].hasRibbon&&p.renderGroups[0].hasCross&&p.emitters[2].groupEntryBase==0&&p.emitters[3].groupEntryBase==1,"Ribbon budget fallback recomputes surviving native offsets");
 std::cout<<"MESH_MAIN_SORT_CONTROL_WARP=PASS assertions="<<assertions<<" actual production groups/packets/dispatches\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 2;}
