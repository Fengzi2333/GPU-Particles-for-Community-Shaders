// Offline WARP numerical test. Independent CPU arithmetic is test-only, not a renderer.
#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
struct V { float x, y, z, w = 0; };
struct Fixture { V N,Vdir,L0,L1,baseMetal,parameters,F0,light0,light1,envD,envS,emission; };
struct Result { V value[10]; };
static_assert(sizeof(Fixture)==192 && sizeof(Result)==160);
static void check(HRESULT hr) { if(FAILED(hr)) throw std::runtime_error("HRESULT="+std::to_string(static_cast<unsigned>(hr))); }
struct D { double x,y,z; };
static D d(V v) { return {v.x,v.y,v.z}; }
static D operator+(D a,D b) {return {a.x+b.x,a.y+b.y,a.z+b.z};}
static D operator*(D a,D b) {return {a.x*b.x,a.y*b.y,a.z*b.z};}
static D operator*(D a,double b) {return {a.x*b,a.y*b,a.z*b};}
static D operator-(double a,D b) {return {a-b.x,a-b.y,a-b.z};}
static double dot(D a,D b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
static D unit(D a) {return a*(1/std::sqrt(dot(a,a)));}
static double sat(double a) {return std::clamp(a,0.,1.);}
static V v(D a,double w=0) {return {float(a.x),float(a.y),float(a.z),float(w)};}
static D clamp(D a) {return {sat(a.x),sat(a.y),sat(a.z)};}
static D max(D a,double b) {return {std::max(a.x,b),std::max(a.y,b),std::max(a.z,b)};}
static D ao(D b,double a) {return max(((b*2.0404 + D{-0.3324,-0.3324,-0.3324})*a + b*(-4.7951)+D{0.6417,0.6417,0.6417})*a*a + (b*2.7552+D{0.6903,0.6903,0.6903})*a,a);}
static Result oracle(const Fixture& f,bool ll)
{
 Result o{}; const D base=clamp(d(f.baseMetal)), N=d(f.N), Vdir=d(f.Vdir);
 const double metal=sat(f.baseMetal.w), rough=std::clamp(double(f.parameters.x),double(0.04f),1.), a=rough*rough, a2=a*a, AO=sat(f.parameters.y);
 D diffuse=base*(1-metal), F0=clamp(d(f.F0))*(1-metal)+base*metal;
 const D lights[]={d(f.light0),d(f.light1)}, dirs[]={d(f.L0),d(f.L1)};
 const double visibility[]={sat(f.parameters.z),sat(f.parameters.w)};
 for(int j=0;j<2;j++) {
  D L=dirs[j]; double nl=dot(N,L);
  if(nl<=0 || dot(N,N)<1e-20 || dot(Vdir,Vdir)<1e-20 || dot(L,L)<1e-20 || dot(Vdir+L,Vdir+L)<1e-20) continue;
  D H=unit(Vdir+L); nl=std::clamp(nl,1e-5,1.); double nv=sat(std::abs(dot(N,Vdir))+1e-5), nh=sat(dot(N,H)), vh=sat(dot(Vdir,H));
  double denominator=nh*nh*(a2-1)+1, distribution=a2/(3.141592653589793*denominator*denominator);
  double smith=.5/std::max(nl*(nv*(1+a)+a)+nv*(nl*(1+a)+a),1e-6);
  double fc=std::pow(1-vh,5); D fresnel=D{fc,fc,fc}+F0*(1-fc);
  D energy=lights[j]*((ll?1.:3.141592653589793)*visibility[j]*nl);
  o.value[2*j]=v(energy*(1-fresnel)*diffuse*(1/3.141592653589793));
  o.value[2*j+1]=v(energy*fresnel*(distribution*smith));
 }
 double nv=sat(dot(N,Vdir));
 double rx=1-rough, ry=.0425-.0275*rough, rz=1.04-.572*rough, rw=.022*rough-.04;
 double a004=std::min(rx*rx,std::exp2(-9.28*nv))*rx+ry;
 D spec=F0*(rz-1.04*a004)+D{rw+1.04*a004,rw+1.04*a004,rw+1.04*a004};
 if(dot(N,N)>=1e-20 && dot(Vdir,Vdir)>=1e-20) {
  o.value[4]=v(diffuse*(1-spec)*ao(base,AO)*d(f.envD));
  o.value[5]=v(spec*sat(std::pow(std::abs(nv+AO),a)-1+AO)*d(f.envS));
 }
 o.value[6]=v(d(f.baseMetal)+d(f.emission)); o.value[7]=v(d(f.light0)*(ll?1.:3.141592653589793));
 o.value[8]=v(F0,rough); o.value[9]=v(diffuse,AO); return o;
}
int main(int argc,char**argv) try {
 if(argc!=3) throw std::runtime_error("usage: mesh_pbr_probe shader.bin output-prefix");
 std::ifstream bin(argv[1],std::ios::binary); std::vector<char> bytes((std::istreambuf_iterator<char>(bin)),{}); if(bytes.empty()) throw std::runtime_error("empty DXBC");
 std::vector<Fixture> fs; std::vector<std::string> names;
 Fixture base{{0,0,1},{0,0,1},{.6f,0,.8f},{-.8f,0,.6f},{.7f,.3f,.12f,0},{.5f,1,1,1},{.04f,.04f,.04f},{1.3f,.8f,.4f},{.2f,.9f,1.1f},{.3f,.4f,.6f},{.7f,.8f,.9f},{.12f,.03f,.08f}};
 auto add=[&](std::string n,Fixture f){names.push_back(n);fs.push_back(f);};
 add("default",base);
 auto f=base; f.parameters.z=.5f; add("sun_T_half",f);
 f=base; f.parameters.y=0; add("AO_zero",f);
 f=base; f.parameters.y=.35f; add("AO_partial",f);
 f=base; f.parameters.z=0; add("sun_off",f);
 f=base; f.parameters.w=0; add("local_off",f);
 f=base; f.parameters.z=f.parameters.w=0; add("all_direct_off",f);
 f=base; f.Vdir={.96f,0,.28f}; add("camera_same_fresnel",f);
 f=base; f.Vdir={-.5f,.4f,.768114575f}; add("camera_general",f);
 f=base; f.F0={.02f,.1f,.22f}; add("colored_dielectric_F0",f);
 f=base; f.L0={0,0,-1}; f.L1={0,-.6f,-.8f}; add("back_lights",f);
 f=base; f.N={0,0,0}; add("zero_normal",f);
 f=base; f.Vdir={0,0,0}; add("zero_view",f);
 f=base; f.L0={0,0,0}; add("zero_light",f);
 f=base; f.Vdir={0,0,-1}; f.L0={0,0,1}; add("opposed_halfvector",f);
 f=base; f.N={0,1,0}; f.Vdir={0,1,0}; f.L0={0,.8f,.6f}; f.L1={.6f,.8f,0}; add("rotated_normal",f);
 for(float metal:{0.f,.5f,1.f}) for(float rough:{0.f,.04f,.5f,1.f,2.f}) {
  f=base; f.baseMetal.w=metal; f.parameters.x=rough; add("metal_"+std::to_string(metal)+"_rough_"+std::to_string(rough),f);
 }
 f=base; f.L0={0,0,1}; f.parameters.x=.04f; add("min_rough_peak",f);
 f=base; f.L0={1,0,0}; add("grazing_zero",f);
 f=base; f.baseMetal={1.2f,-.2f,.4f,2}; f.F0={-1,2,.2f}; f.parameters={-1,-1,2,-1}; add("finite_clamp_boundaries",f);
 f=base; f.L0={.9999995f,0,.001f}; f.Vdir={-.9999995f,0,.001f}; add("grazing_both",f);
 f=base; f.envD=f.envS={0,0,0}; add("missing_environment",f);
 ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; D3D_FEATURE_LEVEL level;
 check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,&level,&ctx));
 std::cout<<"DEVICE=WARP FEATURE_LEVEL="<<std::hex<<level<<std::dec<<" CASES="<<fs.size()<<" LL=0,1\nTOLERANCE=abs2e-5+rel5e-4; rough_min spec rel1e-2 (float GGX cancellation)\n";
 ComPtr<ID3D11ComputeShader> shader; check(dev->CreateComputeShader(bytes.data(),bytes.size(),nullptr,&shader));
 ComPtr<ID3D11ShaderReflection> reflect; check(D3DReflect(bytes.data(),bytes.size(),IID_PPV_ARGS(&reflect)));
 D3D11_SHADER_DESC shaderDesc{}; check(reflect->GetDesc(&shaderDesc));
 D3D11_SHADER_BUFFER_DESC cbDesc{}; unsigned llOffset=~0u;
 for(unsigned i=0;i<shaderDesc.ConstantBuffers;i++) {
  auto cb=reflect->GetConstantBufferByIndex(i); D3D11_SHADER_BUFFER_DESC desc{};check(cb->GetDesc(&desc));
  std::cout<<"REFLECT_BUFFER="<<desc.Name<<"\n";
  for(unsigned j=0;j<desc.Variables;j++) {
   auto variable=cb->GetVariableByIndex(j); D3D11_SHADER_VARIABLE_DESC var{};check(variable->GetDesc(&var));
   if(std::string(var.Name).find("linearLightingSettings")==std::string::npos) continue;
   auto type=variable->GetType(); auto member=type->GetMemberTypeByName("enableLinearLighting"); D3D11_SHADER_TYPE_DESC memberDesc{};check(member->GetDesc(&memberDesc));
   D3D11_SHADER_INPUT_BIND_DESC binding{};check(reflect->GetResourceBindingDescByName(desc.Name,&binding));
   if(binding.BindPoint!=6) throw std::runtime_error("FeatureData did not bind b6");
   cbDesc=desc;llOffset=var.StartOffset+memberDesc.Offset;
  }
 }
 if(llOffset==~0u) throw std::runtime_error("Runtime linearLightingSettings not reflected");
 std::cout<<"FEATUREDATA_BYTES="<<cbDesc.Size<<" LL_OFFSET="<<llOffset<<"\n";
 auto buffer=[&](UINT size,UINT bind,UINT misc,UINT stride,const void* data,D3D11_USAGE usage=D3D11_USAGE_DEFAULT,UINT access=0){
  D3D11_BUFFER_DESC desc{size,usage,bind,access,misc,stride}; D3D11_SUBRESOURCE_DATA init{data,0,0}; ComPtr<ID3D11Buffer> b; check(dev->CreateBuffer(&desc,data?&init:nullptr,&b)); return b; };
 UINT count=UINT(fs.size());
 auto input=buffer(UINT(sizeof(Fixture)*count),D3D11_BIND_SHADER_RESOURCE,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,sizeof(Fixture),fs.data());
 auto output=buffer(UINT(sizeof(Result)*count),D3D11_BIND_UNORDERED_ACCESS,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,sizeof(Result),nullptr);
 auto staging=buffer(UINT(sizeof(Result)*count),0,0,0,nullptr,D3D11_USAGE_STAGING,D3D11_CPU_ACCESS_READ);
 ComPtr<ID3D11ShaderResourceView> srv; check(dev->CreateShaderResourceView(input.Get(),nullptr,&srv));
 ComPtr<ID3D11UnorderedAccessView> uav; check(dev->CreateUnorderedAccessView(output.Get(),nullptr,&uav));
 auto constants=buffer(cbDesc.Size,D3D11_BIND_CONSTANT_BUFFER,0,0,nullptr);
 ctx->CSSetShader(shader.Get(),nullptr,0); auto s=srv.Get();ctx->CSSetShaderResources(0,1,&s);auto u=uav.Get();ctx->CSSetUnorderedAccessViews(0,1,&u,nullptr);auto c=constants.Get();ctx->CSSetConstantBuffers(6,1,&c);
 std::ofstream fixture(std::string(argv[2])+"_fixtures.csv"); fixture<<std::setprecision(9)<<"case,name,component,value\n";
 for(size_t i=0;i<fs.size();i++) for(size_t k=0;k<sizeof(Fixture)/4;k++) fixture<<i<<','<<names[i]<<','<<k<<','<<reinterpret_cast<const float*>(&fs[i])[k]<<'\n';
 std::ofstream raw(std::string(argv[2])+"_raw.csv"); raw<<std::setprecision(9)<<"LL,case,name,lobe,component,gpu,cpu\n";
 int failures=0, checks=0;
 for(unsigned ll=0;ll<2;ll++) {
  std::vector<char> cbData(cbDesc.Size); std::memcpy(cbData.data()+llOffset,&ll,4);ctx->UpdateSubresource(constants.Get(),0,nullptr,cbData.data(),0,0);
  ctx->Dispatch(count,1,1);ctx->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE mapped{};check(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
  std::vector<Result> got(count);std::memcpy(got.data(),mapped.pData,sizeof(Result)*count);ctx->Unmap(staging.Get(),0);
  auto assertNear=[&](double a,double b,double rel,const std::string& label){checks++;if(!std::isfinite(a)||!std::isfinite(b)||std::abs(a-b)>2e-5+rel*std::abs(b)){if(failures++<25)std::cerr<<"FAIL LL="<<ll<<' '<<label<<" gpu="<<a<<" expected="<<b<<'\n';}};
  for(size_t i=0;i<fs.size();i++) {
   Result expected=oracle(fs[i],ll!=0);
   for(int j=0;j<10;j++) for(int k=0;k<4;k++) {
    float actual=reinterpret_cast<float*>(&got[i].value[j])[k], wanted=reinterpret_cast<float*>(&expected.value[j])[k];
    raw<<ll<<','<<i<<','<<names[i]<<','<<j<<','<<k<<','<<actual<<','<<wanted<<'\n';
    double rel=(fs[i].parameters.x<=.04f && (j==1||j==3))?.01:.0005;
    assertNear(actual,wanted,rel,names[i]+" lobe="+std::to_string(j)+" c="+std::to_string(k));
   }
  }
  // Metamorphic assertions supplement the independent reference, without changing
  // expectations for mutants. Sun T must not affect local/indirect/emission/unlit.
  for(int j=0;j<10;j++) for(int k=0;k<3;k++) {
   auto get=[&](int i){return reinterpret_cast<float*>(&got[i].value[j])[k];};
   assertNear(get(1),get(0)*(j<2?.5:1),.0005,"sun_T_once lobe="+std::to_string(j));
   if(j<4||j==6) assertNear(get(2),get(0),.0005,"AO_direct_unlit_independent");
  }
  for(int k=0;k<3;k++) assertNear(reinterpret_cast<float*>(&got[7].value[0])[k],reinterpret_cast<float*>(&got[0].value[0])[k],.0005,"camera_same_Fresnel_diffuse");
  if(std::abs(got[7].value[1].x-got[0].value[1].x)<1e-5) {failures++;std::cerr<<"FAIL camera spec did not change\n";}
  std::cout<<"LL="<<ll<<" numerical_dispatch_complete\n";
 }
 std::cout<<"CHECKS="<<checks<<" FAILURES="<<failures<<" RESULT="<<(failures?"FAIL":"PASS")<<'\n';return failures?2:0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
