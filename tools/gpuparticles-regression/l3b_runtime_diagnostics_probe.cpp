#include "l3b_runtime_fixture.h"
#include "ParticleShadowRuntime.h"
#include "ParticleShadowRuntimeDiagnostics.h"
#include <atomic>
#include <thread>
namespace globals::features {
 struct GPU {
  bool wanted=true;unsigned meshRevocations=0,unexpectedMeshAdmissions=0;
  bool NeedsPointShadows() { return wanted; }
  bool NeedsLegacyPointShadows() { return wanted; }
  bool AdmitMeshPointShadowSnapshot(uint64_t,uint64_t) noexcept {++unexpectedMeshAdmissions;return false;}
  void InvalidateMeshPointShadowPublication(bool) noexcept {++meshRevocations;}
 } gpuParticles;
 struct Feature : LightLimitFix { bool loaded=true; } lightLimitFix;
}
namespace REL { struct Module { static bool IsVR() { return false; } }; }
namespace Util { void SetResourceName(ID3D11DeviceChild*, const char*, const char*) {} }
namespace ParticleShadowDiagnostics { void RecordWriteLight(uint32_t, WriteKind, uintptr_t) noexcept {} }
#include "l3b_frozen_helpers_under_test.h"
#include "l3b_runtime_under_test.h"
static unsigned checks, failures;
static void Expect(bool value,const char* label) { ++checks; if(!value) { ++failures; std::printf("FAIL %s\n",label); } }
static bool Is(const char* a,const char* b) { return std::strcmp(a,b)==0; }
static void Check(HRESULT hr) { if(FAILED(hr)) throw std::runtime_error("fixture D3D failure"); }
// Forwarding view counts only actual production getter calls, never fabricates metadata.
struct CountingView final : ID3D11ShaderResourceView {
 ID3D11ShaderResourceView* target{}; unsigned descriptions{}, resources{};
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override { return target->QueryInterface(id,out); }
 ULONG STDMETHODCALLTYPE AddRef() override { return target->AddRef(); }
 ULONG STDMETHODCALLTYPE Release() override { return target->Release(); }
 void STDMETHODCALLTYPE GetDevice(ID3D11Device** out) override { target->GetDevice(out); }
 HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID id,UINT* bytes,void* out) override { return target->GetPrivateData(id,bytes,out); }
 HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID id,UINT bytes,const void* data) override { return target->SetPrivateData(id,bytes,data); }
 HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID id,const IUnknown* data) override { return target->SetPrivateDataInterface(id,data); }
 void STDMETHODCALLTYPE GetResource(ID3D11Resource** out) override { ++resources; target->GetResource(out); }
 void STDMETHODCALLTYPE GetDesc(D3D11_SHADER_RESOURCE_VIEW_DESC* out) override { ++descriptions; target->GetDesc(out); }
};
int main() {
 using namespace ParticleShadowRuntime;
 try {
  ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
  HRESULT created=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);
  if (FAILED(created)) Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
  ComPtr<ID3D11InfoQueue> queue; device.As(&queue); std::printf("DEBUG_LAYER=%s\n",queue ? "yes":"unavailable");
  globals::d3d::device=device.Get(); globals::d3d::context=context.Get();
  globals::features::gpuParticles.wanted=false; Begin(); Freeze(); End();
  auto d=GetDiagnostics(); Expect(Is(d.begin.reason,"not_wanted") && Is(d.production.beginReason,"not_wanted"),"real Begin disabled gate diagnosed");
  Expect(!production.Active() && !atlas.View(),"disabled still publishes nothing");
  globals::features::gpuParticles.wanted=true; Begin(); Freeze(); End();
  Expect(Is(GetDiagnostics().begin.reason,"ViewNull"),"real Begin missing source has exact helper rejection");
  D3D11_TEXTURE2D_DESC td{}; td.Width=8; td.Height=4; td.ArraySize=2; td.MipLevels=1; td.Format=DXGI_FORMAT_R32_TYPELESS; td.SampleDesc.Count=1; td.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DEPTH_STENCIL;
  ComPtr<ID3D11Texture2D> texture; Check(device->CreateTexture2D(&td,nullptr,&texture));
  D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; vd.Format=DXGI_FORMAT_R32_FLOAT; vd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY; vd.Texture2DArray.MipLevels=1; vd.Texture2DArray.ArraySize=2;
  ComPtr<ID3D11ShaderResourceView> srv; Check(device->CreateShaderResourceView(texture.Get(),&vd,&srv)); renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=srv.Get();
  auto wrongDimension=vd; wrongDimension.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;
  auto singleDescription=td; singleDescription.ArraySize=1; ComPtr<ID3D11Texture2D> single; Check(device->CreateTexture2D(&singleDescription,nullptr,&single));
  ComPtr<ID3D11ShaderResourceView> flatView; Check(device->CreateShaderResourceView(single.Get(),&wrongDimension,&flatView));
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=flatView.Get(); Begin(); Freeze(); End(); d=GetDiagnostics();
  Expect(Is(d.begin.reason,"ViewDimension") && d.production.view.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D && d.production.texture.Width==0,"Begin rejected SRV retains only metadata reached before original gate");
  auto narrowDescription=td; narrowDescription.Width=1; ComPtr<ID3D11Texture2D> narrow; Check(device->CreateTexture2D(&narrowDescription,nullptr,&narrow));
  ComPtr<ID3D11ShaderResourceView> narrowView; Check(device->CreateShaderResourceView(narrow.Get(),&vd,&narrowView));
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=narrowView.Get(); Begin(); Freeze(); End(); d=GetDiagnostics();
  Expect(Is(d.begin.reason,"ViewWidth") && d.production.texture.Width==1 && d.production.texture.Height==4 && d.production.view.Texture2DArray.ArraySize==2,"Begin texture predicate rejection retains both full descriptions");
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=srv.Get();
  RE::BSShadowLight light; light.runtime.shadowmapDescriptors.assign(2,{});
  for(auto& descriptor:light.runtime.shadowmapDescriptors) DirectX::XMStoreFloat4x4(&descriptor.lightTransform,DirectX::XMMatrixIdentity());
  CountingView counted; counted.target=srv.Get(); renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=&counted;
  std::array<int32_t,8> testPorts{}; std::array<float,32> testTransforms{};
  LightLimitFix::ParticleShadow baseline{}, observed{}; ParticleShadowDiagnostics::Sample sample;
  const bool baselineResult=ParticleLightDetail::MakeShadow(&light,light.runtime,0,2,baseline,testPorts,testTransforms,nullptr,0,4);
  auto descriptions=counted.descriptions, resources=counted.resources; counted.descriptions=counted.resources=0;
  const bool observedResult=ParticleLightDetail::MakeShadow(&light,light.runtime,0,2,observed,testPorts,testTransforms,&sample,0,4,ParticleLightDetail::DiagnosticMode::ReuseMetadata);
  Expect(baselineResult && observedResult && std::memcmp(&baseline,&observed,sizeof(baseline))==0 && counted.descriptions==descriptions && counted.resources==resources,"real MakeShadow reuse mode preserves output and SRV getter counts");
  counted.target=flatView.Get(); counted.descriptions=counted.resources=0;
  uintptr_t key{}; uint32_t first{}, count{}; ParticleLightDetail::ShadowMetadata rejectedMetadata;
  const bool rejected=ParticleLightDetail::DescribeShadow(&counted,key,first,count,nullptr,nullptr,&sample,ParticleLightDetail::DiagnosticMode::ReuseMetadata,&rejectedMetadata);
  Expect(!rejected && sample.reason==ParticleShadowDiagnostics::Reason::ViewDimension && counted.descriptions==1 && counted.resources==0 && rejectedMetadata.view.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D,"source early rejection adds no getter beyond original gate");
  counted.target=srv.Get(); counted.descriptions=counted.resources=0;
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=&counted; Begin();
  Expect(counted.descriptions==2 && counted.resources==2,"successful real Begin preserves original two SRV descriptions/resources");
  Freeze(); End(); renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=srv.Get();
  D3D11_DEPTH_STENCIL_VIEW_DESC depthDescription{}; depthDescription.Format=DXGI_FORMAT_D32_FLOAT; depthDescription.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2DARRAY; depthDescription.Texture2DArray.ArraySize=1;
  ComPtr<ID3D11DepthStencilView> depthView; Check(device->CreateDepthStencilView(texture.Get(),&depthDescription,&depthView));
  D3D11_VIEWPORT viewport{0,0,8,4,0,1};
  auto proof=[&] { context->OMSetRenderTargets(0,nullptr,depthView.Get()); context->RSSetViewports(1,&viewport); EnterLight(&light); BeforeDraw(context.Get()); ExitLight(&light); context->OMSetRenderTargets(0,nullptr,nullptr); };
  Begin(); UnknownCommands(context.Get()); Freeze(); End(); d=GetDiagnostics();
  Expect(d.production.unknownCommands==1 && Is(d.production.invalidation,"unknown_commands") && Is(d.production.reason,"tracker_not_ready"),"real unknown commands invalidates and explains tracker");
  Expect(!production.Ready(state.frameCount,production.Epoch()) && !atlas.View(),"unknown commands remains fail closed");
  Begin(); std::thread foreignThread([&] { UnknownCommands(context.Get()); }); foreignThread.join(); Freeze(); End(); d=GetDiagnostics();
  Expect(d.production.foreign==1 && Is(d.production.reason,"foreign_or_nested_access") && !atlas.View(),"foreign observer atomically records access and preserves fail-closed freeze");
  Begin(); EnterLight(&light); ExitLight(&light); Freeze(); End(); d=GetDiagnostics();
  Expect(d.production.candidates==1 && d.production.proofMissing==1 && Is(d.production.reason,"no_frozen_records"),"real Freeze missing proof");
  Begin(); proof(); BeforeClear(context.Get(),depthView.Get(),D3D11_CLEAR_DEPTH); Freeze(); End(); d=GetDiagnostics();
  Expect(d.production.proofInvalid==1 && d.production.targetDraws==1 && d.production.targetClears==1 && !atlas.View(),"real draw ownership invalidated by unattributed clear yields invalid proof");
  Begin(); proof(); light.runtime.shadowmapDescriptors[0].isEnabled=false; Freeze(); End(); d=GetDiagnostics();
  Expect(d.production.makeShadow.reasons[static_cast<size_t>(ParticleShadowDiagnostics::Reason::DescriptorDisabled)]==1 && !atlas.View(),"real MakeShadow rejection recorded without publication");
  Expect(d.production.makeShadow.first.present && d.production.makeShadow.first.reason==ParticleShadowDiagnostics::Reason::DescriptorDisabled && d.production.makeShadow.first.identity==reinterpret_cast<uintptr_t>(&light) && d.production.makeShadow.first.view.width==8,"real MakeShadow first rejection retains light and reached source metadata"); light.runtime.shadowmapDescriptors[0].isEnabled=true;
  Begin(); proof(); Freeze(); End(); d=GetDiagnostics();
  Expect(Is(d.production.reason,"captured") && d.production.frozen==1 && atlas.View(),"real Freeze publishes successful copy");
  auto cubeDescription=td; cubeDescription.Height=8; cubeDescription.ArraySize=6; cubeDescription.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;
  ComPtr<ID3D11Texture2D> cube; Check(device->CreateTexture2D(&cubeDescription,nullptr,&cube));
  auto cubeViewDescription=vd; cubeViewDescription.Texture2DArray.ArraySize=6;
  ComPtr<ID3D11ShaderResourceView> cubeView; Check(device->CreateShaderResourceView(cube.Get(),&cubeViewDescription,&cubeView));
  ComPtr<ID3D11DepthStencilView> cubeDepth; Check(device->CreateDepthStencilView(cube.Get(),&depthDescription,&cubeDepth));
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=cubeView.Get(); Begin();
  context->OMSetRenderTargets(0,nullptr,cubeDepth.Get()); auto cubeViewport=viewport; cubeViewport.Height=8; context->RSSetViewports(1,&cubeViewport);
  EnterLight(&light); BeforeDraw(context.Get()); ExitLight(&light); context->OMSetRenderTargets(0,nullptr,nullptr); Freeze(); End(); d=GetDiagnostics();
  Expect(Is(d.begin.reason,"source_specification") && Is(d.production.reason,"source_view_missing") && d.production.makeShadow.accepted==0 && FrozenCount()==0 && !atlas.View(),"shared plan rejects cube in Begin before collection");
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=srv.Get(); Begin(); proof(); Freeze(); End(); d=GetDiagnostics();
  auto completed=d.production.epoch; Begin(); Expect(GetDiagnostics().production.epoch==completed,"next Begin retains completed production"); Freeze(); End();
  Begin(); proof(); Freeze(); End();
  auto& feature=globals::features::lightLimitFix; feature.particleSnapshot.lights={1}; feature.particleSnapshot.identities={std::shared_ptr<RE::BSLight>(&light,[](auto*){})}; feature.particleSnapshot.publication={state.frameCount,1,true}; feature.particleSnapshot.shadowEpoch=production.Epoch();
  std::vector<LightLimitFix::ParticleShadow> records; ID3D11ShaderResourceView* view{};
  feature.GetFrozenParticleShadows(records,view); Expect(Is(GetDiagnostics().consume.reason,"accepted") && view==atlas.View() && records[0].parameters.w==1,"real consumer success unchanged");
  ++state.frameCount; feature.GetFrozenParticleShadows(records,view); d=GetDiagnostics();
  Expect(Is(d.consume.reason,"publication_not_ready") && d.consume.frame==state.frameCount && d.production.frame!=d.consume.frame && view==nullptr && records[0].parameters.w==0,"real stale consumer gate and separate frames");
  ParticleShadowAtlas::Snapshot failed; Expect(!failed.Capture(device.Get(),nullptr,texture.Get(),vd,state.frameCount,1,nullptr) && Is(failed.LastReason(),"invalid_arguments"),"real atlas early failure diagnosed");
  auto atlasReject=[&](const D3D11_SHADER_RESOURCE_VIEW_DESC& desc,const char* reason) { return !failed.Capture(device.Get(),context.Get(),texture.Get(),desc,state.frameCount,1,NameAtlas) && Is(failed.LastReason(),reason) && !failed.View(); };
  auto badView=vd; badView.Format=DXGI_FORMAT_R32_UINT; Expect(atlasReject(badView,"source_format_pair"),"atlas incompatible SRV rejects with exact pair reason");
  badView=vd; badView.Texture2DArray.ArraySize=0; Expect(atlasReject(badView,"source_view_range"),"atlas empty view reports range rejection");
  ComPtr<ID3D11DeviceContext> deferred; Check(device->CreateDeferredContext(0,&deferred));
  Expect(!failed.Capture(device.Get(),deferred.Get(),texture.Get(),vd,state.frameCount,1,NameAtlas) && Is(failed.LastReason(),"context_not_immediate"),"atlas deferred gate preserved");
  Begin(); BeforeWrite(context.Get(),texture.Get()); Freeze(); End(); Expect(Is(GetDiagnostics().production.invalidation,"source_write"),"real source write invalidation");
  Begin(); Begin(); Freeze(); End(); End(); Expect(GetDiagnostics().production.nesting==1 && producerDepth==0,"nested producer depth still owned by End");
  auto td16=td; td16.Format=DXGI_FORMAT_R16_TYPELESS;
  ComPtr<ID3D11Texture2D> texture16; Check(device->CreateTexture2D(&td16,nullptr,&texture16));
  auto vd16=vd; vd16.Format=DXGI_FORMAT_R16_UNORM;
  ComPtr<ID3D11ShaderResourceView> srv16; Check(device->CreateShaderResourceView(texture16.Get(),&vd16,&srv16));
  auto dd16=depthDescription; dd16.Format=DXGI_FORMAT_D16_UNORM;
  ComPtr<ID3D11DepthStencilView> depth16; Check(device->CreateDepthStencilView(texture16.Get(),&dd16,&depth16));
  renderer.data.depthStencils[RE::kSHADOWMAPS].depthSRV=srv16.Get();
  Begin(); Expect(Is(GetDiagnostics().begin.reason,"collecting"),"R16 actual Runtime Begin accepts shared plan");
  context->OMSetRenderTargets(0,nullptr,depth16.Get()); context->RSSetViewports(1,&viewport);
  EnterLight(&light); BeforeClear(context.Get(),depth16.Get(),D3D11_CLEAR_DEPTH); context->ClearDepthStencilView(depth16.Get(),D3D11_CLEAR_DEPTH,0.5f,0); BeforeDraw(context.Get()); ExitLight(&light);
  context->OMSetRenderTargets(0,nullptr,nullptr); Freeze(); End();
  d=GetDiagnostics(); Expect(Is(d.production.reason,"captured") && FrozenCount()==1 && SnapshotBytes()==128,"R16 real Draw ownership and Freeze copies two-byte storage");
  feature.particleSnapshot.publication={state.frameCount,1,true}; feature.particleSnapshot.shadowEpoch=production.Epoch();
  feature.GetFrozenParticleShadows(records,view);
  Expect(Is(GetDiagnostics().consume.reason,"accepted") && view==atlas.View() && records[0].parameters.w==1,"R16 real frozen consumer accepted");
  context->ClearDepthStencilView(depth16.Get(),D3D11_CLEAR_DEPTH,0.0f,0);
  if (view) {
   ComPtr<ID3D11Resource> resource; view->GetResource(&resource); ComPtr<ID3D11Texture2D> copy; Check(resource.As(&copy));
   auto readDescription=td16; readDescription.Usage=D3D11_USAGE_STAGING; readDescription.BindFlags=0; readDescription.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
   ComPtr<ID3D11Texture2D> readback; Check(device->CreateTexture2D(&readDescription,nullptr,&readback)); context->CopyResource(readback.Get(),copy.Get());
   D3D11_MAPPED_SUBRESOURCE mapped{}; Check(context->Map(readback.Get(),0,D3D11_MAP_READ,0,&mapped));
   bool unchanged=true; for(UINT y=0;y<4;++y) for(UINT x=0;x<8;++x) { auto row=reinterpret_cast<const uint16_t*>(static_cast<const unsigned char*>(mapped.pData)+y*mapped.RowPitch); if(row[x]!=32768) unchanged=false; }
   context->Unmap(readback.Get(),0); Expect(unchanged,"R16 Runtime private texels survive source clear");
  }
  const auto oldEpoch=production.Epoch(); Begin(); feature.GetFrozenParticleShadows(records,view);
  Expect(production.Epoch()!=oldEpoch && Is(GetDiagnostics().consume.reason,"publication_not_ready") && !view,"R16 same-frame new production invalidates old publication");
  Freeze(); End();
  ++state.frameCount; feature.GetFrozenParticleShadows(records,view); Expect(!view && records[0].parameters.w==0,"R16 next-frame never reuses frozen records");
  Expect(globals::features::gpuParticles.unexpectedMeshAdmissions==0 && globals::features::gpuParticles.meshRevocations>0,"legacy runtime never authorizes Mesh snapshot allocation; invalidation boundary observed");
  if(queue) {
   unsigned warnings=0; for(UINT64 i=0;i<queue->GetNumStoredMessages();++i) {
    SIZE_T bytes{}; Check(queue->GetMessage(i,nullptr,&bytes)); std::vector<unsigned char> storage(bytes); auto message=reinterpret_cast<D3D11_MESSAGE*>(storage.data()); Check(queue->GetMessage(i,message,&bytes));
    if(message->Severity<=D3D11_MESSAGE_SEVERITY_WARNING) { ++warnings; std::printf("D3D: %s\n",message->pDescription); }
   }
   Expect(warnings==0,"Runtime debug InfoQueue no warnings/errors");
  }
 } catch(const std::exception& e) { ++failures; std::printf("ERROR %s\n",e.what()); }
 std::printf("RUNTIME_DIAGNOSTICS_CHECKS=%u FAILURES=%u\n",checks,failures); return failures ? 1:0;
}
