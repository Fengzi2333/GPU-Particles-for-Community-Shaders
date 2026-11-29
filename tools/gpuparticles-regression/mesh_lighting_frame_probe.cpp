// Bounded regression: production MeshRenderPS on D3D11 WARP, not an engine draw.
#define NOMINMAX
#include <d3d11.h>
#include <d3d11shader.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include "GPUParticlesMeshLightingSources.h"
#include "mesh-lighting-frame-limits.generated.h"
using Microsoft::WRL::ComPtr;

// ONLY these external producers are fixtures. The complete Capture function below
// is extracted verbatim, with real production declarations/ParticleLighting::Frame.
namespace FrameProbeBoundary {
inline ParticleLighting::PixelInputs common;
inline uint32_t captureFrame=0, captureCalls=0;
struct View { ComPtr<ID3D11ShaderResourceView> resource; ID3D11ShaderResourceView* get()const{return resource.Get();} };
struct Specular {std::array<View,2> views;uint32_t generation=0;bool complete=false;};
struct Dynamic {Specular value;Specular GetParticleSpecularResources(){return value;}};
struct ReadyBoundary {
 bool verdict=true;mutable uint32_t calls=0,frame=0,limit=0;
 bool ReadyFor(uint32_t f,uint32_t n)const{++calls;frame=f;limit=n;return verdict;}
 bool Ready(uint32_t f,uint32_t n)const{return ReadyFor(f,n);}
};
}
struct LightLimitFix {
 static constexpr uint32_t MAX_LIGHTS=MESH_LIGHTING_FRAME_MAX_LIGHTS;
 bool loaded=true;
 struct Snapshot {FrameProbeBoundary::ReadyBoundary publication;} particleSnapshot;
};
namespace globals::features {inline FrameProbeBoundary::Dynamic dynamicCubemaps;inline LightLimitFix lightLimitFix;}
namespace ParticleLighting {
PixelInputs CapturePixelInputs(ID3D11DeviceContext*,Frame& frame){
 ++FrameProbeBoundary::captureCalls;FrameProbeBoundary::captureFrame=frame.frame;return FrameProbeBoundary::common;
}
}
#include "capture-mesh-pixel-inputs.generated.inl"

struct F {float x=0,y=0,z=0,w=0;};
struct U {uint32_t x=0,y=0,z=0,w=0;};
struct Surface {
 F base{.25f,.4f,.6f,.6f},emission{},parameters{0,.5f,1,.04f},normal{1,0,1,1};
 U textures0{~0u,~0u,~0u,~0u},textures1{~0u,~0u,~0u,~0u},channels{0,0,0,4};
};
static_assert(sizeof(F)==16 && sizeof(U)==16 && sizeof(Surface)==112);
static_assert(sizeof(GPUParticlesMesh::LightingPublication)==16);
static void hr(HRESULT r){if(FAILED(r))throw std::runtime_error("D3D HRESULT="+std::to_string(uint32_t(r)));}
static std::vector<char> load(const char* path){std::ifstream f(path,std::ios::binary);std::vector<char> value((std::istreambuf_iterator<char>(f)),{});if(value.empty())throw std::runtime_error(std::string("Empty/missing file: ")+path);return value;}
struct Device {
 ComPtr<ID3D11Device>d;ComPtr<ID3D11DeviceContext>c;ComPtr<ID3D11InfoQueue>queue;HRESULT debugResult;
 Device(){D3D_FEATURE_LEVEL level;debugResult=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&d,&level,&c);if(FAILED(debugResult))hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,&level,&c));d.As(&queue);if(level<D3D_FEATURE_LEVEL_11_0)throw std::runtime_error("WARP feature level below 11_0");}
 ComPtr<ID3D11Buffer> buffer(const void* data,UINT size,UINT bind,UINT stride=0){D3D11_BUFFER_DESC desc{};desc.ByteWidth=size;desc.BindFlags=bind;desc.Usage=D3D11_USAGE_DEFAULT;if(stride){desc.StructureByteStride=stride;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;}D3D11_SUBRESOURCE_DATA init{data,0,0};ComPtr<ID3D11Buffer>b;hr(d->CreateBuffer(&desc,data?&init:nullptr,&b));return b;}
 ComPtr<ID3D11ShaderResourceView> structured(const void* data,UINT count,UINT stride){auto b=buffer(data,count*stride,D3D11_BIND_SHADER_RESOURCE,stride);ComPtr<ID3D11ShaderResourceView>v;hr(d->CreateShaderResourceView(b.Get(),nullptr,&v));return v;}
};
struct Field {UINT slot,offset,size;};
struct Reflection {
 ComPtr<ID3D11ShaderReflection>r;std::ofstream log;
 Reflection(const std::vector<char>& bytes,const std::string& out):log(out+"/reflection.csv"){hr(D3DReflect(bytes.data(),bytes.size(),IID_PPV_ARGS(&r)));log<<"variable,member,slot,offset,size,type\n";}
 static bool exact(const char* actual,const char* target){std::string a(actual),t(target);return a==t||(a.size()>t.size()+2&&a.compare(a.size()-t.size()-2,t.size()+2,"::"+t)==0);}
 Field find(const char* name,const char* member=nullptr){
  D3D11_SHADER_DESC sd{};hr(r->GetDesc(&sd));unsigned matches=0;Field result{};
  for(UINT i=0;i<sd.ConstantBuffers;++i){auto*cb=r->GetConstantBufferByIndex(i);D3D11_SHADER_BUFFER_DESC cd{};hr(cb->GetDesc(&cd));D3D11_SHADER_INPUT_BIND_DESC binding{};hr(r->GetResourceBindingDescByName(cd.Name,&binding));
   for(UINT j=0;j<cd.Variables;++j){auto*v=cb->GetVariableByIndex(j);D3D11_SHADER_VARIABLE_DESC vd{};hr(v->GetDesc(&vd));if(!exact(vd.Name,name))continue;
    D3D11_SHADER_TYPE_DESC type{};auto*t=member?v->GetType()->GetMemberTypeByName(member):v->GetType();hr(t->GetDesc(&type));result={binding.BindPoint,vd.StartOffset+(member?type.Offset:0),member?4u:vd.Size};
    if((std::string(name)=="FrameCount"||std::string(name)=="FrameCountAlwaysActive")&&(type.Type!=D3D_SVT_UINT||result.size!=4))throw std::runtime_error("Shared frame must remain uint32");
    log<<vd.Name<<','<<(member?member:"")<<','<<result.slot<<','<<result.offset<<','<<result.size<<','<<type.Type<<'\n';++matches;
   }
  }
  if(matches!=1)throw std::runtime_error(std::string("Expected one exact reflected field: ")+name);return result;
 }
};
struct Constants {
 Device&g;std::array<std::vector<uint32_t>,14>data;std::array<ComPtr<ID3D11Buffer>,14>buffers;
 Constants(Device& v):g(v){for(UINT s=0;s<14;++s){data[s].resize(16384);buffers[s]=g.buffer(data[s].data(),65536,D3D11_BIND_CONSTANT_BUFFER);auto*b=buffers[s].Get();g.c->PSSetConstantBuffers(s,1,&b);}}
 template<class T>void set(Field field,const T& value){if(field.slot>=14||field.offset+sizeof(T)>65536||sizeof(T)>field.size)throw std::runtime_error("Reflected CB bounds");std::memcpy(reinterpret_cast<char*>(data[field.slot].data())+field.offset,&value,sizeof(value));}
 void flush(UINT s){g.c->UpdateSubresource(buffers[s].Get(),0,nullptr,data[s].data(),0,0);}
};
struct Checks {
 unsigned count=0,failures=0;std::ofstream file;
 Checks(const std::string& out):file(out+"/assertions.csv"){file<<"case,assertion,pass,actual,expected\n";}
 void test(bool pass,const std::string& name,const std::string& label,double actual=0,double expected=0){++count;file<<std::setprecision(12)<<name<<','<<label<<','<<int(pass)<<','<<actual<<','<<expected<<'\n';if(!pass){++failures;std::cerr<<"ASSERTION_FAIL "<<name<<' '<<label<<" actual="<<actual<<" expected="<<expected<<'\n';}}
 void equal(double actual,double expected,const std::string& name,const std::string& label){test(std::isfinite(actual)&&std::abs(actual-expected)<=3e-5+2e-5*std::abs(expected),name,label,actual,expected);}
 void pixel(F actual,F expected,const std::string& name){for(unsigned i=0;i<4;++i)equal((&actual.x)[i],(&expected.x)[i],name,std::string("rgba")+std::to_string(i));}
};
struct DebugLog {
 Device&g;std::string out;unsigned severe=0,warnings=0;
 ~DebugLog(){try{std::ofstream log(out+"/d3d-debug.txt");log<<"WARP debug_device_hresult="<<uint32_t(g.debugResult)<<" queue="<<bool(g.queue)<<'\n';if(g.queue){UINT64 n=g.queue->GetNumStoredMessagesAllowedByRetrievalFilter();for(UINT64 i=0;i<n;++i){SIZE_T size=0;hr(g.queue->GetMessage(i,nullptr,&size));std::vector<char> storage(size);auto*m=reinterpret_cast<D3D11_MESSAGE*>(storage.data());hr(g.queue->GetMessage(i,m,&size));if(m->Severity<=D3D11_MESSAGE_SEVERITY_ERROR)++severe;if(m->Severity==D3D11_MESSAGE_SEVERITY_WARNING)++warnings;log<<"severity="<<m->Severity<<" id="<<m->ID<<' '<<m->pDescription<<'\n';}log<<"severe="<<severe<<" warnings="<<warnings<<'\n';}}catch(...){}}
};
int main(int argc,char**argv)try{
 if(argc!=4)throw std::runtime_error("usage: mesh_lighting_frame_probe PS.bin fixture-VS.bin existing-output-directory");
 const std::string out=argv[3];Checks check(out);Device g;DebugLog debug{g,out};auto psBytes=load(argv[1]),vsBytes=load(argv[2]);
 ComPtr<ID3D11PixelShader>ps;ComPtr<ID3D11VertexShader>vs;hr(g.d->CreatePixelShader(psBytes.data(),psBytes.size(),nullptr,&ps));hr(g.d->CreateVertexShader(vsBytes.data(),vsBytes.size(),nullptr,&vs));g.c->PSSetShader(ps.Get(),nullptr,0);g.c->VSSetShader(vs.Get(),nullptr,0);
 D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=td.MipLevels=td.ArraySize=1;td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;ComPtr<ID3D11Texture2D>rt,read;hr(g.d->CreateTexture2D(&td,nullptr,&rt));ComPtr<ID3D11RenderTargetView>rtv;hr(g.d->CreateRenderTargetView(rt.Get(),nullptr,&rtv));auto*target=rtv.Get();g.c->OMSetRenderTargets(1,&target,nullptr);td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;hr(g.d->CreateTexture2D(&td,nullptr,&read));
 D3D11_VIEWPORT vp{0,0,1,1,0,1};g.c->RSSetViewports(1,&vp);D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=true;ComPtr<ID3D11RasterizerState>rs;hr(g.d->CreateRasterizerState(&rd,&rs));g.c->RSSetState(rs.Get());g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
 // Same simple fixture VS, no model/NIF/facing/engine-window claim. It is front
 // under this fixture's raster state; production FrontCounterClockwise is untouched.
 std::array<F,5>fixture{F{},F{0,0,1,0},F{1,0,0,1},F{1,1,1,.8f},F{1,1,1,.75f}};
 auto fixtureCB=g.buffer(fixture.data(),sizeof(fixture),D3D11_BIND_CONSTANT_BUFFER);auto*b=fixtureCB.Get();g.c->VSSetConstantBuffers(0,1,&b);
 std::array<F,17>render{};static_assert(sizeof(render)==272);auto renderView=g.structured(render.data(),1,272);auto*s=renderView.Get();g.c->PSSetShaderResources(1,1,&s);
 Surface surface;auto surfaceView=g.structured(&surface,1,sizeof(surface));s=surfaceView.Get();g.c->PSSetShaderResources(39,1,&s);ComPtr<ID3D11Resource>surfaceResource;surfaceView->GetResource(&surfaceResource);
 D3D11_SAMPLER_DESC samplerDesc{};samplerDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;samplerDesc.AddressU=samplerDesc.AddressV=samplerDesc.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;samplerDesc.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState>sampler;hr(g.d->CreateSamplerState(&samplerDesc,&sampler));auto*sam=sampler.Get();for(UINT slot=0;slot<=4;++slot)g.c->PSSetSamplers(slot,1,&sam);
 Reflection reflection(psBytes,out);Constants constants(g);
 auto sim=reflection.find("GPUParticles_FrameIndex"),pub=reflection.find("MeshDrawPublication"),mainPub=reflection.find("MeshDrawMain"),expected=reflection.find("MeshDrawExpected"),control=reflection.find("MeshDrawControl"),light=reflection.find("MeshLightingPublication");
 auto always=reflection.find("FrameCountAlwaysActive"),temporal=reflection.find("FrameCount"),sun=reflection.find("DirLightColor"),direction=reflection.find("DirLightDirection"),shR=reflection.find("AmbientSHR"),shG=reflection.find("AmbientSHG"),shB=reflection.find("AmbientSHB"),ll=reflection.find("linearLightingSettings","enableLinearLighting");
 check.test(always.slot==5&&temporal.slot==5&&always.offset!=temporal.offset,"layout","distinct_exact_b5_uint_frames");check.test(sim.slot==1&&pub.slot==4&&light.slot==8&&ll.slot==6,"layout","independent_slots");
 for(auto name:{"ambientGamma","ambientMult","lightGamma","directionalLightMult","pointLightMult","dirLightMult"})constants.set(reflection.find("linearLightingSettings",name),1.f);
 constants.set(reflection.find("linearLightingSettings","isDirLightLinear"),1u);constants.set(direction,F{0,0,1,0});
 FrameProbeBoundary::common.constants={constants.buffers[5],constants.buffers[6],constants.buffers[12]};
 GPUParticlesMesh::FrozenPointInputs frozen;frozen.constants=constants.buffers[7];frozen.sampler=sampler;frozen.resources[0]=renderView;frozen.resources[1]=renderView;frozen.resources[2]=renderView;frozen.resources[4]=renderView;
 auto& ready=globals::features::lightLimitFix.particleSnapshot.publication;
 std::ofstream captureLog(out+"/capture-frames.csv");captureLog<<"case,simulation,CS_frame,frozen_frame,Ready_calls,Ready_frame,Ready_limit,publication_frame,flags\n";
 for(uint32_t cs:{700u,0u,0x7fffffffu,0x80000000u,0xffffffffu}){
  const uint32_t simulation=cs+19u;ParticleLighting::Frame frame(cs);frozen.frame=cs;frozen.uploaded=true;ready.calls=0;ready.verdict=true;
  auto good=GPUParticlesMesh::CaptureMeshPixelInputs(g.c.Get(),frame,frozen);std::string name="capture_cs_"+std::to_string(cs);
  check.test(good.publication.frame==cs,name,"publication_keeps_CS");check.test((good.publication.flags&17)==17,name,"same_CS_frozen_authorized");check.test(ready.calls==1&&ready.frame==cs&&ready.limit==LightLimitFix::MAX_LIGHTS,name,"Ready_receives_CS_not_simulation");check.test(FrameProbeBoundary::captureFrame==cs,name,"external_common_receives_CS");
  captureLog<<name<<','<<simulation<<','<<cs<<','<<frozen.frame<<','<<ready.calls<<','<<ready.frame<<','<<ready.limit<<','<<good.publication.frame<<','<<good.publication.flags<<'\n';
  frozen.frame=simulation;ready.calls=0;auto bad=GPUParticlesMesh::CaptureMeshPixelInputs(g.c.Get(),frame,frozen);check.test((bad.publication.flags&16)==0&&ready.calls==0,name,"simulation_frozen_rejected_before_Ready");
  captureLog<<name+"_wrong_frozen"<<','<<simulation<<','<<cs<<','<<frozen.frame<<','<<ready.calls<<','<<ready.frame<<','<<ready.limit<<','<<bad.publication.frame<<','<<bad.publication.flags<<'\n';
  frozen.frame=cs;ready.calls=0;ready.verdict=false;auto denied=GPUParticlesMesh::CaptureMeshPixelInputs(g.c.Get(),frame,frozen);check.test((denied.publication.flags&16)==0&&ready.calls==1&&ready.frame==cs,name,"Ready_denial_preserved");
  captureLog<<name+"_Ready_denied"<<','<<simulation<<','<<cs<<','<<frozen.frame<<','<<ready.calls<<','<<ready.frame<<','<<ready.limit<<','<<denied.publication.frame<<','<<denied.publication.flags<<'\n';
 }
 frozen.uploaded=false;ready.verdict=true;
 enum class Verdict {Lit,Neutral,Discard,Unlit};
 struct Case {const char*name;uint32_t simulation,geometry,cs,temporal,publication;Verdict verdict;bool core=true;uint32_t flags=0;};
 const std::array<Case,30> cases{{
  {"same_domain",7,7,7,7,7,Verdict::Lit},
  {"different_domains",7,7,700,700,700,Verdict::Lit},
  {"temporal_off",7,7,700,0,700,Verdict::Lit},
  {"simulation_skips",83,83,701,701,701,Verdict::Lit},
  {"simulation_paused_next_CS",83,83,702,702,702,Verdict::Lit},
  {"reload_simulation_rollback",1,1,703,703,703,Verdict::Lit},
  {"simulation_ahead",8000,8000,12,12,12,Verdict::Lit},
  {"CS_rollback",15,15,1,1,1,Verdict::Lit},
  {"uint_signed_max",3,3,0x7fffffffu,0x7fffffffu,0x7fffffffu,Verdict::Lit},
  {"uint_high_bit",3,3,0x80000000u,0x80000000u,0x80000000u,Verdict::Lit},
  {"uint_max",3,3,0xffffffffu,0xffffffffu,0xffffffffu,Verdict::Lit},
  {"CS_wrap_zero",0xffffffffu,0xffffffffu,0,0,0,Verdict::Lit},
  {"simulation_wrap_zero",0,0,1,1,1,Verdict::Lit},
  {"lighting_stale",7,7,700,700,699,Verdict::Neutral},
  {"lighting_future",7,7,700,700,701,Verdict::Neutral},
  {"lighting_uses_simulation",7,7,700,700,7,Verdict::Neutral},
  {"stale_before_CS_wrap",10,10,0,0,0xffffffffu,Verdict::Neutral},
  {"future_after_uint_max",10,10,0xffffffffu,0xffffffffu,0,Verdict::Neutral},
  {"missing_core",7,7,700,700,700,Verdict::Neutral,false},
  {"missing_core_optional_flags",7,7,700,700,700,Verdict::Neutral,false,30},
  {"geometry_wrong_frame",7,8,700,700,700,Verdict::Discard},
  {"geometry_wrong_frame_same_CS",7,8,7,7,7,Verdict::Discard},
  {"geometry_wrap_mismatch",0,0xffffffffu,700,700,700,Verdict::Discard},
  {"geometry_reload_old",1,83,703,703,703,Verdict::Discard},
  {"unlit_different_domains",7,7,700,700,700,Verdict::Unlit},
  {"unlit_temporal_off",7,7,700,0,700,Verdict::Unlit},
  {"unlit_stale",7,7,700,700,699,Verdict::Unlit},
  {"unlit_future",7,7,700,700,701,Verdict::Unlit},
  {"unlit_missing_core",7,7,700,700,700,Verdict::Unlit,false},
  {"unlit_wrap",0xffffffffu,0xffffffffu,0,0,0xffffffffu,Verdict::Unlit}
 }};
 std::ofstream numbers(out+"/pixels.csv");numbers<<std::setprecision(12)<<"case,LL,source,simulation,geometry,CS_frame,temporal,publication,flags,r,g,b,a\n";
 unsigned caseCount=0;const float alpha=.6f*.8f*.75f;const F emission{.125f,.25f,.375f,0};
 auto draw=[&](){g.c->UpdateSubresource(surfaceResource.Get(),0,nullptr,&surface,0,0);for(UINT slot:{1u,4u,5u,6u,8u})constants.flush(slot);float zero[4]{};g.c->ClearRenderTargetView(rtv.Get(),zero);g.c->Draw(3,0);g.c->CopyResource(read.Get(),rt.Get());D3D11_MAPPED_SUBRESOURCE m{};hr(g.c->Map(read.Get(),0,D3D11_MAP_READ,0,&m));F result;std::memcpy(&result,m.pData,sizeof(result));g.c->Unmap(read.Get(),0);return result;};
 for(uint32_t enabled=0;enabled<2;++enabled)for(uint32_t source=0;source<3;++source){
  constants.set(ll,enabled);constants.set(sun,source==1?F{}:F{.4f,.6f,.8f,0});constexpr double sh0=.28209479177387814347;
  constants.set(shR,source==0?F{}:F{float(.2/sh0),0,0,0});constants.set(shG,source==0?F{}:F{float(.3/sh0),0,0,0});constants.set(shB,source==0?F{}:F{float(.4/sh0),0,0,0});
  F reference{};
  for(const auto& test:cases){
   const std::string name=std::string(test.name)+"_LL"+std::to_string(enabled)+"_source"+std::to_string(source);
   constants.set(sim,test.simulation);constants.set(pub,U{11,22,test.geometry,41});constants.set(mainPub,U{33,44,test.geometry,1});constants.set(expected,U{11,22,33,44});constants.set(control,U{test.geometry,41,1,0});constants.set(always,test.cs);constants.set(temporal,test.temporal);
   FrameProbeBoundary::common.constants[1]=test.core?constants.buffers[6]:ComPtr<ID3D11Buffer>{};ParticleLighting::Frame frame(test.cs);auto captured=GPUParticlesMesh::CaptureMeshPixelInputs(g.c.Get(),frame,frozen);
   check.test(captured.publication.frame==test.cs,name,"actual_Capture_CS_frame");
   // ONLY negative publication withdrawal/extra-flag cases alter a captured b8.
   captured.publication.frame=test.publication;captured.publication.flags|=test.flags;constants.set(light,captured.publication);
   surface.channels.w=test.verdict==Verdict::Unlit?5u:4u;surface.emission=test.verdict==Verdict::Lit?F{}:emission;
   F result=draw();++caseCount;numbers<<test.name<<','<<enabled<<','<<source<<','<<test.simulation<<','<<test.geometry<<','<<test.cs<<','<<test.temporal<<','<<test.publication<<','<<captured.publication.flags<<','<<result.x<<','<<result.y<<','<<result.z<<','<<result.w<<'\n';
   if(test.verdict==Verdict::Lit){
    check.test(result.x>1e-5f&&result.y>1e-5f&&result.z>1e-5f,name,"PBR_real_light_nonzero");check.equal(result.w,alpha,name,"independent_opacity");
    check.test(surface.emission.x==0&&surface.emission.y==0&&surface.emission.z==0&&(surface.channels.w&1)==0,name,"PBR_positive_no_emission_no_unlit");
    if(std::string(test.name)=="same_domain")reference=result;
    check.pixel(result,reference,name);
   }else if(test.verdict==Verdict::Neutral){check.pixel(result,F{emission.x*alpha,emission.y*alpha,emission.z*alpha,alpha},name);}
   else if(test.verdict==Verdict::Discard){check.pixel(result,F{},name);}
   else {check.pixel(result,F{(surface.base.x+emission.x)*alpha,(surface.base.y+emission.y)*alpha,(surface.base.z+emission.z)*alpha,alpha},name);}
  }
 }
 // All messages are retained; fail the behavioral run on debug warnings/errors.
 if(g.queue){UINT64 n=g.queue->GetNumStoredMessagesAllowedByRetrievalFilter();unsigned bad=0;for(UINT64 i=0;i<n;++i){SIZE_T size=0;hr(g.queue->GetMessage(i,nullptr,&size));std::vector<char>storage(size);auto*m=reinterpret_cast<D3D11_MESSAGE*>(storage.data());hr(g.queue->GetMessage(i,m,&size));if(m->Severity<=D3D11_MESSAGE_SEVERITY_WARNING)++bad;}check.test(bad==0,"D3D","no_warnings_or_errors",bad,0);}
 std::cout<<"MESH_LIGHTING_FRAME_WARP="<<(check.failures?"FAIL":"PASS")<<" cases="<<caseCount<<" assertions="<<check.count<<" failed_assertions="<<check.failures<<" capture_CS_cases=5 LL=0,1 sources=sun,SH_environment,both debug_queue="<<bool(g.queue)<<'\n';
 return check.failures?2:0;
}catch(const std::exception&e){std::cerr<<"MESH_LIGHTING_FRAME_HOST_ERROR "<<e.what()<<'\n';return 3;}
