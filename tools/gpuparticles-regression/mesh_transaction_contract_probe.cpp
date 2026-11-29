#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dbghelp.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <array>
#include <vector>
#include <string>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <cstdarg>
#include <map>
#include <algorithm>
#include <ClibUtil/detail/SimpleIni.h>
using Microsoft::WRL::ComPtr;
static void hr(HRESULT h){if(FAILED(h))throw std::runtime_error("HRESULT="+std::to_string(unsigned(h)));}
namespace globals {namespace d3d {inline ID3D11Device* device{};inline ID3D11DeviceContext* context{};}namespace features {struct Feature{bool loaded=false;bool texProbeArray=false;};inline Feature ibl,screenSpaceGI,volumetricShadows,skylighting,inverseSquareLighting,dynamicCubemaps;}}
namespace DX {inline void ThrowIfFailed(HRESULT h){hr(h);}}
static std::filesystem::path contentRoot;
static std::string failName;
static unsigned shaderCalls=0;
namespace Util {
void SetResourceName(ID3D11DeviceChild*,const char* format,...){char name[256];va_list args;va_start(args,format);vsnprintf(name,sizeof(name),format,args);va_end(args);if(!failName.empty()&&std::string_view(name).find(failName)!=std::string_view::npos)throw std::bad_alloc();}
namespace PathHelpers {inline std::filesystem::path GetDataPath(){return contentRoot;}}
inline D3D11_SAMPLER_DESC MakeLinearClampSamplerDesc(){D3D11_SAMPLER_DESC d{};d.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;d.AddressU=d.AddressV=d.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;d.MaxLOD=D3D11_FLOAT32_MAX;return d;}
// Explicit shader-factory boundary: real legal WARP stages, not a claim about shader semantics.
ID3D11DeviceChild* CompileShader(const wchar_t*,const std::vector<std::pair<const char*,const char*>>&,const char* target,const char* entry,uint64_t*,std::vector<uint8_t>*);
}
#ifdef MESH_TRANSACTION_NEGATIVE_LEDGER
#include "mesh_transaction_contract_runtime_negative.h"
#else
#include "../../CommunityShaders/src/Features/GPUParticlesMeshMainRuntime.h"
#endif
#include "../../CommunityShaders/src/Features/GPUParticlesCross.h"
#include "../../CommunityShaders/src/Features/GPUParticlesRibbon.h"
namespace ParticleShadowRuntime {inline uint64_t MeshSnapshotBytes()noexcept{return 0;}inline void PollSnapshotRetirement()noexcept{}}
namespace logger {template<class... T>void warn(const char* text,T&&...){std::cout<<"WARN "<<text<<'\n';}template<class... T>void info(const char*,T&&...){} }
namespace eastl {template<class T>using vector=std::vector<T>;}
using uint=uint32_t;using uint4=GPUParticlesMesh::UInt4;struct float2{float x{},y{};};struct float3{float x{},y{},z{};};struct float4{float x{},y{},z{},w{};};
static const char* GetIniString(CSimpleIniA& ini,const char* section,const char* key,const char* fallback){return ini.GetValue(section,key,fallback);}
static bool EqualsIgnoreCase(std::string_view a,std::string_view b){return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](char x,char y){return std::tolower((unsigned char)x)==std::tolower((unsigned char)y);});}
struct GPUParticles {
 enum class RenderMode{Billboard,Volume,CrossBillboard,Ribbon,Mesh};enum class BlendMode{Additive,Alpha,Premultiplied};
 struct EmitterDefinition {RenderMode renderMode=RenderMode::Billboard;BlendMode blendMode=BlendMode::Additive;std::string name,fileName;uint32_t maxParticles=1,slotBase=0,quota=0,ribbonDense=0;bool volume=false,occluded=true;float litAmount=0;GPUParticlesCross::Config cross;GPUParticlesRibbon::Config ribbon;GPUParticlesMesh::Config mesh;std::map<std::string,GPUParticlesMesh::Surface>meshSurfaces;std::map<std::string,uint32_t>meshSurfaceAuthored,meshMaterialAuthored;std::map<std::string,GPUParticlesMaterial::Definition>meshMaterialInputs;GPUParticlesMesh::MeshMaterialMap meshMaterials;std::optional<GPUParticlesMesh::Asset::MaterialSource>meshFallback;};
 struct Settings{bool DepthSort=true;uint64_t MeshGpuPeakBytes=64ull<<20,MeshCpuPeakBytes=64ull<<20,MeshTrianglesPerGroup=10000,MeshFileBytes=1ull<<20,MeshVertices=10000,MeshTriangles=10000,MeshMaterials=1024,MeshSubmeshes=1024,MeshHierarchyDepth=64,MeshLineBytes=10000,MeshPolygonWork=1000000;}settings;
 std::vector<EmitterDefinition>emitters;std::shared_ptr<GPUParticlesMeshMainRuntime>meshRuntime;uint64_t meshConfigurationGeneration=0,meshMainGeneration=0x100000001ull;uint32_t bufferCapacity=8,sortCapacity=0;static constexpr uint32_t kSortBinCount=16;bool meshDataLoaded=false,particlePoolRebuildPending=false;
 std::unique_ptr<Buffer>particleBuffer,deadListBuffer,deadCountBuffer,sortBinBuffer,sortRankBuffer;
 struct{std::shared_ptr<GPUParticlesMesh::Integration::PointLedger>meshLedger;}pointLighting;
 struct{bool available=false;struct Flow{GPUParticlesRibbon::EmitterData data;};std::vector<Flow>flows;}ribbonRuntime;
 struct{void ResetAssets(){}}volumeRenderer;struct{void Invalidate(){}}frameLifecycle;struct{}physicalInputs;
 #include "mesh_transaction_contract_types.h"
 struct alignas(16)RibbonDrawData{uint32_t entries,planes,resourceLow,resourceHigh,frame,mainLow,mainHigh,flags;};using RibbonSortOutput=GPUParticlesRibbon::SortOutput;
 void LoadEmitters(bool);void QueueMeshAssets();void PrepareMeshResources();
 bool LoadEmitterIni(const std::filesystem::path& path,EmitterDefinition& parsed){CSimpleIniA ini;if(ini.LoadFile(path.string().c_str())<0)return false;parsed.name=path.stem().string();parsed.fileName=path.filename().string();parsed.maxParticles=(uint32_t)ini.GetLongValue("Emitter","MaxParticles",1);parsed.litAmount=(float)ini.GetDoubleValue("Appearance","Lit",0);
 #include "mesh_transaction_contract_ini.h"
 return true;}
 uint32_t GetParticleCapacity()const{return bufferCapacity;}bool EmitterOccluded(const EmitterDefinition& e)const{return e.occluded;}
 std::vector<std::filesystem::path>ResolveEmitterDirectories(){return {contentRoot/"emitters"};}std::string FormatCandidates(const std::vector<std::filesystem::path>&){return "fixture";}
 // Explicit non-Mesh game/asset boundaries. The full LoadEmitters body still executes them.
 void InvalidateRibbon(bool){}void InvalidateTransmittance(){}void ClearEmitterTextures(){}void ClearPointClouds(){}void ApplyAttachments(){}void LoadEmitterTextures(){}void LoadMaterialTextures(){}void LoadPointClouds(){}
 void BuildPool(){++meshMainGeneration;auto create=[](uint32_t stride,uint32_t count){D3D11_BUFFER_DESC d{};d.ByteWidth=stride*count;d.StructureByteStride=stride;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;return std::make_unique<Buffer>(d,nullptr,"contract::main");};particleBuffer=create(64,bufferCapacity);deadListBuffer=create(4,bufferCapacity);deadCountBuffer=create(4,2);particlePoolRebuildPending=false;}
};
// Only name lookup is substituted: the unchanged production EngineProvider performs all bounded reads.
class ContractBinaryStream {
 std::ifstream input;
 uint32_t position=0;
public:
 struct Backend {uint32_t totalSize;};
 std::unique_ptr<Backend> stream;
 explicit ContractBinaryStream(std::string name){
  std::replace(name.begin(),name.end(),'\\','/');
  input.open(contentRoot/name,std::ios::binary|std::ios::ate);
  if(!input)return;
  const auto bytes=input.tellg();
  if(bytes<0||uint64_t(bytes)>UINT32_MAX)return;
  stream=std::make_unique<Backend>(Backend{uint32_t(bytes)});input.seekg(0);
 }
 bool good()const{return bool(stream)&&bool(input);}
 uint32_t tell()const{return position;}
 void seek(int32_t offset){input.seekg(offset,std::ios::cur);if(input)position=uint32_t(int64_t(position)+offset);}
 bool read(char* destination,uint32_t count){input.read(destination,count);position+=uint32_t(input.gcount());return bool(input);}
};
static std::shared_ptr<GPUParticlesMesh::Resources::Provider> ContractResourceProvider(){return std::make_shared<GPUParticlesMesh::Resources::EngineProvider<ContractBinaryStream>>();}
#include "mesh_transaction_contract_control.h"
namespace Util {ID3D11DeviceChild* CompileShader(const wchar_t*,const std::vector<std::pair<const char*,const char*>>&,const char* target,const char* entry,uint64_t*,std::vector<uint8_t>*){++shaderCalls;const char* source=target[0]=='v'?"float4 main(uint id:SV_VertexID):SV_Position{return float4(0,0,0,1);}":target[0]=='p'?"float4 main():SV_Target{return 1;}":"[numthreads(1,1,1)]void main(uint3 id:SV_DispatchThreadID){}";ComPtr<ID3DBlob>bin,errors;hr(D3DCompile(source,strlen(source),nullptr,nullptr,nullptr,entry,target,0,0,&bin,&errors));ID3D11DeviceChild* out=nullptr;if(target[0]=='v'){ID3D11VertexShader* v{};hr(globals::d3d::device->CreateVertexShader(bin->GetBufferPointer(),bin->GetBufferSize(),nullptr,&v));out=v;}else if(target[0]=='p'){ID3D11PixelShader* p{};hr(globals::d3d::device->CreatePixelShader(bin->GetBufferPointer(),bin->GetBufferSize(),nullptr,&p));out=p;}else{ID3D11ComputeShader* c{};hr(globals::d3d::device->CreateComputeShader(bin->GetBufferPointer(),bin->GetBufferSize(),nullptr,&c));out=c;}return out;}}
#include "mesh_transaction_contract_device.h"
static unsigned checks=0;
static void check(bool value,const char* message){++checks;if(!value)throw std::runtime_error(message);std::cout<<"PASS "<<message<<'\n';}
static void write(const std::filesystem::path& p,std::string_view text){std::ofstream f(p,std::ios::binary);f<<text;}
static void configure(std::string_view asset="meshes/a.obj",unsigned count=1){write(contentRoot/"emitters"/"b-mesh.ini","[Emitter]\nRenderMode=Mesh\nMaxParticles="+std::to_string(count)+"\n[Mesh]\nAsset="+std::string(asset)+"\nFormat=OBJ\n");}
static void pump(GPUParticles& p){if(p.meshRuntime&&!p.meshRuntime->failed){auto result=p.meshRuntime->loader.PumpGameThread();check(result.has_value(),"real owned-request game pump");}p.PrepareMeshResources();}
static void retire(GPUParticles& p){globals::d3d::context->Flush();for(unsigned i=0;i<2000&&!p.meshRuntime->retired.empty();++i){p.PrepareMeshResources();Sleep(1);}check(p.meshRuntime->retired.empty(),"real MainRuntime EVENT retires old generation");}
static void waitGpu(){ComPtr<ID3D11Query>q;D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT,0};hr(globals::d3d::device->CreateQuery(&desc,&q));globals::d3d::context->End(q.Get());globals::d3d::context->Flush();BOOL done=FALSE;for(unsigned i=0;i<2000&&!done;++i){hr(globals::d3d::context->GetData(q.Get(),&done,sizeof(done),0));if(!done)Sleep(1);}if(!done)throw std::runtime_error("GPU drain timeout");}
struct Trial{bool committed;uint64_t actual,loaderCPU,atlasCPU;};
static Trial trial(uint64_t gpu,uint64_t cpu){GPUParticles p;p.settings.MeshGpuPeakBytes=gpu;p.settings.MeshCpuPeakBytes=cpu;p.LoadEmitters(false);p.BuildPool();if(p.meshRuntime&&!p.meshRuntime->failed){auto result=p.meshRuntime->loader.PumpGameThread();if(!result)throw std::runtime_error(result.error().message);}p.PrepareMeshResources();if(p.emitters.size()!=2||p.emitters[0].quota!=2||p.emitters[1].renderMode!=GPUParticles::RenderMode::Mesh)throw std::runtime_error("budget refusal changed native plan or Mesh shape");waitGpu();return {p.meshRuntime&&p.meshRuntime->committed,p.meshRuntime?p.meshRuntime->ActualGpuBytes():0,p.meshRuntime?p.meshRuntime->loader.Usage().cpuBytes:0,p.meshRuntime?p.meshRuntime->AtlasCPUBytes():0};}
static uint64_t boundary(bool cpu){uint64_t lo=1,hi=262144;auto accepted=[&](uint64_t value){return trial(cpu?64ull<<20:value,cpu?value:64ull<<20).committed;};if(!accepted(hi))throw std::runtime_error("boundary upper bound cannot commit");while(lo<hi){const auto mid=lo+(hi-lo)/2;if(accepted(mid))hi=mid;else lo=mid+1;}check(accepted(lo)&&!accepted(lo-1),cpu?"exact CPU admission boundary and limit-minus-one through actual whole transaction":"exact GPU admission boundary and limit-minus-one through actual whole transaction");return lo;}
static void saveDDS(const std::filesystem::path& path){DirectX::ScratchImage image;hr(image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM,2,2,1,1));for(size_t i=0;i<image.GetPixelsSize();i+=4){auto*p=image.GetPixels()+i;p[0]=64;p[1]=128;p[2]=192;p[3]=255;}DirectX::Blob blob;hr(DirectX::SaveToDDSMemory(image.GetImages(),image.GetImageCount(),image.GetMetadata(),DirectX::DDS_FLAGS_FORCE_DX10_EXT,blob));std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<const char*>(blob.GetBufferPointer()),blob.GetBufferSize());}
static unsigned firstTexel(ID3D11Texture2D* texture){D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> staging;hr(globals::d3d::device->CreateTexture2D(&desc,nullptr,&staging));globals::d3d::context->CopyResource(staging.Get(),texture);D3D11_MAPPED_SUBRESOURCE map{};hr(globals::d3d::context->Map(staging.Get(),0,D3D11_MAP_READ,0,&map));unsigned value=*static_cast<unsigned*>(map.pData);globals::d3d::context->Unmap(staging.Get(),0);return value;}
static LONG WINAPI failureStack(EXCEPTION_POINTERS* exception){std::cerr<<"NATIVE_EXCEPTION="<<std::hex<<exception->ExceptionRecord->ExceptionCode<<" ADDRESS="<<exception->ExceptionRecord->ExceptionAddress<<std::dec<<'\n';SymInitialize(GetCurrentProcess(),nullptr,TRUE);void* stack[40];const auto count=CaptureStackBackTrace(0,40,stack,nullptr);for(unsigned i=0;i<count;++i){alignas(SYMBOL_INFO)char bytes[sizeof(SYMBOL_INFO)+1024]{};auto* symbol=reinterpret_cast<SYMBOL_INFO*>(bytes);symbol->SizeOfStruct=sizeof(SYMBOL_INFO);symbol->MaxNameLen=1023;DWORD64 offset=0;if(SymFromAddr(GetCurrentProcess(),reinterpret_cast<DWORD64>(stack[i]),&offset,symbol))std::cerr<<symbol->Name<<"+"<<offset<<'\n';}return EXCEPTION_EXECUTE_HANDLER;}
int main(int argc,char**argv)try{
 SetUnhandledExceptionFilter(failureStack);std::cout<<std::unitbuf;
 if(argc!=2)throw std::runtime_error("evidence directory required");contentRoot=std::filesystem::path(argv[1])/"data";std::filesystem::create_directories(contentRoot/"meshes");std::filesystem::create_directory(contentRoot/"emitters");write(contentRoot/"meshes"/"a.obj","v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
 ComPtr<ID3D11Device>d;ComPtr<ID3D11DeviceContext>c;hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c));globals::d3d::device=d.Get();globals::d3d::context=c.Get();
 TransactionDeviceObservation observed(d.Get(),c.Get());
 GPUParticles p;write(contentRoot/"emitters"/"a-native.ini","[Emitter]\nRenderMode=Billboard\nMaxParticles=2\n");p.LoadEmitters(false);check(!p.meshRuntime&&shaderCalls==0&&observed.buffers==0&&observed.textures==0&&observed.queries==0,"no Mesh creates zero actual buffers/textures/queries/stages");check(p.emitters.size()==1&&p.emitters[0].quota==2,"complete LoadEmitters native quota");
 configure();p.LoadEmitters(false);check(p.emitters.size()==2&&p.emitters[0].quota==2&&p.emitters[1].slotBase==2&&p.emitters[1].quota==1,"actual full LoadEmitters legacy-first partition");check(p.meshRuntime&&p.meshRuntime->pending==1&&!p.meshRuntime->committed,"actual Queue owns uncommitted request");p.BuildPool();const auto initialBufferBytes=observed.bufferBytes,initialTextureBytes=observed.textureBytes;pump(p);check(p.meshRuntime->committed,"actual OBJ MainRuntime candidate commits");check(p.meshRuntime->ActualGpuBytes()==p.meshRuntime->mainAdditionalBytes+observed.bufferBytes-initialBufferBytes+observed.textureBytes-initialTextureBytes,"independent actual Create ByteWidths equal MainRuntime unified GPU ledger");check(p.meshRuntime->admitted[1]&&p.emitters[1].renderMode==GPUParticles::RenderMode::Mesh,"successful admission does not change shape");check(p.meshRuntime->mainGeneration==p.meshMainGeneration,"full main generation matched");std::cout<<"GPU_ACTUAL="<<p.meshRuntime->ActualGpuBytes()<<" CPU_LOADER="<<p.meshRuntime->loader.Usage().cpuBytes<<" CPU_ATLAS="<<p.meshRuntime->AtlasCPUBytes()<<'\n';
 const auto oldActual=p.meshRuntime->ActualGpuBytes();auto old=p.meshRuntime;auto oldGeneration=old->mainGeneration;auto oldState=old->states->AllocatedBytes();p.LoadEmitters(false);check(p.particlePoolRebuildPending&&!old->committed,"same-capacity full LoadEmitters invalidates old publication");check(p.meshRuntime->retired.size()==1&&p.meshRuntime->RetainedBytes()>=oldState,"old generation remains really owned and charged");old.reset();observed.holdCompletion=true;p.BuildPool();pump(p);check(p.meshRuntime->committed&&p.meshRuntime->mainGeneration!=oldGeneration,"same-capacity reload commits distinct full main generation");check(p.meshRuntime->ActualGpuBytes()==oldActual&&p.meshRuntime->RetainedBytes()==oldActual&&p.meshRuntime->RetainedCPUBytes()>0,"actual old and new buffers simultaneously owned with separate CPU/GPU retirement totals");observed.holdCompletion=false;retire(p);
 configure("meshes/missing.obj");p.LoadEmitters(false);p.BuildPool();pump(p);check(!p.meshRuntime->committed&&p.emitters[0].quota==2&&p.emitters[1].renderMode==GPUParticles::RenderMode::Mesh,"asset failure retains native plan without Billboard substitution");
 configure();p.LoadEmitters(false);auto cancelled=p.meshRuntime;check(cancelled->pending==1,"asynchronous request pending before cancel");p.LoadEmitters(false);check(cancelled->pending==0&&cancelled->loaded.empty(),"actual Queue cancellation barrier clears old ownership requests");auto stale=cancelled->loader.Drain(cancelled->generation);check(stale.empty(),"cancelled generation cannot publish stale completion");p.BuildPool();pump(p);check(p.meshRuntime->committed,"post-cancellation actual fresh generation commits");
 // Budget thresholds execute fresh complete configuration/loader/atlas/resource transactions, never a model.
 const auto gpuLimit=boundary(false),cpuLimit=boundary(true);auto exact=trial(gpuLimit,cpuLimit);std::cout<<"GPU_ADMISSION_BOUNDARY="<<gpuLimit<<" CPU_ADMISSION_BOUNDARY="<<cpuLimit<<" GPU_NOMINAL_ACTUAL="<<exact.actual<<" CPU_LOADER="<<exact.loaderCPU<<" CPU_ATLAS="<<exact.atlasCPU<<'\n';check(exact.committed&&exact.actual<=gpuLimit&&exact.loaderCPU+exact.atlasCPU<=cpuLimit,"CPU and GPU exact limits jointly admit the actual transaction");
 {GPUParticles overlap;overlap.LoadEmitters(false);overlap.BuildPool();pump(overlap);const auto oldGpu=overlap.meshRuntime->ActualGpuBytes();overlap.settings.MeshGpuPeakBytes=gpuLimit+oldGpu-1;overlap.LoadEmitters(false);observed.holdCompletion=true;overlap.BuildPool();pump(overlap);check(!overlap.meshRuntime->committed&&overlap.meshRuntime->RetainedBytes()==oldGpu&&overlap.emitters[0].quota==2&&overlap.emitters[1].renderMode==GPUParticles::RenderMode::Mesh,"candidate-plus-retired GPU limit-minus-one rejects without dropping old ownership or substituting native shape");observed.holdCompletion=false;retire(overlap);}
 {GPUParticles overlap;overlap.LoadEmitters(false);overlap.BuildPool();pump(overlap);overlap.settings.MeshCpuPeakBytes=1;const auto beforeBuffers=observed.buffers;overlap.LoadEmitters(false);check(overlap.meshRuntime->failed&&overlap.meshRuntime->RetainedCPUBytes()>overlap.settings.MeshCpuPeakBytes&&overlap.meshRuntime->RetainedBytes()>0&&observed.buffers==beforeBuffers,"Queue refuses insufficient aggregate CPU while real old CPU/GPU resources stay charged and no candidate GPU allocation occurs");check(overlap.emitters[0].quota==2&&overlap.emitters[1].renderMode==GPUParticles::RenderMode::Mesh,"aggregate CPU refusal leaves native plan and authored Mesh shape intact");retire(overlap);}
 // Fail a real same-device CreateQuery before the old submitted generation can leave ownership.
 retire(p);p.LoadEmitters(false);const auto retainedBefore=p.meshRuntime->RetainedBytes(),retainedCpuBefore=p.meshRuntime->RetainedCPUBytes();const auto nativeQuota=p.emitters[0].quota;observed.failQuery=true;p.PrepareMeshResources();observed.failQuery=false;check(p.meshRuntime->failed&&!p.meshRuntime->committed&&p.meshRuntime->RetainedBytes()==retainedBefore&&p.meshRuntime->RetainedCPUBytes()==retainedCpuBefore&&!p.meshRuntime->retired.empty(),"CreateQuery E_OUTOFMEMORY safely holds and charges old resource generation");check(p.emitters[0].quota==nativeQuota&&p.emitters[1].renderMode==GPUParticles::RenderMode::Mesh,"query failure preserves native quota and requested Mesh shape");retire(p);
 // Real two-semantic DDS Atlas: fail after all candidate objects exist but before any upload.
 std::filesystem::create_directory(contentRoot/"textures");saveDDS(contentRoot/"textures"/"base.dds");saveDDS(contentRoot/"textures"/"mask.dds");configure();{std::ofstream f(contentRoot/"emitters"/"b-mesh.ini",std::ios::app);f<<"[MeshMaterial]\nBaseColorTexture=textures/base.dds\nOpacityTexture=textures/mask.dds\n";}
 {GPUParticles late;late.LoadEmitters(false);late.BuildPool();failName="MeshTextureArray1 SRV";const auto beforeUpdates=observed.updates,beforeTextures=observed.textures;pump(late);failName.clear();check(!late.meshRuntime->committed&&late.meshRuntime->failed&&observed.textures>=beforeTextures+2&&observed.updates==beforeUpdates,"Atlas late object failure causes zero actual GPU upload submissions in full main transaction");check(late.meshRuntime->atlas.gpuBytes==0&&late.emitters[0].quota==2,"failed unsubmitted Atlas cannot affect native plan or publish ownership");waitGpu();}
 {GPUParticles submitted;submitted.LoadEmitters(false);submitted.BuildPool();failName="MeshVertices";const auto beforeUpdates=observed.updates;pump(submitted);failName.clear();check(!submitted.meshRuntime->committed&&submitted.meshRuntime->failed&&observed.updates>beforeUpdates,"post-Atlas host failure happens after real texture uploads");uint64_t submittedAtlas=0;for(const auto& array:submitted.meshRuntime->atlas.arrays)submittedAtlas+=array.bytes;std::cout<<"FAILED_SUBMITTED_ATLAS="<<submittedAtlas<<" GPU_TOTAL="<<submitted.meshRuntime->ActualGpuBytes()<<" ARRAY0="<<submitted.meshRuntime->atlas.arrays[0].width<<'x'<<submitted.meshRuntime->atlas.arrays[0].height<<" MIPS="<<submitted.meshRuntime->atlas.arrays[0].mips<<" SLICES="<<submitted.meshRuntime->atlas.arrays[0].slices<<'\n';check(submittedAtlas==40&&submitted.meshRuntime->ActualGpuBytes()>=submittedAtlas&&submitted.meshRuntime->atlas.arrays[0].texture,"submitted failed candidate Atlas remains really owned and charged");check(firstTexel(submitted.meshRuntime->atlas.arrays[0].texture.Get())==0xffc08040u,"submitted failed candidate keeps correct real GPU texture contents");submitted.LoadEmitters(false);check(submitted.meshRuntime->RetainedBytes()>=submittedAtlas,"failed submitted candidate moves into real reload retirement total");retire(submitted);}
 std::cout<<"TRANSACTION_CONTRACT=PASS CHECKS="<<checks<<"\nBOUNDARIES=fixture-backed BinaryStream with production EngineProvider; nonMesh asset methods; shader factory; common nonMesh INI fields; engine Demand threading\n";return 0;
}catch(const std::exception&e){std::cerr<<"TRANSACTION_CONTRACT_RED "<<e.what()<<'\n';return 1;}
