#pragma once
// Include after the project's PCH (DX::ThrowIfFailed and globals::d3d), as Buffer.h
// requires. Standalone fixtures may supply those two declarations with a real D3D device.
#include "GPUParticlesMeshGeometry.h"
#include "GPUParticlesRibbonBindings.h"
#include "../Buffer.h"
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace Util {
 ID3D11DeviceChild* CompileShader(const wchar_t*,const std::vector<std::pair<const char*,const char*>>&,
  const char*,const char*,uint64_t*,std::vector<uint8_t>*);
}
namespace GPUParticlesMesh::Geometry
{
 /// Optional allocation failure injection/telemetry; never substitutes buffer creation/upload/dispatch.
 struct RuntimeHooks { void (*beforeAllocation)(const char*,std::uint64_t)=nullptr; };
 struct RuntimeRequest {
  std::uint32_t entries{},triangles{},descriptors{};
  std::uint64_t potentialTriangles{},otherResidentBytes{},budgetBytes{DefaultBudget};
  std::uint32_t dispatchGroupLimit{MaximumDispatchGroups};
 };
 enum class RuntimeError { None,InvalidPlan,Budget,Device,Allocation,Inputs,Epoch,Upload,Submission };
 struct RuntimeReport {
  RuntimeError error{RuntimeError::None};
  std::uint64_t candidateOwnedBytes{},residentOwnedBytes{},peakBytes{},borrowedDescriptorBytes{};
  std::uint32_t commandBuffers{};
  bool committed{};
 };
 struct GeometryPublication {
  ID3D11ShaderResourceView* triangleReferences{};
  ID3D11Buffer* indirectArguments{};
  std::uint64_t resourceGeneration{},frame{};
  std::uint32_t epoch{};
  // Submitted means CPU submission succeeded, not a GPU fault readback. GPU faults
  // leave zero instances. Borrowed pointers expire on Build/Execute/invalidation.
  bool submitted{};
 };
 /// Persistent bridge owner. No per-frame Create/Compile, no formal-path GPU readback.
 class Runtime {
  struct Resources {
   ResourcePlan plan;
   std::unique_ptr<Buffer> counts,triangles,status,args;
   std::vector<std::unique_ptr<Buffer>> prefix,sums;
   std::vector<std::unique_ptr<ConstantBuffer>> constants;
   std::uint64_t bytes{},generation{};
   std::uint32_t groupLimit{};
  };
  struct Command {
   std::uint32_t stage{},groups{};
   std::array<std::uint32_t,2> alignment{};
   Constants constants;
   std::array<ID3D11ShaderResourceView*,5> reads{};
   std::array<ID3D11UnorderedAccessView*,5> writes{};
  };
  std::unique_ptr<Resources> active;
  std::vector<std::unique_ptr<Resources>> retired;
  std::array<winrt::com_ptr<ID3D11ComputeShader>,5> shaders;
  winrt::com_ptr<ID3D11Device> device;
  winrt::com_ptr<ID3D11DeviceContext> context;
  std::uint64_t generation{};
  std::uint32_t lastEpoch{};
  GeometryPublication publication;
  RuntimeError lastError{RuntimeError::None};
  static std::size_t ChunkCount(std::uint32_t count,std::uint32_t limit) {return Dispatches(count,limit).size();}
  static std::size_t CommandCount(const ResourcePlan& plan,std::uint32_t limit) {
   std::size_t count=2+ChunkCount(plan.entryCapacity,limit)+ChunkCount(plan.triangleCapacity,limit);
   if(plan.entryCapacity)for(std::size_t i=0;i<plan.levels.size();++i) {
    count+=ChunkCount(plan.levels[i].count,limit);
    if(i+1<plan.levels.size())count+=ChunkCount(plan.levels[i].count,limit);
   }
   return count;
  }
  static void Gate(RuntimeHooks hooks,const std::string& name,std::uint64_t bytes) {
   if(hooks.beforeAllocation)hooks.beforeAllocation(name.c_str(),bytes);
  }
  static std::unique_ptr<Buffer> Make(std::uint32_t count,std::uint32_t stride,const std::string& name,
   RuntimeHooks hooks,bool raw=false,bool indirect=false) {
   if(!count || count>MaximumBufferElements || std::uint64_t(count)*stride>UINT32_MAX)throw std::overflow_error("Mesh bridge ByteWidth");
   D3D11_BUFFER_DESC d{};d.ByteWidth=count*stride;d.Usage=D3D11_USAGE_DEFAULT;
   d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
   d.MiscFlags=raw?D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS:D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
   if(indirect)d.MiscFlags|=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
   d.StructureByteStride=raw?0:stride;Gate(hooks,name,d.ByteWidth);
   auto b=std::make_unique<Buffer>(d,nullptr,name.c_str());
   D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.ViewDimension=D3D11_SRV_DIMENSION_BUFFEREX;
   s.Format=raw?DXGI_FORMAT_R32_TYPELESS:DXGI_FORMAT_UNKNOWN;s.BufferEx.NumElements=count;
   s.BufferEx.Flags=raw?D3D11_BUFFEREX_SRV_FLAG_RAW:0;b->CreateSRV(s);
   D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;
   u.Format=s.Format;u.Buffer.NumElements=count;u.Buffer.Flags=raw?D3D11_BUFFER_UAV_FLAG_RAW:0;b->CreateUAV(u);
   return b;
  }
  bool DeviceCurrent() const noexcept {
   return device && context && globals::d3d::device==device.get() && globals::d3d::context==context.get() &&
    SUCCEEDED(device->GetDeviceRemovedReason());
  }
  static void Unbind(ID3D11DeviceContext* c) noexcept {
   ID3D11ShaderResourceView* s[7]{};ID3D11UnorderedAccessView* u[8]{};
   c->CSSetShaderResources(0,7,s);c->CSSetUnorderedAccessViews(0,8,u,nullptr);
  }
  std::array<ID3D11Resource*,16> Aliases(const std::array<winrt::com_ptr<ID3D11Resource>,3>& inputs={}) const noexcept {
   std::array<ID3D11Resource*,16> result{};std::size_t i=0;
   if(active){for(auto p:{active->counts.get(),active->triangles.get(),active->status.get(),active->args.get()})result[i++]=p->resource.get();
    for(auto& b:active->prefix)result[i++]=b->resource.get();for(auto& b:active->sums)result[i++]=b->resource.get();}
   for(auto& input:inputs)result[i++]=input.get();return result;
  }
  void ClearUnsafe() noexcept {
   publication={};
   if(!active || !DeviceCurrent())return;
   // Raw UAV Clear broadcasts Values[0] to every DWORD. All-zero args are
   // intentionally used on CPU failure; ArgsCS writes {3,count,0,0} on success.
   const UINT args[4]{},status[4]{1,1,1,1};
   context->ClearUnorderedAccessViewUint(active->args->uav.get(),args);
   context->ClearUnorderedAccessViewUint(active->status->uav.get(),status);
  }
  bool Input(ID3D11ShaderResourceView* view,std::uint32_t count,std::uint32_t stride,
   winrt::com_ptr<ID3D11Resource>& resource) const noexcept {
   if(!view || count>MaximumBufferElements)return false;
   D3D11_SHADER_RESOURCE_VIEW_DESC s{};view->GetDesc(&s);
   if(s.Format!=DXGI_FORMAT_UNKNOWN || (s.ViewDimension!=D3D11_SRV_DIMENSION_BUFFER && s.ViewDimension!=D3D11_SRV_DIMENSION_BUFFEREX) ||
    s.Buffer.FirstElement!=0 || s.Buffer.NumElements<count || s.Buffer.NumElements>MaximumBufferElements)return false;
   view->GetResource(resource.put());winrt::com_ptr<ID3D11Buffer> buffer;
   if(FAILED(resource->QueryInterface(__uuidof(ID3D11Buffer),buffer.put_void())))return false;
   winrt::com_ptr<ID3D11Device> owner;resource->GetDevice(owner.put());if(owner.get()!=device.get())return false;
   D3D11_BUFFER_DESC d{};buffer->GetDesc(&d);
   if(d.StructureByteStride!=stride || !(d.MiscFlags&D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) ||
    !(d.BindFlags&D3D11_BIND_SHADER_RESOURCE) || std::uint64_t(s.Buffer.NumElements)*stride>d.ByteWidth)return false;
   auto owned=Aliases();for(auto p:owned)if(p && p==resource.get())return false;
   return true;
  }
 public:
  Runtime()=default;
  Runtime(const Runtime&)=delete;
  Runtime& operator=(const Runtime&)=delete;
  /// Bytes still owned, including old plans explicitly retained until GPU completion.
  std::uint64_t ResidentBytes() const noexcept {
   std::uint64_t bytes=active?active->bytes:0;for(auto& p:retired)bytes+=p->bytes;return bytes;
  }
  /// Caller MUST prove all commands using retired plans have completed before this call.
  void ReleaseRetiredAfterGPUCompletion() noexcept {retired.clear();}
  /// Invalidate publication and indirect instance count without dropping the reusable plan.
  void Invalidate() noexcept {
   publication={};if(!active || !DeviceCurrent())return;
   GPUParticlesRibbon::ProducerBindings guard(context.get(),Aliases());ClearUnsafe();
  }
  /// Build transaction. otherResidentBytes MUST include assets, sidecars, external
  /// descriptors, sort growth, and any parent-held old allocations. Shader/view
  /// driver overhead is opaque; this ledger reports nominal GPU buffer ByteWidths.
  RuntimeReport CreatePlanResources(const RuntimeRequest& request,RuntimeHooks hooks={}) noexcept {
   Invalidate();RuntimeReport report;report.residentOwnedBytes=ResidentBytes();
   try {
    if(!globals::d3d::device || !globals::d3d::context || globals::d3d::device->GetFeatureLevel()<D3D_FEATURE_LEVEL_11_0 ||
     globals::d3d::context->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || FAILED(globals::d3d::device->GetDeviceRemovedReason())) {
     report.error=RuntimeError::Device;return report;
    }
    winrt::com_ptr<ID3D11Device> owner;globals::d3d::context->GetDevice(owner.put());
    if(owner.get()!=globals::d3d::device || (device && !DeviceCurrent())){report.error=RuntimeError::Device;return report;}
    auto plan=Plan(request.entries,request.triangles,request.descriptors,request.potentialTriangles,UINT64_MAX);
    if(!plan.valid || !request.dispatchGroupLimit || request.dispatchGroupLimit>MaximumDispatchGroups || generation==UINT64_MAX) {
     report.error=RuntimeError::InvalidPlan;return report;
    }
    const auto commands=CommandCount(plan,request.dispatchGroupLimit);
    report.borrowedDescriptorBytes=16ull*request.descriptors;
    report.candidateOwnedBytes=plan.bytes-report.borrowedDescriptorBytes-sizeof(Constants)+sizeof(Constants)*commands;
    report.commandBuffers=static_cast<std::uint32_t>(commands);
    if(request.otherResidentBytes<report.borrowedDescriptorBytes || request.otherResidentBytes>UINT64_MAX-report.residentOwnedBytes ||
     request.otherResidentBytes+report.residentOwnedBytes>UINT64_MAX-report.candidateOwnedBytes) {
     report.error=RuntimeError::Budget;return report;
    }
    report.peakBytes=request.otherResidentBytes+report.residentOwnedBytes+report.candidateOwnedBytes;
    if(report.peakBytes>request.budgetBytes){report.error=RuntimeError::Budget;return report;}
    auto candidate=std::make_unique<Resources>();candidate->plan=std::move(plan);candidate->bytes=report.candidateOwnedBytes;
    candidate->generation=generation+1;candidate->groupLimit=request.dispatchGroupLimit;
    candidate->counts=Make(std::max(1u,request.entries),4,"GPUParticles::MeshGeometry.Counts",hooks);
    candidate->triangles=Make(request.triangles,8,"GPUParticles::MeshGeometry.Triangles",hooks);
    candidate->status=Make(4,4,"GPUParticles::MeshGeometry.Status",hooks,true);
    candidate->args=Make(4,4,"GPUParticles::MeshGeometry.Args",hooks,true,true);
    for(std::size_t i=0;i<candidate->plan.levels.size();++i){auto l=candidate->plan.levels[i];
     candidate->prefix.push_back(Make(l.count,4,"GPUParticles::MeshGeometry.Prefix"+std::to_string(i),hooks));
     candidate->sums.push_back(Make(l.blocks,4,"GPUParticles::MeshGeometry.Sums"+std::to_string(i),hooks));}
    for(std::size_t i=0;i<commands;++i){auto name="GPUParticles::MeshGeometry.CommandCB"+std::to_string(i);Gate(hooks,name,sizeof(Constants));
     candidate->constants.push_back(std::make_unique<ConstantBuffer>(ConstantBufferDesc<Constants>(),name.c_str()));}
    auto compiled=shaders;
    const wchar_t* paths[]{L"Data\\Shaders\\GPUParticles\\MeshTriangleCountCS.hlsl",L"Data\\Shaders\\GPUParticles\\MeshTriangleScanCS.hlsl",L"Data\\Shaders\\GPUParticles\\MeshTriangleAddCS.hlsl",L"Data\\Shaders\\GPUParticles\\MeshTriangleExpandCS.hlsl",L"Data\\Shaders\\GPUParticles\\MeshTriangleArgsCS.hlsl"};
    for(std::size_t i=0;i<compiled.size();++i)if(!compiled[i]) {
     compiled[i].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(paths[i],{},"cs_5_0","main",nullptr,nullptr)));
     if(!compiled[i])throw std::runtime_error("Mesh bridge shader unavailable");
     Util::SetResourceName(compiled[i].get(),"GPUParticles::MeshGeometry.Shader%u",static_cast<unsigned>(i));
    }
    // reserve before moving the old plan: allocation failure must retain it intact.
    if(active)retired.reserve(retired.size()+1);
    if(active)retired.push_back(std::move(active));active=std::move(candidate);shaders=std::move(compiled);
    if(!device){device.copy_from(globals::d3d::device);context.copy_from(globals::d3d::context);}
    generation=active->generation;lastEpoch=0;report.committed=true;report.residentOwnedBytes=ResidentBytes();lastError=RuntimeError::None;
   }catch(...){report.error=RuntimeError::Allocation;report.residentOwnedBytes=ResidentBytes();lastError=report.error;}
   return report;
  }
  /// Validates current CPU metadata/SRV ranges, clears stale publication, uploads ALL
  /// distinct command CBs, then dispatches the actual five production shaders.
  GeometryPublication Execute(ID3D11ShaderResourceView* sorted,ID3D11ShaderResourceView* particles,
   ID3D11ShaderResourceView* descriptors,Constants constants,std::uint64_t frame) noexcept {
   publication={};lastError=RuntimeError::Inputs;
   if(!active || !DeviceCurrent()){lastError=RuntimeError::Device;return {};}
   std::array<winrt::com_ptr<ID3D11Resource>,3> inputs;
   const bool ranges=Input(sorted,constants.entryCount,4,inputs[0]) && Input(particles,constants.particleCount,64,inputs[1]) &&
    Input(descriptors,constants.descriptorCount,16,inputs[2]);
   GPUParticlesRibbon::ProducerBindings guard(context.get(),Aliases(inputs));ClearUnsafe();
   if(!ranges || constants.entryCount>active->plan.entryCapacity || constants.descriptorCount>active->plan.descriptorCapacity ||
    !constants.outputCapacity || constants.outputCapacity>active->plan.triangleCapacity || constants.outputCapacity>constants.triangleLimit ||
    !constants.ready || constants.ready!=1 || constants.ribbonCount>MaximumBufferElements || constants.baseIndex || constants.scanCount || constants.phase ||
    constants.reserved[0] || constants.reserved[1] || constants.reserved[2] || constants.reserved[3])return {};
   if(!constants.epoch || constants.epoch!=constants.expectedEpoch || constants.epoch==lastEpoch){lastError=RuntimeError::Epoch;return {};}
   lastEpoch=constants.epoch;
   try {
    std::vector<Command> commands;commands.reserve(active->constants.size());
    auto append=[&](std::uint32_t stage,std::uint32_t count,Constants c,
     std::array<ID3D11ShaderResourceView*,5> reads,std::array<ID3D11UnorderedAccessView*,5> writes) {
     for(auto chunk:Dispatches(count,active->groupLimit)){c.baseIndex=chunk.baseIndex;commands.push_back({stage,chunk.groups,{},c,reads,writes});}
    };
    std::array<ID3D11ShaderResourceView*,5> s{};std::array<ID3D11UnorderedAccessView*,5> u{};
    u[3]=active->status->uav.get();u[4]=active->args->uav.get();commands.push_back({4,1,{},constants,s,u});
    u[4]=nullptr;u[0]=active->counts->uav.get();s[0]=sorted;s[1]=particles;s[2]=descriptors;append(0,constants.entryCount,constants,s,u);
    std::vector<std::uint32_t> levels;
    if(constants.entryCount)for(auto n=constants.entryCount;;){levels.push_back(n);auto blocks=(n+255)/256;if(blocks==1)break;n=blocks;}
    s={};u={};u[3]=active->status->uav.get();
    for(std::size_t i=0;i<levels.size();++i){auto c=constants;c.scanCount=levels[i];
     s[3]=i?active->sums[i-1]->srv.get():active->counts->srv.get();u[0]=active->prefix[i]->uav.get();u[1]=active->sums[i]->uav.get();append(1,levels[i],c,s,u);}
    u[1]=nullptr;
    for(std::size_t i=levels.size();i>1;--i){auto c=constants;c.scanCount=levels[i-2];s[3]=active->prefix[i-1]->srv.get();u[0]=active->prefix[i-2]->uav.get();append(2,c.scanCount,c,s,u);}
    const auto root=levels.empty()?0:levels.size()-1;
    s={};u={};s[3]=active->prefix[0]->srv.get();s[4]=active->sums[root]->srv.get();u[2]=active->triangles->uav.get();u[3]=active->status->uav.get();
    if(constants.entryCount)append(3,constants.outputCapacity,constants,s,u);
    s={};u={};s[3]=active->sums[root]->srv.get();u[3]=active->status->uav.get();u[4]=active->args->uav.get();constants.phase=1;
    commands.push_back({4,1,{},constants,s,u});
    if(commands.size()>active->constants.size())throw std::overflow_error("Mesh command cache capacity");
    lastError=RuntimeError::Upload;
    for(std::size_t i=0;i<commands.size();++i)active->constants[i]->Update(commands[i].constants);
    lastError=RuntimeError::Submission;
    for(std::size_t i=0;i<commands.size();++i){auto& command=commands[i];Unbind(context.get());
     auto cb=active->constants[i]->CB();context->CSSetConstantBuffers(0,1,&cb);context->CSSetShader(shaders[command.stage].get(),nullptr,0);
     context->CSSetShaderResources(0,5,command.reads.data());context->CSSetUnorderedAccessViews(0,5,command.writes.data(),nullptr);context->Dispatch(command.groups,1,1);}
    Unbind(context.get());
    if(FAILED(device->GetDeviceRemovedReason())){ClearUnsafe();lastError=RuntimeError::Device;return {};}
    publication={active->triangles->srv.get(),active->args->resource.get(),generation,frame,constants.epoch,true};lastError=RuntimeError::None;
   }catch(...){Unbind(context.get());ClearUnsafe();}
   return publication;
  }
  /// Last CPU-side failure; GPU data validation is represented by zero indirect count.
  RuntimeError LastError() const noexcept {return lastError;}
  /// Diagnostic inspection of persistent command CB identity/content, never a rendering dependency.
  std::size_t DiagnosticCommandBufferCount() const noexcept {return active?active->constants.size():0;}
  /// Returns a borrowed CB for a valid diagnostic index; no CPU readback occurs here.
  ID3D11Buffer* DiagnosticCommandBuffer(std::size_t i) const noexcept {return active && i<active->constants.size()?active->constants[i]->CB():nullptr;}
  /// Diagnostic access only; production consumers must use the returned publication.
  ID3D11ShaderResourceView* DiagnosticStatus() const noexcept {return active?active->status->srv.get():nullptr;}
  /// Diagnostic access permits verifying stale indirect count clearing on failed Execute.
  ID3D11Buffer* DiagnosticArguments() const noexcept {return active?active->args->resource.get():nullptr;}
 };
}
