#pragma once
#include "GPUParticlesRibbonBindings.h"

namespace RibbonProduction
{
 /** @brief Creates one checked optional buffer; zero capacity means no resource, not a dummy main particle. */
 inline std::unique_ptr<Buffer> MakeBuffer(uint32_t count, uint32_t stride, bool dynamic, const char* name)
 {
  if (!count) return {};
  if (count > (1u << D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP) || uint64_t(count)*stride > UINT32_MAX)
   throw std::overflow_error("Ribbon ByteWidth/element limit");
  D3D11_BUFFER_DESC desc{};desc.ByteWidth=count*stride;desc.StructureByteStride=stride;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  desc.Usage=dynamic?D3D11_USAGE_DYNAMIC:D3D11_USAGE_DEFAULT;desc.CPUAccessFlags=dynamic?D3D11_CPU_ACCESS_WRITE:0;
  desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|(dynamic?0:D3D11_BIND_UNORDERED_ACCESS);
  auto buffer=std::make_unique<Buffer>(desc,nullptr,name);
  D3D11_SHADER_RESOURCE_VIEW_DESC srv{};srv.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;srv.Buffer.NumElements=count;buffer->CreateSRV(srv);
  if(!dynamic){D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};uav.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;uav.Buffer.NumElements=count;buffer->CreateUAV(uav);const UINT zero[4]{};globals::d3d::context->ClearUnorderedAccessViewUint(buffer->uav.get(),zero);}
  return buffer;
 }
 /** @brief Uploads only CPU-write resources; failure is caught by the owning Ribbon transaction. */
 inline void Upload(Buffer& buffer,const void* data,size_t bytes)
 {
  GPUParticlesReloadTrace::Mark("RibbonProduction.Upload.Map.before",bytes);
  D3D11_MAPPED_SUBRESOURCE mapping{};DX::ThrowIfFailed(globals::d3d::context->Map(buffer.resource.get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapping));
  GPUParticlesReloadTrace::Mark("RibbonProduction.Upload.Map.after",bytes);
  std::memcpy(mapping.pData,data,bytes);
  GPUParticlesReloadTrace::Mark("RibbonProduction.Upload.Unmap.before");
  globals::d3d::context->Unmap(buffer.resource.get(),0);
  GPUParticlesReloadTrace::Mark("RibbonProduction.Upload.Unmap.after");
 }
 inline ID3D11Resource* Resource(const std::unique_ptr<Buffer>& buffer){return buffer?buffer->resource.get():nullptr;}
 inline ID3D11ShaderResourceView* View(const std::unique_ptr<Buffer>& buffer){return buffer?buffer->srv.get():nullptr;}
 /** @brief Clears touched producer inputs/outputs between dependent D3D dispatches. */
 inline void Unbind(ID3D11DeviceContext* context){ID3D11ShaderResourceView* reads[4]{};ID3D11UnorderedAccessView* writes[6]{};context->CSSetShaderResources(0,4,reads);context->CSSetUnorderedAccessViews(0,6,writes,nullptr);}
}

void GPUParticles::InvalidateRibbon(bool allowRebuild)
{
 GPUParticlesReloadTrace::Scope trace("InvalidateRibbon");
 GPUParticlesReloadTrace::Mark("InvalidateRibbon.allowRebuild",allowRebuild);
 ribbonRuntime.available=false;ribbonRuntime.frame=UINT32_MAX;ribbonRuntime.pending=allowRebuild;
 runtimeKernel.SetRibbonStreamLimit(0u);
 runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::RibbonChain,0u,0u,48u);
 GPUParticlesReloadTrace::Mark("InvalidateRibbon.consumerDestroy.before",allowRebuild);
 if(allowRebuild)ribbonConsumer={};
 GPUParticlesReloadTrace::Mark("InvalidateRibbon.consumerDestroy.after",allowRebuild);
}

void GPUParticles::PrepareRibbonResources()
{
 GPUParticlesReloadTrace::Scope trace("PrepareRibbonResources");
 if(!ribbonRuntime.pending)return;
 ribbonRuntime.pending=false;ribbonRuntime.available=false;
 try {
  RibbonRuntime candidate;candidate.pending=false;
  if(ribbonIdentityCounter==UINT64_MAX)throw std::overflow_error("Ribbon generation exhausted");
  candidate.resourceGeneration=++ribbonIdentityCounter;candidate.mainGeneration=frameLifecycle.Generation();
  uint32_t historyCount=0,chainCount=0,streamCount=0,endpointCount=0,segmentCount=0,birthCount=0;
  for(uint32_t index=0;index<emitters.size();++index){
   auto& definition=emitters[index];definition.ribbonDense=UINT32_MAX;
   if(definition.renderMode!=RenderMode::Ribbon)continue;
   const auto& config=definition.ribbon;bool history=config.source==GPUParticlesRibbon::SourceKind::SourceHistory;
   uint32_t count=history?config.historyCapacity:definition.quota;
   if(!history&&(count==0||count>65536)){logger::error("[GPU Particles] Ribbon '{}' quota {} outside [1,65536]; rejected",definition.fileName,count);continue;}
   if(uint64_t(endpointCount)+count+(history?1u:0u)>GPUParticlesRibbon::MaximumPoints||uint64_t(segmentCount)+uint64_t(count)*config.subdivisions>GPUParticlesRibbon::MaximumSegments)throw std::overflow_error("Ribbon N/D hard budget");
   RibbonFlow flow;auto& data=flow.data;
   if(ribbonIdentityCounter==UINT64_MAX)throw std::overflow_error("Ribbon generation exhausted");uint64_t generation=++ribbonIdentityCounter;
   uint32_t dense=static_cast<uint32_t>(candidate.flows.size());
   data.mode={uint32_t(config.source),config.facing,config.widthDriver,config.colorDriver};
   data.ranges={history?historyCount:chainCount,count,definition.slotBase,definition.quota};
   data.render={endpointCount,segmentCount,config.subdivisions,index};
   data.generation={uint32_t(generation),uint32_t(generation>>32),uint32_t(candidate.resourceGeneration),uint32_t(candidate.resourceGeneration>>32)};
   data.sampling={config.sampleTime,config.sampleDistance,config.lifetime,config.breakDistance};
   data.geometry={config.segmentLength,config.joinLimit,config.repeatLength,0};data.reference=config.reference;data.uvMode=config.uvMode;
   data.publication={0,uint32_t(candidate.mainGeneration),uint32_t(candidate.mainGeneration>>32),GPUParticlesRibbon::PublicationFlags(dense)};
   flow.phase=config.angle*0.017453292519943295;
   if(history){flow.history.Initialize(config,dense,generation);historyCount+=count+1;}
   else{chainCount+=count;++streamCount;birthCount+=count;}
   endpointCount+=count+(history?1u:0u);segmentCount+=count*config.subdivisions;
   candidate.flows.push_back(std::move(flow));definition.ribbonDense=dense;
  }
  candidate.staticFlowCount=static_cast<uint32_t>(candidate.flows.size());
  bool hasChainPreset=false;
  if(candidate.staticFlowCount>0 && dynamicSuperblocks>0){
   uint32_t maxHist=16u, maxChain=64u, maxSub=1u;
   for(const auto& definition:emitters){
    if(definition.renderMode!=RenderMode::Ribbon)continue;
    if(definition.ribbon.source==GPUParticlesRibbon::SourceKind::SourceHistory)
     maxHist=std::max(maxHist,std::clamp(definition.ribbon.historyCapacity,16u,256u));
    else{
     hasChainPreset=true;
     maxChain=std::max(maxChain,std::clamp(definition.quota,1u,256u));
    }
    maxSub=std::max(maxSub,std::clamp(definition.ribbon.subdivisions,1u,8u));
   }
   for(uint32_t d=0; d<RibbonRuntime::kMaxDynamicRibbonFlows; ++d){
    const uint32_t addEndpoints=std::max(maxHist+1u,hasChainPreset?maxChain:0u);
    const uint32_t addSegments=std::max(maxHist,hasChainPreset?maxChain:0u)*maxSub;
    const uint32_t addChain=hasChainPreset?maxChain:0u;
    const uint32_t addStream=hasChainPreset?1u:0u;
    if(uint64_t(endpointCount)+addEndpoints>GPUParticlesRibbon::MaximumPoints ||
       uint64_t(segmentCount)+addSegments>GPUParticlesRibbon::MaximumSegments)break;
    const uint64_t nextBytes=64ull*(historyCount+maxHist+1u)+48ull*(chainCount+addChain)+32ull*(streamCount+addStream)+
     16ull*(chainCount+addChain)+80ull*(endpointCount+addEndpoints)+16ull*(segmentCount+addSegments)+
     208ull*(candidate.flows.size()+1)+224ull;
    if(nextBytes>256ull*1024*1024)break;
    RibbonRuntime::DynamicRibbonBinding binding{};
    binding.historyBase=historyCount; binding.historyCapacity=maxHist;
    binding.chainBase=chainCount; binding.chainCapacity=addChain;
    binding.endpointBase=endpointCount; binding.segmentBase=segmentCount; binding.maxSubdivisions=maxSub;
    historyCount+=maxHist+1u;
    chainCount+=addChain; streamCount+=addStream; birthCount=chainCount;
    endpointCount+=addEndpoints; segmentCount+=addSegments;
    RibbonFlow dynFlow{};
    dynFlow.data.mode={0u,0u,0u,0u};
    dynFlow.data.ranges={binding.historyBase,1u,0u,0u};
    dynFlow.data.render={binding.endpointBase,binding.segmentBase,1u,UINT32_MAX};
    dynFlow.data.generation={0u,0u,uint32_t(candidate.resourceGeneration),uint32_t(candidate.resourceGeneration>>32)};
    dynFlow.data.publication={0u,uint32_t(candidate.mainGeneration),uint32_t(candidate.mainGeneration>>32),0u};
    candidate.flows.push_back(std::move(dynFlow));
    candidate.dynamicBindings.push_back(binding);
   }
  }
  if(candidate.flows.empty()){
   GPUParticlesReloadTrace::Mark("PrepareRibbonResources.emptyCommit.before",0);
   ribbonRuntime=std::move(candidate);
   runtimeKernel.SetRibbonStreamLimit(0u);
   runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::RibbonChain,0u,0u,48u);
   GPUParticlesReloadTrace::Mark("PrepareRibbonResources.emptyCommit.after",0);
   return;
  }
  candidate.endpointCount=endpointCount;
  const uint64_t rows=candidate.flows.size();
  const uint64_t bytes=64ull*historyCount+48ull*chainCount+32ull*streamCount+16ull*birthCount+80ull*endpointCount+16ull*segmentCount+208ull*rows+224;
  candidate.allocatedBytes=64ull*historyCount+48ull*chainCount+32ull*streamCount+16ull*birthCount+64ull*endpointCount+16ull*segmentCount+192ull*rows+224;
  if(bytes>256ull*1024*1024||candidate.allocatedBytes+ribbonRuntime.allocatedBytes>256ull*1024*1024)throw std::overflow_error("Ribbon reserved/transaction-peak GPU budget exceeds 256MiB");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.history.before",historyCount);
  candidate.history=RibbonProduction::MakeBuffer(historyCount,64,true,"GPUParticles::RibbonHistory");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.history.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.slots.before",chainCount);
  candidate.slots=RibbonProduction::MakeBuffer(chainCount,48,false,"GPUParticles::RibbonChainSlots");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.slots.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.streams.before",streamCount);
  candidate.streams=RibbonProduction::MakeBuffer(streamCount,32,false,"GPUParticles::RibbonStreams");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.streams.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.receipts.before",birthCount);
  candidate.receipts=RibbonProduction::MakeBuffer(birthCount,16,false,"GPUParticles::RibbonReceipts");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.receipts.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.endpoints.before",endpointCount);
  candidate.endpoints=RibbonProduction::MakeBuffer(endpointCount,64,false,"GPUParticles::RibbonEndpoints");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.endpoints.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.segments.before",segmentCount);
  candidate.segments=RibbonProduction::MakeBuffer(segmentCount,16,false,"GPUParticles::RibbonSegments");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.segments.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.counters.before",8);
  candidate.counters=RibbonProduction::MakeBuffer(8,4,false,"GPUParticles::RibbonCounters");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.counters.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.emitters.before",rows);
  candidate.emitters=RibbonProduction::MakeBuffer(static_cast<uint32_t>(rows),192,true,"GPUParticles::RibbonEmitters");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.emitters.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.constants.before");
  candidate.constants=std::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticlesRibbon::EmitterData>(),"GPUParticles::RibbonEmitterCB");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.constants.after");
  auto compile=[&](const wchar_t* path,std::vector<std::pair<const char*,const char*>> defines){winrt::com_ptr<ID3D11ComputeShader> shader;shader.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path,defines,"cs_5_0")));if(!shader)throw std::runtime_error("Ribbon shader returned null");return shader;};
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.emit.before");
  candidate.emit=compile(L"Data\\Shaders\\GPUParticles\\EmitCS.hlsl",{{"GPUPARTICLES_RIBBON_CHAIN","1"}});
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.emit.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.chain.before");
  candidate.chain=compile(L"Data\\Shaders\\GPUParticles\\RibbonChainCS.hlsl",{});
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.chain.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.reset.before");
  candidate.reset=compile(L"Data\\Shaders\\GPUParticles\\RibbonChainCS.hlsl",{{"GPUPARTICLES_RIBBON_RESET","1"}});
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.reset.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.prepare.before");
  candidate.prepare=compile(L"Data\\Shaders\\GPUParticles\\RibbonPrepareCS.hlsl",{});
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.prepare.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.segment.before");
  candidate.segment=compile(L"Data\\Shaders\\GPUParticles\\RibbonSegmentsCS.hlsl",{});
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.compile.segment.after");
  uint32_t streamIndex=0;
  for(size_t fi=0;fi<candidate.flows.size();++fi){auto& flow=candidate.flows[fi];if(flow.data.mode.x==1 || (fi>=candidate.staticFlowCount && hasChainPreset)){
   D3D11_SHADER_RESOURCE_VIEW_DESC srv{};srv.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;srv.Buffer.FirstElement=streamIndex;srv.Buffer.NumElements=1;
   GPUParticlesReloadTrace::Mark("PrepareRibbonResources.streamSRV.before",streamIndex);
   DX::ThrowIfFailed(globals::d3d::device->CreateShaderResourceView(candidate.streams->resource.get(),&srv,flow.streamInput.put()));Util::SetResourceName(flow.streamInput.get(),"GPUParticles::RibbonStreamInput");
   GPUParticlesReloadTrace::Mark("PrepareRibbonResources.streamSRV.after",streamIndex);
   D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};uav.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;uav.Buffer.FirstElement=streamIndex++;uav.Buffer.NumElements=1;
   GPUParticlesReloadTrace::Mark("PrepareRibbonResources.streamUAV.before",uav.Buffer.FirstElement);
   DX::ThrowIfFailed(globals::d3d::device->CreateUnorderedAccessView(candidate.streams->resource.get(),&uav,flow.streamOutput.put()));Util::SetResourceName(flow.streamOutput.get(),"GPUParticles::RibbonStreamOutput");
   GPUParticlesReloadTrace::Mark("PrepareRibbonResources.streamUAV.after",uav.Buffer.FirstElement);
  }}
  candidate.available=true;
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.commit.before",candidate.flows.size());
  ribbonRuntime=std::move(candidate);
  if(hasChainPreset) runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::RibbonChain,0u,1u,48u);
  else runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::RibbonChain,0u,0u,48u);
  runtimeKernel.SetRibbonStreamLimit(static_cast<uint32_t>(ribbonRuntime.dynamicBindings.size()));
  GPUParticlesReloadTrace::Mark("PrepareRibbonResources.commit.after",ribbonRuntime.flows.size());
 }catch(const std::exception& error){InvalidateRibbon(false);logger::error("[GPU Particles] Ribbon resource/shader transaction failed: {}; other shapes continue; explicit invalidation required",error.what());}
 catch(...){InvalidateRibbon(false);logger::error("[GPU Particles] Ribbon resource transaction failed; other shapes continue");}
}

GPUParticlesRibbon::Source GPUParticles::TryResolveRibbonSource(EmitterDefinition& definition,RibbonFlow& flow)
{
 GPUParticlesRibbon::Source result;
 auto spec=std::find_if(settings.Attachments.begin(),settings.Attachments.end(),[&](const auto& item){return item.emitterFile==definition.fileName;});
 RE::NiAVObject* node=definition.attachNode.get();
 definition.ribbonSourceRebound=false;
 if(spec!=settings.Attachments.end()){
  RE::ObjectRefHandle owner;
  auto* root=GetSourceRoot(spec->source,&owner);
  node=root?FollowNodePath(root,spec->path):nullptr;
  auto* ownerRoot=node&&owner?root:nullptr;
  if(!node)owner={};
  definition.ribbonSourceRebound=definition.attachNode.get()!=node ||
   definition.attachOwner.native_handle()!=owner.native_handle() || definition.attachRootIdentity!=ownerRoot;
  definition.attachNode.reset(node);definition.attachOwner=owner;definition.attachRootIdentity=ownerRoot;
  definition.attachSource=spec->source;definition.attachAnchor=spec->anchor;definition.attachRotateDirection=spec->rotateDirection;
  if(!node){flow.sourceNode.reset();return result;}
 }
 const uint32_t bindingKind=node?3u:sourceOverride?1u:settings.FollowPlayer?2u:0u;
 const bool sameBinding=flow.sourceValid&&flow.bindingKind==bindingKind&&flow.sourceNode.get()==node&&flow.bindingAnchor==definition.attachAnchor&&flow.bindingSource==definition.attachSource;
 if(!sameBinding&&ribbonIdentityCounter==UINT64_MAX)throw std::overflow_error("Ribbon binding identity exhausted");
 result.identity=sameBinding?flow.sourceIdentity:++ribbonIdentityCounter;
 flow.bindingKind=bindingKind;flow.bindingAnchor=definition.attachAnchor;flow.bindingSource=definition.attachSource;
 if(node){
  flow.sourceNode.reset(node);auto position=definition.attachAnchor==static_cast<int>(AttachAnchor::BoundsCentre)?node->worldBound.center:node->world.translate;
  result.position={position.x,position.y,position.z};
  GPUParticlesCross::Quaternion rotation;auto x=node->world.rotate*RE::NiPoint3(1,0,0),z=node->world.rotate*RE::NiPoint3(0,0,1);
  if(!GPUParticlesCross::NodeOrientation({x.x,x.y,x.z},{z.x,z.y,z.z},rotation))return result;
  result.orientation={rotation.x,rotation.y,rotation.z,rotation.w};
 }else{
  flow.sourceNode.reset();
  if(settings.FollowPlayer&&!sourceOverride&&!RE::PlayerCharacter::GetSingleton())return result;
  const auto position=ResolveWorldOrigin(definition);result.position={position.x,position.y,position.z};
 }
 result.valid=GPUParticlesRibbon::Finite(result.position);return result;
}

void GPUParticles::AdvanceRibbonSources(float deltaTime,bool paused)
{
 GPUParticlesReloadTrace::Scope trace("AdvanceRibbonSources");
 if(!ribbonRuntime.available)return;
 try{
  for(size_t fi=0;fi<ribbonRuntime.staticFlowCount && fi<ribbonRuntime.flows.size();++fi){auto& flow=ribbonRuntime.flows[fi];auto& data=flow.data;auto& definition=emitters[data.render.w];auto source=TryResolveRibbonSource(definition,flow);
   if(ribbonIdentityCounter==UINT64_MAX)throw std::overflow_error("Ribbon source generation exhausted");
   uint64_t generation=uint64_t(data.generation.x)|(uint64_t(data.generation.y)<<32);
   if(data.mode.x==0){
    GPUParticlesReloadTrace::Mark("AdvanceRibbonSources.historyCPU.before",definition.ribbonDense);
    flow.history.Advance(definition.ribbon,source,deltaTime,paused,++ribbonIdentityCounter);generation=flow.history.generation;
    GPUParticlesReloadTrace::Mark("AdvanceRibbonSources.historyCPU.after",definition.ribbonDense);
   }else{
    bool discontinuity=!flow.sourceValid||flow.sourceIdentity!=source.identity;
    if(!paused&&!flow.wasPaused&&source.valid&&flow.sourceValid&&GPUParticlesRibbon::Distance(data.currentSource,source.position)>definition.ribbon.breakDistance)discontinuity=true;
    if(discontinuity&&source.valid){generation=++ribbonIdentityCounter;flow.resetNeeded=true;flow.sequence=0;}
    if(!paused)flow.phase=std::remainder(flow.phase+definition.ribbon.speed*0.017453292519943295*deltaTime,6.283185307179586);
   }
   data.previousSource=paused||flow.wasPaused||!flow.sourceValid?source.position:data.currentSource;data.currentSource=source.position;data.sourceValid=source.valid?1u:0u;data.orientation=source.orientation;
   data.geometry.w=float(data.mode.x==0?flow.history.phase:flow.phase);data.deltaTime=paused?0:deltaTime;data.generation.x=uint32_t(generation);data.generation.y=uint32_t(generation>>32);
   data.publication.x=globals::state->frameCount;data.birth={0,0,0,definition.ribbon.maxSamples};
   flow.sourceValid=source.valid;flow.sourceIdentity=source.identity;flow.wasPaused=paused;
  }
  const auto& kernelInstances=runtimeKernel.Instances();
  for(auto& binding:ribbonRuntime.dynamicBindings){
   if(!binding.active)continue;
   const uint32_t bSlot=GPUParticlesKernel::TokenSlot(binding.token);
   const bool alive=(bSlot<kernelInstances.size() && kernelInstances[bSlot].token==binding.token &&
    (kernelInstances[bSlot].state==GPUParticlesKernel::InstanceState::Active || kernelInstances[bSlot].state==GPUParticlesKernel::InstanceState::Draining));
   if(!alive){
    binding.active=false;
    const uint32_t dense=ribbonRuntime.staticFlowCount+static_cast<uint32_t>(&binding-ribbonRuntime.dynamicBindings.data());
    if(dense<ribbonRuntime.flows.size()){
     ribbonRuntime.flows[dense].data.sourceValid=0u;
     ribbonRuntime.flows[dense].data.publication.w&=~1u;
    }
   }
  }
  for(uint32_t slot=0;slot<static_cast<uint32_t>(kernelInstances.size());++slot){
   const auto& rec=kernelInstances[slot];
   if(rec.state!=GPUParticlesKernel::InstanceState::Active && rec.state!=GPUParticlesKernel::InstanceState::Draining)continue;
   uint32_t presetIndex=UINT32_MAX;
   for(uint32_t ei=0;ei<static_cast<uint32_t>(emitters.size());++ei){if(emitters[ei].name==rec.presetName){presetIndex=ei;break;}}
   if(presetIndex==UINT32_MAX || emitters[presetIndex].renderMode!=RenderMode::Ribbon)continue;
   const auto& def=emitters[presetIndex];
   const auto& config=def.ribbon;
   const bool isHistory=config.source==GPUParticlesRibbon::SourceKind::SourceHistory;
   size_t dynSlot=SIZE_MAX;
   for(size_t d=0;d<ribbonRuntime.dynamicBindings.size();++d){if(ribbonRuntime.dynamicBindings[d].active && ribbonRuntime.dynamicBindings[d].token==rec.token){dynSlot=d;break;}}
   bool newlyClaimed=false;
   if(dynSlot==SIZE_MAX){
    for(size_t d=0;d<ribbonRuntime.dynamicBindings.size();++d){
     if(!ribbonRuntime.dynamicBindings[d].active && (isHistory || ribbonRuntime.dynamicBindings[d].chainCapacity>0)){
      dynSlot=d; newlyClaimed=true; break;
     }
    }
   }
   if(dynSlot==SIZE_MAX)continue;
   auto& binding=ribbonRuntime.dynamicBindings[dynSlot];
   const uint32_t dense=ribbonRuntime.staticFlowCount+static_cast<uint32_t>(dynSlot);
   if(dense>=ribbonRuntime.flows.size())continue;
   auto& flow=ribbonRuntime.flows[dense];
   auto& data=flow.data;
   const uint32_t globalId=DynamicInstanceBase()+slot;
   const uint32_t logicalQuota=rec.EffectiveQuota();
   const uint32_t count=isHistory?std::min(config.historyCapacity,binding.historyCapacity):std::min(logicalQuota,binding.chainCapacity);
   const uint32_t subdiv=std::min(config.subdivisions,binding.maxSubdivisions);
   if(newlyClaimed){
    binding.active=true; binding.token=rec.token; binding.presetEmitterIndex=presetIndex;
    binding.globalInstanceId=globalId; binding.slotBase=rec.slab.slotBase; binding.quota=isHistory?logicalQuota:count;
    uint64_t gen=++ribbonIdentityCounter;
    data.mode={uint32_t(config.source),config.facing,config.widthDriver,config.colorDriver};
    data.ranges={isHistory?binding.historyBase:binding.chainBase,count,rec.slab.slotBase,isHistory?logicalQuota:count};
    data.render={binding.endpointBase,binding.segmentBase,subdiv,globalId};
    data.generation={uint32_t(gen),uint32_t(gen>>32),uint32_t(ribbonRuntime.resourceGeneration),uint32_t(ribbonRuntime.resourceGeneration>>32)};
    data.sampling={config.sampleTime,config.sampleDistance,config.lifetime,config.breakDistance};
    data.geometry={config.segmentLength,config.joinLimit,config.repeatLength,0};
    data.reference=config.reference; data.uvMode=config.uvMode;
    data.publication={0,uint32_t(ribbonRuntime.mainGeneration),uint32_t(ribbonRuntime.mainGeneration>>32),GPUParticlesRibbon::PublicationFlags(dense)};
    flow.phase=config.angle*0.017453292519943295;
    flow.sourceValid=false; flow.resetNeeded=!isHistory; flow.sequence=0;
    if(isHistory){
     auto dynCfg=config; dynCfg.historyCapacity=count;
     flow.history.Initialize(dynCfg,dense,gen);
    }
   }
   float3 worldPos{};
   GPUParticlesRibbon::Source source{};
   if(ResolveDynamicHostPosition(rec,worldPos)){
    source.position={worldPos.x,worldPos.y,worldPos.z};
    source.identity=rec.token;
    source.valid=GPUParticlesRibbon::Finite(source.position);
   }
   uint64_t generation=uint64_t(data.generation.x)|(uint64_t(data.generation.y)<<32);
   if(data.mode.x==0){
    auto dynCfg=config; dynCfg.historyCapacity=count;
    flow.history.Advance(dynCfg,source,deltaTime,paused,++ribbonIdentityCounter);
    generation=flow.history.generation;
   }else{
    bool discontinuity=!flow.sourceValid||flow.sourceIdentity!=source.identity;
    if(!paused&&!flow.wasPaused&&source.valid&&flow.sourceValid&&GPUParticlesRibbon::Distance(data.currentSource,source.position)>config.breakDistance)discontinuity=true;
    if(discontinuity&&source.valid){generation=++ribbonIdentityCounter;flow.resetNeeded=true;flow.sequence=0;}
    if(!paused)flow.phase=std::remainder(flow.phase+config.speed*0.017453292519943295*deltaTime,6.283185307179586);
   }
   data.previousSource=paused||flow.wasPaused||!flow.sourceValid?source.position:data.currentSource;
   data.currentSource=source.position; data.sourceValid=source.valid?1u:0u; data.orientation=source.orientation;
   data.geometry.w=float(data.mode.x==0?flow.history.phase:flow.phase); data.deltaTime=paused?0:deltaTime;
   data.generation.x=uint32_t(generation); data.generation.y=uint32_t(generation>>32);
   data.publication.x=globals::state->frameCount; data.birth={0,0,0,config.maxSamples};
   flow.sourceValid=source.valid; flow.sourceIdentity=source.identity; flow.wasPaused=paused;
  }
  if(ribbonRuntime.history){
   GPUParticlesReloadTrace::Mark("AdvanceRibbonSources.historyMap.before");
   D3D11_MAPPED_SUBRESOURCE mapping{};DX::ThrowIfFailed(globals::d3d::context->Map(ribbonRuntime.history->resource.get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapping));
   GPUParticlesReloadTrace::Mark("AdvanceRibbonSources.historyMap.after");
   for(size_t fi=0;fi<ribbonRuntime.flows.size();++fi){
    const auto& flow=ribbonRuntime.flows[fi];
    if(flow.data.mode.x==0 && !flow.history.points.empty() && (fi<ribbonRuntime.staticFlowCount || ribbonRuntime.dynamicBindings[fi-ribbonRuntime.staticFlowCount].active))
     std::memcpy(static_cast<std::byte*>(mapping.pData)+size_t(flow.data.ranges.x)*64,flow.history.points.data(),flow.history.points.size()*64);
   }
   GPUParticlesReloadTrace::Mark("AdvanceRibbonSources.historyUnmap.before");
   globals::d3d::context->Unmap(ribbonRuntime.history->resource.get(),0);
   GPUParticlesReloadTrace::Mark("AdvanceRibbonSources.historyUnmap.after");
  }
 }catch(const std::exception& error){InvalidateRibbon(false);logger::error("[GPU Particles] Ribbon source/upload failed: {}; other shapes continue",error.what());}
 catch(...){InvalidateRibbon(false);}
}

bool GPUParticles::BeginRibbonBirths(EmitterDefinition& definition,uint64_t requested,uint32_t& spawnCount)
{
 GPUParticlesReloadTrace::Scope trace("BeginRibbonBirths");
 GPUParticlesReloadTrace::Mark("BeginRibbonBirths.dense",definition.ribbonDense);
 const uint32_t submitted=spawnCount;spawnCount=0;if(!ribbonRuntime.available||definition.ribbonDense>=ribbonRuntime.flows.size())return false;
 try{
  auto context=globals::d3d::context;auto& flow=ribbonRuntime.flows[definition.ribbonDense];auto& data=flow.data;
  if(flow.sequence>UINT64_MAX-requested)throw std::overflow_error("Ribbon logical sequence exhausted");
  uint64_t sequence=flow.sequence;flow.sequence+=requested;
  spawnCount=data.sourceValid?submitted:0u;
  data.birth={uint32_t(sequence),uint32_t(sequence>>32),spawnCount,definition.ribbon.maxSamples};
  GPUParticlesReloadTrace::Mark("BeginRibbonBirths.UpdateCB.before",spawnCount);
  ribbonRuntime.constants->Update(data);
  GPUParticlesReloadTrace::Mark("BeginRibbonBirths.UpdateCB.after",spawnCount);
  ID3D11Buffer* cb=ribbonRuntime.constants->CB();context->CSSetConstantBuffers(3,1,&cb);
  if(flow.resetNeeded){
   ID3D11UnorderedAccessView* resetViews[5]{particleBuffer->uav.get(),deadListBuffer->uav.get(),deadCountBuffer->uav.get(),ribbonRuntime.slots->uav.get(),flow.streamOutput.get()};
   RibbonProduction::Unbind(context);context->CSSetUnorderedAccessViews(0,5,resetViews,nullptr);context->CSSetShader(ribbonRuntime.reset.get(),nullptr,0);
   GPUParticlesReloadTrace::Mark("BeginRibbonBirths.resetDispatch.before",definition.ribbonDense);
   context->Dispatch(1,1,1);
   GPUParticlesReloadTrace::Mark("BeginRibbonBirths.resetDispatch.after",definition.ribbonDense);
   RibbonProduction::Unbind(context);flow.resetNeeded=false;
  }
  ID3D11UnorderedAccessView* receipt=ribbonRuntime.receipts->uav.get();context->CSSetUnorderedAccessViews(3,1,&receipt,nullptr);return true;
 }catch(const std::exception& error){spawnCount=0;InvalidateRibbon(false);logger::error("[GPU Particles] Ribbon births failed: {}; other shapes continue",error.what());return false;}
 catch(...){spawnCount=0;InvalidateRibbon(false);return false;}
}

void GPUParticles::FinishRibbonChain(EmitterDefinition& definition)
{
 GPUParticlesReloadTrace::Scope trace("FinishRibbonChain");
 GPUParticlesReloadTrace::Mark("FinishRibbonChain.dense",definition.ribbonDense);
 if(!ribbonRuntime.available||definition.ribbonDense>=ribbonRuntime.flows.size())return;
 try{
  auto context=globals::d3d::context;auto& flow=ribbonRuntime.flows[definition.ribbonDense];
  RibbonProduction::Unbind(context);ID3D11ShaderResourceView* reads[2]{particleBuffer->srv.get(),ribbonRuntime.receipts->srv.get()};context->CSSetShaderResources(0,2,reads);
  ID3D11UnorderedAccessView* writes[3]{ribbonRuntime.slots->uav.get(),flow.streamOutput.get(),ribbonRuntime.counters->uav.get()};context->CSSetUnorderedAccessViews(3,3,writes,nullptr);
  context->CSSetShader(ribbonRuntime.chain.get(),nullptr,0);
  GPUParticlesReloadTrace::Mark("FinishRibbonChain.Dispatch.before",definition.ribbonDense);
  context->Dispatch(1,1,1);
  GPUParticlesReloadTrace::Mark("FinishRibbonChain.Dispatch.after",definition.ribbonDense);
  RibbonProduction::Unbind(context);
 }catch(...){InvalidateRibbon(false);}
}

bool GPUParticles::BeginDynamicRibbonBirths(uint32_t dense,uint32_t maxSamples,uint64_t requested,uint32_t& spawnCount)
{
 const uint32_t submitted=spawnCount;spawnCount=0;if(!ribbonRuntime.available||dense>=ribbonRuntime.flows.size())return false;
 try{
  auto context=globals::d3d::context;auto& flow=ribbonRuntime.flows[dense];auto& data=flow.data;
  if(flow.sequence>UINT64_MAX-requested)throw std::overflow_error("Ribbon logical sequence exhausted");
  uint64_t sequence=flow.sequence;flow.sequence+=requested;
  spawnCount=data.sourceValid?submitted:0u;
  data.birth={uint32_t(sequence),uint32_t(sequence>>32),spawnCount,maxSamples};
  ribbonRuntime.constants->Update(data);
  ID3D11Buffer* cb=ribbonRuntime.constants->CB();context->CSSetConstantBuffers(3,1,&cb);
  if(flow.resetNeeded){
   ID3D11UnorderedAccessView* resetViews[5]{particleBuffer->uav.get(),deadListBuffer->uav.get(),deadCountBuffer->uav.get(),ribbonRuntime.slots->uav.get(),flow.streamOutput.get()};
   RibbonProduction::Unbind(context);context->CSSetUnorderedAccessViews(0,5,resetViews,nullptr);context->CSSetShader(ribbonRuntime.reset.get(),nullptr,0);
   context->Dispatch(1,1,1);
   RibbonProduction::Unbind(context);flow.resetNeeded=false;
  }
  ID3D11UnorderedAccessView* receipt=ribbonRuntime.receipts->uav.get();context->CSSetUnorderedAccessViews(3,1,&receipt,nullptr);return true;
 }catch(...){spawnCount=0;InvalidateRibbon(false);return false;}
}

void GPUParticles::FinishDynamicRibbonChain(uint32_t dense)
{
 if(!ribbonRuntime.available||dense>=ribbonRuntime.flows.size())return;
 try{
  auto context=globals::d3d::context;auto& flow=ribbonRuntime.flows[dense];
  ribbonRuntime.constants->Update(flow.data);
  ID3D11Buffer* cb=ribbonRuntime.constants->CB();
  RibbonProduction::Unbind(context);
  context->CSSetConstantBuffers(3,1,&cb);
  ID3D11ShaderResourceView* reads[2]{particleBuffer->srv.get(),ribbonRuntime.receipts->srv.get()};context->CSSetShaderResources(0,2,reads);
  ID3D11UnorderedAccessView* writes[3]{ribbonRuntime.slots->uav.get(),flow.streamOutput.get(),ribbonRuntime.counters->uav.get()};context->CSSetUnorderedAccessViews(3,3,writes,nullptr);
  context->CSSetShader(ribbonRuntime.chain.get(),nullptr,0);
  context->Dispatch(1,1,1);
  RibbonProduction::Unbind(context);
 }catch(...){InvalidateRibbon(false);}
}

void GPUParticles::PublishRibbonFrame(bool advanced)
{
 GPUParticlesReloadTrace::Scope trace("PublishRibbonFrame");
 if(!ribbonRuntime.available)return;
 try{
  auto context=globals::d3d::context;
  for(size_t index=0;index<ribbonRuntime.flows.size();++index){
   auto& flow=ribbonRuntime.flows[index];auto& data=flow.data;
   if(index>=ribbonRuntime.staticFlowCount && !ribbonRuntime.dynamicBindings[index-ribbonRuntime.staticFlowCount].active){
    data.sourceValid=0u; data.publication.w&=~1u; continue;
   }
   data.publication.x=globals::state->frameCount;
   data.publication.y=uint32_t(frameLifecycle.Generation());data.publication.z=uint32_t(frameLifecycle.Generation()>>32);
   data.publication.w=GPUParticlesRibbon::PublicationFlags(static_cast<uint32_t>(index));
   if(!advanced)continue;
   GPUParticlesReloadTrace::Mark("PublishRibbonFrame.UpdateCB.before",index);
   ribbonRuntime.constants->Update(data);
   GPUParticlesReloadTrace::Mark("PublishRibbonFrame.UpdateCB.after",index);
   ID3D11Buffer* cb=ribbonRuntime.constants->CB();context->CSSetConstantBuffers(3,1,&cb);
   ID3D11ShaderResourceView* inputs[4]{particleBuffer?particleBuffer->srv.get():nullptr,RibbonProduction::View(ribbonRuntime.history),RibbonProduction::View(ribbonRuntime.slots),flow.streamInput.get()};context->CSSetShaderResources(0,4,inputs);
   ID3D11UnorderedAccessView* endpoints=ribbonRuntime.endpoints->uav.get();context->CSSetUnorderedAccessViews(0,1,&endpoints,nullptr);context->CSSetShader(ribbonRuntime.prepare.get(),nullptr,0);
   uint32_t count=data.ranges.y+(data.mode.x==0?1u:0u);uint32_t groups=(count+255)/256;
   GPUParticlesReloadTrace::Mark("PublishRibbonFrame.prepareDispatch.before",index);
   context->Dispatch(std::min(groups,1024u),(groups+1023)/1024,1);
   GPUParticlesReloadTrace::Mark("PublishRibbonFrame.prepareDispatch.after",index);
   RibbonProduction::Unbind(context);
   ID3D11ShaderResourceView* endpointInput=ribbonRuntime.endpoints->srv.get();context->CSSetShaderResources(0,1,&endpointInput);ID3D11UnorderedAccessView* output[2]{ribbonRuntime.segments->uav.get(),ribbonRuntime.counters->uav.get()};context->CSSetUnorderedAccessViews(0,2,output,nullptr);context->CSSetShader(ribbonRuntime.segment.get(),nullptr,0);
   groups=(data.ranges.y*data.render.z+255)/256;
   GPUParticlesReloadTrace::Mark("PublishRibbonFrame.segmentDispatch.before",index);
   context->Dispatch(std::min(groups,1024u),(groups+1023)/1024,1);
   GPUParticlesReloadTrace::Mark("PublishRibbonFrame.segmentDispatch.after",index);
   RibbonProduction::Unbind(context);
  }
  GPUParticlesReloadTrace::Mark("PublishRibbonFrame.Map.before",ribbonRuntime.flows.size());
  D3D11_MAPPED_SUBRESOURCE mapping{};DX::ThrowIfFailed(context->Map(ribbonRuntime.emitters->resource.get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapping));
  GPUParticlesReloadTrace::Mark("PublishRibbonFrame.Map.after");
  for(size_t index=0;index<ribbonRuntime.flows.size();++index)std::memcpy(static_cast<std::byte*>(mapping.pData)+index*192,&ribbonRuntime.flows[index].data,192);
  GPUParticlesReloadTrace::Mark("PublishRibbonFrame.Unmap.before");
  context->Unmap(ribbonRuntime.emitters->resource.get(),0);
  GPUParticlesReloadTrace::Mark("PublishRibbonFrame.Unmap.after");
  ribbonRuntime.mainGeneration=frameLifecycle.Generation();ribbonRuntime.frame=globals::state->frameCount;
 }catch(const std::exception& error){InvalidateRibbon(false);logger::error("[GPU Particles] Ribbon endpoint publication failed: {}; other shapes continue",error.what());}
 catch(...){InvalidateRibbon(false);}
}

bool GPUParticles::QueryRibbonFrameState(uint32_t frame,RibbonFrameState& result) const
{
 result={};if(!loaded||!settings.Enabled||!globals::d3d::context||!ribbonRuntime.available||!globals::state||globals::state->IsMainOrLoadingMenuOpen()||!RE::Main::WorldRootCamera()||particlePoolRebuildPending||frame!=globals::state->frameCount||ribbonRuntime.frame!=frame||!frameLifecycle.IsReady(frame,true)||ribbonRuntime.mainGeneration!=frameLifecycle.Generation())return false;
 result.frame=frame;result.mainGeneration=ribbonRuntime.mainGeneration;result.resourceGeneration=ribbonRuntime.resourceGeneration;result.endpoints=ribbonRuntime.endpoints->srv;result.segments=ribbonRuntime.segments->srv;result.emitters=ribbonRuntime.emitters->srv;return true;
}
