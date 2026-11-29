#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <vector>
#include <wrl/client.h>
#include <iostream>
#include <stdexcept>
#include "GPUParticlesRibbonBindings.h"
using Microsoft::WRL::ComPtr;
static void HR(HRESULT value){if(FAILED(value))throw std::runtime_error("D3D failure");}
static void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
int main() try {
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
 HRESULT created=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);
 if(FAILED(created))created=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);HR(created);
 ComPtr<ID3D11InfoQueue> queue;const bool debug=SUCCEEDED(device.As(&queue));std::cout<<"DEBUG_LAYER="<<(debug?"ON":"OFF")<<'\n';
 D3D11_BUFFER_DESC desc{};desc.ByteWidth=64;desc.StructureByteStride=16;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
 ComPtr<ID3D11Buffer> a,b,c;HR(device->CreateBuffer(&desc,nullptr,&a));HR(device->CreateBuffer(&desc,nullptr,&b));HR(device->CreateBuffer(&desc,nullptr,&c));
 ComPtr<ID3D11ShaderResourceView> read;ComPtr<ID3D11UnorderedAccessView> writeA,writeB,writeC;
 HR(device->CreateShaderResourceView(a.Get(),nullptr,&read));HR(device->CreateUnorderedAccessView(a.Get(),nullptr,&writeA));HR(device->CreateUnorderedAccessView(b.Get(),nullptr,&writeB));HR(device->CreateUnorderedAccessView(c.Get(),nullptr,&writeC));auto* rawC=writeC.Get();context->OMSetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,7,1,&rawC,nullptr);
 auto* rawRead=read.Get();auto* rawWriteB=writeB.Get();context->VSSetShaderResources(17,1,&rawRead);context->PSSetShaderResources(43,1,&rawRead);context->CSSetShaderResources(2,1,&rawRead);context->CSSetUnorderedAccessViews(5,1,&rawWriteB,nullptr);
 try {
  GPUParticlesRibbon::ProducerBindings guard(context.Get(),{a.Get(),c.Get(),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr});
  ComPtr<ID3D11ShaderResourceView> actual;context->VSGetShaderResources(17,1,&actual);Check(!actual,"VS read alias must clear");context->PSGetShaderResources(43,1,&actual);Check(!actual,"PS read alias must clear");
  ComPtr<ID3D11UnorderedAccessView> pixel;context->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,7,1,&pixel);Check(!pixel,"OM output alias must clear");
  auto* raw=writeA.Get();context->CSSetUnorderedAccessViews(3,1,&raw,nullptr);throw std::runtime_error("injected producer failure");
 }catch(const std::runtime_error& error){Check(std::string(error.what())=="injected producer failure",error.what());}
 ComPtr<ID3D11ShaderResourceView> actual;context->VSGetShaderResources(17,1,&actual);Check(actual.Get()==read.Get(),"VS alias restore");actual.Reset();context->PSGetShaderResources(43,1,&actual);Check(actual.Get()==read.Get(),"PS alias restore");actual.Reset();context->CSGetShaderResources(2,1,&actual);Check(actual.Get()==read.Get(),"CS input restore");
 ComPtr<ID3D11UnorderedAccessView> output;context->CSGetUnorderedAccessViews(5,1,&output);Check(output.Get()==writeB.Get(),"original u5 restore");output.Reset();context->CSGetUnorderedAccessViews(3,1,&output);Check(!output,"producer u3 cleared");
 ComPtr<ID3D11UnorderedAccessView> pixel;context->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,7,1,&pixel);Check(pixel.Get()==writeC.Get(),"OM alias restore");
 if(debug){for(UINT64 i=0;i<queue->GetNumStoredMessagesAllowedByRetrievalFilter();++i){SIZE_T size=0;HR(queue->GetMessage(i,nullptr,&size));std::vector<char> storage(size);auto* message=reinterpret_cast<D3D11_MESSAGE*>(storage.data());HR(queue->GetMessage(i,message,&size));Check(message->Severity!=D3D11_MESSAGE_SEVERITY_ERROR&&message->Severity!=D3D11_MESSAGE_SEVERITY_CORRUPTION,message->pDescription);}}
 std::cout<<"PASS 10 actual D3D alias/exception restore assertions; debug error/corruption=0 when available\n";return 0;
}catch(const std::exception& error){std::cout<<"ASSERTION: "<<error.what()<<'\n';return 1;}
