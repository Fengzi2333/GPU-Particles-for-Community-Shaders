// Standalone production-window regression. The runner supplies frozen, verbatim Draw methods.
// Named fixtures: admission, engine producers/fog property and Geometry::Execute (NOT the bridge).
#define NOMINMAX
#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <winrt/base.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <d3d11sdklayers.h>
#include "window_leaf.generated.inl"
#include "production/Features/GPUParticlesMeshDrawBindings.h"
#ifdef WINDOW_NEGATIVE_OM
#include "window_state_backup_negative.generated.h"
#else
#include "production/Features/GPUParticlesStateBackup.h"
#endif
#include "production/Features/GPUParticlesMeshLightingSources.h"
#ifdef WINDOW_NEGATIVE_DEPTH
#include "window_depth_resources_negative.generated.h"
#else
#include "production/Features/GPUParticlesMeshOpaqueDepth.h"
#endif
#include "production/Features/GPUParticlesMeshOpaqueFog.h"
#include "production/Features/GPUParticlesMeshGeometry.h"

namespace globals::d3d { inline ID3D11Device* device{}; inline ID3D11DeviceContext* context{}; }
namespace DX { inline void ThrowIfFailed(HRESULT value) { hr(value); } }
namespace Util {
void SetResourceName(ID3D11DeviceChild* resource,const char* format,...) {
 if(!resource)return; char name[512]{};va_list a;va_start(a,format);vsnprintf_s(name,sizeof(name),_TRUNCATE,format,a);va_end(a);
 hr(resource->SetPrivateData(WKPDID_D3DDebugObjectName,static_cast<UINT>(strlen(name)),name));
}
}
#include "production/Buffer.h"
#include "window_capture_boundary.generated.h"
#include "window_pixel_bindings.generated.inl"
#include "window_blend.generated.inl"
#include "window_snapshot.generated.inl"

static ComPtr<ID3DBlob> compile(const std::string& text,const char* entry,const char* profile) {
 ComPtr<ID3DBlob>b,e;auto r=D3DCompile(text.data(),text.size(),nullptr,nullptr,nullptr,entry,profile,D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_SKIP_OPTIMIZATION,0,&b,&e);
 if(FAILED(r)&&e)std::cerr<<static_cast<char*>(e->GetBufferPointer());hr(r);return b;
}
static void require(bool condition,const char* message) { if(!condition)throw std::runtime_error(message); }
struct Oracle {
 unsigned checks=0,failures=0,states=0,warnings=0,cases=0;std::ofstream report,pixels,debug,trace,raw;
 explicit Oracle(const std::string& out):report(out+"/assertions.csv"),pixels(out+"/pixels.csv"),debug(out+"/d3d-debug.txt"),trace(out+"/trace.txt"),raw(out+"/images.rgba32f",std::ios::binary) {
  report<<"case,category,label,pass,actual,expected\n";pixels<<std::setprecision(10)<<"case,x,y,r,g,b,a\n";trace<<std::unitbuf;
 }
 void check(bool value,const std::string& name,const std::string& category,const std::string& label,double actual=0,double expected=0) {
  ++checks;if(!value)++failures;report<<name<<','<<category<<','<<label<<','<<value<<','<<actual<<','<<expected<<'\n';
 }
 void expectNear(float actual,float expected,const std::string& name,const std::string& category,const std::string& label,float tolerance=4e-5f) {
  check(std::isfinite(actual)&&std::abs(actual-expected)<=tolerance,name,category,label,actual,expected);
 }
 void queue(ID3D11InfoQueue* q,const std::string& name) {
  unsigned count=0;for(UINT64 j=0;j<q->GetNumStoredMessages();++j){SIZE_T size=0;hr(q->GetMessage(j,nullptr,&size));std::vector<char>bytes(size);auto* m=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());hr(q->GetMessage(j,m,&size));debug<<name<<','<<m->Severity<<','<<m->ID<<','<<m->pDescription<<'\n';if(m->Severity<=D3D11_MESSAGE_SEVERITY_WARNING)++count;}
  warnings+=count;check(count==0,name,"debug","warning_error",count,0);q->ClearStoredMessages();
 }
 void image(const std::string& name,const std::vector<F>& image) {
  raw.write(reinterpret_cast<const char*>(image.data()),static_cast<std::streamsize>(image.size()*sizeof(F)));
  for(unsigned y:{4u,8u,12u})for(unsigned x:{3u,8u,12u}){const auto& v=image[y*16+x];pixels<<name<<','<<x<<','<<y<<','<<v.x<<','<<v.y<<','<<v.z<<','<<v.w<<'\n';}
 }
};
static Oracle* oracle{};
namespace logger { template<class...T> void warn(const char* message,const T&...) { if(oracle)oracle->trace<<"production-warning: "<<message<<'\n'; } }
struct FixtureFeature {bool loaded=false;ComPtr<ID3D11ShaderResourceView> texProbeArray;};
namespace globals::features { inline FixtureFeature ibl,screenSpaceGI,volumetricShadows,skylighting,inverseSquareLighting; }
namespace EngineFogFixture {
 struct Color{float red{},green{},blue{};};
 struct Property{Color nearColor{.1f,.2f,.3f},farColor{.1f,.2f,.3f};float nearDistance=0,farDistance=10,power=0,clamp=.4f;};
 struct Runtime{std::shared_ptr<Property> fogProperty=std::make_shared<Property>();};
 struct Scene{Runtime data;Runtime& GetRuntimeData(){return data;}};
 struct State{Scene scene;std::array<Scene*,1>shadowSceneNode{&scene};};
}
namespace globals {struct StateFixture{uint32_t frameCount=7;};inline StateFixture stateOwner;inline StateFixture* state=&stateOwner;}
namespace globals::game {inline EngineFogFixture::State fogOwner;inline EngineFogFixture::State* smState=&fogOwner;}
namespace ParticleShadowRuntime {inline uint64_t MeshSnapshotBytes(){return 0;}}

// All non-fault uploads call the production ConstantBuffer implementation (real Map/Unmap).
struct RecordingConstants {
 ConstantBuffer actual;unsigned calls=0,failAt=0;std::function<void()> after;
 static D3D11_BUFFER_DESC Exact(unsigned bytes){auto desc=ConstantBufferDesc(bytes);desc.ByteWidth=bytes;return desc;}
 explicit RecordingConstants(unsigned bytes):actual(Exact(bytes),"MeshOpaqueWindow::Constants"){}
 ID3D11Buffer* CB()const{return actual.CB();}
 template<class T>void Update(const T& value){if(++calls==failAt)throw std::runtime_error("named CB pre-upload checkpoint");actual.Update(value);if(after)after();}
};
struct FixtureStates {std::unique_ptr<Buffer> meta,state;ID3D11ShaderResourceView* MetaSRV(){return meta->srv.get();}ID3D11ShaderResourceView* StateSRV(){return state->srv.get();}};
struct FixtureRenderBuffer {std::unique_ptr<Buffer> value;ID3D11ShaderResourceView* SRV(){return value->srv.get();}};
// Transparent telemetry facade forwards every real allocation/copy/clear/query to production.
struct RecordingDepth {
 GPUParticlesMesh::Opaque::DepthResources actual;std::array<unsigned,2> begins{};unsigned polls=0,success=0;ID3D11ShaderResourceView* expectedDepthSlot{};
 uint64_t ResidentBytes()const{return actual.ResidentBytes();}
 void Poll(ID3D11DeviceContext* c){++polls;actual.Poll(c);}
 bool Begin(ID3D11Device* d,ID3D11DeviceContext* c,ID3D11DepthStencilView* source,ID3D11RenderTargetView* target,bool scene,D3D11_COMPARISON_FUNC comparison,uint64_t budget,std::string& error){
  ++begins[scene?1:0];ComPtr<ID3D11ShaderResourceView>bound;c->PSGetShaderResources(17,1,&bound);require(bound.Get()==expectedDepthSlot,"single-pass Opaque must preserve the original PS t17 identity before Begin");
  const bool ok=actual.Begin(d,c,source,target,scene,comparison,budget,error);if(ok){++success;ComPtr<ID3D11Resource>resource;actual.View(scene)->GetResource(&resource);ComPtr<ID3D11Texture2D>texture;hr(resource.As(&texture));D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);require(desc.BindFlags==D3D11_BIND_DEPTH_STENCIL,"private single-pass clone owns no shader-resource binding");}return ok;
 }
 ID3D11DepthStencilView* View(bool scene)const{return actual.View(scene);}ID3D11DepthStencilView* ReadOnlyView(bool scene)const{return actual.ReadOnlyView(scene);}
 ID3D11DepthStencilState* WriteState()const{return actual.WriteState();}ID3D11BlendState* BlendState()const{return actual.BlendState();}
};
struct FixtureGeometry {
 // Test-only publication scope-exit checkpoint. With valid input and no preparation fault, the
 // verbatim DrawMeshGroup has already submitted its real DrawInstancedIndirect before this exits.
 // This is not a driver exception or a production GeometryPublication destructor contract.
 struct Result{ID3D11ShaderResourceView*triangleReferences{};ID3D11Buffer*indirectArguments{};bool submitted=false;FixtureGeometry* checkpoint{};unsigned call=0;~Result()noexcept(false){if(checkpoint&&checkpoint->exitFailAt==call&&std::uncaught_exceptions()==0){checkpoint->exitFailAt=0;++checkpoint->exitFaults;throw std::runtime_error("named Geometry publication scope-exit after real draw");}}};
 std::unique_ptr<Buffer> references;ComPtr<ID3D11Buffer> arguments;unsigned calls=0,failAt=0,invalidations=0,colorCalls=0,exitFailAt=0,exitFaults=0;
 std::function<void(unsigned)> observe;
 Result Execute(ID3D11ShaderResourceView* entries,ID3D11ShaderResourceView*,ID3D11ShaderResourceView*,const GPUParticlesMesh::Geometry::Constants& constants,uint32_t frame){
  ++calls;require(entries&&constants.entryCount==1&&constants.outputCapacity==1&&constants.epoch==constants.expectedEpoch&&frame==globals::state->frameCount,"named Geometry fixture input contract");
  if(observe)observe(calls);if(calls==failAt)throw std::runtime_error("named Geometry Execute checkpoint");return {references->srv.get(),arguments.Get(),true,this,calls};
 }
 void Invalidate(){++invalidations;}
};
struct WindowRuntimeFixture {
 bool committed=true,opaqueRequested=true,opaqueFailureLogged=false;uint32_t bridgeEntries=2,bridgeTriangles=2,bridgeEpoch=0;uint64_t generation=0x100000001ull;
 struct Limits{uint64_t trianglesPerGroup=8,gpuPeakBytes=1ull<<24;}limits;
 std::map<uint32_t,std::unique_ptr<Buffer>>additiveLists;std::unique_ptr<Buffer>descriptorBuffer,vertices,triangles,draws,surfaces;
 std::unique_ptr<FixtureStates>states;struct Atlas{struct Array{ComPtr<ID3D11ShaderResourceView>view;};std::array<Array,7>arrays;}atlas;
 std::map<uint32_t,winrt::com_ptr<ID3D11VertexShader>>vertexShaders;std::map<uint32_t,winrt::com_ptr<ID3D11PixelShader>>pixelShaders,opaquePixelShaders;
 winrt::com_ptr<ID3D11SamplerState>sampler;winrt::com_ptr<ID3D11RasterizerState>rasterizer;
 std::unique_ptr<RecordingConstants>opaqueFog,publication,lighting;GPUParticlesMesh::FrozenPointInputs point;std::vector<U>drawRows;
 RecordingDepth opaqueDepth;FixtureGeometry geometry;
 uint64_t ActualGpuBytes()const{return opaqueDepth.ResidentBytes()+4096;}uint64_t RetainedBytes()const{return 0;}
};
struct GPUParticles {
 #include "window_enums.generated.inl"
 struct EmitterDefinition{RenderMode renderMode=RenderMode::Mesh;BlendMode blendMode=BlendMode::Opaque;uint32_t quota=1;bool scene=true;};
 struct RenderGroup{BlendMode blendMode=BlendMode::Opaque;bool hasCross=false,hasRibbon=false,hasMesh=true,occlude=true;std::vector<uint32_t>emitters;uint32_t totalEntries=1;uint64_t meshTriangles=1;};
 struct Settings{bool DepthSort=false;int DepthFuncMode=0;}settings;
 std::unique_ptr<WindowRuntimeFixture>meshRuntime;std::vector<EmitterDefinition>emitters;uint32_t bufferCapacity=2;uint64_t meshMainGeneration=0x100000029ull;bool particlePoolRebuildPending=false;
 struct Timing{uint32_t frameIndex=7;}updateTiming;
 std::unique_ptr<Buffer>particleBuffer,sortSortedSlotBuffer;std::unique_ptr<FixtureRenderBuffer>emitterRenderDataBuffer;std::unique_ptr<RecordingConstants>perFrameCB;
 winrt::com_ptr<ID3D11SamplerState>linearClampSampler;
 struct Ribbon{std::unique_ptr<Buffer>segments;}ribbonRuntime;
 mutable unsigned sortQueries=0,legacyCalls=0;bool MeshReady(uint32_t index)const{return index<emitters.size()&&meshRuntime&&meshRuntime->committed;}
 bool EmitterOccluded(const EmitterDefinition& e)const{return e.scene;}
 bool SortResourcesUsable(uint32_t)const{++sortQueries;return true;}
 bool BindMeshLegacyGeometry(const RenderGroup&,uint32_t&){++legacyCalls;return false;}
 bool DrawMeshGroup(const RenderGroup&,bool,ParticleLighting::Frame&);
 ID3D11DepthStencilView* DrawOpaqueMeshes(ID3D11RenderTargetView*,ID3D11DepthStencilView*,ParticleLighting::Frame&);
};
#ifdef WINDOW_NEGATIVE_OFF
#include "window_methods_negative_off.generated.inl"
#else
#include "window_methods.generated.inl"
#endif

struct ReflectedConstants {
 struct Field{unsigned slot,offset;};D3D&g;ComPtr<ID3D11ShaderReflection>reflection;std::array<std::vector<unsigned>,14>data;std::array<ComPtr<ID3D11Buffer>,14>buffers;std::ofstream fields;
 ReflectedConstants(D3D& device,const std::vector<char>& bytes,const std::string& out):g(device),fields(out+"/reflection.csv"){
  hr(D3DReflect(bytes.data(),bytes.size(),IID_PPV_ARGS(&reflection)));for(auto&value:data)value.resize(16384);fields<<"variable,member,slot,offset\n";
 }
 Field find(const char* name,const char* member=nullptr){D3D11_SHADER_DESC shader{};hr(reflection->GetDesc(&shader));for(unsigned i=0;i<shader.ConstantBuffers;++i){auto*cb=reflection->GetConstantBufferByIndex(i);D3D11_SHADER_BUFFER_DESC desc{};hr(cb->GetDesc(&desc));D3D11_SHADER_INPUT_BIND_DESC binding{};hr(reflection->GetResourceBindingDescByName(desc.Name,&binding));for(unsigned j=0;j<desc.Variables;++j){auto*v=cb->GetVariableByIndex(j);D3D11_SHADER_VARIABLE_DESC variable{};hr(v->GetDesc(&variable));if(std::string(variable.Name).find(name)==std::string::npos)continue;unsigned offset=variable.StartOffset;if(member){D3D11_SHADER_TYPE_DESC type{};hr(v->GetType()->GetMemberTypeByName(member)->GetDesc(&type));offset+=type.Offset;}fields<<name<<','<<(member?member:"")<<','<<binding.BindPoint<<','<<offset<<'\n';return {binding.BindPoint,offset};}}throw std::runtime_error(std::string("missing reflected field ")+name);}
 template<class T>void set(Field field,const T& value){require(field.slot<14&&field.offset+sizeof(T)<=65536,"reflection bounds");memcpy(reinterpret_cast<char*>(data[field.slot].data())+field.offset,&value,sizeof(T));}
 void flush(){for(unsigned slot=0;slot<14;++slot){if(!buffers[slot])buffers[slot]=g.buffer(data[slot].data(),65536,D3D11_BIND_CONSTANT_BUFFER);else g.c->UpdateSubresource(buffers[slot].Get(),0,nullptr,data[slot].data(),0,0);}}
};
static std::unique_ptr<Buffer> input(const void* data,unsigned count,unsigned stride) {
 auto desc=StructuredBufferDesc<unsigned>(uint64_t(count),false,false);desc.ByteWidth=count*stride;desc.StructureByteStride=stride;
 D3D11_SUBRESOURCE_DATA init{data,0,0};auto buffer=std::make_unique<Buffer>(desc,&init,"MeshOpaqueWindow::Input");D3D11_SHADER_RESOURCE_VIEW_DESC view{};view.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;view.Buffer.NumElements=count;buffer->CreateSRV(view);return buffer;
}
static std::vector<unsigned char> textureBytes(D3D& g,ID3D11Resource* resource,unsigned rowBytes) {
 ComPtr<ID3D11Texture2D>texture;hr(resource->QueryInterface(IID_PPV_ARGS(&texture)));D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);desc.BindFlags=desc.MiscFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
 ComPtr<ID3D11Texture2D>staging;hr(g.d->CreateTexture2D(&desc,nullptr,&staging));g.c->CopyResource(staging.Get(),texture.Get());D3D11_MAPPED_SUBRESOURCE map{};hr(g.c->Map(staging.Get(),0,D3D11_MAP_READ,0,&map));std::vector<unsigned char> bytes(rowBytes*desc.Height);for(unsigned y=0;y<desc.Height;++y)memcpy(bytes.data()+y*rowBytes,static_cast<unsigned char*>(map.pData)+y*map.RowPitch,rowBytes);g.c->Unmap(staging.Get(),0);return bytes;
}
static std::vector<F> colorRead(D3D&g,ID3D11Texture2D* texture){auto bytes=textureBytes(g,texture,16*16);std::vector<F>image(256);memcpy(image.data(),bytes.data(),bytes.size());return image;}
static std::vector<float> depthRead(D3D&g,ID3D11DepthStencilView* dsv){ComPtr<ID3D11Resource>resource;dsv->GetResource(&resource);auto bytes=textureBytes(g,resource.Get(),16*8);std::vector<float>depth(256);for(unsigned i=0;i<256;++i)memcpy(&depth[i],bytes.data()+i*8,4);return depth;}
static std::vector<unsigned char> sourceRead(D3D&g,ID3D11DepthStencilView* dsv){ComPtr<ID3D11Resource>resource;dsv->GetResource(&resource);return textureBytes(g,resource.Get(),16*8);}
static U publicationRead(D3D&g,ID3D11Buffer* source){D3D11_BUFFER_DESC desc{};source->GetDesc(&desc);require(desc.ByteWidth==16,"b8 remains exactly 16 bytes");desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer>read;hr(g.d->CreateBuffer(&desc,nullptr,&read));g.c->CopyResource(read.Get(),source);D3D11_MAPPED_SUBRESOURCE mapped{};hr(g.c->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped));U value;memcpy(&value,mapped.pData,16);g.c->Unmap(read.Get(),0);return value;}

int main(int argc,char**argv)try {
 if(argc!=3)throw std::runtime_error("binaries new-output-directory required");const std::string bin=argv[1],out=argv[2];Oracle evidence(out);oracle=&evidence;
 D3D g;g.c.Reset();g.d.Reset();D3D_FEATURE_LEVEL level;hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&g.d,&level,&g.c));ComPtr<ID3D11InfoQueue>queue;hr(g.d.As(&queue));globals::d3d::device=g.d.Get();globals::d3d::context=g.c.Get();
 #include "window_sentinels.generated.inl"
 ComPtr<ID3D11ClassInstance>pixelInstance;hr(link->CreateClassInstance("ValueClass",1,0,0,0,&pixelInstance));
 auto compute=compile(common+"RWStructuredBuffer<float>o:register(u0);[numthreads(1,1,1)]void compute(uint3 id:SV_DispatchThreadID){o[id.x]=selected.Value();}","compute","cs_5_0");ComPtr<ID3D11ComputeShader>cs;hr(g.d->CreateComputeShader(compute->GetBufferPointer(),compute->GetBufferSize(),link.Get(),&cs));
 D3D11_SAMPLER_DESC neutralDesc{};neutralDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;neutralDesc.AddressU=neutralDesc.AddressV=neutralDesc.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;neutralDesc.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState>neutralSampler;hr(g.d->CreateSamplerState(&neutralDesc,&neutralSampler));
 auto cb=g.buffer(nullptr,65536,D3D11_BIND_CONSTANT_BUFFER),vertexBuffer=g.buffer(nullptr,128,D3D11_BIND_VERTEX_BUFFER);auto sentinelSRV=g.srv(&data,1,16);
 std::array<ComPtr<ID3D11UnorderedAccessView>,11>uavs;for(auto&u:uavs){auto b=g.buffer(&data,16,D3D11_BIND_UNORDERED_ACCESS,16);hr(g.d->CreateUnorderedAccessView(b.Get(),nullptr,&u));}
 D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=16;td.ArraySize=td.MipLevels=1;td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;
 ComPtr<ID3D11Texture2D>sentinelTarget,target;hr(g.d->CreateTexture2D(&td,nullptr,&sentinelTarget));hr(g.d->CreateTexture2D(&td,nullptr,&target));ComPtr<ID3D11RenderTargetView>sentinelRTV,rtv;hr(g.d->CreateRenderTargetView(sentinelTarget.Get(),nullptr,&sentinelRTV));hr(g.d->CreateRenderTargetView(target.Get(),nullptr,&rtv));
 // Named parent-window sprite atlas: old PS retains a Texture2DArray declaration even on Mesh branches.
 D3D11_TEXTURE2D_DESC spriteDesc=td;spriteDesc.Width=spriteDesc.Height=1;spriteDesc.BindFlags=D3D11_BIND_SHADER_RESOURCE;F white{1,1,1,1};D3D11_SUBRESOURCE_DATA spriteInit{&white,16,16};ComPtr<ID3D11Texture2D>spriteTexture;hr(g.d->CreateTexture2D(&spriteDesc,&spriteInit,&spriteTexture));D3D11_SHADER_RESOURCE_VIEW_DESC spriteViewDesc{};spriteViewDesc.Format=spriteDesc.Format;spriteViewDesc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;spriteViewDesc.Texture2DArray.MipLevels=spriteViewDesc.Texture2DArray.ArraySize=1;ComPtr<ID3D11ShaderResourceView>spriteView;hr(g.d->CreateShaderResourceView(spriteTexture.Get(),&spriteViewDesc,&spriteView));
 td.Format=DXGI_FORMAT_R32G8X24_TYPELESS;td.BindFlags=D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE;
 ComPtr<ID3D11Texture2D>sourceDepth;hr(g.d->CreateTexture2D(&td,nullptr,&sourceDepth));D3D11_DEPTH_STENCIL_VIEW_DESC dv{};dv.Format=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;dv.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;ComPtr<ID3D11DepthStencilView>sourceWritable,sourceDSV;hr(g.d->CreateDepthStencilView(sourceDepth.Get(),&dv,&sourceWritable));dv.Flags=D3D11_DSV_READ_ONLY_DEPTH|D3D11_DSV_READ_ONLY_STENCIL;hr(g.d->CreateDepthStencilView(sourceDepth.Get(),&dv,&sourceDSV));
 D3D11_SHADER_RESOURCE_VIEW_DESC sdv{};sdv.Format=DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;sdv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sdv.Texture2D.MipLevels=1;ComPtr<ID3D11ShaderResourceView>sourceSRV;hr(g.d->CreateShaderResourceView(sourceDepth.Get(),&sdv,&sourceSRV));
 D3D11_BLEND_DESC bd{};bd.RenderTarget[0].RenderTargetWriteMask=15;bd.RenderTarget[0].BlendEnable=true;bd.RenderTarget[0].SrcBlend=D3D11_BLEND_BLEND_FACTOR;bd.RenderTarget[0].DestBlend=D3D11_BLEND_INV_BLEND_FACTOR;bd.RenderTarget[0].BlendOp=D3D11_BLEND_OP_ADD;bd.RenderTarget[0].SrcBlendAlpha=D3D11_BLEND_ONE;bd.RenderTarget[0].DestBlendAlpha=D3D11_BLEND_ZERO;bd.RenderTarget[0].BlendOpAlpha=D3D11_BLEND_OP_ADD;ComPtr<ID3D11BlendState>blend;hr(g.d->CreateBlendState(&bd,&blend));
 D3D11_DEPTH_STENCIL_DESC dd{};dd.DepthEnable=true;dd.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;dd.DepthFunc=D3D11_COMPARISON_GREATER;dd.StencilEnable=true;dd.StencilReadMask=dd.StencilWriteMask=255;dd.FrontFace=dd.BackFace={D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_COMPARISON_ALWAYS};ComPtr<ID3D11DepthStencilState>sentinelDepth;hr(g.d->CreateDepthStencilState(&dd,&sentinelDepth));dd.StencilEnable=false;dd.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;ComPtr<ID3D11DepthStencilState>legacyDepth;hr(g.d->CreateDepthStencilState(&dd,&legacyDepth));
 std::array<ComPtr<ID3D11BlendState>,3>legacyBlends;for(unsigned mode=0;mode<3;++mode){auto desc=ProductionBlend(mode);hr(g.d->CreateBlendState(&desc,&legacyBlends[mode]));}
 auto vertexBytes=load(bin+"/mesh-vs.bin"),pixelBytes=load(bin+"/opaque-ps.bin"),skyBytes=load(bin+"/opaque-sky-ps.bin"),legacyBytes=load(bin+"/legacy-ps.bin"),legacyPremult=load(bin+"/legacy-premult-ps.bin");
 ComPtr<ID3D11VertexShader>sharedVS;ComPtr<ID3D11PixelShader>sharedOpaque,sharedOpaqueSky,sharedOld,sharedOldPremult;
 hr(g.d->CreateVertexShader(vertexBytes.data(),vertexBytes.size(),nullptr,&sharedVS));hr(g.d->CreatePixelShader(pixelBytes.data(),pixelBytes.size(),nullptr,&sharedOpaque));hr(g.d->CreatePixelShader(skyBytes.data(),skyBytes.size(),nullptr,&sharedOpaqueSky));hr(g.d->CreatePixelShader(legacyBytes.data(),legacyBytes.size(),nullptr,&sharedOld));hr(g.d->CreatePixelShader(legacyPremult.data(),legacyPremult.size(),nullptr,&sharedOldPremult));
 ReflectedConstants constants(g,pixelBytes,out);constants.set(constants.find("FrameCountAlwaysActive"),7u);constants.set(constants.find("CameraData"),F{1,.1f,1,1});constants.set(constants.find("BufferDim"),F{16,16,1.f/16,1.f/16});
 for(auto member:{"enableLinearLighting","isDirLightLinear"})constants.set(constants.find("linearLightingSettings",member),1u);
 for(auto member:{"ambientGamma","ambientMult","lightGamma","directionalLightMult","pointLightMult","dirLightMult","fogGamma","fogAlphaGamma"})constants.set(constants.find("linearLightingSettings",member),1.f);
 constants.set(constants.find("FrameParams"),F{0,1,1,0});std::array<float,16>identity{};for(unsigned i=0;i<4;++i)identity[i*5]=1;constants.set(constants.find("CameraViewProj"),identity);
 auto ehfEnabled=constants.find("exponentialHeightFogSettings","enabled");constants.set(ehfEnabled,0u);constants.set(constants.find("exponentialHeightFogSettings","fogDensity"),50.f);constants.set(constants.find("exponentialHeightFogSettings","fogHeightFalloff"),0.f);constants.set(constants.find("exponentialHeightFogSettings","originalFogColorAmount"),1.f);constants.flush();
 MeshCaptureBoundary::common.constants={constants.buffers[5],constants.buffers[6],constants.buffers[12]};globals::features::dynamicCubemaps.publication.complete=false;globals::features::lightLimitFix.loaded=false;
 auto setup=[&](){g.c->ClearState();set();auto*inst=pixelInstance.Get();g.c->PSSetShader(ps.Get(),&inst,1);auto*b=cb.Get();for(unsigned slot:{9u,12u})g.c->PSSetConstantBuffers(slot,1,&b);for(unsigned slot=0;slot<2;++slot)g.c->CSSetConstantBuffers(slot,1,&b);auto*s=sentinelSRV.Get();for(unsigned slot=0;slot<19;++slot)g.c->PSSetShaderResources(slot,1,&s);auto*sprite=spriteView.Get();g.c->PSSetShaderResources(0,1,&sprite);auto*sourceView=sourceSRV.Get();g.c->PSSetShaderResources(17,1,&sourceView);for(unsigned slot:{30u,31u,50u,60u,61u,62u,63u,64u,65u,76u,77u,98u})g.c->PSSetShaderResources(slot,1,&s);for(unsigned slot=0;slot<4;++slot)g.c->CSSetShaderResources(slot,1,&s);auto*sam=s2.Get();for(unsigned slot:{0u,1u,3u})g.c->PSSetSamplers(slot,1,&sam);auto*vb=vertexBuffer.Get();UINT stride=16,offset=4;g.c->IASetVertexBuffers(0,1,&vb,&stride,&offset);D3D11_VIEWPORT vp{0,0,16,16,0,1};g.c->RSSetViewports(1,&vp);auto*i=instance.Get();g.c->CSSetShader(cs.Get(),&i,1);ID3D11UnorderedAccessView* cu[4]={uavs[0].Get(),uavs[1].Get(),uavs[2].Get(),uavs[3].Get()};g.c->CSSetUnorderedAccessViews(0,4,cu,nullptr);ID3D11UnorderedAccessView*ou[7]={uavs[4].Get(),uavs[5].Get(),uavs[6].Get(),uavs[7].Get(),uavs[8].Get(),uavs[9].Get(),uavs[10].Get()};auto*rt=sentinelRTV.Get();g.c->OMSetRenderTargetsAndUnorderedAccessViews(1,&rt,sourceDSV.Get(),1,7,ou,nullptr);float factors[4]={.2f,.3f,.4f,.5f};g.c->OMSetBlendState(blend.Get(),factors,0x13579bdf);g.c->OMSetDepthStencilState(sentinelDepth.Get(),37);};
 // Fill a source scene with a left half occluder, right half far depth and nonzero stencil.
 auto fillSource=[&](bool reverse){g.c->ClearState();struct DS{float depth;unsigned stencil;}pixels[256];for(unsigned y=0;y<16;++y)for(unsigned x=0;x<16;++x)pixels[y*16+x]={reverse?(x<8?.8f:0.f):(x<8?.2f:1.f),0x5au};D3D11_TEXTURE2D_DESC desc{};sourceDepth->GetDesc(&desc);D3D11_SUBRESOURCE_DATA init{pixels,sizeof(DS)*16,0};ComPtr<ID3D11Texture2D>upload;hr(g.d->CreateTexture2D(&desc,&init,&upload));g.c->CopyResource(sourceDepth.Get(),upload.Get());};
 std::array<Particle,2>particles{};std::array<Render,2>renders{};std::array<EmitterGpu,2>metadata{};std::array<State,2>states{};std::array<U,2>draws{};std::array<SurfaceGpu,2>surfaces{};Frame frame{};
 auto build=[&](bool reverseOrder,bool scene,bool reverseDepth=false,bool reverseTriangle=false){
  GPUParticles value;value.emitters.resize(2);for(auto&e:value.emitters)e.scene=scene;value.meshRuntime=std::make_unique<WindowRuntimeFixture>();auto&r=*value.meshRuntime;r.drawRows.resize(2);value.settings.DepthFuncMode=reverseDepth?1:0;
  for(unsigned i=0;i<2;++i){const bool nearest=bool(i)==reverseOrder;particles[i]={{0,0,reverseDepth?(nearest?.7f:.3f):(nearest?.3f:.7f)},.25f,{0,0,0},1,1,{1,1,1},i,{}};renders[i]={};for(auto&s:renders[i].sizes)s={1,0,0,0};for(auto&c:renders[i].colors)c={1,1,1,.5f};renders[i].soft={8,8,0,0};Config config;config.valid=true;metadata[i]=BuildEmitterGpu(config,{0,0,0,1},i,1,i,i,r.generation,7,static_cast<uint32_t>(value.meshMainGeneration));states[i]={{0,0,0,1},{0,0,0,1},{0,0,0},1};draws[i]={0,1,nearest?0u:1u,1};r.drawRows[i]=draws[i];unsigned slot=i;r.additiveLists[i]=input(&slot,1,4);}
  surfaces[0]={};surfaces[0].baseOpacity={.6f,.15f,.2f,.2f};surfaces[0].emission={.1f,.05f,.02f,0};surfaces[0].channelsAndFlags.w=3;surfaces[1]={};surfaces[1].baseOpacity={.1f,.6f,.2f,.8f};surfaces[1].emission={.02f,.04f,.1f,0};surfaces[1].channelsAndFlags.w=3;
  value.particleBuffer=input(particles.data(),2,64);value.emitterRenderDataBuffer=std::make_unique<FixtureRenderBuffer>();value.emitterRenderDataBuffer->value=input(renders.data(),2,272);
  r.states=std::make_unique<FixtureStates>();r.states->meta=input(metadata.data(),2,192);r.states->state=input(states.data(),2,48);r.draws=input(draws.data(),2,16);r.surfaces=input(surfaces.data(),2,112);U desc{};r.descriptorBuffer=input(&desc,1,16);
  Vertex vertices[]={{{-1,-1,0},{0,0,1},{0,0},{1,0,0,1},{1,1,1,.25f}},{{-1,3,0},{0,0,1},{0,1},{1,0,0,1},{1,1,1,.25f}},{{3,-1,0},{0,0,1},{1,0},{1,0,0,1},{1,1,1,.25f}}};r.vertices=input(vertices,3,64);U triangle=reverseTriangle?U{2,1,0,0}:U{0,1,2,0};r.triangles=input(&triangle,1,16);std::array<unsigned,2>reference{0,0};r.geometry.references=input(reference.data(),1,8);
  D3D11_BUFFER_DESC args{};args.ByteWidth=16;args.MiscFlags=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;std::array<unsigned,4>a{3,1,0,0};D3D11_SUBRESOURCE_DATA ai{a.data(),0,0};hr(g.d->CreateBuffer(&args,&ai,&r.geometry.arguments));
  winrt::com_ptr<ID3D11VertexShader>vertex;vertex.copy_from(sharedVS.Get());r.vertexShaders.emplace(0,std::move(vertex));winrt::com_ptr<ID3D11PixelShader>pixel,old,oldPre;pixel.copy_from(sharedOpaque.Get());old.copy_from(sharedOld.Get());oldPre.copy_from(sharedOldPremult.Get());r.opaquePixelShaders.emplace(0,std::move(pixel));winrt::com_ptr<ID3D11PixelShader>sky;sky.copy_from(sharedOpaqueSky.Get());r.opaquePixelShaders.emplace(32,std::move(sky));r.pixelShaders.emplace(0,std::move(old));r.pixelShaders.emplace(2,std::move(oldPre));
  r.publication=std::make_unique<RecordingConstants>(64);r.lighting=std::make_unique<RecordingConstants>(16);r.opaqueFog=std::make_unique<RecordingConstants>(64);value.perFrameCB=std::make_unique<RecordingConstants>(304);frame={};reinterpret_cast<unsigned*>(&frame.timing)[2]=7;for(auto&m:frame.matrix)for(int i=0;i<4;++i)m[i*5]=1;value.perFrameCB->Update(frame);
  D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.FrontCounterClockwise=true;raster.DepthClipEnable=true;hr(g.d->CreateRasterizerState(&raster,r.rasterizer.put()));r.sampler.copy_from(s4.Get());value.linearClampSampler.copy_from(neutralSampler.Get());
  return value;
 };
 std::ofstream mismatches(out+"/state-mismatches.csv");mismatches<<"path,state,expected,actual\n";unsigned sequence=0,totalGeometry=0,totalBegin=0;UINT64 lastOpaqueVertices=0;
 auto invoke=[&](GPUParticles&v,const std::string&name,F background){
  auto&r=*v.meshRuntime;r.opaqueDepth.expectedDepthSlot=sourceSRV.Get();const unsigned startGeometry=r.geometry.calls,startBegin=r.opaqueDepth.begins[0]+r.opaqueDepth.begins[1];setup();auto*emitterView=v.emitterRenderDataBuffer->SRV();g.c->PSSetShaderResources(1,1,&emitterView);evidence.queue(queue.Get(),name+"_setup");WindowSnapshot before(g.c.Get());g.c->ClearRenderTargetView(rtv.Get(),&background.x);
  D3D11_QUERY_DESC qd{D3D11_QUERY_PIPELINE_STATISTICS,0};ComPtr<ID3D11Query>stats;hr(g.d->CreateQuery(&qd,&stats));g.c->Begin(stats.Get());ParticleLighting::Frame lighting(globals::state->frameCount);auto*result=v.DrawOpaqueMeshes(rtv.Get(),sourceDSV.Get(),lighting);g.c->End(stats.Get());
  WindowSnapshot after(g.c.Get());unsigned mismatch=before.compare(after,mismatches,sequence++);evidence.states+=static_cast<unsigned>(before.state.size());evidence.check(mismatch==0,name,"state","complete_Get_restore",mismatch,0);
  auto image=colorRead(g,target.Get());evidence.image(name,image);D3D11_QUERY_DATA_PIPELINE_STATISTICS statistics{};while(g.c->GetData(stats.Get(),&statistics,sizeof(statistics),0)==S_FALSE)Sleep(1);lastOpaqueVertices=statistics.IAVertices;evidence.trace<<name<<" bridge="<<r.geometry.calls<<" beginOn="<<r.opaqueDepth.begins[1]<<" beginOff="<<r.opaqueDepth.begins[0]<<" IAVertices="<<statistics.IAVertices<<" PSInvocations="<<statistics.PSInvocations<<" return="<<result<<'\n';
  evidence.check(statistics.IAVertices<=uint64_t(r.geometry.calls-startGeometry)*3,name,"draw","no_extra_or_fallback_draw",double(statistics.IAVertices),double((r.geometry.calls-startGeometry)*3));if(!r.geometry.failAt&&!r.publication->failAt&&!r.lighting->failAt)evidence.check(statistics.IAVertices==uint64_t(r.geometry.calls-startGeometry)*3,name,"draw","actual_indirect_vertices_exact",double(statistics.IAVertices),double((r.geometry.calls-startGeometry)*3));evidence.check(v.legacyCalls==0&&!v.particlePoolRebuildPending&&r.committed,name,"fallback","opaque_not_transparent_or_rebuild");evidence.check(v.sortQueries==0,name,"sort","opaque_sorted_false",v.sortQueries,0);evidence.queue(queue.Get(),name);++evidence.cases;totalGeometry+=r.geometry.calls-startGeometry;totalBegin+=r.opaqueDepth.begins[0]+r.opaqueDepth.begins[1]-startBegin;return std::pair{result,image};
 };
 auto phases=[&](GPUParticles&v,const std::string&name){auto&r=*v.meshRuntime;r.geometry.observe=[&,name](unsigned){ComPtr<ID3D11DepthStencilState>ds;UINT stencil;g.c->OMGetDepthStencilState(&ds,&stencil);D3D11_DEPTH_STENCIL_DESC depth{};if(ds)ds->GetDesc(&depth);ComPtr<ID3D11BlendState>bs;float factors[4];UINT mask;g.c->OMGetBlendState(&bs,factors,&mask);D3D11_BLEND_DESC blend{};if(bs)bs->GetDesc(&blend);ComPtr<ID3D11ShaderResourceView>srv;g.c->PSGetShaderResources(17,1,&srv);ComPtr<ID3D11DepthStencilView>dsv;g.c->OMGetRenderTargets(0,nullptr,&dsv);D3D11_DEPTH_STENCIL_VIEW_DESC desc{};if(dsv)dsv->GetDesc(&desc);++r.geometry.colorCalls;ComPtr<ID3D11SamplerState>activeSampler;g.c->PSGetSamplers(0,1,&activeSampler);evidence.check(activeSampler.Get()==v.linearClampSampler.get(),name,"phase","opaque_s0_explicit_neutral_identity");
  evidence.check(ds&&depth.DepthEnable&&depth.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ALL,name,"phase","single_color_depth_write_ALL");evidence.check(bs&&!blend.RenderTarget[0].BlendEnable&&blend.RenderTarget[0].RenderTargetWriteMask==15,name,"phase","single_color_blend_disabled_all_channels");evidence.check(dsv&&!(desc.Flags&D3D11_DSV_READ_ONLY_DEPTH),name,"phase","single_color_writable_DSV");evidence.check(srv.Get()==sourceSRV.Get(),name,"phase","original_t17_never_replaced_or_cleared");};};
 const F backgrounds[2]={{.03f,.08f,.12f,.4f},{.8f,.3f,.7f,.9f}};const F object{.7f,.2f,.22f,1};
 std::vector<F>reference;
 for(unsigned reversed=0;reversed<2;++reversed)for(unsigned scene=0;scene<2;++scene)for(unsigned order=0;order<2;++order)for(unsigned fog=0;fog<2;++fog)for(unsigned bg=0;bg<2;++bg){
  const std::string name="opaque_"+std::to_string(reversed)+std::to_string(scene)+std::to_string(order)+std::to_string(fog)+std::to_string(bg);fillSource(bool(reversed));auto original=sourceRead(g,sourceDSV.Get());auto v=build(bool(order),bool(scene),bool(reversed));phases(v,name);globals::game::fogOwner.scene.data.fogProperty->clamp=fog?.4f:0.f;constants.set(ehfEnabled,0u);constants.flush();auto [returned,image]=invoke(v,name,backgrounds[bg]);auto&r=*v.meshRuntime;
  evidence.check(bool(returned)==bool(scene),name,"depth","On_return_private_Off_no_publish");evidence.check(r.opaqueDepth.begins[scene?1:0]==1&&r.opaqueDepth.begins[scene?0:1]==0,name,"begin","one_Begin_per_used_mode");evidence.check(r.geometry.calls==2&&r.geometry.colorCalls==2,name,"draw","two_batch_single_color_depth_pass",r.geometry.calls,2);evidence.check(original==sourceRead(g,sourceDSV.Get()),name,"source","scene_depth_stencil_unchanged");
  auto depth=depthRead(g,r.opaqueDepth.ReadOnlyView(bool(scene)));for(unsigned p=0;p<256;++p){bool blocked=scene&&(p%16<8);float expectedDepth=blocked?(reversed?.8f:.2f):(reversed?.7f:.3f);evidence.expectNear(depth[p],expectedDepth,name,"depth","nearest_pixel");F expected=blocked?backgrounds[bg]:F{object.x*(fog?.6f:1)+.1f*(fog?.4f:0),object.y*(fog?.6f:1)+.2f*(fog?.4f:0),object.z*(fog?.6f:1)+.3f*(fog?.4f:0),1};for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&expected.x)[channel],name,"pixel","opaque_no_background_coverage");}
  if(!scene&&!fog&&!bg&&!reversed){if(!order)reference=image;else evidence.check(memcmp(reference.data(),image.data(),image.size()*sizeof(F))==0,name,"order","reverse_emitter_index_bitwise_nearest");}
 }
 // Reverse the real index buffer as well as the emitter traversal order (DoubleSided material).
 {fillSource(false);auto v=build(false,false,false,true);globals::game::fogOwner.scene.data.fogProperty->clamp=0;phases(v,"index_reverse");auto[result,image]=invoke(v,"index_reverse",backgrounds[0]);evidence.check(!result&&memcmp(reference.data(),image.data(),image.size()*sizeof(F))==0,"index_reverse","order","reverse_real_triangle_indices_bitwise_nearest");}
 // EHF-enabled color still covers exactly one and cannot borrow a background color.
 for(unsigned ehf=0;ehf<2;++ehf){std::vector<F>first;for(unsigned bg=0;bg<2;++bg){fillSource(false);auto v=build(false,false);const std::string name="ehf_"+std::to_string(ehf)+std::to_string(bg);globals::game::fogOwner.scene.data.fogProperty->clamp=.4f;constants.set(ehfEnabled,ehf);constants.flush();phases(v,name);auto[result,image]=invoke(v,name,backgrounds[bg]);evidence.check(!result,name,"publication","Off_never_replaces_transparent_scene_depth");for(auto&p:image)evidence.expectNear(p.w,1,name,"fog","EHF_alpha_one");if(!bg)first=image;else evidence.check(memcmp(first.data(),image.data(),image.size()*sizeof(F))==0,name,"fog","EHF_background_independent_bitwise");}if(ehf)evidence.check(std::abs(first[128].x-(object.x*.6f+.1f*.4f))>1e-6f,"ehf_signal","fog","EHF_is_non_neutral");}
 constants.set(ehfEnabled,0u);constants.flush();
 // Invalid/missing native fog publication withdraws fog only, never object coverage.
 for(unsigned invalid=0;invalid<2;++invalid){fillSource(false);auto v=build(false,false);auto*saved=globals::game::smState;if(invalid==0)globals::game::smState=nullptr;else{constants.set(constants.find("FrameCountAlwaysActive"),8u);constants.flush();}auto[result,image]=invoke(v,"invalid_fog_"+std::to_string(invalid),backgrounds[1]);for(auto&p:image)for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&p.x)[channel],(&object.x)[channel],"invalid_fog_"+std::to_string(invalid),"fog","invalid_fog_neutral_alpha_one");globals::game::smState=saved;constants.set(constants.find("FrameCountAlwaysActive"),7u);constants.flush();}
 // Loaded Skylighting has one stable Opaque PS key even while probe readiness changes.
 // The named common producer denies probe authorization in both states: compare real PBR pixels
 // against the production non-SKYLIGHTING neutral baseline, not an Unlit bypass.
 std::vector<F>skyNeutral,skyNull;std::unique_ptr<GPUParticles>skyLive;WindowRuntimeFixture* previousSkyRuntime{};ID3D11PixelShader* previousSkyShader{};ID3D11DepthStencilView* previousSkyDepth{};
 for(unsigned route=0;route<3;++route){fillSource(false);if(route<2)skyLive=std::make_unique<GPUParticles>(build(false,false));auto&v=*skyLive;auto&r=*v.meshRuntime;v.emitters[1].quota=0;globals::features::skylighting.loaded=route!=0;globals::features::skylighting.texProbeArray.Reset();if(route==2)globals::features::skylighting.texProbeArray=spriteView;if(route)r.opaquePixelShaders.erase(0); // Only the loaded-feature key was prepared; no opportunistic transient-key fallback.
  if(route==2){globals::state->frameCount=8;v.updateTiming.frameIndex=8;for(auto&item:metadata)item.publication.z=8;r.states->meta=input(metadata.data(),2,192);reinterpret_cast<unsigned*>(&frame.timing)[2]=8;v.perFrameCB->Update(frame);constants.set(constants.find("FrameCountAlwaysActive"),8u);}
  surfaces[0].channelsAndFlags.w=2;r.surfaces=input(surfaces.data(),2,112);Vertex vertices[]={{{-1,-1,0},{0,0,-1},{0,0},{1,0,0,1},{1,1,1,1}},{{-1,3,0},{0,0,-1},{0,1},{1,0,0,1},{1,1,1,1}},{{3,-1,0},{0,0,-1},{1,0},{1,0,0,1},{1,1,1,1}}};r.vertices=input(vertices,3,64);for(auto name:{"AmbientSHR","AmbientSHG","AmbientSHB"})constants.set(constants.find(name),F{1,0,0,0});constants.flush();MeshCaptureBoundary::common.resources[3].Reset();globals::game::fogOwner.scene.data.fogProperty->clamp=0;const std::string name="sky_key_"+std::to_string(route);phases(v,name);auto[result,image]=invoke(v,name,backgrounds[0]);evidence.check(!result&&lastOpaqueVertices==3,name,"skylighting","stable_loaded_key_real_draw");auto publication=publicationRead(g,r.lighting->CB());evidence.check((publication.x&1)!=0&&(publication.x&4)==0&&publication.y==globals::state->frameCount,name,"skylighting","actual_b8_denies_probe_but_keeps_shared_authorization");for(auto&p:image)evidence.expectNear(p.w,1,name,"skylighting","missing_authorized_probe_never_withdraws_coverage");evidence.check(image[136].x>surfaces[0].emission.x+1e-5f,name,"skylighting","nonzero_PBR_ambient_visibility_control");if(!route)skyNeutral=image;else{for(unsigned p=0;p<256;++p)for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&skyNeutral[p].x)[channel],name,"skylighting","unauthorized_probe_preserves_neutral_PBR");if(route==1){skyNull=image;previousSkyRuntime=&r;previousSkyShader=r.opaquePixelShaders.at(32).get();previousSkyDepth=r.opaqueDepth.ReadOnlyView(false);}else{evidence.check(memcmp(skyNull.data(),image.data(),image.size()*sizeof(F))==0,name,"skylighting","null_to_nonnull_probe_same_Opaque_variant_bitwise");evidence.check(previousSkyRuntime==&r&&previousSkyShader==r.opaquePixelShaders.at(32).get()&&previousSkyDepth==r.opaqueDepth.ReadOnlyView(false)&&r.opaqueDepth.begins[0]==2,name,"skylighting","same_runtime_shader_and_cache_one_Begin_each_frame");}}evidence.queue(queue.Get(),name+"_publication");}
 skyLive.reset();globals::state->frameCount=7;constants.set(constants.find("FrameCountAlwaysActive"),7u);globals::features::skylighting.loaded=false;globals::features::skylighting.texProbeArray.Reset();for(auto name:{"AmbientSHR","AmbientSHG","AmbientSHB"})constants.set(constants.find(name),F{});constants.flush();
 // Both includeScene modes in ONE call; one Begin each despite two batches in each mode.
 {fillSource(false);auto v=build(false,true);v.emitters.resize(4);auto&r=*v.meshRuntime;for(unsigned i=2;i<4;++i){v.emitters[i].scene=false;const unsigned slot=i-2;r.additiveLists[i]=input(&slot,1,4);r.drawRows.push_back(U{0,1,0,1});}v.bufferCapacity=4;auto originalParticles=particles;std::array<Particle,4>four{particles[0],particles[1],particles[0],particles[1]};for(unsigned i=2;i<4;++i){four[i].emitter=i-2;}v.particleBuffer=input(four.data(),4,64);phases(v,"both_modes");auto[result,image]=invoke(v,"both_modes",backgrounds[0]);evidence.check(result&&r.opaqueDepth.begins[0]==1&&r.opaqueDepth.begins[1]==1&&r.geometry.calls==4,"both_modes","begin","one_each_mode_four_batches");particles=originalParticles;}
 // No Opaque frame must not touch GPU or allocate private depth, even when an old runtime requested it.
 {fillSource(false);auto v=build(false,true);for(auto&e:v.emitters)e.blendMode=GPUParticles::BlendMode::Alpha;auto[result,image]=invoke(v,"no_opaque",backgrounds[0]);auto&r=*v.meshRuntime;evidence.check(!result&&!r.geometry.calls&&!r.opaqueDepth.begins[0]&&!r.opaqueDepth.begins[1]&&!r.opaqueDepth.ResidentBytes(),"no_opaque","idle","zero_depth_allocation_copy_draw");for(const auto&p:image)for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&p.x)[channel],(&backgrounds[0].x)[channel],"no_opaque","pixel","unchanged");}
 // Exact CPU admission rejects sorted/mixed/legacy Opaque, without invoking its geometry fixture.
 {fillSource(false);auto v=build(false,true);auto&r=*v.meshRuntime;setup();WindowSnapshot before(g.c.Get());ParticleLighting::Frame lighting(7);GPUParticles::RenderGroup group;group.emitters={0};evidence.check(!v.DrawMeshGroup(group,true,lighting),"mesh_only","admission","Opaque_sorted_rejected");group.emitters={0,1};evidence.check(!v.DrawMeshGroup(group,false,lighting),"mesh_only","admission","Opaque_multi_emitter_group_rejected");group.emitters={0};v.emitters[0].renderMode=GPUParticles::RenderMode::Billboard;v.emitters[1].quota=0;evidence.check(!v.DrawMeshGroup(group,false,lighting)&&!v.DrawOpaqueMeshes(rtv.Get(),sourceDSV.Get(),lighting),"mesh_only","admission","legacy_Opaque_never_falls_back");WindowSnapshot after(g.c.Get());evidence.check(before.compare(after,mismatches,sequence++)==0&&!r.geometry.calls&&!r.opaqueDepth.ResidentBytes()&&!v.legacyCalls,"mesh_only","state","rejected_before_allocations_and_draw");evidence.queue(queue.Get(),"mesh_only");}
 // A successful Begin with no submitted color may safely return a fresh scene clone. Check its
 // numbers rather than requiring null. Later failures retain only actual color/depth fragments.
 for(unsigned fault=0;fault<7;++fault){fillSource(false);auto before=sourceRead(g,sourceDSV.Get());auto v=build(false,true);auto&r=*v.meshRuntime;const std::string name="fault_"+std::to_string(fault);if(fault==0)r.opaqueFog->failAt=1;if(fault==1)r.geometry.failAt=2;if(fault==2)r.publication->failAt=2;if(fault==3)r.lighting->failAt=1;if(fault==4)r.limits.gpuPeakBytes=4097;if(fault==5)r.opaqueFog.reset();if(fault==6)r.opaquePixelShaders.clear();globals::game::fogOwner.scene.data.fogProperty->clamp=0;phases(v,name);auto[result,image]=invoke(v,name,backgrounds[0]);if(fault==4)evidence.check(r.opaqueDepth.ResidentBytes()==0,name,"budget","rejected_before_owned_allocation");evidence.check(before==sourceRead(g,sourceDSV.Get()),name,"source","fault_preserves_depth_stencil");const bool drawn=fault==1||fault==2;auto depths=depthRead(g,result?result:sourceDSV.Get());for(unsigned p=0;p<256;++p){const bool visible=drawn&&p%16>=8;const F expected=visible?object:backgrounds[0];evidence.expectNear(depths[p],p%16<8?.2f:(visible?.3f:1.f),name,"depth","failure_depth_matches_only_submitted_color");for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&expected.x)[channel],name,"fallback","only_real_single_pass_fragments");}}
 // P1 regression: an Off failure AFTER completed On color must retain the current On depth.
 // Then exercise a real old Alpha Mesh behind it, with soft/near fade disabled as a visibility control.
 std::vector<F>onOnlyReference;
 for(unsigned failure=0;failure<3;++failure){
  const std::string name="late_off_"+std::to_string(failure);fillSource(false);auto original=sourceRead(g,sourceDSV.Get());auto v=build(false,true);auto&r=*v.meshRuntime;v.emitters[1].scene=false;if(failure==0)v.emitters[1].quota=0;
  if(failure==1)r.limits.gpuPeakBytes=4096+16*16*8+6*4096; // One cache's four objects plus WriteState/BlendState, not enough for Off.
  if(failure==2)r.geometry.failAt=2; // On color/depth submitted once, then Off Execute fails.
  globals::game::fogOwner.scene.data.fogProperty->clamp=0;phases(v,name);auto[returned,onImage]=invoke(v,name,backgrounds[0]);
  evidence.check(returned&&returned==r.opaqueDepth.ReadOnlyView(true),name,"late_failure","completed_current_On_depth_retained");
  evidence.check(r.opaqueDepth.begins[1]==1&&r.opaqueDepth.begins[0]==unsigned(failure!=0),name,"late_failure","one_Begin_per_reached_mode");
  if(!failure)onOnlyReference=onImage;else evidence.check(memcmp(onOnlyReference.data(),onImage.data(),onImage.size()*sizeof(F))==0,name,"late_failure","Off_failure_keeps_On_color");
  r.geometry.failAt=0;r.geometry.observe={};v.settings.DepthSort=true;v.emitters[1].quota=1;v.emitters[1].blendMode=GPUParticles::BlendMode::Alpha;renders[1].soft={};v.emitterRenderDataBuffer->value=input(renders.data(),2,272);unsigned slot=1;v.sortSortedSlotBuffer=input(&slot,1,4);
  auto*rt=rtv.Get();auto*dsv=returned?returned:sourceDSV.Get();g.c->OMSetRenderTargets(1,&rt,dsv);g.c->OMSetDepthStencilState(legacyDepth.Get(),0);g.c->OMSetBlendState(legacyBlends[1].Get(),nullptr,~0u);auto*sceneView=sourceSRV.Get();g.c->PSSetShaderResources(17,1,&sceneView);auto*emitterView=v.emitterRenderDataBuffer->SRV();g.c->PSSetShaderResources(1,1,&emitterView);WindowSnapshot before(g.c.Get());
  r.geometry.observe=[&](unsigned){ComPtr<ID3D11DepthStencilState>state;UINT ref;g.c->OMGetDepthStencilState(&state,&ref);D3D11_DEPTH_STENCIL_DESC desc{};state->GetDesc(&desc);ComPtr<ID3D11ShaderResourceView>view;g.c->PSGetShaderResources(17,1,&view);evidence.check(desc.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ZERO&&view.Get()==sourceSRV.Get(),name,"transparent","old_DepthZERO_and_original_t17");};
  GPUParticles::RenderGroup group;group.blendMode=GPUParticles::BlendMode::Alpha;group.emitters={1};ParticleLighting::Frame lighting(7);evidence.check(v.DrawMeshGroup(group,true,lighting),name,"late_failure","real_behind_Alpha_draw_submitted");WindowSnapshot after(g.c.Get());evidence.check(before.compare(after,mismatches,sequence++)==0,name,"state","post_failure_Alpha_restore");auto image=colorRead(g,target.Get());evidence.image(name+"_after_alpha",image);
  for(unsigned p=0;p<256;++p)for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&onOnlyReference[p].x)[channel],name,"late_failure","behind_Alpha_must_not_mix_into_On");
  evidence.check(original==sourceRead(g,sourceDSV.Get()),name,"source","late_failure_scene_depth_stencil_unchanged");evidence.queue(queue.Get(),name+"_alpha");
 }
 // P2: separate left/right On triangles. Pending geometry must never leave invisible depth.
 // A fullscreen old Alpha at z=.5 is behind submitted left z=.3 but in front of the untouched scene.
 for(unsigned fault=0;fault<6;++fault){
  const std::string name="partial_on_"+std::to_string(fault);fillSource(false);g.c->ClearDepthStencilView(sourceWritable.Get(),D3D11_CLEAR_DEPTH|D3D11_CLEAR_STENCIL,1,0x5a);auto original=sourceRead(g,sourceDSV.Get());auto v=build(false,true);auto&r=*v.meshRuntime;
  const float points[9][2]={{-1,-1},{-1,3},{0,-1},{0,-1},{0,3},{1,-1},{-1,-1},{-1,3},{3,-1}};Vertex vertices[9]{};for(unsigned i=0;i<9;++i){vertices[i].p[0]=points[i][0];vertices[i].p[1]=points[i][1];vertices[i].n[2]=1;vertices[i].t[0]=vertices[i].t[3]=1;for(auto&c:vertices[i].c)c=1;}r.vertices=input(vertices,9,64);std::array<U,3>faces{U{0,1,2,0},U{3,4,5,0},U{6,7,8,0}};r.triangles=input(faces.data(),3,16);draws[0]={0,1,0,1};draws[1]={1,1,1,1};r.drawRows={draws[0],draws[1]};r.draws=input(draws.data(),2,16);particles[0].position[2]=.3f;particles[1].position[2]=.2f;v.particleBuffer=input(particles.data(),2,64);
  if(fault==1)r.publication->failAt=1;if(fault==2)r.publication->failAt=2;if(fault==3)r.geometry.failAt=2;if(fault==4)r.geometry.exitFailAt=1;if(fault==5)r.geometry.exitFailAt=2;
  const unsigned submitted=fault==0||fault==5?2u:fault==1?0u:1u;globals::game::fogOwner.scene.data.fogProperty->clamp=0;phases(v,name);auto[returned,image]=invoke(v,name,backgrounds[0]);evidence.check(lastOpaqueVertices==submitted*3,name,"partial_failure","real_draw_count_before_exception",double(lastOpaqueVertices),double(submitted*3));if(fault>=4)evidence.check(r.geometry.exitFaults==1&&r.geometry.invalidations==1,name,"partial_failure","post_real_draw_scope_exit_reaches_original_catch");
  auto*published=returned?returned:sourceDSV.Get();auto depths=depthRead(g,published);auto coverage=[](unsigned p,bool right){const float x=2*(float(p%16)+.5f)/16-1,y=1-2*(float(p/16)+.5f)/16;return right?(x>0&&x<1&&y<3-4*x):(x<0&&x>-1&&y<-4*x-1);};
  unsigned protectedPixels=0,revealedPixels=0;for(unsigned p=0;p<256;++p){const bool left=submitted>=1&&coverage(p,false),right=submitted==2&&coverage(p,true);const F expected=left?object:right?F{.12f,.64f,.3f,1}:backgrounds[0];evidence.expectNear(depths[p],left?.3f:right?.2f:1.f,name,"depth","no_uncolored_prepass_depth");for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&expected.x)[channel],name,"partial_failure","only_submitted_color_has_opaque_depth");}
  r.geometry.failAt=r.geometry.exitFailAt=0;r.geometry.observe={};r.publication->failAt=0;v.settings.DepthSort=true;v.emitters[1].blendMode=GPUParticles::BlendMode::Alpha;particles[1].position[2]=.5f;v.particleBuffer=input(particles.data(),2,64);draws[1]={2,1,1,1};r.draws=input(draws.data(),2,16);renders[1].soft={};v.emitterRenderDataBuffer->value=input(renders.data(),2,272);unsigned slot=1;v.sortSortedSlotBuffer=input(&slot,1,4);auto*rt=rtv.Get();g.c->OMSetRenderTargets(1,&rt,published);g.c->OMSetDepthStencilState(legacyDepth.Get(),0);g.c->OMSetBlendState(legacyBlends[1].Get(),nullptr,~0u);auto*emitterView=v.emitterRenderDataBuffer->SRV();g.c->PSSetShaderResources(1,1,&emitterView);WindowSnapshot before(g.c.Get());GPUParticles::RenderGroup group;group.blendMode=GPUParticles::BlendMode::Alpha;group.emitters={1};ParticleLighting::Frame lighting(7);evidence.check(v.DrawMeshGroup(group,true,lighting),name,"partial_failure","real_Alpha_visibility_control_submitted");WindowSnapshot after(g.c.Get());evidence.check(before.compare(after,mismatches,sequence++)==0,name,"state","partial_On_Alpha_restore");auto alpha=colorRead(g,target.Get());evidence.image(name+"_after_alpha",alpha);
  for(unsigned p=0;p<256;++p){const bool left=submitted>=1&&coverage(p,false),right=submitted==2&&coverage(p,true);F expected=left?object:right?F{.12f,.64f,.3f,1}:backgrounds[0];if(!left&&!right){const float source[3]={.12f,.64f,.3f};for(unsigned channel=0;channel<3;++channel)(&expected.x)[channel]=source[channel]*.4f+(&expected.x)[channel]*.6f;if(coverage(p,true)||submitted==0)++revealedPixels;}else ++protectedPixels;for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&alpha[p].x)[channel],(&expected.x)[channel],name,"partial_failure","Alpha_protects_drawn_and_reveals_uncolored");}
  evidence.check(submitted==0?revealedPixels>0:protectedPixels>0,name,"partial_failure","nontrivial_color_visibility_control");if(submitted==1)evidence.check(revealedPixels>0,name,"partial_failure","pending_right_geometry_does_not_occlude_Alpha");evidence.check(original==sourceRead(g,sourceDSV.Get()),name,"source","partial_On_preserves_source_depth_stencil");evidence.queue(queue.Get(),name+"_alpha");
 }
 // A fully typed native depth source is also accepted; its bytes/stencil stay unchanged.
 {fillSource(false);D3D11_TEXTURE2D_DESC desc{};sourceDepth->GetDesc(&desc);desc.Format=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;desc.BindFlags=D3D11_BIND_DEPTH_STENCIL;struct DS{float depth;unsigned stencil;}data[256];for(unsigned p=0;p<256;++p)data[p]={p%16<8?.2f:1.f,0x63};D3D11_SUBRESOURCE_DATA initial{data,16*8,0};ComPtr<ID3D11Texture2D>typed;hr(g.d->CreateTexture2D(&desc,&initial,&typed));D3D11_DEPTH_STENCIL_VIEW_DESC view{};view.Format=desc.Format;view.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;view.Flags=D3D11_DSV_READ_ONLY_DEPTH|D3D11_DSV_READ_ONLY_STENCIL;ComPtr<ID3D11DepthStencilView>typedView;hr(g.d->CreateDepthStencilView(typed.Get(),&view,&typedView));auto saved=sourceDSV;sourceDSV=typedView;auto original=sourceRead(g,sourceDSV.Get());auto v=build(false,true);globals::game::fogOwner.scene.data.fogProperty->clamp=0;phases(v,"typed_source");auto[result,image]=invoke(v,"typed_source",backgrounds[0]);evidence.check(result!=nullptr,"typed_source","publication","typed_source_initialized_clone");auto depths=depthRead(g,result?result:sourceDSV.Get());for(unsigned p=0;p<256;++p){F expected=p%16<8?backgrounds[0]:object;evidence.expectNear(depths[p],p%16<8?.2f:.3f,"typed_source","depth","typed_nearest_with_scene");for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&expected.x)[channel],"typed_source","pixel","typed_source_single_pass");}evidence.check(original==sourceRead(g,sourceDSV.Get()),"typed_source","source","typed_source_depth_stencil_unchanged");sourceDSV=saved;}
 // Wrong-frame publication is rejected by the REAL VS/PS, not a fixture visibility rule.
 {fillSource(false);auto v=build(false,true);v.updateTiming.frameIndex=8;auto[result,image]=invoke(v,"wrong_frame",backgrounds[0]);evidence.check(result!=nullptr,"wrong_frame","publication","fresh_scene_copy_only");auto depth=depthRead(g,result);for(unsigned p=0;p<256;++p){evidence.expectNear(depth[p],p%16<8?.2f:1.f,"wrong_frame","depth","no_stale_opaque");for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&backgrounds[0].x)[channel],"wrong_frame","pixel","invalid_publication_withdrawn");}}
 // Two real render-frame publications reuse the cache but refresh source depth; a later wrong-size
 // Begin must withdraw the old view, and an idle frame may never republish it.
 {fillSource(false);auto v=build(false,true);globals::game::fogOwner.scene.data.fogProperty->clamp=0;auto[first,image]=invoke(v,"refresh_frame7",backgrounds[0]);auto&r=*v.meshRuntime;const auto resident=r.opaqueDepth.ResidentBytes();g.c->ClearState();g.c->ClearDepthStencilView(sourceWritable.Get(),D3D11_CLEAR_DEPTH|D3D11_CLEAR_STENCIL,.1f,0x5a);
  globals::state->frameCount=8;v.updateTiming.frameIndex=8;for(auto&item:metadata)item.publication.z=8;r.states->meta=input(metadata.data(),2,192);reinterpret_cast<unsigned*>(&frame.timing)[2]=8;v.perFrameCB->Update(frame);constants.set(constants.find("FrameCountAlwaysActive"),8u);constants.flush();auto[second,refreshed]=invoke(v,"refresh_frame8",backgrounds[1]);evidence.check(first&&second==first&&r.opaqueDepth.begins[1]==2&&r.opaqueDepth.ResidentBytes()==resident,"refresh_frame8","begin","one_refresh_per_frame_cache_reused");auto depths=depthRead(g,second);for(unsigned p=0;p<256;++p){evidence.expectNear(depths[p],.1f,"refresh_frame8","depth","new_scene_not_last_frame_mesh");for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&refreshed[p].x)[channel],(&backgrounds[1].x)[channel],"refresh_frame8","pixel","new_scene_occludes_all");}
  D3D11_TEXTURE2D_DESC smallDesc{};target->GetDesc(&smallDesc);smallDesc.Width=smallDesc.Height=8;ComPtr<ID3D11Texture2D>smallerTexture;ComPtr<ID3D11RenderTargetView>smallRTV;hr(g.d->CreateTexture2D(&smallDesc,nullptr,&smallerTexture));hr(g.d->CreateRenderTargetView(smallerTexture.Get(),nullptr,&smallRTV));setup();auto*emitterView=v.emitterRenderDataBuffer->SRV();g.c->PSSetShaderResources(1,1,&emitterView);WindowSnapshot before(g.c.Get());const unsigned drawsBefore=r.geometry.calls;ParticleLighting::Frame lighting(8);auto*wrongSize=v.DrawOpaqueMeshes(smallRTV.Get(),sourceDSV.Get(),lighting);WindowSnapshot after(g.c.Get());evidence.check(!wrongSize&&!r.opaqueDepth.ReadOnlyView(true)&&r.geometry.calls==drawsBefore,"wrong_size","publication","no_wrong_size_or_old_DSV");evidence.check(before.compare(after,mismatches,sequence++)==0,"wrong_size","state","rejection_Get_restore");const unsigned beginBefore=r.opaqueDepth.begins[1];for(auto&e:v.emitters)e.blendMode=GPUParticles::BlendMode::Alpha;auto*idle=v.DrawOpaqueMeshes(rtv.Get(),sourceDSV.Get(),lighting);evidence.check(!idle&&r.opaqueDepth.begins[1]==beginBefore&&r.opaqueDepth.ResidentBytes()==resident,"idle_after_rejection","publication","no_stale_view_copy_or_allocation");evidence.queue(queue.Get(),"refresh_and_reject");globals::state->frameCount=7;constants.set(constants.find("FrameCountAlwaysActive"),7u);constants.flush();}
 // Real old transparent PS and production DrawMeshGroup, no private WriteALL inheritance.
 for(unsigned mode=0;mode<3;++mode){fillSource(false);auto v=build(false,false);auto&r=*v.meshRuntime;v.settings.DepthSort=true;for(auto&e:v.emitters)e.blendMode=mode==0?GPUParticles::BlendMode::Additive:mode==1?GPUParticles::BlendMode::Alpha:GPUParticles::BlendMode::Premultiplied;for(auto&render:renders)render.soft={};v.emitterRenderDataBuffer->value=input(renders.data(),2,272);globals::game::fogOwner.scene.data.fogProperty->clamp=0;constants.set(ehfEnabled,0u);constants.flush();setup();evidence.queue(queue.Get(),"legacy_setup_"+std::to_string(mode));auto*rt=rtv.Get();g.c->OMSetRenderTargets(1,&rt,sourceDSV.Get());g.c->OMSetBlendState(legacyBlends[mode].Get(),nullptr,~0u);g.c->OMSetDepthStencilState(legacyDepth.Get(),0);auto*sceneView=sourceSRV.Get();g.c->PSSetShaderResources(17,1,&sceneView);auto*emitterView=v.emitterRenderDataBuffer->SRV();g.c->PSSetShaderResources(1,1,&emitterView);WindowSnapshot before(g.c.Get());g.c->ClearRenderTargetView(rtv.Get(),&backgrounds[0].x);ParticleLighting::Frame lighting(7);auto original=sourceRead(g,sourceDSV.Get());
  // Back then front, both partial and visible on the right half.
  for(unsigned i:{1u,0u}){GPUParticles::RenderGroup group;group.blendMode=v.emitters[i].blendMode;group.emitters={i};if(mode){unsigned slot=i;v.sortSortedSlotBuffer=input(&slot,1,4);}evidence.check(v.DrawMeshGroup(group,mode!=0,lighting),"legacy_"+std::to_string(mode),"draw","real_transparent_DrawMeshGroup");}
  WindowSnapshot after(g.c.Get());evidence.check(before.compare(after,mismatches,sequence++)==0,"legacy_"+std::to_string(mode),"state","transparent_Get_restore");auto image=colorRead(g,target.Get());evidence.image("legacy_"+std::to_string(mode),image);evidence.check(original==sourceRead(g,sourceDSV.Get()),"legacy_"+std::to_string(mode),"depth","old_transparent_DepthZERO");for(unsigned p=0;p<256;++p){F expected=backgrounds[0];if(p%16>=8){const F sources[2]={{.12f,.64f,.3f,.4f},{.7f,.2f,.22f,.1f}};for(auto src:sources)for(unsigned channel=0;channel<3;++channel)(&expected.x)[channel]=(&src.x)[channel]*src.w+(&expected.x)[channel]*(mode?1-src.w:1);}for(unsigned channel=0;channel<4;++channel)evidence.expectNear((&image[p].x)[channel],(&expected.x)[channel],"legacy_"+std::to_string(mode),"pixel","old_overlap_translucent_blend");}evidence.queue(queue.Get(),"legacy_"+std::to_string(mode));++evidence.cases;
 }
 g.c->ClearState();std::ofstream summary(out+"/summary.json");summary<<"{\"pass\":"<<(evidence.failures?"false":"true")<<",\"cases\":"<<evidence.cases<<",\"checks\":"<<evidence.checks<<",\"failures\":"<<evidence.failures<<",\"stateEntries\":"<<evidence.states<<",\"warningErrors\":"<<evidence.warnings<<",\"geometryCalls\":"<<totalGeometry<<",\"beginCalls\":"<<totalBegin<<"}\n";
 std::cout<<"MESH_OPAQUE_REAL_CPU_WINDOW="<<(evidence.failures?"FAIL":"PASS")<<" cases="<<evidence.cases<<" checks="<<evidence.checks<<" failures="<<evidence.failures<<" states="<<evidence.states<<" warning_error="<<evidence.warnings<<'\n';return evidence.failures?2:0;
}catch(const std::exception&error){std::cerr<<"SETUP_OR_INFRASTRUCTURE_FAILURE: "<<error.what()<<'\n';return 3;}
