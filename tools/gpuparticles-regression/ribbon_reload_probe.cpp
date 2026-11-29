// Appended to a generated adapter of ribbon_producer_runtime.cpp; not a game host.
#include <d3d11sdklayers.h>
#include <chrono>
static unsigned dispatches=0;
void GPUParticles::AdvanceParticles(float){
 ++oldShapeVisits;
 auto& d=emitters[0];
 if(d.ribbon.source!=GPUParticlesRibbon::SourceKind::ParticleChain)return;
 uint32_t spawn=2;Check(BeginRibbonBirths(d,2,spawn),"BeginRibbonBirths");
 std::array<uint32_t,76> words{};
 auto put=[&](size_t offset,float value){std::memcpy(reinterpret_cast<char*>(words.data())+offset,&value,4);};
 put(0,d.position.x);put(16,0);put(24,1);put(48,.1f);put(52,.1f);
 for(size_t i=64;i<192;i+=4)put(i,1);
 put(192,1);put(196,1);words[50]=d.quota;put(208,d.position.x);
 words[56]=d.slotBase;words[57]=d.quota;words[58]=spawn;words[59]=0;
 put(240,1);put(244,1);put(248,1);put(252,1);put(256,1);put(260,1);put(264,1);words[69]=1;
 emitterCB->Update(words);
 auto c=globals::d3d::context;ID3D11Buffer* cb=emitterCB->CB();c->CSSetConstantBuffers(0,1,&cb);cb=perFrameCB->CB();c->CSSetConstantBuffers(1,1,&cb);
 ID3D11UnorderedAccessView* writes[]{particleBuffer->uav.get(),deadListBuffer->uav.get(),deadCountBuffer->uav.get()};c->CSSetUnorderedAccessViews(0,3,writes,nullptr);
 c->CSSetShader(ribbonRuntime.emit.get(),nullptr,0);c->Dispatch(1,1,1);++dispatches;
 RibbonProduction::Unbind(c);c->CSSetUnorderedAccessViews(0,3,writes,nullptr);c->CSSetShader(simulateCS.get(),nullptr,0);c->Dispatch(1,1,1);++dispatches;
 FinishRibbonChain(d);
}
static ID3D11Resource* Identity(ID3D11ShaderResourceView* v){ComPtr<ID3D11Resource> r;if(v)v->GetResource(&r);return r.Get();}
static void CheckAliases(ID3D11DeviceContext* c,const std::vector<ComPtr<ID3D11Resource>>& retired){
 auto current=[&](ID3D11Resource* r){return std::none_of(retired.begin(),retired.end(),[&](const auto& old){return old.Get()==r;});};
 using Getter=void(STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT,UINT,ID3D11ShaderResourceView**);
 const Getter getters[]{&ID3D11DeviceContext::VSGetShaderResources,&ID3D11DeviceContext::HSGetShaderResources,&ID3D11DeviceContext::DSGetShaderResources,&ID3D11DeviceContext::GSGetShaderResources,&ID3D11DeviceContext::PSGetShaderResources,&ID3D11DeviceContext::CSGetShaderResources};
 for(auto get:getters){ID3D11ShaderResourceView* views[128]{};(c->*get)(0,128,views);for(auto v:views)if(v){bool okay=current(Identity(v));v->Release();Check(okay,"old endpoint alias bound to shader stage");}}
 ID3D11UnorderedAccessView* views[8]{};c->CSGetUnorderedAccessViews(0,8,views);for(auto v:views)if(v){ComPtr<ID3D11Resource> r;v->GetResource(&r);v->Release();Check(current(r.Get()),"retired resource UAV still bound");}
 c->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,0,8,views);for(auto v:views)if(v){ComPtr<ID3D11Resource> r;v->GetResource(&r);v->Release();Check(current(r.Get()),"retired resource OM UAV still bound");}
}
static unsigned CheckDebug(ID3D11InfoQueue* queue){
 unsigned warnings=0;for(UINT64 i=0;i<queue->GetNumStoredMessages();++i){SIZE_T size=0;DX::ThrowIfFailed(queue->GetMessage(i,nullptr,&size));std::vector<char> bytes(size);auto* m=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());DX::ThrowIfFailed(queue->GetMessage(i,m,&size));
 if(m->Severity<=D3D11_MESSAGE_SEVERITY_WARNING)std::cout<<"D3D "<<m->Severity<<" "<<m->pDescription<<std::endl;
 Check(m->Severity>D3D11_MESSAGE_SEVERITY_ERROR,"D3D11 error/corruption");if(m->Severity==D3D11_MESSAGE_SEVERITY_WARNING)++warnings;}
 queue->ClearStoredMessages();return warnings;
}
int main(int argc,char** argv)try{
 if(argc!=2)throw std::runtime_error("evidence directory required");evidence=argv[1];std::cout.setf(std::ios::unitbuf);
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
 DX::ThrowIfFailed(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 globals::d3d::device=device.Get();globals::d3d::context=context.Get();ComPtr<ID3D11InfoQueue> queue;DX::ThrowIfFailed(device.As(&queue));
 GPUParticles p;Init(p);p.simulateCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"SimulateCS",{},"cs_5_0")));p.emitCS=p.simulateCS;
 unsigned warnings=0,swaps=0,frames=0,liveChains=0;GPUParticles::RibbonFrameState held;
 for(unsigned round=0;round<20;++round)for(unsigned stage=0;stage<3;++stage){
  const bool chain=stage==1;const unsigned capacity=chain?8:stage==2?4:0;
  auto old=held;const auto oldIdentity=Identity(old.endpoints.get());const auto generation=p.ribbonRuntime.resourceGeneration;const auto mainGeneration=p.frameLifecycle.Generation();
  std::vector<ComPtr<ID3D11Resource>> retired;
  for(auto* buffer:{p.particleBuffer.get(),p.deadListBuffer.get(),p.deadCountBuffer.get(),p.ribbonRuntime.history.get(),p.ribbonRuntime.slots.get(),p.ribbonRuntime.streams.get(),p.ribbonRuntime.receipts.get(),p.ribbonRuntime.endpoints.get(),p.ribbonRuntime.segments.get(),p.ribbonRuntime.counters.get(),p.ribbonRuntime.emitters.get()})if(buffer)retired.emplace_back(buffer->resource.get());
  std::cout<<"BEGIN round="<<round<<" stage="<<stage<<" pool="<<capacity<<std::endl;
  // Only the two production invalidation calls from LoadEmitters; INI/assets/pool recreation are NOT LoadEmitters.
  p.frameLifecycle.Invalidate();p.InvalidateRibbon(true);GPUParticles::RibbonFrameState rejected;
  Check(!p.QueryRibbonFrameState(globals::state->frameCount,rejected)&&!rejected.endpoints,"invalidation revokes publication");
  p.emitters.assign(1,GPUParticles::EmitterDefinition{});auto& d=p.emitters[0];d.ribbon.source=chain?GPUParticlesRibbon::SourceKind::ParticleChain:GPUParticlesRibbon::SourceKind::SourceHistory;
  d.ribbon.historyCapacity=8;d.ribbon.subdivisions=1;d.quota=chain?8:0;d.position.x=10.f+float(round);
  if(!chain&&capacity){auto other=d;other.renderMode=GPUParticles::RenderMode::Billboard;other.quota=capacity;p.emitters.push_back(other);}
  p.particleBuffer=RibbonProduction::MakeBuffer(capacity,64,false,"probe-main");p.deadListBuffer=RibbonProduction::MakeBuffer(capacity,4,false,"probe-free");p.deadCountBuffer=RibbonProduction::MakeBuffer(capacity?static_cast<uint32_t>(p.emitters.size()):0,4,false,"probe-count");
  p.bufferCapacity=capacity;p.bufferEmitterCount=static_cast<uint32_t>(p.emitters.size());p.particlePoolRebuildPending=false;
  for(unsigned step=0;step<6;++step){
   ++globals::state->frameCount;globals::game::ui->paused=step==2||step==3;p.emitters[0].position.x+=1;
   auto before=p.frameIndex;auto submitted=dispatches;auto sequence=p.ribbonRuntime.flows.empty()?0:p.ribbonRuntime.flows[0].history.sequence;p.EarlyPrepass();++frames;
   if(!chain&&globals::game::ui->paused)Check(p.ribbonRuntime.flows[0].history.sequence==sequence,"paused history sequence frozen");
   if(!chain&&step==4)Check(p.ribbonRuntime.flows[0].history.points.back().flags==0,"resume has no pause-debt head");
   Check(p.frameIndex==before+1,"Early completed once");Check(p.QueryRibbonFrameState(globals::state->frameCount,held),"fresh publication");
   Check(held.resourceGeneration>generation&&held.mainGeneration>mainGeneration,"resource/main generations advanced");
   Check(Identity(held.endpoints.get())==p.ribbonRuntime.endpoints->resource.get()&&(!oldIdentity||Identity(held.endpoints.get())!=oldIdentity),"new endpoint identity not held old resource");
   Check(bool(p.ribbonRuntime.slots)==chain&&bool(p.ribbonRuntime.history)!=chain,"no stale mode resources");
   if(chain){ComPtr<ID3D11Resource> stream;p.ribbonRuntime.flows[0].streamInput->GetResource(&stream);Check(stream.Get()==p.ribbonRuntime.streams->resource.get(),"stream view owns current generation");}
   if(globals::game::ui->paused)Check(dispatches==submitted,"pause submits no Emit/Simulate");
   auto bytes=Read(*p.ribbonRuntime.endpoints);Check(!bytes.empty(),"endpoint staging readable");
   Read(*p.ribbonRuntime.segments);Read(*p.ribbonRuntime.emitters);auto counters=Read(*p.ribbonRuntime.counters);uint32_t failure=0;std::memcpy(&failure,counters.data()+20,4);Check(failure==0,"chain failure counter zero");
   if(chain){auto streams=Read(*p.ribbonRuntime.streams);auto* values=reinterpret_cast<const uint32_t*>(streams.data());Check(values[3]==1,"chain stream valid");if(values[2]>0)++liveChains;Read(*p.particleBuffer);Read(*p.ribbonRuntime.slots);}
   CheckAliases(context.Get(),retired);warnings+=CheckDebug(queue.Get());
   p.EarlyPrepass();p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::LateFallback);Check(p.frameIndex==before+1,"same-frame Early/Late deduplicated");
  }
  ++swaps;std::cout<<"END swaps="<<swaps<<" frame="<<globals::state->frameCount<<" ribbon_generation="<<held.resourceGeneration<<" main_generation="<<held.mainGeneration<<std::endl;
 }
 Check(!p.meshRuntime&&LegacyRegressionMesh::forbiddenOperations==0&&LegacyRegressionMesh::resourceVisits>0&&LegacyRegressionMesh::frameVisits>0,"Ribbon reload never creates or calls Mesh production");
 Check(GPUParticlesReloadTrace::observedMarks>0&&GPUParticlesReloadTrace::observedScopes>0&&GPUParticlesReloadTrace::activeScopes==0,"trace callsite observer balanced; not production logging validation");
 Check(liveChains>0,"real emitted particles reached chain");Check(warnings==0,"D3D11 warnings zero");context->ClearState();context->Flush();warnings+=CheckDebug(queue.Get());Check(warnings==0,"D3D11 final warnings zero");
 std::cout<<"PASS rounds=20 swaps="<<swaps<<" frames="<<frames<<" emit_simulate_dispatches="<<dispatches<<" live_chain_readbacks="<<liveChains<<" assertions="<<assertions<<" d3d_errors=0 d3d_warnings="<<warnings<<std::endl;return 0;
}catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<std::endl;return 1;}
