#define NOMINMAX
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include "GPUParticlesRibbon.h"
#include "GPUParticlesStateBackup.h"
#include "GPUParticlesCrossBindings.h"
#include "GPUParticlesRibbonRenderBindings.h"
using Microsoft::WRL::ComPtr;
static void HR(HRESULT value){if(FAILED(value))throw std::runtime_error("HRESULT "+std::to_string(static_cast<unsigned>(value)));}
using Bytes=std::vector<uint8_t>;
static Bytes Read(const std::filesystem::path& path){std::ifstream input(path,std::ios::binary);if(!input)throw std::runtime_error("missing "+path.string());return {std::istreambuf_iterator<char>(input),{}};}
static void Save(const std::filesystem::path& path,const Bytes& bytes){std::ofstream output(path,std::ios::binary);output.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));}
template<class T>struct Pointer:ComPtr<T>{using ComPtr<T>::operator=;T* get()const{return this->Get();}T** put(){return this->ReleaseAndGetAddressOf();}};
struct Field{UINT offset=0,count=0;D3D_REGISTER_COMPONENT_TYPE type{};};
struct Capture{bool ribbon=false;bool currentT0=false;UINT vertices=0,instances=0,stride=0;std::map<std::string,Field> fields;Bytes bytes;};
struct FixtureContext {
 ID3D11Device* device;ID3D11DeviceContext* native;ID3D11VertexShader* ribbonShader=nullptr;ID3D11ShaderResourceView* expectedT0=nullptr;
 std::map<ID3D11VertexShader*,Bytes> shaders;std::vector<Capture> captures;
 void OMSetBlendState(ID3D11BlendState* s,const FLOAT* f,UINT mask){native->OMSetBlendState(s,f,mask);}void OMSetDepthStencilState(ID3D11DepthStencilState* s,UINT ref){native->OMSetDepthStencilState(s,ref);}
 void VSSetShader(ID3D11VertexShader* s,ID3D11ClassInstance*const* i,UINT n){native->VSSetShader(s,i,n);}void PSSetShader(ID3D11PixelShader* s,ID3D11ClassInstance*const* i,UINT n){native->PSSetShader(s,i,n);}
 void VSSetShaderResources(UINT first,UINT n,ID3D11ShaderResourceView*const* v){native->VSSetShaderResources(first,n,v);}void VSSetConstantBuffers(UINT first,UINT n,ID3D11Buffer*const* b){native->VSSetConstantBuffers(first,n,b);}void PSSetConstantBuffers(UINT first,UINT n,ID3D11Buffer*const* b){native->PSSetConstantBuffers(first,n,b);}void PSSetSamplers(UINT first,UINT n,ID3D11SamplerState*const* s){native->PSSetSamplers(first,n,s);}void RSSetState(ID3D11RasterizerState* s){native->RSSetState(s);}
 // Instrumentation changes only IA/GS/SO and performs readback. It never publishes any SRV/CB.
 void DrawInstanced(UINT vertices,UINT instances,UINT startVertex,UINT startInstance){
  ComPtr<ID3D11VertexShader> active;native->VSGetShader(&active,nullptr,nullptr);const auto& code=shaders.at(active.Get());Capture capture;capture.ribbon=active.Get()==ribbonShader;capture.vertices=vertices;capture.instances=instances;
  ComPtr<ID3D11ShaderResourceView> actual;native->VSGetShaderResources(0,1,&actual);capture.currentT0=actual.Get()==expectedT0;
  ComPtr<ID3D11ShaderReflection> reflection;HR(D3DReflect(code.data(),code.size(),IID_PPV_ARGS(&reflection)));D3D11_SHADER_DESC desc{};HR(reflection->GetDesc(&desc));std::vector<std::string> names;names.reserve(desc.OutputParameters);std::vector<D3D11_SO_DECLARATION_ENTRY> declaration;
  for(UINT index=0;index<desc.OutputParameters;++index){D3D11_SIGNATURE_PARAMETER_DESC parameter{};HR(reflection->GetOutputParameterDesc(index,&parameter));names.emplace_back(parameter.SemanticName);BYTE first=0,count=0;while(first<4&&!(parameter.Mask&(1u<<first)))++first;for(BYTE component=first;component<4&&(parameter.Mask&(1u<<component));++component)++count;declaration.push_back({0,names.back().c_str(),parameter.SemanticIndex,0,count,0});capture.fields[names.back()+std::to_string(parameter.SemanticIndex)]={capture.stride,count,parameter.ComponentType};capture.stride+=count*4u;}
  ComPtr<ID3D11GeometryShader> passthrough;HR(device->CreateGeometryShaderWithStreamOutput(code.data(),code.size(),declaration.data(),static_cast<UINT>(declaration.size()),&capture.stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&passthrough));
  D3D11_BUFFER_DESC bufferDesc{};bufferDesc.ByteWidth=capture.stride*vertices*instances;bufferDesc.BindFlags=D3D11_BIND_STREAM_OUTPUT;ComPtr<ID3D11Buffer> output;HR(device->CreateBuffer(&bufferDesc,nullptr,&output));auto* raw=output.Get();UINT offset=0;native->SOSetTargets(1,&raw,&offset);native->IASetInputLayout(nullptr);native->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);native->GSSetShader(passthrough.Get(),nullptr,0);native->DrawInstanced(vertices,instances,startVertex,startInstance);raw=nullptr;native->SOSetTargets(1,&raw,&offset);
  bufferDesc.BindFlags=0;bufferDesc.Usage=D3D11_USAGE_STAGING;bufferDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer> staging;HR(device->CreateBuffer(&bufferDesc,nullptr,&staging));native->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE mapping{};HR(native->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapping));capture.bytes.resize(bufferDesc.ByteWidth);std::memcpy(capture.bytes.data(),mapping.pData,capture.bytes.size());native->Unmap(staging.Get(),0);captures.push_back(std::move(capture));
 }
};
namespace globals{struct State{uint32_t frameCount=7;};inline State stateObject;inline State* state=&stateObject;namespace d3d{inline FixtureContext* context=nullptr;}}
struct Buffer{Pointer<ID3D11Buffer> resource;Pointer<ID3D11ShaderResourceView> srv;Pointer<ID3D11UnorderedAccessView> uav;ID3D11ShaderResourceView* SRV(){return srv.get();}};
struct ConstantBuffer{Pointer<ID3D11Buffer> resource;ID3D11Buffer* CB(){return resource.get();}template<class T>void Update(const T&){throw std::runtime_error("unexpected submit Map/Update");}};
struct GPUParticles{
 enum class RenderMode{Billboard,CrossBillboard,Ribbon,Volume};enum class BlendMode{Additive,Alpha,Opaque};
 struct Definition{RenderMode renderMode=RenderMode::Ribbon;BlendMode blendMode=BlendMode::Additive;uint32_t ribbonDense=0,quota=2,slotBase=0;GPUParticlesRibbon::Vector previousWorldPosition;struct{uint32_t planeCount=2;}cross;};
 struct Plan{uint32_t entries=2,planes=1,dense=0;std::unique_ptr<ConstantBuffer> constants,crossConstants;};
 struct{bool ready=true,pointReady=false;uint32_t frame=7;uint64_t generation=7,mainGeneration=5;Pointer<ID3D11VertexShader> vertex;Pointer<ID3D11PixelShader> pixel[2];Pointer<ID3D11SamplerState> sampler;Pointer<ID3D11RasterizerState> rasterizer;std::unique_ptr<Buffer> points;std::vector<Plan> draws;std::vector<std::unique_ptr<ConstantBuffer>> emitters;}ribbonConsumer;
 struct Flow{GPUParticlesRibbon::EmitterData data;};struct{std::vector<Flow> flows;std::unique_ptr<Buffer> endpoints,segments,emitters;}ribbonRuntime;
 struct RibbonFrameState{uint32_t frame=7;uint64_t resourceGeneration=7,mainGeneration=5;};
 bool QueryRibbonFrameState(uint32_t frame,RibbonFrameState& result)const{result={};return frame==7;}
 bool CrossReady()const{return false;}bool EmitterOccluded(const Definition&)const{return false;}
 bool BindCrossDraw(uint32_t,uint32_t,uint32_t&){return false;}
 std::array<uint32_t,76> BuildEmitterData(const Definition&,GPUParticlesRibbon::Vector,uint32_t,uint32_t,uint32_t){throw std::runtime_error("unexpected legacy prepare during submit");}
 std::unique_ptr<Buffer> particleBuffer,crossEmitterBuffer,crossStateBuffer;std::unique_ptr<ConstantBuffer> emitterCB;
 std::vector<Definition> emitters;Pointer<ID3D11BlendState> additiveBlendState;Pointer<ID3D11DepthStencilState> depth;Pointer<ID3D11VertexShader> renderVS,crossRenderVS;Pointer<ID3D11PixelShader> renderPS,renderPSProbe;std::array<Pointer<ID3D11DepthStencilState>,1> occludeDepthStates;
 bool BindRibbonDraw(uint32_t,uint32_t,uint32_t,uint32_t&);
 void Submit(){auto* context=globals::d3d::context;bool ribbonDrawReady=true,crossDrawReady=false,clipProbeActive=false;ID3D11DepthStencilView* mainDSV=nullptr;auto* noDepthState=depth.get();size_t depthFuncIndex=0;struct{bool drawSprites=true;}spriteDepthDecision;constexpr uint32_t kNoGroup=0xFFFFFFFFu;std::vector<uint32_t> groupOfEmitter(emitters.size(),kNoGroup);std::vector<bool> groupUsable;std::optional<GPUParticlesRibbon::RenderBindings> ribbonSlots;ribbonSlots.emplace(context->native);
#include "additive-loop.h"
 }
};
#include "actual-binder.h"
static std::unique_ptr<Buffer> Structured(ID3D11Device* device,const Bytes& bytes,UINT stride,bool output=false){auto buffer=std::make_unique<Buffer>();D3D11_BUFFER_DESC desc{};desc.ByteWidth=static_cast<UINT>(bytes.size());desc.StructureByteStride=stride;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|(output?D3D11_BIND_UNORDERED_ACCESS:0);D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=bytes.data();HR(device->CreateBuffer(&desc,&initial,buffer->resource.put()));D3D11_SHADER_RESOURCE_VIEW_DESC view{};view.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;view.Buffer.NumElements=desc.ByteWidth/stride;HR(device->CreateShaderResourceView(buffer->resource.get(),&view,buffer->srv.put()));if(output){D3D11_UNORDERED_ACCESS_VIEW_DESC write{};write.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;write.Buffer.NumElements=view.Buffer.NumElements;HR(device->CreateUnorderedAccessView(buffer->resource.get(),&write,buffer->uav.put()));}return buffer;}
static std::unique_ptr<ConstantBuffer> Constants(ID3D11Device* device,const Bytes& bytes){auto buffer=std::make_unique<ConstantBuffer>();D3D11_BUFFER_DESC desc{};desc.ByteWidth=static_cast<UINT>(bytes.size());desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=bytes.data();HR(device->CreateBuffer(&desc,&initial,buffer->resource.put()));return buffer;}
static std::vector<float> Floats(const Capture& capture,UINT vertex,const std::string& field){const auto& layout=capture.fields.at(field);std::vector<float> values(layout.count);std::memcpy(values.data(),capture.bytes.data()+vertex*capture.stride+layout.offset,layout.count*4u);return values;}
static bool Near(float a,float b){return std::isfinite(a)&&std::abs(a-b)<.0001f;}
int main(int argc,char** argv)try{
 if(argc!=2)throw std::runtime_error("evidence directory required");std::filesystem::path out=argv[1];ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> native;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&native));FixtureContext context{device.Get(),native.Get(),nullptr,nullptr,{}, {}};globals::d3d::context=&context;ComPtr<ID3D11InfoQueue> info;HR(device.As(&info));unsigned checks=0,failures=0;
 std::ofstream result(out/"results.json");result<<"{\"cases\":[";bool firstCase=true;
 for(unsigned source=0;source<2;++source)for(unsigned order=0;order<3;++order)for(unsigned residue=0;residue<2;++residue){
  native->ClearState();context.captures.clear();context.shaders.clear();const auto prefix=std::to_string(source)+"-"+std::to_string(order)+"-";GPUParticles particles;unsigned ribbonIndex=order==1?1u:0u;const bool hasLegacy=order!=0;const bool hasPool=source==1||hasLegacy;
  if(hasPool)particles.particleBuffer=Structured(device.Get(),Read(out/(prefix+"main.bin")),64);auto poison=Structured(device.Get(),Read(out/(prefix+"poison.bin")),64);auto* entry=residue?poison->srv.get():nullptr;native->VSSetShaderResources(0,1,&entry);context.expectedT0=particles.particleBuffer?particles.particleBuffer->srv.get():nullptr;
  auto code=Read(out/"ribbon.dxbc");HR(device->CreateVertexShader(code.data(),code.size(),nullptr,particles.ribbonConsumer.vertex.put()));context.ribbonShader=particles.ribbonConsumer.vertex.get();context.shaders[context.ribbonShader]=code;code=Read(out/"legacy.dxbc");HR(device->CreateVertexShader(code.data(),code.size(),nullptr,particles.renderVS.put()));context.shaders[particles.renderVS.get()]=code;
  auto configs=Read(out/(prefix+"configs.bin"));GPUParticles::Flow flow;std::memcpy(&flow.data,configs.data(),192);particles.ribbonRuntime.flows.push_back(flow);particles.ribbonRuntime.emitters=Structured(device.Get(),configs,192);particles.ribbonRuntime.endpoints=Structured(device.Get(),Read(out/(prefix+"endpoints.bin")),64,true);particles.ribbonRuntime.segments=Structured(device.Get(),Read(out/"segments.bin"),16);GPUParticles::Plan plan;plan.constants=Constants(device.Get(),Read(out/"draw.bin"));particles.ribbonConsumer.draws.push_back(std::move(plan));particles.emitters.resize(hasLegacy?2:1);particles.ribbonConsumer.emitters.resize(particles.emitters.size());particles.ribbonConsumer.emitters[ribbonIndex]=Constants(device.Get(),Read(out/(prefix+"ribbon-emitter.bin")));
  if(hasLegacy){unsigned index=1-ribbonIndex;particles.emitters[index].renderMode=GPUParticles::RenderMode::Billboard;particles.emitters[index].quota=1;particles.emitters[index].slotBase=2;particles.ribbonConsumer.emitters[index]=Constants(device.Get(),Read(out/(prefix+"old-emitter.bin")));}
  // Execute real PrepareCS against the current pool (CS t0 only), not pre-authored VS endpoints.
  auto history=Structured(device.Get(),Read(out/(prefix+"history.bin")),64);auto slots=Structured(device.Get(),Read(out/(prefix+"slots.bin")),48);auto stream=Structured(device.Get(),Read(out/(prefix+"stream.bin")),32);auto preparation=Constants(device.Get(),configs);code=Read(out/"prepare.dxbc");ComPtr<ID3D11ComputeShader> prepare;HR(device->CreateComputeShader(code.data(),code.size(),nullptr,&prepare));ID3D11ShaderResourceView* inputs[4]{particles.particleBuffer?particles.particleBuffer->srv.get():nullptr,history->srv.get(),slots->srv.get(),stream->srv.get()};native->CSSetShaderResources(0,4,inputs);auto* prepareCB=preparation->CB();native->CSSetConstantBuffers(3,1,&prepareCB);auto* endpointOutput=particles.ribbonRuntime.endpoints->uav.get();native->CSSetUnorderedAccessViews(0,1,&endpointOutput,nullptr);native->CSSetShader(prepare.Get(),nullptr,0);native->Dispatch(1,1,1);ID3D11ShaderResourceView* emptyInputs[4]{};native->CSSetShaderResources(0,4,emptyInputs);endpointOutput=nullptr;native->CSSetUnorderedAccessViews(0,1,&endpointOutput,nullptr);native->CSSetShader(nullptr,nullptr,0);
  D3D11_BLEND_DESC blend{};blend.RenderTarget[0].RenderTargetWriteMask=15;HR(device->CreateBlendState(&blend,particles.additiveBlendState.put()));D3D11_DEPTH_STENCIL_DESC depth{};depth.DepthFunc=D3D11_COMPARISON_ALWAYS;HR(device->CreateDepthStencilState(&depth,particles.depth.put()));D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.DepthClipEnable=TRUE;HR(device->CreateRasterizerState(&raster,particles.ribbonConsumer.rasterizer.put()));D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;HR(device->CreateSamplerState(&sampler,particles.ribbonConsumer.sampler.put()));auto frame=Constants(device.Get(),Read(out/"frame.bin"));auto* frameCB=frame->CB();native->VSSetConstantBuffers(1,1,&frameCB);
  {Effects11Util::D3D11ScopedPostFxBackup shared;shared.Save(native.Get());GPUParticlesUtil::ScopedParticleStateBackup restore(native.Get(),shared);GPUParticlesCross::DrawBindings stages(native.Get());particles.Submit();}
  ComPtr<ID3D11ShaderResourceView> restored;native->VSGetShaderResources(0,1,&restored);bool restoredT0=restored.Get()==entry;++checks;if(!restoredT0)++failures;
  bool geometry=true,legacy=true,published=true;float widths[2]{};unsigned draws=0;
  for(size_t index=0;index<context.captures.size();++index){const auto& capture=context.captures[index];Save(out/(prefix+std::to_string(residue)+"-draw"+std::to_string(index)+".so.bin"),capture.bytes);++draws;
   if(capture.ribbon){published=capture.currentT0;for(unsigned endpoint=0;endpoint<2;++endpoint){auto left=Floats(capture,endpoint*2,"TEXCOORD2"),right=Floats(capture,endpoint*2+1,"TEXCOORD2");float square=0;for(unsigned axis=0;axis<3;++axis){float delta=left[axis]-right[axis];square+=delta*delta;float expected=axis==0?10.f+4.f*endpoint:axis==1?20.f:30.f;geometry&=Near((left[axis]+right[axis])*.5f,expected);}widths[endpoint]=std::sqrt(square);geometry&=Near(widths[endpoint],source?(endpoint?8.f:6.f):2.f);auto color=Floats(capture,endpoint*2,"COLOR0");const float rgb[2][3]{{.25f,.5f,.75f},{.5f,.25f,1.f}};for(unsigned channel=0;channel<3;++channel)geometry&=Near(color[channel],source?rgb[endpoint][channel]:1.f);geometry&=Near(color[3],1.f);}
    for(unsigned vertex=4;vertex<8;++vertex){auto color=Floats(capture,vertex,"COLOR0");geometry&=color==std::vector<float>({0,0,0,0});}
   }else{for(unsigned vertex=0;vertex<4;++vertex){auto position=Floats(capture,vertex,"TEXCOORD2"),color=Floats(capture,vertex,"COLOR0");legacy&=Near(position[0],30.f+((vertex&1u)?.5f:-.5f))&&Near(position[1],(vertex&2u)?.5f:-.5f)&&Near(position[2],10.f)&&Near(color[0],.6f)&&Near(color[1],.7f)&&Near(color[2],.8f);}}
  }
  checks+=4;if(!geometry)++failures;if(!legacy)++failures;if(!published)++failures;if(draws!=(hasLegacy?2u:1u))++failures;
  if(!firstCase)result<<',';firstCase=false;result<<"{\"source\":"<<source<<",\"order\":"<<order<<",\"residue\":"<<residue<<",\"geometry\":"<<(geometry?"true":"false")<<",\"current_pool_published\":"<<(published?"true":"false")<<",\"legacy_geometry\":"<<(legacy?"true":"false")<<",\"t0_restored\":"<<(restoredT0?"true":"false")<<",\"draws\":"<<draws<<",\"widths\":["<<widths[0]<<','<<widths[1]<<"]}";
  std::cout<<"source="<<source<<" order="<<order<<" residue="<<residue<<" widths="<<widths[0]<<','<<widths[1]<<" geometry="<<geometry<<" published="<<published<<" restored="<<restoredT0<<'\n';
 }
 unsigned errors=0,warnings=0;for(UINT64 index=0;index<info->GetNumStoredMessages();++index){SIZE_T size=0;HR(info->GetMessage(index,nullptr,&size));Bytes bytes(size);auto* message=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());HR(info->GetMessage(index,message,&size));if(message->Severity<=D3D11_MESSAGE_SEVERITY_ERROR){++errors;std::cerr<<message->pDescription<<'\n';}else if(message->Severity==D3D11_MESSAGE_SEVERITY_WARNING)++warnings;}result<<"],\"checks\":"<<checks<<",\"failures\":"<<failures<<",\"debug_errors\":"<<errors<<",\"debug_warnings\":"<<warnings<<"}\n";std::cout<<"CHECKS="<<checks<<" FAILURES="<<failures<<" DEBUG_ERRORS="<<errors<<" DEBUG_WARNINGS="<<warnings<<'\n';return failures||errors?1:0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 2;}
