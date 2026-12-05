#pragma once
#include "GPUParticlesRibbonRenderBindings.h"

void GPUParticles::PrepareRibbonConsumerResources()
{
 GPUParticlesReloadTrace::Scope trace("PrepareRibbonConsumerResources");
 ribbonConsumer.ready=false;ribbonConsumer.pointReady=false;
 RibbonFrameState published;
 if(!globals::state || !QueryRibbonFrameState(globals::state->frameCount,published))return;
 if(ribbonConsumer.generation!=published.resourceGeneration)ribbonConsumer={};
 if(ribbonConsumer.attempted)return;
 ribbonConsumer.attempted=true;ribbonConsumer.generation=published.resourceGeneration;
 try {
  RibbonConsumer candidate;candidate.attempted=true;candidate.generation=published.resourceGeneration;
  const uint32_t endpoints=ribbonRuntime.endpointCount;
  candidate.pointCount=endpoints;
  for(const auto& definition:emitters)if(definition.renderMode!=RenderMode::Volume && (definition.renderMode==RenderMode::Ribbon?definition.ribbonDense<ribbonRuntime.flows.size():definition.quota!=0))++candidate.constantCount;
  if(ribbonRuntime.allocatedBytes+16ull*endpoints+208ull*ribbonRuntime.flows.size()+304ull*candidate.constantCount>256ull*1024*1024)throw std::overflow_error("Ribbon consumer preparation exceeds 256MiB");
  candidate.points=RibbonProduction::MakeBuffer(endpoints,16,false,"GPUParticles::RibbonPointResults");
  const auto compileVertex=[&](std::vector<std::pair<const char*,const char*>> defines){winrt::com_ptr<ID3D11VertexShader> shader;shader.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl",defines,"vs_5_0")));if(!shader)throw std::runtime_error("Ribbon vertex compilation failed");return shader;};
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.vertex.before");
  candidate.vertex=compileVertex({{"GPUPARTICLES_RIBBON_RENDER","1"}});
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.vertex.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.sortedVertex.before");
  candidate.sortedVertex=compileVertex({{"GPUPARTICLES_RIBBON_RENDER","1"},{"GPUPARTICLES_SORTED_LIST","1"}});
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.sortedVertex.after");
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.crossVertex.before");
  candidate.crossVertex=compileVertex({{"GPUPARTICLES_RIBBON_RENDER","1"},{"GPUPARTICLES_SORTED_LIST","1"},{"GPUPARTICLES_CROSS_BILLBOARD","1"}});
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.crossVertex.after");
  std::vector<std::pair<const char*,const char*>> lighting{{"GPUPARTICLES_RIBBON_RENDER","1"},{"GPUPARTICLES_SCENE_VOLUMETRIC_FOG","1"}};
  if(globals::features::exponentialHeightFog.loaded)lighting.push_back({"EXP_HEIGHT_FOG",nullptr});
  if(globals::features::ibl.loaded)lighting.push_back({"IBL",nullptr});
  if(globals::features::screenSpaceGI.loaded)lighting.push_back({"SSGI",nullptr});
  if(globals::features::volumetricShadows.loaded)lighting.push_back({"VOLUMETRIC_SHADOWS",nullptr});
  if(globals::features::skylighting.loaded&&globals::features::skylighting.texProbeArray)lighting.push_back({"SKYLIGHTING",nullptr});
  for (bool clipProbe : {false, true}) {
   auto defines = lighting;
   if (clipProbe) defines.push_back({"GPUPARTICLES_CLIP_PROBE", "1"});
   else if (settings.TransparentMotionVectors) defines.push_back({"GPUPARTICLES_TRANSPARENT_MOTION", "1"});
   GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.pixel.before",clipProbe);
   candidate.pixel[clipProbe].attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderPS.hlsl",defines,"ps_5_0")));
   GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.pixel.after",clipProbe);
   if (!candidate.pixel[clipProbe]) throw std::runtime_error("Ribbon pixel compilation failed");
  }
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.sort.before");
  candidate.sort.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RibbonSortBuildCS.hlsl",{},"cs_5_0")));
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.compile.sort.after");
  if(!candidate.sort)throw std::runtime_error("Ribbon sort compilation failed");
  D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sampler.AddressU=D3D11_TEXTURE_ADDRESS_WRAP;sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
  DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&sampler,candidate.sampler.put()));Util::SetResourceName(candidate.sampler.get(),"GPUParticles::RibbonWrapSampler");
  D3D11_RASTERIZER_DESC rasterizer{};rasterizer.FillMode=D3D11_FILL_SOLID;rasterizer.CullMode=D3D11_CULL_NONE;rasterizer.DepthClipEnable=TRUE;
  DX::ThrowIfFailed(globals::d3d::device->CreateRasterizerState(&rasterizer,candidate.rasterizer.put()));Util::SetResourceName(candidate.rasterizer.get(),"GPUParticles::RibbonDoubleSided");
  candidate.emitters.resize(emitters.size());candidate.configurations.resize(ribbonRuntime.flows.size());candidate.outputs.resize(ribbonRuntime.flows.size());
  for(size_t index=0;index<emitters.size();++index){const auto& definition=emitters[index];if(definition.renderMode==RenderMode::Volume || (definition.renderMode==RenderMode::Ribbon?definition.ribbonDense>=ribbonRuntime.flows.size():definition.quota==0))continue;candidate.emitters[index]=std::make_unique<ConstantBuffer>(ConstantBufferDesc<EmitterData>(),"GPUParticles::RibbonLegacyEmitterCB");}
  for(auto& constants:candidate.configurations)constants=std::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticlesRibbon::EmitterData>(),"GPUParticles::RibbonSortEmitterCB");
  for(auto& constants:candidate.outputs)constants=std::make_unique<ConstantBuffer>(ConstantBufferDesc<RibbonSortOutput>(),"GPUParticles::RibbonSortOutputCB");
  candidate.available=true;
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.commit.before",candidate.pointCount);
  ribbonConsumer=std::move(candidate);
  GPUParticlesReloadTrace::Mark("PrepareRibbonConsumerResources.commit.after",ribbonConsumer.pointCount);
 }catch(const std::exception& error){logger::error("[GPU Particles] Ribbon consumer resources failed: {}; old shapes retained",error.what());}
 catch(...){logger::error("[GPU Particles] Ribbon consumer resources failed; old shapes retained");}
}

bool GPUParticles::PrepareRibbonDraws()
{
 GPUParticlesReloadTrace::Scope trace("PrepareRibbonDraws");
 RibbonFrameState published;
 if(!ribbonConsumer.available || !globals::state || !QueryRibbonFrameState(globals::state->frameCount,published) || ribbonConsumer.generation!=published.resourceGeneration){ribbonConsumer.ready=false;return false;}
 ribbonConsumer.ready=true;
 try {
  for(const auto& group:renderGroups)if(group.hasRibbon && uint64_t(group.totalEntries)*group.planeBudget>16777216ull)throw std::overflow_error("Ribbon group instance budget");
  const uint64_t count=ribbonRuntime.flows.size();
  const uint64_t drawLimit=count+renderGroups.size();
  uint64_t crossDrawCount=0;for(const auto& group:renderGroups)if(group.hasRibbon&&group.hasCross)++crossDrawCount;
  uint32_t required=0;for(const auto& group:renderGroups)required=std::max(required,group.totalEntries);
  uint64_t baseRequired=0;
  for(const auto& group:renderGroups){uint64_t oldEntries=0;for(auto index:group.emitters)if(emitters[index].renderMode!=RenderMode::Ribbon)oldEntries+=EmitterSortEntryCount(emitters[index]);baseRequired=std::max(baseRequired,oldEntries);}
  const uint64_t additionalSort=12ull*(required>baseRequired?required-baseRequired:0);
  // Includes all named consumer CBs, point output, sort growth and transaction overlap.
  const uint64_t consumerBytes=16ull*ribbonConsumer.pointCount+208ull*count+32ull*drawLimit+16ull*crossDrawCount+304ull*ribbonConsumer.constantCount+additionalSort;
  const uint64_t fixedSortBytes=(required || sortBinBuffer || sortRankBuffer)?2ull*sizeof(uint32_t)*kSortBinCount:0ull;
  const uint64_t peakBytes=ribbonRuntime.allocatedBytes+consumerBytes-additionalSort+fixedSortBytes+(required>sortCapacity?12ull*required+12ull*sortCapacity:12ull*sortCapacity);
  if(ribbonRuntime.allocatedBytes+consumerBytes>256ull*1024*1024 || peakBytes>256ull*1024*1024)throw std::overflow_error("Ribbon consumer/sort transaction peak exceeds 256MiB");
  for(uint32_t index=0;index<emitters.size();++index){if(!ribbonConsumer.emitters[index])continue;const auto& definition=emitters[index];auto data=BuildEmitterData(definition,definition.previousWorldPosition,index,definition.slotBase,0);if(definition.renderMode==RenderMode::Ribbon && definition.ribbonDense<ribbonRuntime.flows.size()){data.maxParticles=ribbonRuntime.flows[definition.ribbonDense].data.ranges.y*definition.ribbon.subdivisions;}
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.emitterUpdateCB.before",index);
   ribbonConsumer.emitters[index]->Update(data);
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.emitterUpdateCB.after",index);
  }
  for(size_t dense=0;dense<ribbonRuntime.flows.size();++dense){const auto& data=ribbonRuntime.flows[dense].data;
   if(dense>=ribbonRuntime.staticFlowCount && !ribbonRuntime.dynamicBindings[dense-ribbonRuntime.staticFlowCount].active)continue;
   const uint32_t entryBase=(dense<ribbonRuntime.staticFlowCount)?emitters[data.render.w].groupEntryBase:ribbonRuntime.dynamicBindings[dense-ribbonRuntime.staticFlowCount].groupEntryBase;
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.configurationUpdateCB.before",dense);
   ribbonConsumer.configurations[dense]->Update(data);
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.configurationUpdateCB.after",dense);
   RibbonSortOutput output{entryBase,data.render.y,data.ranges.y*data.render.z,static_cast<uint32_t>(dense)};
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.outputUpdateCB.before",dense);
   ribbonConsumer.outputs[dense]->Update(output);
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.outputUpdateCB.after",dense);
  }
  size_t cursor=0;
  auto prepareDraw=[&](uint32_t entries,uint32_t planes,uint32_t dense,bool cross){
   if(uint64_t(entries)*planes>16777216ull)throw std::overflow_error("Ribbon draw instance limit");
   if(cursor==ribbonConsumer.draws.size()){RibbonDrawPlan plan;plan.constants=std::make_unique<ConstantBuffer>(ConstantBufferDesc<RibbonDrawData>(),"GPUParticles::RibbonDrawCB");ribbonConsumer.draws.push_back(std::move(plan));}
   auto& plan=ribbonConsumer.draws[cursor++];plan.entries=entries;plan.planes=planes;plan.dense=dense;
   uint32_t flags=1u|(ribbonConsumer.pointReady?2u:0u)|(dense==UINT32_MAX?0u:dense<<2);
   RibbonDrawData data{entries,planes,uint32_t(published.resourceGeneration),uint32_t(published.resourceGeneration>>32),published.frame,uint32_t(published.mainGeneration),uint32_t(published.mainGeneration>>32),flags};
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.drawUpdateCB.before",dense);
   plan.constants->Update(data);
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.drawUpdateCB.after",dense);
   if(cross){if(!plan.crossConstants)plan.crossConstants=std::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticlesCross::UInt4>(),"GPUParticles::RibbonCrossDrawCB");
    GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.crossUpdateCB.before",dense);
    plan.crossConstants->Update(GPUParticlesCross::UInt4{planes,entries,crossResourceGeneration,0});
    GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.crossUpdateCB.after",dense);
   }else plan.crossConstants.reset();
  };
  for(size_t dense=0;dense<ribbonRuntime.flows.size();++dense){
   const auto& flow=ribbonRuntime.flows[dense];
   if(dense<ribbonRuntime.staticFlowCount){
    const auto& definition=emitters[flow.data.render.w];
    if(definition.blendMode==BlendMode::Additive)prepareDraw(flow.data.ranges.y*flow.data.render.z,1,definition.ribbonDense,false);
   }else{
    const auto& b=ribbonRuntime.dynamicBindings[dense-ribbonRuntime.staticFlowCount];
    if(b.active && b.presetEmitterIndex<emitters.size() && emitters[b.presetEmitterIndex].blendMode==BlendMode::Additive)
     prepareDraw(flow.data.ranges.y*flow.data.render.z,1,static_cast<uint32_t>(dense),false);
   }
  }
  for(const auto& group:renderGroups)if(group.hasRibbon)prepareDraw(group.totalEntries,group.planeBudget,UINT32_MAX,group.hasCross);
  ribbonConsumer.draws.resize(cursor);
  // Existing CreateSortResources already commits all five resources only after creation succeeds.
  // It is last: no fallible CPU preparation remains after shared resources are committed.
  if(required>sortCapacity){
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.sharedSortGrow.before",required);
   CreateSortResources();
   GPUParticlesReloadTrace::Mark("PrepareRibbonDraws.sharedSortGrow.after",sortCapacity);
  }
  ribbonConsumer.frame=published.frame;ribbonConsumer.mainGeneration=published.mainGeneration;
  return true;
 }catch(const std::exception& error){logger::error("[GPU Particles] Ribbon draw preparation failed: {}; old shapes retained",error.what());}
 catch(...){logger::error("[GPU Particles] Ribbon draw preparation failed; old shapes retained");}
 ribbonConsumer.ready=false;ribbonConsumer.available=false;
 BuildRenderGroups();
 return false;
}

bool GPUParticles::BindRibbonDraw(uint32_t entries,uint32_t planes,uint32_t dense,uint32_t& instances)
{
 RibbonFrameState published;
 if(!ribbonConsumer.ready || !planes || uint64_t(entries)*planes>16777216ull || !globals::state || !QueryRibbonFrameState(globals::state->frameCount,published) || published.resourceGeneration!=ribbonConsumer.generation || published.mainGeneration!=ribbonConsumer.mainGeneration || published.frame!=ribbonConsumer.frame)return false;
 for(const auto& plan:ribbonConsumer.draws)if(plan.entries==entries&&plan.planes==planes&&plan.dense==dense){if(plan.crossConstants&&(!CrossReady()||!crossEmitterBuffer))return false;auto* context=globals::d3d::context;ID3D11Buffer* cb=plan.constants->CB();context->VSSetConstantBuffers(3,1,&cb);ID3D11ShaderResourceView* views[]{ribbonRuntime.endpoints->srv.get(),ribbonRuntime.segments->srv.get(),ribbonRuntime.emitters->srv.get(),ribbonConsumer.pointReady?ribbonConsumer.points->srv.get():nullptr};context->VSSetShaderResources(6,4,views);if(plan.crossConstants){ID3D11Buffer* cross=plan.crossConstants->CB();context->VSSetConstantBuffers(2,1,&cross);ID3D11ShaderResourceView* crossViews[]{crossEmitterBuffer->SRV(),crossStateBuffer?crossStateBuffer->srv.get():nullptr};context->VSSetShaderResources(4,2,crossViews);}auto* sampler=ribbonConsumer.sampler.get();context->PSSetSamplers(2,1,&sampler);context->RSSetState(ribbonConsumer.rasterizer.get());instances=entries*planes;return true;}
 return false;
}

void GPUParticles::EvaluateRibbonPointLighting(ID3D11ShaderResourceView* const* inputs,ID3D11Buffer* parameters)
{
 GPUParticlesReloadTrace::Scope trace("EvaluateRibbonPointLighting");
 ribbonConsumer.pointReady=false;
 RibbonFrameState published;
 if(!ribbonConsumer.available || !ribbonConsumer.points || !globals::state || !QueryRibbonFrameState(globals::state->frameCount,published) || published.resourceGeneration!=ribbonConsumer.generation)return;
 try {
  const bool inverseSquare=globals::features::inverseSquareLighting.loaded;
  if(ribbonConsumer.pointInverseSquare!=inverseSquare){ribbonConsumer.point=nullptr;ribbonConsumer.pointAttempted=false;ribbonConsumer.pointInverseSquare=inverseSquare;}
  if(!ribbonConsumer.point && ribbonConsumer.pointAttempted)return;
  if(!ribbonConsumer.point){ribbonConsumer.pointAttempted=true;std::vector<std::pair<const char*,const char*>> defines;if(inverseSquare)defines.push_back({"INVERSE_SQUARE_LIGHTING",nullptr});
   GPUParticlesReloadTrace::Mark("EvaluateRibbonPointLighting.compile.before");
   ribbonConsumer.point.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RibbonPointLightingCS.hlsl",defines,"cs_5_0")));
   GPUParticlesReloadTrace::Mark("EvaluateRibbonPointLighting.compile.after");
   if(!ribbonConsumer.point)throw std::runtime_error("Ribbon endpoint point shader failed");}
  auto* context=globals::d3d::context;
  GPUParticlesRibbon::ProducerBindings restore(context,std::array<ID3D11Resource*,1>{ribbonConsumer.points->resource.get()});
  ID3D11ShaderResourceView* views[7];std::copy_n(inputs,7,views);views[0]=ribbonRuntime.endpoints->srv.get();context->CSSetShaderResources(0,7,views);
  context->CSSetConstantBuffers(0,1,&parameters);auto* output=ribbonConsumer.points->uav.get();context->CSSetUnorderedAccessViews(0,1,&output,nullptr);context->CSSetShader(ribbonConsumer.point.get(),nullptr,0);
  const auto dispatch=ParticleLightState::PointDispatch(ribbonConsumer.pointCount);
  GPUParticlesReloadTrace::Mark("EvaluateRibbonPointLighting.Dispatch.before",ribbonConsumer.pointCount);
  context->Dispatch(dispatch.x,dispatch.y,1);
  GPUParticlesReloadTrace::Mark("EvaluateRibbonPointLighting.Dispatch.after",ribbonConsumer.pointCount);
  ribbonConsumer.pointReady=true;
 }catch(...){ribbonConsumer.pointReady=false;}
}
