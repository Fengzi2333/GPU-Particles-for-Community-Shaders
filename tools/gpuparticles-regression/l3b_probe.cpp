#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include <fstream>
#include <iterator>
#include <vector>
#include <cstdio>
#include <cmath>
using Microsoft::WRL::ComPtr;
static void Check(HRESULT h) { if(FAILED(h)) throw h; }
int main(int argc,char** argv) try {
 if(argc<2) return 2;
 const bool sorted = argc > 2;
 ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
 Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 std::ifstream file(argv[1],std::ios::binary); std::vector<char> code((std::istreambuf_iterator<char>(file)),{});
 ComPtr<ID3D11ComputeShader> shader; Check(device->CreateComputeShader(code.data(),code.size(),nullptr,&shader));
 D3D11_BUFFER_DESC d{}; d.ByteWidth=32; d.Usage=D3D11_USAGE_DEFAULT; d.BindFlags=D3D11_BIND_UNORDERED_ACCESS; d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; d.StructureByteStride=16;
 ComPtr<ID3D11Buffer> buffer,staging; Check(device->CreateBuffer(&d,nullptr,&buffer));
 ComPtr<ID3D11UnorderedAccessView> uav; Check(device->CreateUnorderedAccessView(buffer.Get(),nullptr,&uav));
 ComPtr<ID3D11Buffer> inputs[3]; ComPtr<ID3D11ShaderResourceView> views[3];
 if(sorted) {
  uint32_t particles[32]{}; particles[12]=0; particles[28]=1;
  const uint32_t slots[2]={1,0}; const float lighting[8]={2,4,6,0,3,5,7,0};
  const void* values[3]={particles,slots,lighting}; const UINT strides[3]={64,4,16};
  for(int i=0;i<3;++i){D3D11_BUFFER_DESC input{};input.ByteWidth=2*strides[i];input.StructureByteStride=strides[i];input.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;input.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA init{values[i]};Check(device->CreateBuffer(&input,&init,&inputs[i]));Check(device->CreateShaderResourceView(inputs[i].Get(),nullptr,&views[i]));}
  ID3D11ShaderResourceView* bindings[]={views[0].Get(),views[1].Get(),nullptr,views[2].Get()};context->CSSetShaderResources(0,4,bindings);
 }
 auto* out=uav.Get(); context->CSSetUnorderedAccessViews(0,1,&out,nullptr); context->CSSetShader(shader.Get(),nullptr,0); context->Dispatch(1,1,1);
 d.Usage=D3D11_USAGE_STAGING; d.BindFlags=0; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ; d.MiscFlags=0; d.StructureByteStride=0; Check(device->CreateBuffer(&d,nullptr,&staging));
 context->CopyResource(staging.Get(),buffer.Get()); D3D11_MAPPED_SUBRESOURCE m{}; Check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));
 const float materialExpected[8]={.5f,1.05f,1.8f,.6f,.2f,.3f,.4f,.6f};
 const float sortedExpected[8]={3,5,7,1,2,4,6,0};
 const float* expected=sorted?sortedExpected:materialExpected; int failures=0;
 for(int i=0;i<8;++i) {float got=static_cast<float*>(m.pData)[i]; if(!std::isfinite(got)||std::abs(got-expected[i])>1e-5) {printf("FAIL material[%d]: got %.8f expected %.8f\n",i,got,expected[i]); ++failures;} }
 context->Unmap(staging.Get(),0); printf("L3B_%s_CHECKS=8 FAILURES=%d\n",sorted?"SORTED_SLOT":"MATERIAL",failures); return failures?1:0;
} catch(HRESULT h) {printf("HRESULT=%08x\n",unsigned(h));return 2;}
