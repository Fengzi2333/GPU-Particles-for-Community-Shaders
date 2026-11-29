"""Generate a narrow engine adapter around actual production consumer methods, not a second runtime."""
import os
if os.environ.get('GPUPARTICLES_LEGACY_OUTPUT_ROOT'):
    import legacy_regression_runtime as h
else:
    import ribbon_consumer_gpu as h
from pathlib import Path
import json,sys
from legacy_regression_runtime import bytecode_alias
root=h.ROOT;out=h.OUT
out.mkdir(parents=True, exist_ok=True)
cpp=(root/'tools/gpuparticles-regression/ribbon_producer_runtime.cpp').read_text(encoding='utf-8')
header=(root/'CommunityShaders/src/Features/GPUParticles.h').read_text(encoding='utf-8')
source=(root/'CommunityShaders/src/Features/GPUParticles.cpp').read_text(encoding='utf-8')
features=root/'CommunityShaders/src/Features'
# Execute the real device/descriptor identity check, not a reuse-by-size fake.
sort_compatibility=(features/'GPUParticlesMeshIntegrationSort.h').read_text(encoding='utf-8')
(out/'legacy_sort_compatibility_under_test.h').write_text(sort_compatibility[sort_compatibility.index('namespace GPUParticlesMesh::Integration'):],encoding='utf-8')
start=header.index('\tstruct RibbonFlow');end=header.index('\t/** Cross resources',start)
(out/'ribbon_consumer_members.h').write_text(header[start:end],encoding='utf-8')
def method(signature):
    start=source.index(signature);end=source.index('\n}\n',start)+3
    return source[start:end]
methods=['bool GPUParticles::PrepareParticleUpdate()','void GPUParticles::EarlyPrepass()','void GPUParticles::EnsureUpdatedForFrame(','bool GPUParticles::QueryFrameState(','void GPUParticles::BuildRenderGroups()','void GPUParticles::CreateSortResources()']
draw_start=source.index('void GPUParticles::Draw()')
sizing_start=source.index('\t{\n\t\tuint32_t maxEntries = 0;',draw_start)
sizing_end=source.index('\n\t// An invalidated generation',sizing_start)
sizing='void GPUParticles::TestLegacySortSizing() {\n'+source[sizing_start:sizing_end]+'\n}\n'
(out/'ribbon_consumer_methods.h').write_text('\n'.join(method(s) for s in methods)+'\n'+sizing,encoding='utf-8')
# Create actual current shader bytecode for the production compiler boundary.
variants=[('EmitCS','cs_5_0',('GPUPARTICLES_RIBBON_CHAIN',)),('RibbonChainCS','cs_5_0',()),('RibbonChainCS','cs_5_0',('GPUPARTICLES_RIBBON_RESET',)),('RibbonPrepareCS','cs_5_0',()),('RibbonSegmentsCS','cs_5_0',()),('RibbonSortBuildCS','cs_5_0',()),('RibbonPointLightingCS','cs_5_0',()),('RenderVS','vs_5_0',('GPUPARTICLES_RIBBON_RENDER',)),('RenderVS','vs_5_0',('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST')),('RenderVS','vs_5_0',('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST','GPUPARTICLES_CROSS_BILLBOARD'))]
variants.append(('RibbonPointLightingCS','cs_5_0',('INVERSE_SQUARE_LIGHTING',)))
variants += [('RenderPS','ps_5_0',defs) for defs in [(),('GPUPARTICLES_RIBBON_RENDER',),('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_CLIP_PROBE')]]
aliases=[bytecode_alias(file+'-'+profile+'-'+','.join(defs)+'.dxbc') for file,profile,defs in variants]
assert len(set(aliases)) == len(aliases), 'Bytecode alias collision'
for file,profile,defs in variants:
    binary=h.g.compile_shader('runtime-fixture-'+file+'-'+str(len(defs)),h.cases.PREFIX+file+'.hlsl',profile,defs,
                              extra_include=root/'CommunityShaders/features/Light Limit Fix/Shaders')
    key=file+'-'+profile+'-'+','.join(defs)+'.dxbc'
    (out/key).write_bytes(binary.read_bytes())
    (out/bytecode_alias(key)).write_bytes(binary.read_bytes())
start=cpp.index(' inline ID3D11DeviceChild* CompileShader(');end=cpp.index('\n}\nstruct GPUParticles',start)
cpp=cpp[:start]+''' inline ID3D11DeviceChild* CompileShader(const wchar_t* path,const std::vector<std::pair<const char*,const char*>>& defines,const char* profile){
 ++shaderCompilations;if(shaderFailure)return nullptr;
 std::wstring raw(path);auto begin=raw.find_last_of(L"\\\\");auto file=std::filesystem::path(raw.substr(begin==raw.npos?0:begin+1)).stem().string();
 std::string key=file+"-"+profile+"-";for(size_t i=0;i<defines.size();++i){if(i)key+=",";key+=defines[i].first;}key+=".dxbc";
 uint32_t aliasHash=2166136261u;for(unsigned char value:key)aliasHash=(aliasHash^value)*16777619u;char alias[32];std::snprintf(alias,sizeof(alias),"shader-%08x.dxbc",aliasHash);
 std::ifstream input(evidence/alias,std::ios::binary);if(!input)throw std::runtime_error("missing current shader "+key);std::vector<char> bytes((std::istreambuf_iterator<char>(input)),{});
 if(profile[0]=='v'){ID3D11VertexShader* shader=nullptr;DX::ThrowIfFailed(globals::d3d::device->CreateVertexShader(bytes.data(),bytes.size(),nullptr,&shader));return shader;}
 if(profile[0]=='p'){ID3D11PixelShader* shader=nullptr;DX::ThrowIfFailed(globals::d3d::device->CreatePixelShader(bytes.data(),bytes.size(),nullptr,&shader));return shader;}
 ID3D11ComputeShader* shader=nullptr;DX::ThrowIfFailed(globals::d3d::device->CreateComputeShader(bytes.data(),bytes.size(),nullptr,&shader));return shader;
 }
'''+cpp[end:]
cpp=cpp.replace('using Microsoft::WRL::ComPtr;', '''using Microsoft::WRL::ComPtr;
inline bool failNextCpuAllocation=false;inline size_t cpuAllocationCount=0;
void* operator new(size_t bytes){++cpuAllocationCount;if(std::exchange(failNextCpuAllocation,false))throw std::bad_alloc();if(auto* result=std::malloc(bytes?bytes:1))return result;throw std::bad_alloc();}
void operator delete(void* pointer)noexcept{std::free(pointer);}
void operator delete(void* pointer,size_t)noexcept{std::free(pointer);}
''')
cpp=cpp.replace('#include <iostream>','#include <iostream>\n#include <cstdio>\n#include <cstdlib>\n#include <utility>\n#include <chrono>\nusing namespace std::chrono;\n#include <d3d11sdklayers.h>')
cpp=cpp.replace('inline unsigned shaderCompilations=0;','inline unsigned shaderCompilations=0,bufferAllocations=0;')
cpp=cpp.replace('if(allocationFailure)throw std::bad_alloc();','++bufferAllocations;if(allocationFailure)throw std::bad_alloc();')
cpp=cpp.replace('template<class... T>void error(T&&...){}',"template<class... T>void error(T&&... values){((std::cout<<values<<' '),...);std::cout<<'\\n';}")
cpp=cpp.replace(' void CreateSRV(', ' ID3D11ShaderResourceView* SRV(){return srv.get();}\n void CreateSRV(')
cpp=cpp.replace('namespace logger {','namespace ParticleLightState { struct Dispatch {UINT x,y;};inline Dispatch PointDispatch(uint32_t n){UINT g=(n+63)/64;return {std::min(g,1024u),(g+1023)/1024};} }\nnamespace logger {')
cpp=cpp.replace('namespace globals {inline GameState','namespace globals {namespace features {struct Feature {bool loaded=false;void* texProbeArray=nullptr;};inline Feature ibl,screenSpaceGI,volumetricShadows,skylighting,inverseSquareLighting;}inline GameState')
cpp=cpp.replace('enum class RenderMode {','enum class BlendMode {Additive,Alpha,Opaque};\n enum class RenderMode {')
cpp=cpp.replace('std::string fileName="ribbon.ini";','std::string fileName="ribbon.ini";BlendMode blendMode=BlendMode::Alpha;bool volume=false;uint32_t groupEntryBase=0;struct {uint32_t planeCount=2;}cross;float3 previousWorldPosition{};')
cpp=cpp.replace('bool Enabled=true,FollowPlayer=false;','bool Enabled=true,FollowPlayer=false,DepthSort=true;')
cpp=cpp.replace('void BuildRenderGroups(){}','void BuildRenderGroups();void CreateSortResources();void TestLegacySortSizing();')
cpp=cpp.replace('void CreateParticleBuffer(){}','void CreateParticleBuffer(){bufferEmitterCount=static_cast<uint32_t>(emitters.size());particlePoolRebuildPending=false;}')
cpp=cpp.replace('#include "ribbon_producer_members.h"','''struct alignas(16) EmitterData {uint32_t maxParticles=0;uint32_t padding[75]{};};
 EmitterData BuildEmitterData(const EmitterDefinition& d,float3,uint32_t,uint32_t,uint32_t){EmitterData data;data.maxParticles=d.quota;return data;}
 bool CrossReady()const{return true;}bool EmitterOccluded(const EmitterDefinition&)const{return true;}
 struct RenderGroup {bool occlude=false;std::vector<uint32_t> emitters;uint32_t totalEntries=0,planeBudget=1;uint64_t effectivePlanes=0;bool hasCross=false,hasRibbon=false,hasMesh=false;uint64_t meshTriangles=0;};
 std::vector<RenderGroup> renderGroups;
 std::unique_ptr<Buffer> sortSlotBuffer,sortKeyBuffer,sortSortedSlotBuffer,sortBinBuffer,sortRankBuffer;
 uint32_t sortCapacity=0,crossResourceGeneration=1;std::unique_ptr<Buffer> crossEmitterBuffer;static constexpr uint32_t kSortBinCount=32768;
 winrt::com_ptr<ID3D11ComputeShader> sortBuildCS,sortHistogramCS,sortScanCS,sortScatterCS;
 winrt::com_ptr<ID3D11PixelShader> renderPS;
 winrt::com_ptr<ID3D11BlendState> premultipliedBlendState;
#include "ribbon_consumer_members.h"''')
cpp=cpp.replace('#include "ribbon_producer_early.h"','#include "GPUParticlesRibbonRender.h"\n#include "legacy_sort_compatibility_under_test.h"\n#include "ribbon_consumer_methods.h"')
# Existing factory uses EASTL unique_ptr; boundary uses standard ownership with identical behavior.
cpp=cpp.replace('namespace winrt {','namespace eastl {using std::make_unique;using std::unique_ptr;}\nnamespace winrt {')
# Unused producer helper bodies are intentionally excluded from this consumer fixture.
cpp=cpp[:cpp.index('static std::vector<char> Read(')]+'''
static void Init(GPUParticles& p){p.emitterCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticlesRibbon::EmitterData>());p.perFrameCB=std::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticles::PerFrameData>());}
int main(int argc,char** argv)try{
 if(argc!=2)throw std::runtime_error("evidence directory required");evidence=argv[1];ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;DX::ThrowIfFailed(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));globals::d3d::device=device.Get();globals::d3d::context=context.Get();
 GPUParticles p;Init(p);p.emitters[0].blendMode=GPUParticles::BlendMode::Additive;p.EarlyPrepass();p.PrepareRibbonConsumerResources();Check(p.ribbonConsumer.available,"actual consumer shader/resource transaction");Check(std::size(p.ribbonConsumer.pixel)==2&&p.ribbonConsumer.pixel[0]&&p.ribbonConsumer.pixel[1],"real Ribbon consumer publishes only ordinary and clip-probe shaders");Check(p.PrepareRibbonDraws(),"actual draw CB preparation without main pool");uint32_t instances=0;mapFailure=true;Check(p.BindRibbonDraw(2048,1,0,instances)&&instances==2048,"submission uses preuploaded CB with Map failure armed");mapFailure=false;
 std::array<uint32_t,48> pointParameters{};pointParameters[46]=p.ribbonConsumer.pointCount;pointParameters[47]=globals::state->frameCount;ConstantBuffer pointConstants(ConstantBufferDesc<decltype(pointParameters)>());pointConstants.Update(pointParameters);ID3D11ShaderResourceView* pointInputs[7]{};p.EvaluateRibbonPointLighting(pointInputs,pointConstants.CB());Check(p.ribbonConsumer.pointReady,"real endpoint evaluator dispatch succeeds for history-only publication");auto pointCompilationsBefore=shaderCompilations;globals::features::inverseSquareLighting.loaded=true;p.EvaluateRibbonPointLighting(pointInputs,pointConstants.CB());Check(p.ribbonConsumer.pointReady&&shaderCompilations==pointCompilationsBefore+1,"endpoint point define follows the same inverse-square switch as main point");pointCompilationsBefore=shaderCompilations;p.EvaluateRibbonPointLighting(pointInputs,pointConstants.CB());Check(shaderCompilations==pointCompilationsBefore,"same endpoint point define never recompiles per frame");globals::features::inverseSquareLighting.loaded=false;shaderFailure=true;p.EvaluateRibbonPointLighting(pointInputs,pointConstants.CB());shaderFailure=false;pointCompilationsBefore=shaderCompilations;p.EvaluateRibbonPointLighting(pointInputs,pointConstants.CB());Check(!p.ribbonConsumer.pointReady&&p.ribbonConsumer.available&&shaderCompilations==pointCompilationsBefore,"endpoint shader failure is zero-light, local and latched until define/resource invalidation");
 auto oldGeneration=p.ribbonConsumer.generation;p.ribbonRuntime.resourceGeneration++;Check(!p.PrepareRibbonDraws(),"stale full resource identity rejects draw");p.ribbonRuntime.resourceGeneration=oldGeneration;
 p.PrepareRibbonConsumerResources();mapFailure=true;Check(!p.PrepareRibbonDraws(),"actual Map failure locally rejects Ribbon");mapFailure=false;Check(p.sortCapacity==0,"failed upload does not replace old sort buffers");
 GPUParticles failed;Init(failed);failed.EarlyPrepass();allocationFailure=true;failed.PrepareRibbonConsumerResources();allocationFailure=false;Check(!failed.ribbonConsumer.available,"bad_alloc consumer failure isolated");
 GPUParticles shader;Init(shader);shader.EarlyPrepass();shaderFailure=true;shader.PrepareRibbonConsumerResources();shaderFailure=false;Check(!shader.ribbonConsumer.available,"consumer shader null isolated");auto compilationCountBefore=shaderCompilations;shader.PrepareRibbonConsumerResources();Check(shaderCompilations==compilationCountBefore,"failed consumer generation never recompiles every frame");
 GPUParticles mixed;Init(mixed);mixed.emitters[0].ribbon.subdivisions=1;mixed.emitters[0].ribbon.historyCapacity=2;auto oldDefinition=mixed.emitters[0];oldDefinition.renderMode=GPUParticles::RenderMode::Billboard;oldDefinition.quota=4;mixed.emitters.push_back(oldDefinition);mixed.EarlyPrepass();mixed.PrepareRibbonConsumerResources();mixed.sortBuildCS=mixed.ribbonConsumer.sort;mixed.sortHistogramCS=mixed.sortBuildCS;mixed.sortScanCS=mixed.sortBuildCS;mixed.sortScatterCS=mixed.sortBuildCS;mixed.renderPS.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"RenderPS",{},"ps_5_0")));D3D11_BLEND_DESC blend{};blend.RenderTarget[0].RenderTargetWriteMask=15;DX::ThrowIfFailed(device->CreateBlendState(&blend,mixed.premultipliedBlendState.put()));mixed.BuildRenderGroups();mixed.CreateSortResources();auto* oldSlots=mixed.sortSlotBuffer.get();auto* oldBins=mixed.sortBinBuffer.get();Check(mixed.sortCapacity==4,"old group baseline exists before optional expansion");auto allocationsBefore=bufferAllocations;allocationFailure=true;Check(!mixed.PrepareRibbonDraws(),"actual shared sort expansion allocation failure rejects Ribbon");allocationFailure=false;Check(bufferAllocations>allocationsBefore,"fault reached actual shared sort buffer creation, not an earlier admission gate");Check(mixed.sortSlotBuffer.get()==oldSlots&&mixed.sortBinBuffer.get()==oldBins&&mixed.sortCapacity==4,"failed expansion preserves old lists and histogram identity");Check(mixed.renderGroups.size()==1&&mixed.renderGroups[0].totalEntries==4&&!mixed.renderGroups[0].hasRibbon,"failure rebuild keeps old effective-depth group");
 mixed.InvalidateRibbon(true);mixed.emitters[1].renderMode=GPUParticles::RenderMode::CrossBillboard;++globals::state->frameCount;mixed.EarlyPrepass();mixed.PrepareRibbonConsumerResources();mixed.sortBuildCS=mixed.ribbonConsumer.sort;mixed.sortHistogramCS=mixed.sortBuildCS;mixed.sortScanCS=mixed.sortBuildCS;mixed.sortScatterCS=mixed.sortBuildCS;mixed.renderPS.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"RenderPS",{},"ps_5_0")));mixed.crossEmitterBuffer=RibbonProduction::MakeBuffer(2,128,true,"cross-config-adapter");mixed.crossStateBuffer=RibbonProduction::MakeBuffer(1,32,false,"cross-state-adapter");auto* histogramBefore=mixed.sortBinBuffer.get();Check(mixed.PrepareRibbonDraws()&&mixed.renderGroups[0].hasRibbon&&mixed.renderGroups[0].hasCross,"mixed Ribbon-Cross preparation preserves one effective-depth group");Check(mixed.sortBinBuffer.get()==histogramBefore,"successful optional expansion reuses existing histogram");mapFailure=true;Check(mixed.BindRibbonDraw(6,2,UINT32_MAX,instances)&&instances==12,"mixed Cross b2 and Ribbon b3 bind preuploaded matching entries/P without Map");mapFailure=false;ComPtr<ID3D11Buffer> boundCross;context->VSGetConstantBuffers(2,1,&boundCross);Check(boundCross.Get()==mixed.ribbonConsumer.draws[0].crossConstants->CB(),"mixed group binds its own matching Cross constant identity");
 mixed.ribbonConsumer.ready=false;mixed.BuildRenderGroups();auto sizingAllocations=bufferAllocations;mixed.TestLegacySortSizing();Check(mixed.sortCapacity==6&&bufferAllocations==sizingAllocations,"actual next-frame Draw sizing never shrinks and reallocates healthy Ribbon sort capacity");
 mixed.ribbonConsumer.ready=true;mixed.settings.DepthSort=false;mixed.BuildRenderGroups();Check(mixed.renderGroups.size()==1&&!mixed.renderGroups[0].hasRibbon&&mixed.renderGroups[0].totalEntries==4&&mixed.renderGroups[0].emitters==std::vector<uint32_t>{1}&&mixed.emitters[1].blendMode==GPUParticles::BlendMode::Alpha,"DepthSort off omits Ribbon without changing the native emitter mode");mixed.settings.DepthSort=true;mixed.emitters[1].quota=600000;mixed.emitters[1].cross.planeCount=32;mixed.BuildRenderGroups();Check(mixed.renderGroups.size()==1&&!mixed.renderGroups[0].hasRibbon&&mixed.renderGroups[0].totalEntries==600000&&mixed.renderGroups[0].hasCross,"Ribbon P instance overflow strips only Ribbon and preserves unrestricted old Cross group");
 mixed.emitters[1].quota=4;mixed.emitters[1].cross.planeCount=2;mixed.ribbonConsumer.ready=false;mixed.BuildRenderGroups();auto cpuAllocationsBefore=cpuAllocationCount;failNextCpuAllocation=true;Check(!mixed.PrepareRibbonDraws(),"actual mixed group std::bad_alloc is locally caught");Check(cpuAllocationCount==cpuAllocationsBefore+1&&mixed.renderGroups.size()==1&&mixed.renderGroups[0].totalEntries==4&&!mixed.renderGroups[0].hasRibbon,"CPU failure restores native plan by move without any fallback allocation");
 Check(!p.meshRuntime&&!mixed.meshRuntime&&LegacyRegressionMesh::forbiddenOperations==0&&LegacyRegressionMesh::readinessVisits==0,"Ribbon consumer never creates or calls Mesh production");
 Check(GPUParticlesReloadTrace::observedMarks>0&&GPUParticlesReloadTrace::observedScopes>0&&GPUParticlesReloadTrace::activeScopes==0,"trace callsite observer balanced; not production logging validation");
 std::cout<<"PASS actual production consumer assertions="<<assertions<<'\\n';return 0;
}catch(const std::exception& error){std::cout<<"ASSERTION: "<<error.what()<<'\\n';return 1;}
'''
if '--plan-mutant' in sys.argv:
    render=(features/'GPUParticlesRibbonRender.h').read_text(encoding='utf-8')
    render=render.replace(' auto nativeGroups=std::move(renderGroups);','')
    old=' ribbonConsumer.ready=false;ribbonConsumer.available=false;renderGroups=std::move(nativeGroups);\n for(auto& group:renderGroups){uint32_t base=0;for(auto index:group.emitters){emitters[index].groupEntryBase=base;base+=emitters[index].quota;}}\n return false;'
    assert old in render
    render=render.replace(old,' ribbonConsumer.ready=false;ribbonConsumer.available=false;BuildRenderGroups();return false;')
    (out/'plan-rollback-mutant.h').write_text(render,encoding='utf-8')
    cpp=cpp.replace('#include "GPUParticlesRibbonRender.h"','#include "plan-rollback-mutant.h"')
(out/'ribbon_consumer_runtime.cpp').write_text(cpp,encoding='utf-8')
print('Generated actual production members/method adapters in',out)
