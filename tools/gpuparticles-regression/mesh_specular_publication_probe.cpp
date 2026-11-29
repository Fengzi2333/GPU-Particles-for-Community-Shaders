#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include "DynamicCubemapSpecularPublication.h"
namespace winrt {
 template<class T> struct com_ptr {
  Microsoft::WRL::ComPtr<T> value;
  T* get()const{return value.Get();} T** put(){return value.ReleaseAndGetAddressOf();}
  T* operator->()const{return get();} explicit operator bool()const{return get()!=nullptr;}
  void copy_from(T* p){value=p;}
 };
}
#include "epoch.inc"
using uint=unsigned;
constexpr auto MIPLEVELS=9;
static unsigned assertions=0;
static void require(bool p,const char* name){++assertions;if(!p)throw std::runtime_error(name);}
static void check(HRESULT r){if(FAILED(r))throw std::runtime_error("HRESULT="+std::to_string(unsigned(r)));}
struct Texture2D{winrt::com_ptr<ID3D11Resource>resource;winrt::com_ptr<ID3D11ShaderResourceView>srv;D3D11_TEXTURE2D_DESC desc{};};
struct Device {bool removed=false;HRESULT GetDeviceRemovedReason(){return removed?DXGI_ERROR_DEVICE_REMOVED:S_OK;}};
struct Context {
 std::vector<std::string> trace;unsigned updates=0,dispatches=0,throwUpdate=~0u,throwDispatch=~0u,removeAt=~0u;bool throwCopy=false;
 void add(std::string s){trace.push_back(s);}
 template<class T>void ptr(std::string s,T*p){add(s+":"+std::to_string(reinterpret_cast<uintptr_t>(p)));}
 void CopySubresourceRegion(ID3D11Resource*d,uint ds,uint,uint,uint,ID3D11Resource*s,uint ss,const D3D11_BOX*){ptr("CopyFaceDst",d);ptr("CopyFaceSrc",s);add(std::format("subresources:{},{}",ds,ss));}
 void GenerateMips(ID3D11ShaderResourceView*s){ptr("GenerateMips",s);}
 void CSSetShaderResources(uint start,uint n,ID3D11ShaderResourceView*const*p){add(std::format("SRV:{},{}",start,n));for(uint i=0;i<n;i++)ptr("view",p[i]);}
 void CSSetSamplers(uint start,uint n,ID3D11SamplerState*const*p){add(std::format("Sampler:{},{}",start,n));for(uint i=0;i<n;i++)ptr("sampler",p[i]);}
 void CSSetShader(ID3D11ComputeShader*s,ID3D11ClassInstance*const*,uint){ptr("Shader",s);}
 void CSSetConstantBuffers(uint start,uint n,ID3D11Buffer*const*p){add(std::format("CB:{},{}",start,n));for(uint i=0;i<n;i++)ptr("cb",p[i]);}
 void CSSetUnorderedAccessViews(uint start,uint n,ID3D11UnorderedAccessView*const*p,const uint*){add(std::format("UAV:{},{}",start,n));for(uint i=0;i<n;i++)ptr("uav",p[i]);}
 void Dispatch(uint x,uint y,uint z);
 void CopyResource(ID3D11Resource*d,ID3D11Resource*s){ptr("CopyResourceDst",d);ptr("CopyResourceSrc",s);if(throwCopy)throw std::runtime_error("injected copy failure");}
 void reset(){trace.clear();updates=dispatches=0;}
};
struct Profiler {void BeginPass(const std::string&);void EndPass();};
namespace globals {namespace d3d {inline Context*context=nullptr;inline Device*device=nullptr;}inline Profiler*profiler=nullptr;}
void Context::Dispatch(uint x,uint y,uint z){add(std::format("Dispatch:{},{},{}",x,y,z));++dispatches;if(dispatches==removeAt)globals::d3d::device->removed=true;if(dispatches==throwDispatch)throw std::runtime_error("injected dispatch failure");}
void Profiler::BeginPass(const std::string&s){globals::d3d::context->add("Begin:"+s);}void Profiler::EndPass(){globals::d3d::context->add("End");}
namespace logger {template<class...T>void error(const char*,T...){}}
struct ConstantBuffer {
 ID3D11Buffer* CB(){return reinterpret_cast<ID3D11Buffer*>(123);}
 template<class T>void Update(const T&t){auto*c=globals::d3d::context;c->add("Update:"+std::to_string(sizeof(T)));auto*p=reinterpret_cast<const unsigned char*>(&t);for(unsigned i=0;i<sizeof(T);++i)c->add(std::to_string(p[i]));if(++c->updates==c->throwUpdate)throw std::runtime_error("injected CBUpdate failure");}
};
struct CubeResources {
 struct SpecularMapFilterSettingsCB{float roughness;float pad[3];};
 struct BC6HEncodeCB{uint TextureSizeInBlocksX,TextureSizeInBlocksY,MipLevel,pad;};
 DynamicCubemapSourceEpoch environmentSourceEpoch;
 bool loaded=true,activeReflections=false,resetCapture[2]{false,false};
 Texture2D *envTexture{},*envReflectionsTexture{},*envInferredTexture{},*envTextureBC6H{},*envReflectionsTextureBC6H{},*bc6hScratchTexture{};
 ID3D11ShaderResourceView *envTextureArraySRV{},*envReflectionsTextureArraySRV{};
 ID3D11UnorderedAccessView*uavArray[8]{},*uavReflectionsArray[8]{},*bc6hScratchUAVs[9]{};
 ConstantBuffer *spmapCB{},*bc6hEncodeCB{};uint32_t bc6hMipLevels=7;
 ID3D11SamplerState*computeSampler=reinterpret_cast<ID3D11SamplerState*>(456);
 ID3D11ComputeShader *updateCubemapCS=reinterpret_cast<ID3D11ComputeShader*>(1),*inferCubemapCS=reinterpret_cast<ID3D11ComputeShader*>(2),*filterShader=reinterpret_cast<ID3D11ComputeShader*>(3),*encodeShader=reinterpret_cast<ID3D11ComputeShader*>(4);
 ID3D11ComputeShader*GetComputeShaderSpecularIrradiance(){globals::d3d::context->add("GetFilterShader");return filterShader;}
 ID3D11ComputeShader*GetComputeShaderBC6HEncode(){globals::d3d::context->add("GetEncodeShader");return encodeShader;}
};
struct ObservedCube:CubeResources {
 struct SpecularInputs{std::array<winrt::com_ptr<ID3D11ShaderResourceView>,2>views;unsigned generation=0;bool complete=false;};
 DynamicCubemapSpecular::Identity SpecularIdentity(bool)const noexcept;bool ObserveSpecularDevice()noexcept;SpecularInputs GetParticleSpecularResources();
 void Irradiance(bool,uint32_t,uint32_t,bool);void CompressToBC6H(bool);
};
struct LegacyCube:CubeResources {void Irradiance(bool,uint32_t,uint32_t,bool);void CompressToBC6H(bool);};
#include "observed.inc"
#include "legacy.inc"
struct Fixture {
 Microsoft::WRL::ComPtr<ID3D11Device>device;Microsoft::WRL::ComPtr<ID3D11DeviceContext>context;
 std::vector<std::unique_ptr<Texture2D>>textures;std::vector<winrt::com_ptr<ID3D11UnorderedAccessView>>uavs;std::vector<winrt::com_ptr<ID3D11ShaderResourceView>>srvs;
 Device status;Context calls;Profiler profiler;ConstantBuffer filter,encoder;ObservedCube observed;LegacyCube legacy;
 Fixture(){D3D_FEATURE_LEVEL level;check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context));globals::d3d::context=&calls;globals::d3d::device=&status;globals::profiler=&profiler;
  CubeResources r;r.envTexture=texture(256,9,DXGI_FORMAT_R16G16B16A16_FLOAT,true);r.envReflectionsTexture=texture(256,9,DXGI_FORMAT_R16G16B16A16_FLOAT,true);r.envInferredTexture=texture(256,9,DXGI_FORMAT_R16G16B16A16_FLOAT,true);r.envTextureBC6H=texture(256,7,DXGI_FORMAT_BC6H_UF16,true);r.envReflectionsTextureBC6H=texture(256,7,DXGI_FORMAT_BC6H_UF16,true);r.bc6hScratchTexture=texture(64,7,DXGI_FORMAT_R32G32B32A32_UINT,false);
  r.envTextureArraySRV=arrayView(r.envTexture);r.envReflectionsTextureArraySRV=arrayView(r.envReflectionsTexture);
  for(uint i=1;i<9;i++){r.uavArray[i-1]=uav(r.envTexture,i);r.uavReflectionsArray[i-1]=uav(r.envReflectionsTexture,i);}for(uint i=0;i<7;i++)r.bc6hScratchUAVs[i]=uav(r.bc6hScratchTexture,i);
  r.spmapCB=&filter;r.bc6hEncodeCB=&encoder;static_cast<CubeResources&>(observed)=r;static_cast<CubeResources&>(legacy)=r;
 }
 Texture2D*texture(uint width,uint mips,DXGI_FORMAT format,bool cube){auto t=std::make_unique<Texture2D>();auto&d=t->desc;d.Width=d.Height=width;d.MipLevels=mips;d.ArraySize=6;d.Format=format;d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(format==DXGI_FORMAT_BC6H_UF16?0:D3D11_BIND_UNORDERED_ACCESS);d.MiscFlags=cube?D3D11_RESOURCE_MISC_TEXTURECUBE:0;Microsoft::WRL::ComPtr<ID3D11Texture2D>resource;check(device->CreateTexture2D(&d,nullptr,&resource));t->resource.copy_from(resource.Get());if(cube){D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.Format=format;s.ViewDimension=D3D11_SRV_DIMENSION_TEXTURECUBE;s.TextureCube.MipLevels=mips;check(device->CreateShaderResourceView(resource.Get(),&s,t->srv.put()));}auto*p=t.get();textures.push_back(std::move(t));return p;}
 ID3D11UnorderedAccessView*uav(Texture2D*t,uint level){D3D11_UNORDERED_ACCESS_VIEW_DESC d{};d.Format=t->desc.Format;d.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2DARRAY;d.Texture2DArray.MipSlice=level;d.Texture2DArray.ArraySize=6;winrt::com_ptr<ID3D11UnorderedAccessView>v;check(device->CreateUnorderedAccessView(t->resource.get(),&d,v.put()));auto*p=v.get();uavs.push_back(std::move(v));return p;}
 ID3D11ShaderResourceView*arrayView(Texture2D*t){D3D11_SHADER_RESOURCE_VIEW_DESC d{};d.Format=t->desc.Format;d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;d.Texture2DArray.MipLevels=t->desc.MipLevels;d.Texture2DArray.ArraySize=6;winrt::com_ptr<ID3D11ShaderResourceView>v;check(device->CreateShaderResourceView(t->resource.get(),&d,v.put()));auto*p=v.get();srvs.push_back(std::move(v));return p;}
 void prepare(bool reflection){auto&p=observed.environmentSourceEpoch.specular;auto gen=observed.environmentSourceEpoch.generation;p.BeginCapture(reflection,gen);p.CaptureSubmitted(reflection,gen,true);p.InferenceSubmitted(reflection,gen,true);}
 void stage(bool reflection,uint start,uint end,bool setup){calls.reset();observed.Irradiance(reflection,start,end,setup);auto trace=calls.trace;calls.reset();legacy.Irradiance(reflection,start,end,setup);if(trace!=calls.trace){for(unsigned i=0;i<std::min(trace.size(),calls.trace.size());++i)if(trace[i]!=calls.trace[i]){std::cerr<<"trace mismatch "<<i<<" actual="<<trace[i]<<" baseline="<<calls.trace[i]<<'\n';break;}}require(trace==calls.trace,"Actual Irradiance call order/arguments changed");}
 void compress(bool reflection){calls.reset();observed.CompressToBC6H(reflection);auto trace=calls.trace;calls.reset();legacy.CompressToBC6H(reflection);require(trace==calls.trace,"Actual Compress call order/arguments changed");}
 bool ready(){return observed.GetParticleSpecularResources().complete;}
 void full(bool reflection){prepare(reflection);stage(reflection,1,2,true);stage(reflection,2,8,false);stage(reflection,8,9,false);compress(reflection);}
};
int main()try{
 {
  Fixture f;require(!f.ready(),"Allocation was mistaken for completion");f.prepare(false);f.stage(false,1,2,true);require(!f.ready(),"Mip A published");f.stage(false,2,8,false);require(!f.ready(),"Mip BA published");f.stage(false,8,9,false);require(!f.ready(),"Filtering alone published");f.compress(false);require(f.ready(),"Full base submission missing");auto published=f.observed.GetParticleSpecularResources();require(published.views[0].get()==f.observed.envTextureBC6H->srv.get()&&published.views[1].get()==published.views[0].get(),"Base-only binding wrong");
  f.observed.activeReflections=true;require(!f.ready(),"Missing reflection completion accepted");f.full(true);require(f.ready(),"Full reflection+base pair rejected");published=f.observed.GetParticleSpecularResources();require(published.views[0].get()==f.observed.envReflectionsTextureBC6H->srv.get()&&published.views[1].get()==f.observed.envTextureBC6H->srv.get(),"Reflection pair identities wrong");
  f.prepare(false);require(f.ready(),"New capture caused BC6H flicker");f.stage(false,1,2,true);require(f.ready(),"a_doSetup revoked unchanged BC6H");f.stage(false,2,8,false);require(f.ready(),"Partial filtered update revoked BC6H");f.stage(false,8,9,false);f.compress(false);require(f.ready(),"Refresh completion missing");
  f.observed.environmentSourceEpoch.Invalidate();require(!f.ready(),"Cache/timejump/loading/rebuild invalidation retained pair");f.prepare(false);f.stage(false,1,2,true);f.observed.environmentSourceEpoch.Invalidate();f.stage(false,2,8,false);f.stage(false,8,9,false);f.compress(false);require(!f.ready(),"Mid-cycle reset published old mips");
 }
 {
  Fixture f;f.prepare(false);f.stage(false,1,2,true);f.stage(false,2,8,false);f.compress(false);require(!f.ready(),"Missing filtered BB mip accepted");
 }
 {
  Fixture f;f.prepare(false);f.observed.filterShader=f.legacy.filterShader=nullptr;f.stage(false,1,2,true);f.stage(false,2,8,false);f.stage(false,8,9,false);f.compress(false);require(!f.ready(),"Missing filter shader accepted");
 }
 {
  Fixture f;f.full(false);f.prepare(false);f.stage(false,1,9,true);f.observed.encodeShader=f.legacy.encodeShader=nullptr;f.compress(false);require(f.ready(),"Missing encoder revoked untouched old target");f.observed.environmentSourceEpoch.Invalidate();f.compress(false);require(!f.ready(),"Missing encoder published allocation");
 }
 {
  Fixture f;f.prepare(false);f.stage(false,1,9,true);f.observed.bc6hScratchUAVs[2]=f.legacy.bc6hScratchUAVs[2]=nullptr;f.compress(false);require(!f.ready(),"Missing encode UAV/mip accepted");
 }
 {
  Fixture f;f.prepare(false);f.observed.uavArray[6]=f.legacy.uavArray[6]=nullptr;f.stage(false,1,9,true);f.compress(false);require(!f.ready(),"Missing filter UAV accepted");
 }
 {
  Fixture f;f.full(false);f.observed.envTextureBC6H=f.observed.envReflectionsTextureBC6H;require(!f.ready(),"New target identity accepted old publication");
 }
 {
  Fixture f;f.full(false);f.observed.loaded=false;require(!f.ready(),"Disabled feature published");f.observed.loaded=true;require(!f.ready(),"Reenabled feature resurrected old completion");
 }
 {
  Fixture f;f.prepare(false);f.calls.reset();f.calls.throwUpdate=2;bool threw=false;try{f.observed.Irradiance(false,1,9,true);}catch(...){threw=true;}require(threw,"CBUpdate injection missing");f.calls.throwUpdate=~0u;f.compress(false);require(!f.ready(),"Failed CBUpdate published");
 }
 {
  Fixture f;f.prepare(false);f.stage(false,1,9,true);f.calls.reset();f.calls.throwUpdate=3;bool threw=false;try{f.observed.CompressToBC6H(false);}catch(...){threw=true;}require(threw,"Encode CBUpdate injection missing");f.calls.throwUpdate=~0u;require(!f.ready(),"Partial encoder published");
 }
 {
  Fixture f;f.prepare(false);f.calls.reset();f.calls.throwDispatch=2;bool threw=false;try{f.observed.Irradiance(false,1,9,true);}catch(...){threw=true;}require(threw,"Dispatch injection missing");f.calls.throwDispatch=~0u;f.compress(false);require(!f.ready(),"Failed middle dispatch published");
 }
 {
  Fixture f;f.full(false);f.prepare(false);f.stage(false,1,9,true);f.calls.throwCopy=true;bool threw=false;try{f.observed.CompressToBC6H(false);}catch(...){threw=true;}require(threw,"Copy injection missing");require(!f.ready(),"Failed target overwrite retained previous completion");
 }
 {
  Fixture f;f.full(false);f.status.removed=true;require(!f.ready(),"Device lost retained old publication");f.status.removed=false;require(!f.ready(),"Device recovery resurrected revoked publication");
 }
 {
  Fixture f;f.prepare(false);f.calls.reset();f.calls.removeAt=3;f.observed.Irradiance(false,1,9,true);f.calls.removeAt=~0u;f.status.removed=false;f.compress(false);require(!f.ready(),"Device lost during filter published");
 }
 {
  Fixture f;f.full(false);auto reflection=f.observed.envReflectionsTextureBC6H;f.observed.envReflectionsTextureBC6H=nullptr;require(f.ready(),"Inactive reflections incorrectly require reflection resources");f.observed.activeReflections=true;require(!f.ready(),"Active reflections ignored missing reflection resource");f.observed.envReflectionsTextureBC6H=reflection;
 }
 {
  Fixture f;f.prepare(false);f.stage(false,1,9,true);f.observed.bc6hMipLevels=f.legacy.bc6hMipLevels=6;f.compress(false);require(!f.ready(),"Truncated encoded mip count accepted");
 }
 {
  Fixture f;f.prepare(false);f.observed.uavArray[2]=f.legacy.uavArray[2]=f.observed.uavArray[1];f.stage(false,1,9,true);f.compress(false);require(!f.ready(),"Wrong filter UAV mip identity accepted");
 }
 {
  Fixture f;f.prepare(false);f.stage(false,1,9,true);f.observed.bc6hScratchUAVs[2]=f.legacy.bc6hScratchUAVs[2]=f.observed.bc6hScratchUAVs[1];f.compress(false);require(!f.ready(),"Wrong encode UAV mip identity accepted");
 }
 {
  Fixture f;f.full(false);f.prepare(false);f.observed.filterShader=f.legacy.filterShader=nullptr;f.stage(false,1,9,true);require(f.ready(),"Untouched completed target revoked after filter failure");f.compress(false);require(!f.ready(),"Invalid new copy preserved stale target completion");
 }
 {
  Fixture f;auto&p=f.observed.environmentSourceEpoch.specular;p.BeginCapture(false,0);p.CaptureSubmitted(false,0,false);p.InferenceSubmitted(false,0,true);f.stage(false,1,9,true);f.compress(false);require(!f.ready(),"Missing capture accepted");
 }
 {
  Fixture f;auto&p=f.observed.environmentSourceEpoch.specular;p.BeginCapture(false,0);p.CaptureSubmitted(false,0,true);p.InferenceSubmitted(false,0,false);f.stage(false,1,9,true);f.compress(false);require(!f.ready(),"Missing inference accepted");
 }
 {
  Fixture f;f.full(false);f.full(true);f.observed.activeReflections=true;f.observed.environmentSourceEpoch.generation++;require(!f.ready(),"Generation changed without reset resurrected pair");
 }
 std::cout<<"SPECULAR_PUBLICATION=PASS assertions="<<assertions<<" actual production Irradiance/Compress/resource API extracted; WARP resource descriptors; dispatch/copy calls recorded, NOT GPU cubemap execution\n";return 0;
}catch(const std::exception&e){std::cerr<<"SPECULAR_PUBLICATION=FAIL assertions="<<assertions<<" "<<e.what()<<'\n';return 2;}
