#include "task-1-production-helpers.h"

static void Slots(bool expected){
 auto* c=globals::d3d::context;
 Ptr<ID3D11ShaderResourceView> vs,ps,cs;Ptr<ID3D11Buffer> vb,pb,cb;
 c->VSGetShaderResources(126,1,&vs);c->PSGetShaderResources(126,1,&ps);c->CSGetShaderResources(126,1,&cs);
 c->VSGetConstantBuffers(13,1,&vb);c->PSGetConstantBuffers(13,1,&pb);c->CSGetConstantBuffers(13,1,&cb);
 Check(bool(vs)==expected&&bool(ps)==expected&&bool(cs)==expected&&bool(vb)==expected&&bool(pb)==expected&&bool(cb)==expected,"all three reserved slots match strict authorization");
 if(expected)Check(vs.get()==ps.get()&&vs.get()==cs.get()&&vb.get()==pb.get()&&vb.get()==cb.get(),"three stages share one publication and CB");
}
static bool ReservedEmpty(){
 auto* c=globals::d3d::context;Ptr<ID3D11ShaderResourceView> v;Ptr<ID3D11Buffer> b;
 c->VSGetShaderResources(126,1,&v);c->VSGetConstantBuffers(13,1,&b);if(v||b)return false;
 c->PSGetShaderResources(126,1,&v);c->PSGetConstantBuffers(13,1,&b);if(v||b)return false;
 c->CSGetShaderResources(126,1,&v);c->CSGetConstantBuffers(13,1,&b);return !v&&!b;
}
template<class Owner>static auto MakeGuard(ID3D11DeviceContext* c,Owner& owner){
 if constexpr(requires{ConsumerBindings(c,owner);})return ConsumerBindings(c,owner);
 else return ConsumerBindings(c); // Exact round0 behavioral RED adapter only.
}
static void FixContracts(GPUParticles& p,const char* mode){
 auto* c=globals::d3d::context;
 if(!mode||std::strcmp(mode,"staleRestore")==0){
  {auto guard=MakeGuard(c,p.transmittanceConsumer);globals::game::sky->flags.hidden=true;p.BindTransmittanceForScene();Slots(false);}
  Check(ReservedEmpty(),"stale own authorization must not restore after revoke");
  globals::game::sky->flags.hidden=false;p.BindTransmittanceForScene();Slots(true);
 }
 if(!mode||std::strcmp(mode,"neutralRepeatedMap")==0){
  unsigned maps=consumerMapCalls;globals::game::sky->flags.hidden=true;p.BindTransmittanceForScene();Slots(false);
  globals::game::sky->flags.hidden=false;p.BindTransmittanceForScene();Slots(true);
  Check(consumerMapCalls==maps,"same publication valid neutral valid does not Map");
 }
 if(!mode){
  unsigned maps=consumerMapCalls;
  globals::state->isMapMenuOpen=true;ProbeEngineDispatch([](void*,void*,uint32_t,uint32_t,uint32_t){Slots(false);});Check(ReservedEmpty(),"gate revoked before guard cannot restore own field");globals::state->isMapMenuOpen=false;p.BindTransmittanceForScene();
  ProbeEngineDispatch([](void*,void*,uint32_t,uint32_t,uint32_t){Slots(true);globals::state->isStatsMenuOpen=true;});Check(ReservedEmpty(),"exit revalidation rejects gate changed inside actual dispatch");globals::state->isStatsMenuOpen=false;p.BindTransmittanceForScene();
  auto* directional=globals::game::scene.shadowSceneNode[0]->runtime.sunLight->light.get();
  directional->travel.x=.1f;ProbeEngineDispatch([](void*,void*,uint32_t,uint32_t,uint32_t){Slots(false);});Check(ReservedEmpty(),"light revoked before guard cannot restore own field");directional->travel.x=0;p.BindTransmittanceForScene();
  ProbeEngineDispatch([](void*,void*,uint32_t,uint32_t,uint32_t){Slots(true);globals::game::scene.shadowSceneNode[0]->runtime.sunLight->light.get()->travel.x=.1f;});Check(ReservedEmpty(),"exit revalidation rejects light changed inside actual dispatch");directional->travel.x=0;p.BindTransmittanceForScene();
  ProbeEngineDispatch([](void*,void*,uint32_t,uint32_t,uint32_t){Slots(true);globals::features::gpuParticles.settings.DirectionalTransmittance=false;});Check(ReservedEmpty(),"exit revalidation rejects total Off inside actual dispatch");p.settings.DirectionalTransmittance=true;p.BindTransmittanceForScene();
  Check(consumerMapCalls==maps,"all same-publication gate and light recovery paths reuse CB bytes");
 }
}
#include "legacy_regression_scattering_oracle.h"
static std::vector<DirectX::XMFLOAT4> SampleWorld(Consumer&,const Field&,const std::vector<DirectX::XMFLOAT4>&,bool);
static void Root(Scene& scene){
 auto* c=globals::d3d::context;auto& p=globals::features::gpuParticles;Setup(p);
 p.BindTransmittanceForScene();Slots(false);
 Check(!GPUParticles::Settings{}.DirectionalTransmittance,"real Settings default false");
 json j=p.settings;Check(j.contains("DirectionalTransmittance")&&!j["DirectionalTransmittance"].get<bool>(),"real serialization includes default false");
 p.settings.DirectionalTransmittance=true;p.SaveSettings(j);GPUParticles::Settings round=j;
 Check(round.DirectionalTransmittance,"actual JSON roundtrip preserves total On");
 p.RequestTransmittance(Mode::Off);Next();scene.Upload();p.EarlyPrepass();
 Check(Ready(p,true),"actual Early core succeeds");
 Check(bool(p.QueryTransmittance(globals::state->frameCount)),"total On diagnostic Off must publish root field");
 Check(!p.QueryTransmittance(globals::state->frameCount-1),"root rejects old global frame");
 {Consumer actual;auto values=SampleWorld(actual,p.QueryTransmittance(globals::state->frameCount),{{.5f,.5f,.5f,0}},true);const double expected=LegacyScatteringOracle::UniformQuery(.5,.5,.5,std::log(2.),std::log(2.),4,4,32);std::cout<<"ACTUAL_EARLY_PUBLIC value="<<values[0].x<<" independent_double="<<expected<<'\n';Check(std::abs(values[0].x-expected)<1e-3,"public helper consumes actual Early-produced prefix");actual.Reset(c);}
 unsigned before=consumerMapCalls;p.BindTransmittanceForScene();Slots(true);
 Check(consumerMapCalls==before+1,"first identity uploads once");p.BindTransmittanceForScene();Slots(true);
 Check(consumerMapCalls==before+1,"repeat identity does not Map");
 char redMode[64]{};if(GetEnvironmentVariableA("L4_FIX_RED",redMode,64)){FixContracts(p,redMode);return;}
 FixContracts(p,nullptr);
 {auto saved=MakeGuard(c,p.transmittanceConsumer);c->ClearState();}Slots(true);
 Check(consumerMapCalls==before+1,"unchanged own guard restoration does not upload");
 auto* oldPrefix=p.transmittance.prefix.Get();p.RequestTransmittance(Mode::Transmittance);p.RequestTransmittance(Mode::Off);p.BindTransmittanceForScene();Slots(true);
 Check(consumerMapCalls==before+1,"diagnostic Off cannot revoke total On publication");
 p.settings.DirectionalTransmittance=false;p.RequestTransmittance(Mode::Transmittance);p.BindTransmittanceForScene();Slots(false);
 Check(bool(p.QueryTransmittance(globals::state->frameCount)),"diagnostic-only can query production without scene authority");
 p.settings.DirectionalTransmittance=true;p.BindTransmittanceForScene();Slots(true);
 globals::shaderCache->enabled=false;p.BindTransmittanceForScene();Slots(false);globals::shaderCache->enabled=true;
 p.loaded=false;p.BindTransmittanceForScene();Slots(false);p.loaded=true;
 globals::state->isMapMenuOpen=true;p.BindTransmittanceForScene();Slots(false);globals::state->isMapMenuOpen=false;p.BindTransmittanceForScene();Slots(true);
 globals::state->isStatsMenuOpen=true;p.BindTransmittanceForScene();Slots(false);globals::state->isStatsMenuOpen=false;p.BindTransmittanceForScene();Slots(true);
 globals::game::sky->flags.hidden=true;p.BindTransmittanceForScene();Slots(false);globals::game::sky->flags.hidden=false;p.BindTransmittanceForScene();Slots(true);
 Util::interior=true;p.BindTransmittanceForScene();Slots(false);Util::interior=false;
 scene.directional.travel.x=.1f;p.BindTransmittanceForScene();Slots(false);scene.directional.travel.x=0;
 scene.sun.light.value=nullptr;p.BindTransmittanceForScene();Slots(false);scene.sun.light.value=&scene.directional;
 p.BindTransmittanceForScene();Slots(true);auto generation=p.transmittance.generation;
 p.Reset();Slots(false);Check(p.transmittance.prefix.Get()==oldPrefix&&p.transmittance.generation==generation,"per-frame Reset does not rebuild Producer");
 Next();p.BindTransmittanceForScene();Slots(false);Check(!p.QueryTransmittance(globals::state->frameCount-1),"root rejects old global frame");
 scene.Upload();p.EarlyPrepass();before=consumerMapCalls;p.BindTransmittanceForScene();Slots(true);Check(consumerMapCalls==before+1,"new identity uploads once");
 p.LoadSettings(j);Slots(false);Check(!p.QueryTransmittance(globals::state->frameCount),"real LoadSettings revokes publication even when total remains On");
 Early(p,scene);p.BindTransmittanceForScene();Slots(true);p.RestoreDefaultSettings();Slots(false);Check(!p.settings.DirectionalTransmittance,"real RestoreDefaultSettings resets total");
 p.settings.DirectionalTransmittance=true;Early(p,scene);p.BindTransmittanceForScene();Slots(true);
 p.InvalidateTransmittance();Slots(false);Check(Ready(p,true),"consumer invalidation never revokes core");
 Early(p,scene);p.BindTransmittanceForScene();Slots(true);p.ClearTransmittanceShaders();Slots(false);
 Early(p,scene);p.BindTransmittanceForScene();Slots(true);p.ResetTransmittance();Slots(false);Check(!p.transmittance.prefix,"reset releases prefix without consumer references");
 Early(p,scene);p.BindTransmittanceForScene();Slots(true);
 // Test-only malformed ByteWidth triggers real CreateBuffer failure (no HRESULT stub).
 p.transmittanceConsumer.Reset(c);consumerPrepareFailure=true;p.BindTransmittanceForScene();Slots(false);consumerPrepareFailure=false;
 Check(p.transmittanceConsumer.failed&&Ready(p,true),"actual preparation failure latched without core revocation");p.BindTransmittanceForScene();Slots(false);
 p.ClearTransmittanceShaders();Early(p,scene);p.BindTransmittanceForScene();Slots(true);
 // Make real D3D Map(WRITE_DISCARD) fail on DEFAULT storage, not a stub HRESULT.
 p.transmittanceConsumer.Invalidate(c);D3D11_BUFFER_DESC d{};d.ByteWidth=320;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
 p.transmittanceConsumer.buffer.Reset();HR(globals::d3d::device->CreateBuffer(&d,nullptr,&p.transmittanceConsumer.buffer));
 p.BindTransmittanceForScene();Slots(false);Check(p.transmittanceConsumer.failed&&Ready(p,true),"actual Map failure latched without core revocation");
 before=consumerMapCalls;p.Reset();p.BindTransmittanceForScene();Slots(false);Check(consumerMapCalls==before,"per-frame Reset must not clear Map failure latch");
 p.ClearTransmittanceShaders();Early(p,scene);p.BindTransmittanceForScene();Slots(true);
 Check(!p.transmittanceConsumer.failed,"explicit cache clear restores upload");
 c->ClearState();ProbeEngineDispatch([](void*,void*,uint32_t,uint32_t,uint32_t){Slots(true);});Slots(false);
 Check(Ready(p,true),"actual engine compute bind/restore preserves core");p.BindTransmittanceForScene();
 // Low slots untouched; reserved-slot guard must restore non-identical prior values.
 auto low=MakeCB(16);auto* lowCB=low->CB();auto* lowView=p.particleBuffer->srv.get();
 c->VSSetConstantBuffers(1,1,&lowCB);c->PSSetConstantBuffers(1,1,&lowCB);c->CSSetConstantBuffers(1,1,&lowCB);
 c->VSSetShaderResources(1,1,&lowView);c->PSSetShaderResources(1,1,&lowView);c->CSSetShaderResources(1,1,&lowView);
 {auto saved=MakeGuard(c,p.transmittanceConsumer);p.settings.DirectionalTransmittance=false;p.BindTransmittanceForScene();Slots(false);}
 Check(ReservedEmpty(),"total Off cannot restore old own authorization");
 c->VSSetConstantBuffers(13,1,&lowCB);c->PSSetConstantBuffers(13,1,&lowCB);c->CSSetConstantBuffers(13,1,&lowCB);
 c->VSSetShaderResources(126,1,&lowView);c->PSSetShaderResources(126,1,&lowView);c->CSSetShaderResources(126,1,&lowView);
 {auto saved=MakeGuard(c,p.transmittanceConsumer);p.BindTransmittanceForScene();Slots(false);}
 Slots(true); // These are foreign sentinel slots, not a revoked own publication.
 {Ptr<ID3D11ShaderResourceView> restored;Ptr<ID3D11Buffer> restoredCB;c->PSGetShaderResources(126,1,&restored);c->PSGetConstantBuffers(13,1,&restoredCB);Check(restored.get()==lowView&&restoredCB.get()==lowCB,"foreign nonempty reserved slots restore exactly");}
 Ptr<ID3D11Buffer> b;Ptr<ID3D11ShaderResourceView> v;
 c->VSGetConstantBuffers(1,1,&b);c->VSGetShaderResources(1,1,&v);Check(b.get()==lowCB&&v.get()==lowView,"VS low slots unchanged");
 b=nullptr;v=nullptr;c->PSGetConstantBuffers(1,1,&b);c->PSGetShaderResources(1,1,&v);Check(b.get()==lowCB&&v.get()==lowView,"PS low slots unchanged");
 b=nullptr;v=nullptr;c->CSGetConstantBuffers(1,1,&b);c->CSGetShaderResources(1,1,&v);Check(b.get()==lowCB&&v.get()==lowView,"CS low slots unchanged");
 p.settings.DirectionalTransmittance=true;Early(p,scene);p.BindTransmittanceForScene();
 auto guardEmpty=[](const auto& guard){for(const auto& view:guard.views)if(view)return false;for(const auto& cb:guard.buffers)if(cb)return false;return true;};
 unsigned changedMaps=consumerMapCalls;
 {auto saved=MakeGuard(c,p.transmittanceConsumer);
  scene.shadow.runtime.shadowmapDescriptors.values[0].lightTransform._41+=.125f;Early(p,scene);p.BindTransmittanceForScene();Slots(true);
  Check(guardEmpty(saved),"new field drops saved old SRV and shared rewritten CB pair");
  Check(consumerMapCalls==changedMaps+1,"different publication uploads exactly once while guard active");
 }
 Check(ReservedEmpty(),"old guard never restores rewritten CB with old authorization");p.BindTransmittanceForScene();Check(consumerMapCalls==changedMaps+1,"new field rebind after old guard has no extra Map");
 {auto outer=MakeGuard(c,p.transmittanceConsumer);{auto inner=MakeGuard(c,p.transmittanceConsumer);
   p.ResetTransmittance();Check(guardEmpty(inner)&&guardEmpty(outer)&&!p.transmittance.prefix,"reset releases all nested guard old-prefix references before reallocation");
   Early(p,scene);p.BindTransmittanceForScene();Slots(true);Check(guardEmpty(inner)&&guardEmpty(outer),"new allocation does not revive discarded old guard references");
  }Check(ReservedEmpty(),"nested reset guard does not restore old allocation");p.BindTransmittanceForScene();
 }
 Check(ReservedEmpty(),"outer reset guard does not restore old allocation");p.BindTransmittanceForScene();
 {auto saved=MakeGuard(c,p.transmittanceConsumer);p.InvalidateTransmittance();Check(guardEmpty(saved),"explicit invalidation immediately releases own saved COM references");}
 Check(ReservedEmpty(),"explicit invalidation remains neutral after guard exit");
 p.InvalidateTransmittance();c->ClearState();std::cout<<"CONSUMER_ROOT_BINDINGS_JSON_LIFECYCLE=PASS\n";
}
static std::vector<DirectX::XMFLOAT4> SampleWorld(Consumer& consumer,const Field& field,const std::vector<DirectX::XMFLOAT4>& points,bool enabled=true){
 auto* c=globals::d3d::context;auto* device=globals::d3d::device;consumer.Bind(device,c,enabled,field);
 Ptr<ID3DBlob> code,errors;auto hr=D3DCompileFromFile(L"transmittance_consumer_probe.hlsl",nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,"main","cs_5_0",D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);if(errors)std::cout<<(const char*)errors->GetBufferPointer();HR(hr);
 Ptr<ID3D11ComputeShader> shader;HR(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader));
 auto input=MakeBuffer(points.data(),16,UINT(points.size()));std::vector<DirectX::XMFLOAT4> result(points.size());auto output=MakeBuffer(result.data(),16,UINT(result.size()));
 auto* view=input->srv.get();auto* uav=output->uav.get();c->CSSetShaderResources(0,1,&view);c->CSSetUnorderedAccessViews(0,1,&uav,nullptr);c->CSSetShader(shader.get(),nullptr,0);c->Dispatch(UINT(points.size()),1,1);
 ID3D11UnorderedAccessView* empty=nullptr;c->CSSetUnorderedAccessViews(0,1,&empty,nullptr);
 D3D11_BUFFER_DESC d{};output->resource->GetDesc(&d);d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Ptr<ID3D11Buffer> staging;HR(device->CreateBuffer(&d,nullptr,&staging));c->CopyResource(staging.get(),output->resource.get());D3D11_MAPPED_SUBRESOURCE mapped{};HR(c->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));std::memcpy(result.data(),mapped.pData,result.size()*16);c->Unmap(staging.get(),0);return result;
}
struct Synthetic{
 Ptr<ID3D11Texture2D> texture;Ptr<ID3D11ShaderResourceView> view;Field field;
 Synthetic(float nearTau,float farTau){
  D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=32;d.ArraySize=64;d.MipLevels=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_R32_FLOAT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  std::vector<std::vector<float>> pixels(64,std::vector<float>(32*32));std::vector<D3D11_SUBRESOURCE_DATA> data(64);
  for(unsigned i=0;i<64;++i){std::fill(pixels[i].begin(),pixels[i].end(),(i<32?nearTau:farTau)*TauScale*float(i%32+1)/32);data[i]={pixels[i].data(),128,4096};}
  HR(globals::d3d::device->CreateTexture2D(&d,data.data(),&texture));HR(globals::d3d::device->CreateShaderResourceView(texture.get(),nullptr,&view));
  field.prefix=view.get();field.configuration={32,32,32};field.constants.configuration={32,32,32,1};field.outputGeneration=1;
  for(auto& m:field.constants.projection)DirectX::XMStoreFloat4x4(&m,DirectX::XMMatrixTranslation(-100,-200,-300));
 }
};
static void Numeric(){
 for(bool vertex:{true,false}){Ptr<ID3DBlob> code,errors;auto hr=D3DCompileFromFile(L"transmittance_consumer_probe.hlsl",nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,vertex?"vertexMain":"pixelMain",vertex?"vs_5_0":"ps_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&code,&errors);if(errors)std::cout<<(const char*)errors->GetBufferPointer();HR(hr);if(vertex){Ptr<ID3D11VertexShader> shader;HR(globals::d3d::device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader));}else{Ptr<ID3D11PixelShader> shader;HR(globals::d3d::device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader));}}
 Consumer owner;auto point=[](float x,float y,float z){return DirectX::XMFLOAT4{100+x,200+y,300+z,0};};
 for(float tau:{0.f,float(std::log(2.)),float(std::log(4.))}){
  Synthetic s(tau,tau);std::vector<DirectX::XMFLOAT4> points{point(.5f,.5f,0),point(.5f,.5f,.25f),point(.5f,.5f,.5f),point(.5f,.5f,.75f),point(.5f,.5f,1)};
  auto values=SampleWorld(owner,s.field,points);for(unsigned i=0;i<values.size();++i)Check(std::abs(values[i].x-LegacyScatteringOracle::UniformQuery(.5,.5,double(i)/4,tau,tau))<2e-5,"public absolute-world T1/.5/.25 front back and fractional depth");
  s.field.constants.sourceDepth={1,1,0,0};values=SampleWorld(owner,s.field,points);for(unsigned i=0;i<values.size();++i)Check(std::abs(values[i].x-LegacyScatteringOracle::UniformQuery(.5,.5,double(i)/4,tau,tau,32,32,32,true))<2e-5,"public reversed depth preserves travel orientation");
 }
 Synthetic overlap(float(std::log(2.)),float(std::log(4.)));
 auto result=SampleWorld(owner,overlap.field,{point(0,.5f,.5f),point(.0625f,.5f,.5f),point(.125f,.5f,.5f),point(.5f,.5f,.5f)});
 float farT=.5f,nearT=std::sqrt(.5f);Check(std::abs(result[0].x-LegacyScatteringOracle::UniformQuery(0,.5,.5,std::log(2.),std::log(4.)))<1e-5&&std::abs(result[1].x-LegacyScatteringOracle::UniformQuery(.0625,.5,.5,std::log(2.),std::log(4.)))<1e-5&&std::abs(result[2].x-nearT)<1e-5&&std::abs(result[3].x-nearT)<1e-5,"distinct cascades interpolate T continuously across four texels and prefer near interior");
 // A camera-relative caller reconstructs the same absolute coordinate using its own camera origin.
 DirectX::XMFLOAT4 relative{.5f,.5f,.5f,0};relative.x+=100;relative.y+=200;relative.z+=300;
 Check(std::abs(SampleWorld(owner,overlap.field,{relative})[0].x-nearT)<1e-5,"nonzero camera-origin bridge equals absolute-world projection");
 auto nan=std::numeric_limits<float>::quiet_NaN(),inf=std::numeric_limits<float>::infinity();
 auto neutral=[&](const Field& field,const std::vector<DirectX::XMFLOAT4>& p,bool enabled=true){auto v=SampleWorld(owner,field,p,enabled);for(auto value:v)Check(value.x==1&&value.z==5,"invalid public query is neutral and direct-light equivalent");};
 neutral(overlap.field,{point(-.01f,.5f,.5f),point(1.01f,.5f,.5f),point(.5f,.5f,-.01f),point(.5f,.5f,1.01f),{nan,200,300,0},{inf,200,300,0}});
 neutral(overlap.field,{point(.5f,.5f,.5f)},false);
 Check(SampleWorld(owner,overlap.field,{relative},false)[0].y==0,"public enabled helper rejects neutral null authorization");
 Check(SampleWorld(owner,overlap.field,{relative})[0].y==1,"public enabled helper accepts current legal authorization");
 auto depthBlend=SampleWorld(owner,overlap.field,{point(.5f,.5f,1.f-1.f/64)});
 Check(std::abs(depthBlend[0].x-LegacyScatteringOracle::UniformQuery(.5,.5,1.-1./64,std::log(2.),std::log(4.)))<1e-5,"one depth-bin transition interpolates T smoothly");
 auto invalid=overlap.field;invalid.constants.configuration.x=0;neutral(invalid,{relative});invalid=overlap.field;invalid.constants.configuration.x=33;neutral(invalid,{relative});
 invalid=overlap.field;for(auto& m:invalid.constants.projection)m._44=0;neutral(invalid,{relative});
 invalid=overlap.field;for(auto& m:invalid.constants.projection)m._11=nan;neutral(invalid,{relative});
 invalid=overlap.field;invalid.constants.projection[0]._41=-110;Check(std::abs(SampleWorld(owner,invalid,{relative})[0].x-farT)<1e-5,"only far cascade valid uses far without clamping");
 invalid=overlap.field;invalid.constants.projection[1]._41=-110;Check(std::abs(SampleWorld(owner,invalid,{relative})[0].x-nearT)<1e-5,"only near cascade valid uses near");
 // Keep cap discrimination away from fully neutral endpoints; original tolerances remain unchanged.
 Synthetic cap(160,160);auto sampleTiny=SampleWorld(owner,cap.field,{point(.5f,.5f,.01f)});const double fractional=LegacyScatteringOracle::UniformQuery(.5,.5,.01,160,160);Check(std::abs(fractional-LegacyScatteringOracle::UniformQuery(.5,.5,.01,80,80))>.05,"fraction-before-cap fixture remains nonvacuous through public fade");Check(std::abs(sampleTiny[0].x-fractional)<2e-3,"fraction reconstruction precedes cap80");
 auto saturated=SampleWorld(owner,cap.field,{point(.5f,.5f,.75f)});Check(saturated[0].x>0&&saturated[0].x<1e-34f,"cap80 keeps finite positive lower bound");
 owner.Reset(globals::d3d::context);globals::d3d::context->ClearState();std::cout<<"CONSUMER_PUBLIC_HLSL_WARP=PASS\n";
}
int main(){try{
 Ptr<ID3D11Device> device;Ptr<ID3D11DeviceContext> context;
 HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 globals::d3d::device=device.get();globals::d3d::context=context.get();Asset();Scene scene;Root(scene);Numeric();
 std::cout<<"TRANSMITTANCE_CONSUMER=PASS\n";return 0;
}catch(const std::exception& e){std::cout<<"FAIL: "<<e.what()<<'\n';return 1;}}
