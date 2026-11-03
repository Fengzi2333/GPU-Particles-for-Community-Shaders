#include "ParticleLightingFrame.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <fstream>
#include <iterator>
#include <vector>
#include <cmath>
#include <cstdio>
using Microsoft::WRL::ComPtr;
int main(int argc,char** argv) try
{
 if(argc!=2)return 2;
 auto require=[](HRESULT h){if(FAILED(h))throw h;};
 ComPtr<ID3D11Device>device;ComPtr<ID3D11DeviceContext>context;
 require(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 std::ifstream file(argv[1],std::ios::binary);std::vector<char>code((std::istreambuf_iterator<char>(file)),{});
 ComPtr<ID3D11ComputeShader>shader;require(device->CreateComputeShader(code.data(),code.size(),nullptr,&shader));
 D3D11_BUFFER_DESC d{};d.ByteWidth=16;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
 ComPtr<ID3D11Buffer>parameters;require(device->CreateBuffer(&d,nullptr,&parameters));
 d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.StructureByteStride=16;
 ComPtr<ID3D11Buffer>output,staging;require(device->CreateBuffer(&d,nullptr,&output));
 ComPtr<ID3D11UnorderedAccessView>uav;require(device->CreateUnorderedAccessView(output.Get(),nullptr,&uav));
 d.BindFlags=0;d.MiscFlags=0;d.StructureByteStride=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
 require(device->CreateBuffer(&d,nullptr,&staging));
 int checks=0,failed=0;
 for(int test=0;test<4;++test){
  ParticleLighting::Frame frame(17);
  ParticleLighting::SetPixelStates(frame,test!=0,test==2,true,true,test!=1,true);
  // 0: core absent, 1: ordinary shadow absent, 2: full context, 3: IBL absent.
  const float params[4]={frame.EffectiveLit(.75f),.5f,0,0};
  context->UpdateSubresource(parameters.Get(),0,nullptr,params,0,0);
  auto* cb=parameters.Get();context->CSSetConstantBuffers(0,1,&cb);auto* out=uav.Get();context->CSSetUnorderedAccessViews(0,1,&out,nullptr);
  context->CSSetShader(shader.Get(),nullptr,0);context->Dispatch(1,1,1);
  context->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE mapped{};require(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
  const float expectedMissing[4]={.3f,.45f,.6f,.6f};
  const float expectedNormal[4]={.45f,.9f,1.5f,.6f};
  const float* expected=test==0?expectedMissing:expectedNormal;
  for(int i=0;i<4;++i){++checks;const float got=static_cast<const float*>(mapped.pData)[i];if(!std::isfinite(got)||std::abs(got-expected[i])>1e-5f){++failed;std::printf("FAIL material test=%d channel=%d got=%f expected=%f\n",test,i,got,expected[i]);}}
  context->Unmap(staging.Get(),0);
 }
 std::printf("FRAME_MATERIAL_CHECKS=%d FRAME_MATERIAL_FAILED=%d\n",checks,failed);return failed;
}catch(HRESULT h){std::printf("HRESULT=%08x\n",static_cast<unsigned>(h));return 2;}
