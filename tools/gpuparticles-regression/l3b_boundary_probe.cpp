#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include "ParticleLightState.h"
#include <vector>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <string>
using Microsoft::WRL::ComPtr;
static void Check(HRESULT hr){if(FAILED(hr))throw hr;}
struct V{float x{},y{},z{},w{};};
struct Shadow{float transform[16]{};V parameters;unsigned metadata[4]{};};
struct Parameters{float matrices[32]{};V camera,depth;unsigned cluster[4]{},counts[4]{},particleLights[4]{};};
struct Buffer{ComPtr<ID3D11Buffer> resource;ComPtr<ID3D11ShaderResourceView> srv;ComPtr<ID3D11UnorderedAccessView> uav;};
int main(int argc,char** argv)try{
 if(argc!=3)return 2;bool capacity=std::string(argv[2])=="capacity";
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
 Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 std::ifstream f(argv[1],std::ios::binary);std::vector<char> code((std::istreambuf_iterator<char>(f)),{});ComPtr<ID3D11ComputeShader> shader;Check(device->CreateComputeShader(code.data(),code.size(),nullptr,&shader));context->CSSetShader(shader.Get(),nullptr,0);
 auto make=[&](unsigned count,unsigned stride,const void* data,bool output){D3D11_BUFFER_DESC d{};d.ByteWidth=count*stride;d.StructureByteStride=stride;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(output?D3D11_BIND_UNORDERED_ACCESS:0);D3D11_SUBRESOURCE_DATA init{data};Buffer b;Check(device->CreateBuffer(&d,data?&init:nullptr,&b.resource));Check(device->CreateShaderResourceView(b.resource.Get(),nullptr,&b.srv));if(output)Check(device->CreateUnorderedAccessView(b.resource.Get(),nullptr,&b.uav));return b;};
 D3D11_BUFFER_DESC cb{};cb.ByteWidth=sizeof(Parameters);cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ComPtr<ID3D11Buffer> constants;Check(device->CreateBuffer(&cb,nullptr,&constants));auto* c=constants.Get();context->CSSetConstantBuffers(0,1,&c);
 unsigned failures=0,checks=0;
 if(capacity){
  constexpr unsigned maximum=4194304;auto input=make(maximum,64,nullptr,true);auto output=make(maximum+64,16,nullptr,true);
  const UINT zero[4]{};context->ClearUnorderedAccessViewUint(input.uav.Get(),zero);
  // Exercise real lighting in the last 65 slots as well as clearing every dead slot.
  // A small partial upload avoids allocating a 256 MiB CPU mirror of the pool.
  std::vector<float> tail(65*16);for(unsigned i=0;i<65;++i){tail[i*16+7]=10;tail[i*16+8]=1;}
  D3D11_BOX tailBox{(maximum-65)*64,0,0,maximum*64,1,1};context->UpdateSubresource(input.resource.Get(),0,&tailBox,tail.data(),0,0);
  float lightData[20]{};lightData[0]=lightData[3]=1;lightData[4]=10;auto light=make(1,80,lightData,false);auto* lightView=light.srv.Get();context->CSSetShaderResources(1,1,&lightView);context->CSSetShaderResources(7,1,&lightView);
  std::vector<float> erd(68,0.f);erd[48]=1.f;erd[49]=1.f;auto renderBuf=make(1,272,erd.data(),false);auto* erdView=renderBuf.srv.Get();context->CSSetShaderResources(10,1,&erdView);
  auto* particles=input.srv.Get();context->CSSetShaderResources(0,1,&particles);auto* out=output.uav.Get();context->CSSetUnorderedAccessViews(0,1,&out,nullptr);
  D3D11_BUFFER_DESC d{};d.ByteWidth=(maximum+64)*16;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer> staging;Check(device->CreateBuffer(&d,nullptr,&staging));
  for(unsigned count:{63u,64u,65535u*64,65535u*64+1,maximum-1,maximum}){
   const UINT sentinel[4]={0x3f800000,0x3f800000,0x3f800000,0x3f800000};context->ClearUnorderedAccessViewUint(out,sentinel);
   Parameters p{};p.particleLights[3]=1;p.counts[2]=count;context->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0);
   const auto shape=ParticleLightState::PointDispatch(count);context->Dispatch(shape.x,shape.y,1);
   context->CopyResource(staging.Get(),output.resource.Get());D3D11_MAPPED_SUBRESOURCE m{};Check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));
   const float* values=static_cast<const float*>(m.pData);unsigned missed=0,overwritten=0;
   for(unsigned i=0;i<maximum+64;++i){++checks;bool correct=true;for(unsigned k=0;k<4;++k){float expected=i<count?((i>=maximum-65&&k==0)?1.f:0.f):1.f;correct&=values[i*4+k]==expected;}if(!correct){if(i<count)++missed;else ++overwritten;}}
   context->Unmap(staging.Get(),0);if(missed||overwritten||shape.x>65535||shape.y>65535){++failures;printf("FAIL capacity=%u dispatch=(%u,%u) missed=%u overwritten=%u\n",count,shape.x,shape.y,missed,overwritten);}else printf("PASS capacity=%u dispatch=(%u,%u) every slot and guard checked\n",count,shape.x,shape.y);
  }
 }else{
  Shadow shadow{};for(int i=0;i<4;++i)shadow.transform[i*5]=1;shadow.parameters={2,10,0,1};shadow.metadata[1]=77;auto s=make(1,sizeof(Shadow),&shadow,false);auto* v=s.srv.Get();context->CSSetShaderResources(4,1,&v);
  V points[2]={{0,4,0,0},{0,-4,-.00001f,0}};auto q=make(2,sizeof(V),points,false);v=q.srv.Get();context->CSSetShaderResources(7,1,&v);
  auto output=make(2,sizeof(V),nullptr,true);auto* out=output.uav.Get();context->CSSetUnorderedAccessViews(0,1,&out,nullptr);
  D3D11_BUFFER_DESC d{};d.ByteWidth=2*sizeof(V);d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer> staging;Check(device->CreateBuffer(&d,nullptr,&staging));
  D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState> sampler;Check(device->CreateSamplerState(&sd,&sampler));auto* sam=sampler.Get();context->CSSetSamplers(0,1,&sam);
  Parameters p{};p.counts[3]=77;context->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0);
  // Independent invariance oracle: EVERY texel in the receiving half has the same
  // depth. Its comparison must be exactly 0 or 1, regardless of the OTHER half.
  // No reproduction of Gather footprint/clamping arithmetic in this oracle.
  for(unsigned height:{4u,16u,2048u,4096u})for(unsigned half:{0u,1u})for(float own:{.1f,.9f})for(float other:{.1f,.9f}){
   const unsigned width=8;std::vector<float> pixels(width*height);for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x)pixels[y*width+x]=((y<height/2)==(half==0))?own:other;
   D3D11_TEXTURE2D_DESC td{};td.Width=width;td.Height=height;td.ArraySize=1;td.MipLevels=1;td.Format=DXGI_FORMAT_R32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA init{pixels.data(),width*4,0};ComPtr<ID3D11Texture2D> map;Check(device->CreateTexture2D(&td,&init,&map));D3D11_SHADER_RESOURCE_VIEW_DESC vd{};vd.Format=td.Format;vd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;vd.Texture2DArray.ArraySize=1;vd.Texture2DArray.MipLevels=1;ComPtr<ID3D11ShaderResourceView> view;Check(device->CreateShaderResourceView(map.Get(),&vd,&view));v=view.Get();context->CSSetShaderResources(6,1,&v);
   context->Dispatch(2,1,1);context->CopyResource(staging.Get(),output.resource.Get());D3D11_MAPPED_SUBRESOURCE m{};Check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));float got=static_cast<V*>(m.pData)[half].x;context->Unmap(staging.Get(),0);++checks;const float expected=own>.4f?1.f:0.f;
   if(!std::isfinite(got)||got!=expected){++failures;printf("FAIL seam height=%u half=%u own=%g other=%g got=%g expected=%g\n",height,half,own,other,got,expected);}
  }
 }
 printf("L3B_%s_CHECKS=%u FAILURES=%u\n",capacity?"CAPACITY":"SEAM_INVARIANCE",checks,failures);return failures?1:0;
}catch(HRESULT hr){printf("HRESULT=%08x\n",unsigned(hr));return 2;}
