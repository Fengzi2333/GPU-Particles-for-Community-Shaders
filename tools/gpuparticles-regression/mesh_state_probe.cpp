// Test-only independent double quaternion oracle; execution uses actual MeshState.hlsli on WARP.
#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include "../../CommunityShaders/src/Features/GPUParticlesMeshGpu.h"
#include <fstream>
#include <iomanip>
#include <iostream>
#include <vector>
#include <cstring>
#include <stdexcept>
#include <limits>
using Microsoft::WRL::ComPtr;
using namespace GPUParticlesMesh;
using U = GPUParticlesCross::UInt4;
using F = GPUParticlesCross::Float4;
struct Fixture { EmitterGpu birthConfig,nextConfig; State stale; F birthVelocity,nextVelocity,timing; U control,expectedBirthPublication,expectedNextPublication; };
struct Result { State birth,simulated,reborn,dead; Quaternion finalOrientation; U indexStatus,publicationStatus; EmitterGpu emitterEcho; State stateEcho; };
static_assert(sizeof(Fixture)==560 && offsetof(Fixture,nextConfig)==208 && offsetof(Fixture,stale)==416 && offsetof(Fixture,control)==512 && offsetof(Fixture,expectedBirthPublication)==528 && offsetof(Fixture,expectedNextPublication)==544);
static_assert(sizeof(Result)==496 && offsetof(Result,finalOrientation)==192 && offsetof(Result,indexStatus)==208 && offsetof(Result,publicationStatus)==224 && offsetof(Result,emitterEcho)==240 && offsetof(Result,stateEcho)==448);
struct Vec { double x,y,z; };
struct Q { double x,y,z,w; };
struct S { Q base{},rotation{}; Vec angular{}; unsigned valid=0; };
static Vec operator+(Vec a,Vec b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
static Vec operator*(Vec a,double b){return {a.x*b,a.y*b,a.z*b};}
static double dot(Vec a,Vec b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static Vec cross(Vec a,Vec b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static bool finite(Vec a){return std::isfinite(a.x)&&std::isfinite(a.y)&&std::isfinite(a.z);}
static bool finite(Q a){return finite(Vec{a.x,a.y,a.z})&&std::isfinite(a.w);}
static Vec unit(Vec a){return a*(1/std::sqrt(dot(a,a)));}
static Q q(Quaternion a){return {a.x,a.y,a.z,a.w};}
static Vec vec(F a){return {a.x,a.y,a.z};}
static Q multiply(Q a,Q b){Vec v=Vec{a.x,a.y,a.z}*b.w+Vec{b.x,b.y,b.z}*a.w+cross({a.x,a.y,a.z},{b.x,b.y,b.z});return {v.x,v.y,v.z,a.w*b.w-dot({a.x,a.y,a.z},{b.x,b.y,b.z})};}
static bool normalize(Q& a){double m=std::max({std::abs(a.x),std::abs(a.y),std::abs(a.z),std::abs(a.w)});if(!(m>1e-20)||!finite(a))return false;double n=std::sqrt((a.x/m)*(a.x/m)+(a.y/m)*(a.y/m)+(a.z/m)*(a.z/m)+(a.w/m)*(a.w/m));a={a.x/m/n,a.y/m/n,a.z/m/n,a.w/m/n};return finite(a);}
static Vec rotate(Q a,Vec v){Vec xyz{a.x,a.y,a.z};return v+cross(xyz,cross(xyz,v)+v*a.w)*2;}
static Q axis(Vec a,double angle){double s=std::sin(std::remainder(angle,6.283185307179586)*.5);return {a.x*s,a.y*s,a.z*s,std::cos(std::remainder(angle,6.283185307179586)*.5)};}
static Q euler(Vec a){return multiply(axis({0,0,1},a.z),multiply(axis({0,1,0},a.y),axis({1,0,0},a.x)));}
static Q basis(Vec x,Vec z){
 x=unit(x+z*(-dot(x,z)));Vec y=cross(z,x);double trace=x.x+y.y+z.z;Q out;
 if(trace>0){double s=2*std::sqrt(trace+1);out={(y.z-z.y)/s,(z.x-x.z)/s,(x.y-y.x)/s,s*.25};}
 else if(x.x>y.y&&x.x>z.z){double s=2*std::sqrt(1+x.x-y.y-z.z);out={s*.25,(y.x+x.y)/s,(z.x+x.z)/s,(y.z-z.y)/s};}
 else if(y.y>z.z){double s=2*std::sqrt(1+y.y-x.x-z.z);out={(y.x+x.y)/s,s*.25,(z.y+y.z)/s,(z.x-x.z)/s};}
 else{double s=2*std::sqrt(1+z.z-x.x-y.y);out={(z.x+x.z)/s,(z.y+y.z)/s,s*.25,(x.y-y.x)/s};}
 normalize(out);return out;
}
static Q velocity(Vec v,Q previous,Q offset,double threshold,bool history){
 double speed=std::sqrt(dot(v,v));if(!finite(v)||speed==0||speed<threshold)return offset;
 Vec z=unit(v);if(history){Vec old=rotate(previous,{0,0,1});double d=std::clamp(dot(old,z),-1.,1.);Q arc;
  if(d<-.999999){Vec x=rotate(previous,{1,0,0});Q flip{x.x,x.y,x.z,0};Vec c=cross(old*(-1),z);Q correction{c.x,c.y,c.z,1+dot(old*(-1),z)};normalize(correction);arc=multiply(correction,flip);normalize(arc);}
  else{Vec c=cross(old,z);arc={c.x,c.y,c.z,1+d};normalize(arc);}Q out=multiply(arc,previous);normalize(out);return out;
 }
 Vec x=rotate(offset,{1,0,0});x=x+z*(-dot(x,z));if(dot(x,x)<1e-10){Vec a{std::abs(z.x),std::abs(z.y),std::abs(z.z)};x=a.x<=a.y&&a.x<=a.z?Vec{1,0,0}:a.y<=a.z?Vec{0,1,0}:Vec{0,0,1};}return basis(x,z);
}
static double random(uint32_t& s){uint32_t old=s;s=s*747796405u+2891336453u;uint32_t w=((old>>((old>>28)+4))^old)*277803737u;return double(((w>>22)^w)>>8)/16777216.;}
static Vec sample(F low,F high,uint32_t& seed){double x=random(seed),y=random(seed),z=random(seed);return {low.x+(high.x-low.x)*x,low.y+(high.y-low.y)*y,low.z+(high.z-low.z)*z};}
static bool advance(S& state,double dt,unsigned space){
 if(!std::isfinite(dt)||!finite(state.angular)||space>1)return false;
 double maximum=std::max({std::abs(state.angular.x),std::abs(state.angular.y),std::abs(state.angular.z)});
 if(maximum==0)return normalize(state.rotation);
 double speed=std::sqrt(dot(state.angular,state.angular)),angle=speed*dt;
 if(!std::isfinite(angle)||std::abs(angle)>std::numeric_limits<float>::max())return false;
 Q step=axis(unit(state.angular),angle);state.rotation=space==0?multiply(state.rotation,step):multiply(step,state.rotation);return normalize(state.rotation);
}
static bool publication(const EmitterGpu& c,U expected){return c.mode.w==1&&(expected.x!=0||expected.y!=0)&&c.publication.x==expected.x&&c.publication.y==expected.y&&c.publication.z==expected.z&&c.publication.w==expected.w;}
static unsigned birthToken(const EmitterGpu& c,unsigned simFrame){return ((c.instanceIdentity.x&0x3FFu)<<22u)|((simFrame&0x1FFFFFu)<<1u)|1u;}
static S birth(const EmitterGpu& c,Vec v,uint32_t seed,double pre,U expected){S state;if(!publication(c,expected))return state;state.base=q(c.frameOrientation);if(c.mode.x==2)state.base=velocity(v,q(c.orientationOffset),q(c.orientationOffset),c.velocity.x,false);seed^=0x68E31DA4u;Vec angles=sample(c.randomAnglesMin,c.randomAnglesMax,seed);state.angular=sample(c.angularVelocityMin,c.angularVelocityMax,seed);state.rotation=euler(vec(c.initialAngles)+angles);unsigned ok=normalize(state.base)&&normalize(state.rotation)&&advance(state,pre,c.mode.z);state.valid=ok?birthToken(c,expected.z):0u;if(!state.valid)state={};return state;}
static S simulate(S state,const EmitterGpu& c,Vec v,double dt,bool alive,U expected){unsigned token=state.valid;if(!alive||(token&1u)==0u||!publication(c,expected)||!std::isfinite(dt)||dt<0)return {};if(c.mode.y==0&&dt>0)state.base=c.mode.x==2?velocity(v,state.base,q(c.orientationOffset),c.velocity.x,true):q(c.frameOrientation);unsigned ok=normalize(state.base)&&advance(state,dt,c.mode.z);state.valid=ok?token:0u;return state.valid?state:S{};}
static bool index(const Fixture& f,unsigned& result){result=0;auto c=f.birthConfig;auto slot=f.control.x,count=f.control.z;if(c.mode.w!=1||c.mode.x>2||c.mode.y>1||c.mode.z>1||slot<c.states.z||slot-c.states.z>=c.states.y)return false;unsigned local=slot-c.states.z;if(c.states.x>count||local>=count-c.states.x)return false;result=c.states.x+local;return true;}
static void check(HRESULT hr){if(FAILED(hr))throw std::runtime_error("HRESULT="+std::to_string(unsigned(hr)));}
int main(int argc,char** argv) try {
 if(argc!=3)throw std::runtime_error("usage: mesh_state_probe shader.bin output-prefix");
 std::ifstream file(argv[1],std::ios::binary);std::vector<char> dxbc((std::istreambuf_iterator<char>(file)),{});if(dxbc.empty())throw std::runtime_error("empty DXBC");
 std::vector<Fixture> fs;std::vector<std::string> names;
 Config config;config.valid=true;config.eulerDegrees={19,-31,43};config.initialDegrees={23,37,-29};config.randomDegreesMin={-20,-40,-70};config.randomDegreesMax={80,55,100};config.angularDegreesMin=config.angularDegreesMax={41,-67,113};
 auto make=[&](unsigned source,unsigned update,unsigned space,uint64_t resource=0x123456789abcdef0ull){ 
  Config c=config;c.orientationSource=static_cast<GPUParticlesCross::Source>(source);c.orientationUpdate=static_cast<GPUParticlesCross::UpdateMode>(update);c.rotationSpace=static_cast<RotationSpace>(space);
  auto offset=GPUParticlesCross::Euler(c.eulerDegrees);auto b=source==1?GPUParticlesCross::Multiply(GPUParticlesCross::Euler({33,17,-58}),offset):offset;auto n=source==1?GPUParticlesCross::Multiply(GPUParticlesCross::Euler({-11,71,26}),offset):offset;
  Fixture f{};f.birthConfig=BuildEmitterGpu(c,b,7,12,100,9,resource,27,81);f.nextConfig=BuildEmitterGpu(c,n,7,12,100,9,resource,28,81);
  // Expected identity is immutable independent fixture input. Corruption cases
  // below change only the published config, never rederive expected from it.
  f.expectedBirthPublication={uint32_t(resource),uint32_t(resource>>32),27,81};
  f.expectedNextPublication={uint32_t(resource),uint32_t(resource>>32),28,81};
  f.stale={{.11f,.22f,.33f,.44f},{.55f,.66f,.77f,.88f},{12,13,14},99};f.birthVelocity={2,3,5,0};f.nextVelocity={-4,2,-3,0};f.timing={-.017f,.041f,0,0};f.control={103,0x1234abcd,32,1};return f;
 };
 auto add=[&](std::string name,Fixture f){names.push_back(name);fs.push_back(f);};
 for(unsigned s=0;s<3;s++)for(unsigned u=0;u<2;u++)for(unsigned r=0;r<2;r++)add("source"+std::to_string(s)+"_update"+std::to_string(u)+"_space"+std::to_string(r),make(s,u,r));
 auto f=make(1,0,0);f.timing={0,0,0,0};add("dt_zero_freeze",f);
 f=make(0,0,0);f.birthConfig.randomAnglesMin=f.birthConfig.randomAnglesMax={0,0,0,0};f.timing={-.02f,.02f,0,0};add("subframe_negative_then_dt_cancel",f);
 f=make(2,0,0);f.birthVelocity={0,0,0,0};f.nextVelocity={1e-8f,0,0,0};add("low_speed_offset_fallback",f);
 f=make(2,0,0);f.nextVelocity={-2,-3,-5,0};add("velocity_antipodal",f);
 f=make(2,0,0);f.nextVelocity={-2.0001f,-3,-5,0};add("velocity_near_antipodal",f);
 f=make(2,1,1);f.birthVelocity={0,0,-1,0};f.nextVelocity={0,1,0,0};add("negative_Z_atspawn",f);
 f=make(0,0,0);f.control.w=0;add("death_and_new_birth",f);
 f=make(0,0,0);f.nextConfig.mode.w=0;add("simulation_admission_revoked",f);
 f=make(0,0,0);f.birthConfig.mode.w=0;add("index_admission_rejected",f);
 for(unsigned axis=0;axis<3;axis++){f=make(0,0,0);reinterpret_cast<uint32_t*>(&f.birthConfig.mode)[axis]=axis==0?3:2;add("index_invalid_mode"+std::to_string(axis),f);}
 f=make(0,0,0);f.control.x=99;add("index_below_main_base",f);
 f=make(0,0,0);f.control.x=112;add("index_at_quota_end",f);
 f=make(0,0,0);f.control.z=10;add("index_at_capacity_end",f);
 f=make(0,0,0);f.birthConfig.states.x=UINT32_MAX;add("index_overflow_base",f);
 f=make(0,0,0);f.birthConfig.states={UINT32_MAX-1,5,UINT32_MAX-3,9};f.control.x=UINT32_MAX;f.control.z=UINT32_MAX;add("index_overflow_sum",f);
 // Each publication lane is corrupted separately while independent expected
 // inputs remain unchanged. Birth and simulation are attacked independently.
 const char* lanes[]={"resource_low32","resource_high32","frame","main_token32"};
 for(unsigned lane=0;lane<4;lane++){
  f=make(0,0,0);reinterpret_cast<uint32_t*>(&f.birthConfig.publication)[lane]^=1u;add(std::string("birth_stale_")+lanes[lane],f);
  f=make(0,0,0);reinterpret_cast<uint32_t*>(&f.nextConfig.publication)[lane]^=1u;add(std::string("simulate_stale_")+lanes[lane],f);
 }
 f=make(0,0,0);f.birthConfig.publication={0,0,0,0};add("birth_zero_publication_mismatch",f);
 f=make(0,0,0,0);add("zero_resource_even_when_expected_matches",f);
 f=make(0,0,0,1ull<<32);add("nonzero_resource_high32_only",f);
 f=make(0,0,0,1);add("nonzero_resource_low32_only",f);
 f=make(0,0,0);f.timing.y=-.01f;add("negative_simulation_dt_rejected",f);
 f=make(0,0,0);f.timing.y=std::numeric_limits<float>::infinity();add("infinite_simulation_dt_rejected",f);
 f=make(0,0,0);f.timing.y=std::numeric_limits<float>::quiet_NaN();add("invalid_dt_nan",f);
 f=make(0,0,0);f.timing.x=std::numeric_limits<float>::infinity();add("invalid_pre_time_inf",f);
 f=make(0,0,0);f.birthConfig.frameOrientation={0,0,0,0};add("invalid_frame_zero",f);
 f=make(0,0,0);f.nextConfig.frameOrientation.x=std::numeric_limits<float>::quiet_NaN();add("invalid_live_frame_nan",f);
 f=make(0,0,0);f.birthConfig.angularVelocityMin.x=f.birthConfig.angularVelocityMax.x=std::numeric_limits<float>::infinity();add("invalid_angular_inf",f);
 f=make(2,0,0);f.nextVelocity.x=std::numeric_limits<float>::quiet_NaN();add("velocity_nan_fallback",f);
 f=make(0,0,0);f.birthConfig.frameOrientation={1e30f,2e30f,-3e30f,4e30f};add("large_finite_quaternion_normalized",f);
 for(unsigned seed=0;seed<24;seed++){f=make(seed%3,seed%2,seed%2);f.control.y=seed*7919;f.birthConfig.angularVelocityMin={-2,-3,-4,0};f.birthConfig.angularVelocityMax={3,4,5,0};add("random_ranges_seed"+std::to_string(seed),f);}
 ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;D3D_FEATURE_LEVEL level;check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,&level,&ctx));
 std::cout<<"DEVICE=WARP FEATURE_LEVEL="<<std::hex<<level<<std::dec<<" CASES="<<fs.size()<<" STATE_BYTES="<<sizeof(State)<<" EMITTER_BYTES="<<sizeof(EmitterGpu)<<"\nTOLERANCE=3e-4_abs; quaternion sign invariant; raw layout exact bits\n";
 ComPtr<ID3D11ComputeShader> shader;check(dev->CreateComputeShader(dxbc.data(),dxbc.size(),nullptr,&shader));
 auto buffer=[&](UINT size,UINT bind,UINT misc,UINT stride,const void* data,D3D11_USAGE usage=D3D11_USAGE_DEFAULT,UINT access=0){D3D11_BUFFER_DESC desc{size,usage,bind,access,misc,stride};D3D11_SUBRESOURCE_DATA init{data,0,0};ComPtr<ID3D11Buffer> b;check(dev->CreateBuffer(&desc,data?&init:nullptr,&b));return b;};
 unsigned count=unsigned(fs.size());auto input=buffer(count*sizeof(Fixture),D3D11_BIND_SHADER_RESOURCE,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,sizeof(Fixture),fs.data());auto output=buffer(count*sizeof(Result),D3D11_BIND_UNORDERED_ACCESS,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,sizeof(Result),nullptr);auto staging=buffer(count*sizeof(Result),0,0,0,nullptr,D3D11_USAGE_STAGING,D3D11_CPU_ACCESS_READ);
 ComPtr<ID3D11ShaderResourceView> srv;check(dev->CreateShaderResourceView(input.Get(),nullptr,&srv));ComPtr<ID3D11UnorderedAccessView> uav;check(dev->CreateUnorderedAccessView(output.Get(),nullptr,&uav));auto s=srv.Get();auto u=uav.Get();ctx->CSSetShader(shader.Get(),nullptr,0);ctx->CSSetShaderResources(0,1,&s);ctx->CSSetUnorderedAccessViews(0,1,&u,nullptr);ctx->Dispatch(count,1,1);ctx->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE map{};check(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&map));std::vector<Result> results(count);std::memcpy(results.data(),map.pData,count*sizeof(Result));ctx->Unmap(staging.Get(),0);
 std::ofstream fixture(std::string(argv[2])+"_fixtures.bin",std::ios::binary);fixture.write(reinterpret_cast<const char*>(fs.data()),fs.size()*sizeof(Fixture));
 std::ofstream gpu(std::string(argv[2])+"_raw.bin",std::ios::binary);gpu.write(reinterpret_cast<const char*>(results.data()),results.size()*sizeof(Result));
 std::ofstream raw(std::string(argv[2])+"_raw.csv");raw<<std::setprecision(12)<<"case,name,field,component,gpu,cpu\n";
 std::ofstream table(std::string(argv[2])+"_fixtures.csv");table<<"case,name,word,hex_bits\n";for(size_t i=0;i<fs.size();i++)for(unsigned k=0;k<sizeof(Fixture)/4;k++){uint32_t bits;std::memcpy(&bits,reinterpret_cast<const char*>(&fs[i])+k*4,4);table<<i<<','<<names[i]<<','<<k<<','<<std::hex<<bits<<std::dec<<'\n';}
 unsigned failures=0,checks=0;
 for(size_t i=0;i<fs.size();i++){
  const auto& a=fs[i];const auto& r=results[i];
  auto assertValue=[&](bool good,std::string label){checks++;if(!good&&failures++<30)std::cerr<<"FAIL case="<<i<<" name="<<names[i]<<' '<<label<<'\n';};
  auto value=[&](double actual,double expected,std::string field,unsigned component){raw<<i<<','<<names[i]<<','<<field<<','<<component<<','<<actual<<','<<expected<<'\n';assertValue(std::isfinite(actual)&&std::isfinite(expected)&&std::abs(actual-expected)<=3e-4,field+" component="+std::to_string(component)+" gpu="+std::to_string(actual)+" cpu="+std::to_string(expected));};
  auto quat=[&](Quaternion actual,Q expected,std::string field){Q actualD=q(actual);double sign=actualD.x*expected.x+actualD.y*expected.y+actualD.z*expected.z+actualD.w*expected.w<0?-1:1;value(actual.x,expected.x*sign,field,0);value(actual.y,expected.y*sign,field,1);value(actual.z,expected.z*sign,field,2);value(actual.w,expected.w*sign,field,3);};
  auto state=[&](const State& actual,const S& expected,std::string field){quat(actual.baseOrientation,expected.base,field+".base");quat(actual.rotation,expected.rotation,field+".rotation");value(actual.angularVelocity.x,expected.angular.x,field+".angular",0);value(actual.angularVelocity.y,expected.angular.y,field+".angular",1);value(actual.angularVelocity.z,expected.angular.z,field+".angular",2);assertValue(actual.valid==expected.valid,field+".valid");};
  // Structured echo verifies every field, including the float3/uint tail and all publication lanes.
  for(unsigned k=0;k<sizeof(EmitterGpu)/4;k++){uint32_t x,y;std::memcpy(&x,reinterpret_cast<const char*>(&a.birthConfig)+k*4,4);std::memcpy(&y,reinterpret_cast<const char*>(&r.emitterEcho)+k*4,4);assertValue(x==y,"EmitterGpu raw word "+std::to_string(k));}
  for(unsigned k=0;k<sizeof(State)/4;k++){uint32_t x,y;std::memcpy(&x,reinterpret_cast<const char*>(&a.stale)+k*4,4);std::memcpy(&y,reinterpret_cast<const char*>(&r.stateEcho)+k*4,4);assertValue(x==y,"State raw word "+std::to_string(k));}
  unsigned expectedIndex;bool admitted=index(a,expectedIndex);assertValue(r.indexStatus.x==unsigned(admitted)&&r.indexStatus.y==expectedIndex,"MeshStateIndex");assertValue(r.indexStatus.z==a.control.y,"birth RNG does not advance caller seed");assertValue(r.indexStatus.w==a.birthConfig.publication.w,"publication lane echo");
  U expectedPublicationStatus{unsigned(publication(a.birthConfig,a.expectedBirthPublication)),unsigned(publication(a.nextConfig,a.expectedNextPublication)),a.expectedBirthPublication.x,a.expectedNextPublication.y};
  for(unsigned k=0;k<4;k++){uint32_t actual=reinterpret_cast<const uint32_t*>(&r.publicationStatus)[k],wanted=reinterpret_cast<const uint32_t*>(&expectedPublicationStatus)[k];raw<<i<<','<<names[i]<<",publication,"<<k<<','<<actual<<','<<wanted<<'\n';assertValue(actual==wanted,"MeshPublicationValid/independent expected lane "+std::to_string(k));}
  S b{},after{},reborn{};Q final{};
  if(admitted){b=birth(a.birthConfig,vec(a.birthVelocity),a.control.y,a.timing.x,a.expectedBirthPublication);after=simulate(b,a.nextConfig,vec(a.nextVelocity),a.timing.y,a.control.w!=0,a.expectedNextPublication);reborn=birth(a.birthConfig,vec(a.birthVelocity),a.control.y+1,0,a.expectedBirthPublication);final=a.nextConfig.mode.z==0?multiply(after.base,after.rotation):multiply(after.rotation,after.base);}
  state(r.birth,b,"birth");state(r.simulated,after,"simulated");state(r.reborn,reborn,"reborn");state(r.dead,S{},"dead");quat(r.finalOrientation,final,"final");
  // Check the rotated 3D basis, not only unit-quaternion components.
  for(unsigned axisIndex=0;axisIndex<3;axisIndex++){Vec basisAxis{axisIndex==0?1.:0,axisIndex==1?1.:0,axisIndex==2?1.:0};Vec x=rotate(q(r.finalOrientation),basisAxis),y=rotate(final,basisAxis);value(x.x,y.x,"basis"+std::to_string(axisIndex),0);value(x.y,y.y,"basis"+std::to_string(axisIndex),1);value(x.z,y.z,"basis"+std::to_string(axisIndex),2);}
 }
 std::cout<<"CHECKS="<<checks<<" FAILURES="<<failures<<" RESULT="<<(failures?"FAIL":"PASS")<<"\nPUBLICATION_SCOPE=independent_expected_four_lane_comparison_and_nonzero_resource64; CPU_main_generation64_pairing_not_covered\n";return failures?2:0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
