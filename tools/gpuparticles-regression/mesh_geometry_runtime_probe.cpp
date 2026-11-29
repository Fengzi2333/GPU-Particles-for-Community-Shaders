#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
namespace globals::d3d { ID3D11Device* device=nullptr;ID3D11DeviceContext* context=nullptr; }
namespace DX { inline void ThrowIfFailed(HRESULT h){if(FAILED(h))throw std::runtime_error("D3D HRESULT="+std::to_string(static_cast<unsigned>(h)));} }
static std::filesystem::path shaderRoot,compiledRoot;
static unsigned compileCalls=0,allocationCalls=0,failAllocation=0;
static std::uint64_t allocationBytes=0;
namespace Util {
 void SetResourceName(ID3D11DeviceChild* resource,const char* format,...) {
  char name[512];va_list args;va_start(args,format);vsnprintf_s(name,sizeof(name),_TRUNCATE,format,args);va_end(args);
  DX::ThrowIfFailed(resource->SetPrivateData(WKPDID_D3DDebugObjectName,static_cast<UINT>(std::strlen(name)),name));
 }
 ID3D11DeviceChild* CompileShader(const wchar_t* path,const std::vector<std::pair<const char*,const char*>>&,
  const char* profile,const char* entry,uint64_t*,std::vector<uint8_t>*) {
  ++compileCalls;auto file=shaderRoot/std::filesystem::path(path).filename();
  Microsoft::WRL::ComPtr<ID3DBlob> code,error;
  auto hr=D3DCompileFromFile(file.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,entry,profile,D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_WARNINGS_ARE_ERRORS,0,&code,&error);
  if(error)std::cerr.write(static_cast<char*>(error->GetBufferPointer()),error->GetBufferSize());DX::ThrowIfFailed(hr);
  std::ofstream binary(compiledRoot/(file.stem().string()+".dxbc"),std::ios::binary);binary.write(static_cast<const char*>(code->GetBufferPointer()),code->GetBufferSize());
  std::cout<<"COMPILE "<<file.filename().string()<<" bytes="<<code->GetBufferSize()<<"\n";
  ID3D11ComputeShader* shader=nullptr;DX::ThrowIfFailed(globals::d3d::device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader));return shader;
 }
}
#include "../../CommunityShaders/src/Features/GPUParticlesMeshGeometryRuntime.h"
using Microsoft::WRL::ComPtr;
namespace G=GPUParticlesMesh::Geometry;
using U=std::uint32_t;
static void expect(bool ok,const std::string& message){if(!ok)throw std::runtime_error("ASSERT "+message);}
static void allocation(const char*,std::uint64_t bytes){++allocationCalls;allocationBytes+=bytes;if(failAllocation&&allocationCalls==failAllocation)throw std::bad_alloc();}
static std::unique_ptr<Buffer> input(U count,U stride,const void* data,const char* name) {
 D3D11_BUFFER_DESC d{};d.ByteWidth=count*stride;d.StructureByteStride=stride;d.Usage=D3D11_USAGE_DEFAULT;
 d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
 D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=data;auto b=std::make_unique<Buffer>(d,&initial,name);
 D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;s.Buffer.NumElements=count;b->CreateSRV(s);
 D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;u.Buffer.NumElements=count;b->CreateUAV(u);return b;
}
static std::vector<U> read(ID3D11Buffer* resource,const std::filesystem::path& path) {
 D3D11_BUFFER_DESC d{};resource->GetDesc(&d);auto bytes=d.ByteWidth;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;d.StructureByteStride=0;
 ComPtr<ID3D11Buffer> staging;DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&d,nullptr,&staging));
 globals::d3d::context->CopyResource(staging.Get(),resource);D3D11_MAPPED_SUBRESOURCE m{};
 DX::ThrowIfFailed(globals::d3d::context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));std::vector<U> values(bytes/4);
 std::memcpy(values.data(),m.pData,bytes);globals::d3d::context->Unmap(staging.Get(),0);
 std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<const char*>(values.data()),bytes);return values;
}
static std::vector<U> read(ID3D11ShaderResourceView* view,const std::filesystem::path& path) {
 ComPtr<ID3D11Resource> resource;view->GetResource(&resource);ComPtr<ID3D11Buffer> buffer;DX::ThrowIfFailed(resource.As(&buffer));return read(buffer.Get(),path);
}
struct Particle {float p[3]{},life=0,v[3]{},maxLife=1,size=1,color[3]{1,1,1};U emitter=0;float pad[3]{};};
static_assert(sizeof(Particle)==64);
struct State {
 ComPtr<ID3D11ComputeShader> shader;
 std::array<ComPtr<ID3D11Buffer>,5> constants;
 ComPtr<ID3D11ClassInstance> instance;
 ComPtr<ID3D11ClassLinkage> linkage;
 State() {
  // Actual dynamic linkage forces guard to preserve a real CS class instance.
  const char* source="interface IValue { uint Value(); }; class ValueClass : IValue { uint Value(){return 7;} }; IValue selected; RWStructuredBuffer<uint> output : register(u0); [numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID){output[id.x]=selected.Value();}";
  ComPtr<ID3DBlob> blob,error;DX::ThrowIfFailed(D3DCompile(source,std::strlen(source),nullptr,nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_SKIP_OPTIMIZATION,0,&blob,&error));
  DX::ThrowIfFailed(globals::d3d::device->CreateClassLinkage(&linkage));
  DX::ThrowIfFailed(globals::d3d::device->CreateComputeShader(blob->GetBufferPointer(),blob->GetBufferSize(),linkage.Get(),&shader));
  DX::ThrowIfFailed(linkage->CreateClassInstance("ValueClass",0,0,0,0,&instance));
  Util::SetResourceName(shader.Get(),"MeshRuntimeProbe.SavedShader");Util::SetResourceName(instance.Get(),"MeshRuntimeProbe.SavedInstance");Util::SetResourceName(linkage.Get(),"MeshRuntimeProbe.Linkage");
  for(unsigned i=0;i<5;++i){auto d=ConstantBufferDesc<G::Constants>();DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&d,nullptr,&constants[i]));Util::SetResourceName(constants[i].Get(),"MeshRuntimeProbe.SavedCB%u",i);}
 }
 void bind(ID3D11ShaderResourceView* alias,ID3D11UnorderedAccessView* other,ID3D11UnorderedAccessView* pixel) {
  auto* inst=instance.Get();globals::d3d::context->CSSetShader(shader.Get(),&inst,1);
  std::array<ID3D11Buffer*,5> c{};for(unsigned i=0;i<5;++i)c[i]=constants[i].Get();globals::d3d::context->CSSetConstantBuffers(0,5,c.data());
  globals::d3d::context->VSSetShaderResources(17,1,&alias);globals::d3d::context->HSSetShaderResources(23,1,&alias);
  globals::d3d::context->DSSetShaderResources(31,1,&alias);globals::d3d::context->GSSetShaderResources(39,1,&alias);
  globals::d3d::context->PSSetShaderResources(43,1,&alias);globals::d3d::context->CSSetShaderResources(6,1,&alias);
  globals::d3d::context->CSSetUnorderedAccessViews(5,1,&other,nullptr);
  globals::d3d::context->OMSetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,7,1,&pixel,nullptr);
 }
 void verify(ID3D11ShaderResourceView* alias,ID3D11UnorderedAccessView* other,ID3D11UnorderedAccessView* pixel) {
  ComPtr<ID3D11ComputeShader> actual;ID3D11ClassInstance* instances[256]{};UINT count=256;
  globals::d3d::context->CSGetShader(&actual,instances,&count);
  expect(actual.Get()==shader.Get()&&count==1&&instances[0]==instance.Get(),"actual CS/class instance restore");for(UINT i=0;i<count;++i)if(instances[i])instances[i]->Release();
  for(unsigned i=0;i<5;++i){ComPtr<ID3D11Buffer> cb;globals::d3d::context->CSGetConstantBuffers(i,1,&cb);expect(cb.Get()==constants[i].Get(),"actual CB restore");}
  using Get=void(STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT,UINT,ID3D11ShaderResourceView**);
  const Get getters[]={&ID3D11DeviceContext::VSGetShaderResources,&ID3D11DeviceContext::HSGetShaderResources,&ID3D11DeviceContext::DSGetShaderResources,&ID3D11DeviceContext::GSGetShaderResources,&ID3D11DeviceContext::PSGetShaderResources,&ID3D11DeviceContext::CSGetShaderResources};
  const UINT slots[]={17,23,31,39,43,6};
  for(unsigned i=0;i<6;++i){ComPtr<ID3D11ShaderResourceView> view;(globals::d3d::context->*getters[i])(slots[i],1,&view);expect(view.Get()==alias,"all-stage alias restore");}
  ComPtr<ID3D11UnorderedAccessView> view;globals::d3d::context->CSGetUnorderedAccessViews(5,1,&view);expect(view.Get()==other,"CS UAV restore");
  view.Reset();globals::d3d::context->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,7,1,&view);expect(view.Get()==pixel,"OM UAV restore");
 }
};
int main(int argc,char** argv)try {
 if(argc!=3)throw std::runtime_error("usage: runtime_probe shader-snapshot output");shaderRoot=argv[1];std::filesystem::path out=argv[2];std::filesystem::create_directories(out);compiledRoot=out/"compiled";std::filesystem::create_directories(compiledRoot);
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
 auto hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);
 if(FAILED(hr))hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);DX::ThrowIfFailed(hr);
 globals::d3d::device=device.Get();globals::d3d::context=context.Get();ComPtr<ID3D11InfoQueue> queue;device.As(&queue);
 std::cout<<"D3D_DRIVER_TYPE_WARP debug="<<bool(queue)<<"\n";
 G::Runtime runtime;G::RuntimeRequest request{65537,500000,3,200000,48,G::DefaultBudget,64};
 allocationCalls=0;allocationBytes=0;auto built=runtime.CreatePlanResources(request,{allocation});
 expect(built.committed&&built.error==G::RuntimeError::None,"initial Build");expect(allocationBytes==built.candidateOwnedBytes,"all actual buffer ByteWidths incl per-command CBs");
 expect(compileCalls==5,"compile once");const auto allocated=allocationCalls;const auto resident=runtime.ResidentBytes();
 std::cout<<"BUILD owned="<<resident<<" peak="<<built.peakBytes<<" CBs="<<built.commandBuffers<<" actualAllocations="<<allocationCalls<<"\n";
 std::vector<U> references(65537);for(U i=0;i<references.size();++i)references[i]=i%3==0?0x80000000u:i%2;
 std::array<Particle,2> particles{};particles[1].emitter=1;
 std::array<G::Descriptor,3> descriptors{{{0,0,0,1},{4,7,0,1},{2,0,3,1}}};
 auto sorted=input(U(references.size()),4,references.data(),"MeshRuntimeProbe.Sorted");auto pool=input(2,64,particles.data(),"MeshRuntimeProbe.Particles");auto geometry=input(3,16,descriptors.data(),"MeshRuntimeProbe.Descriptors");
 U zeros[16]{};auto other=input(16,4,zeros,"MeshRuntimeProbe.Other");auto pixel=input(16,4,zeros,"MeshRuntimeProbe.Pixel");State saved;
 G::Constants c{};c.entryCount=U(references.size());c.particleCount=2;c.descriptorCount=3;c.ribbonCount=1;c.outputCapacity=500000;c.ready=1;c.epoch=c.expectedEpoch=1;
 auto pub=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,100);
 expect(pub.submitted&&pub.frame==100,"production Execute publication");
 std::uint64_t expectedTotal=0;std::vector<std::array<U,2>> expected;
 for(U i=0;i<references.size();++i){U count=(references[i]&0x80000000u)?2:references[i]==0?2:7;expectedTotal+=count;for(U t=0;t<count;++t)expected.push_back({i,t});}
 auto args=read(pub.indirectArguments,out/"cross_layer.args.raw");auto triangles=read(pub.triangleReferences,out/"cross_layer.triangles.raw");auto status=read(runtime.DiagnosticStatus(),out/"cross_layer.status.raw");
 expect(args==std::vector<U>({3,U(expectedTotal),0,0})&&status[0]==0,"cross-layer actual indirect and status");
 for(std::size_t i=0;i<expected.size();++i)expect(triangles[2*i]==expected[i][0]&&triangles[2*i+1]==expected[i][1],"CPU oracle ordered refs");
 std::cout<<"CROSS_LAYER_CHUNKED=PASS entries="<<references.size()<<" triangles="<<expectedTotal<<"\n";
 std::vector<ID3D11Buffer*> seenCB;bool sawScan=false,sawChunk=false,sawFinal=false;
 for(std::size_t i=0;i<runtime.DiagnosticCommandBufferCount();++i){auto* cb=runtime.DiagnosticCommandBuffer(i);expect(std::find(seenCB.begin(),seenCB.end(),cb)==seenCB.end(),"command CBs have unique real resource identities");seenCB.push_back(cb);
  auto words=read(cb,out/("commandCB_"+std::to_string(i)+".raw"));expect(words[6]==1&&words[7]==1,"all command CBs preuploaded epoch");
  sawScan|=words[9]>0;sawChunk|=words[10]>0;sawFinal|=words[11]==1;}
 expect(sawScan&&sawChunk&&sawFinal,"real CB content differs by scanCount/baseIndex/phase");
 std::cout<<"DISTINCT_REAL_COMMAND_CB_CONTENT=PASS count="<<seenCB.size()<<"\n";
 // Bind the production output as read aliases on EVERY graphics stage. Saved OM
 // UAV aliases the borrowed particle input, which the producer must clear as well.
 saved.bind(pub.triangleReferences,other->uav.get(),pool->uav.get());
 c.epoch=c.expectedEpoch=2;auto again=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,101);
 expect(again.submitted,"repeat Execute");saved.verify(pub.triangleReferences,other->uav.get(),pool->uav.get());
 expect(allocationCalls==allocated&&compileCalls==5,"Execute has no Create/Compile");
 std::cout<<"ALL_STAGE_ALIAS_CS_CB_CLASSINSTANCE_RESTORE=PASS; NO_FRAME_CREATE_COMPILE=PASS\n";
 // A smaller logical entry range must select a DIFFERENT root scan buffer/CB data.
 context->ClearState();c.entryCount=257;c.epoch=c.expectedEpoch=3;pub=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,102);
 args=read(pub.indirectArguments,out/"smaller_root.args.raw");U smallTotal=0;for(U i=0;i<257;++i)smallTotal+=(references[i]&0x80000000u)?2:references[i]==0?2:7;
 expect(pub.submitted&&args[1]==smallTotal,"smaller range picks actual root");
 c.entryCount=0;c.epoch=c.expectedEpoch=4;pub=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,103);
 args=read(pub.indirectArguments,out/"empty.args.raw");expect(pub.submitted&&args==std::vector<U>({3,0,0,0}),"empty clears old count");
 c.entryCount=257;c.epoch=5;c.expectedEpoch=6;saved.bind(pub.triangleReferences,other->uav.get(),pool->uav.get());
 auto invalid=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,104);expect(!invalid.submitted&&runtime.LastError()==G::RuntimeError::Epoch,"invalid epoch rejected");
 saved.verify(pub.triangleReferences,other->uav.get(),pool->uav.get());args=read(runtime.DiagnosticArguments(),out/"invalid_epoch.args.raw");expect(args[1]==0,"invalid epoch cannot reuse args");
 context->ClearState();c.epoch=c.expectedEpoch=7;pub=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,105);expect(pub.submitted,"recover after metadata failure");
 auto same=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,105);expect(!same.submitted&&runtime.LastError()==G::RuntimeError::Epoch,"same epoch rejected");
 c.epoch=c.expectedEpoch=8;c.particleCount=3;invalid=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,106);expect(!invalid.submitted,"physical SRV dimension rejected");
 args=read(runtime.DiagnosticArguments(),out/"invalid_dimension.args.raw");expect(args[1]==0,"dimension failure clears old args");c.particleCount=2;
 // Deterministic allocation failure after two REAL candidate buffers were made.
 failAllocation=allocationCalls+3;auto failed=runtime.CreatePlanResources(request,{allocation});failAllocation=0;
 expect(!failed.committed&&failed.error==G::RuntimeError::Allocation&&runtime.ResidentBytes()==resident,"candidate allocation failure retains old plan");
 c.epoch=c.expectedEpoch=9;pub=runtime.Execute(sorted->srv.get(),pool->srv.get(),geometry->srv.get(),c,107);expect(pub.submitted,"old retained plan executes after allocation failure");
 auto low=request;low.budgetBytes=resident+48;const auto beforeCalls=allocationCalls;auto denied=runtime.CreatePlanResources(low,{allocation});
 expect(!denied.committed&&denied.error==G::RuntimeError::Budget&&allocationCalls==beforeCalls,"growth peak denied before allocating");
 auto growth=runtime.CreatePlanResources(request,{allocation});expect(growth.committed&&growth.peakBytes==resident+growth.candidateOwnedBytes+48,"old+new growth peak");
 expect(runtime.ResidentBytes()==resident+growth.candidateOwnedBytes&&compileCalls==5,"retired plan residency and shader cache");
 context->Flush(); // Completion proof is diagnostic-only: an event query, not a production readback.
 D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT,0};ComPtr<ID3D11Query> event;DX::ThrowIfFailed(device->CreateQuery(&qd,&event));context->End(event.Get());context->Flush();
 while(context->GetData(event.Get(),nullptr,0,0)==S_FALSE)Sleep(1);
 runtime.ReleaseRetiredAfterGPUCompletion();expect(runtime.ResidentBytes()==growth.candidateOwnedBytes,"completed retired bytes released");
 std::cout<<"EMPTY_SMALLER_ROOT_EPOCH_DIMENSIONS=PASS; ALLOCATION_ROLLBACK_BUDGET_OVERLAP=PASS\n";
 if(queue){for(UINT64 i=0;i<queue->GetNumStoredMessagesAllowedByRetrievalFilter();++i){SIZE_T bytes=0;DX::ThrowIfFailed(queue->GetMessage(i,nullptr,&bytes));std::vector<char> storage(bytes);auto* m=reinterpret_cast<D3D11_MESSAGE*>(storage.data());DX::ThrowIfFailed(queue->GetMessage(i,m,&bytes));
  if(m->Severity==D3D11_MESSAGE_SEVERITY_ERROR||m->Severity==D3D11_MESSAGE_SEVERITY_CORRUPTION)throw std::runtime_error(m->pDescription);}}
 std::cout<<"MESH_GEOMETRY_RUNTIME=PASS; debug error/corruption=0 when debug layer available\n";context->ClearState();return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
