#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <vector>
#include <fstream>
#include <iterator>
#include <iostream>
#include <cstring>
#include <cmath>
#include <stdexcept>
#include <string>
using Microsoft::WRL::ComPtr;
static void Require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
static void HR(HRESULT value){if(FAILED(value))throw std::runtime_error("D3D HRESULT "+std::to_string(static_cast<unsigned>(value)));}
static std::vector<char> Bytes(const char* path){std::ifstream f(path,std::ios::binary);Require(bool(f),"shader file missing");return {std::istreambuf_iterator<char>(f),{}};}
static const char* vertexSource=R"(
cbuffer TestCB:register(b0){float4 test;}
struct Output{float4 position:SV_POSITION;float2 uv:TEXCOORD0;float4 color:COLOR0;float2 screen:TEXCOORD1;float3 world:TEXCOORD2;float3 camera:TEXCOORD3;float3 view:TEXCOORD4;nointerpolation uint emitter:TEXCOORD5;float3 center:TEXCOORD6;float3 pointLight:TEXCOORD7;nointerpolation uint tile:TEXCOORD8;float4 surfaceNormal:TEXCOORD15;};
Output main(uint id:SV_VertexID){Output o=(Output)0;float2 corner=float2(id&1,(id>>1)&1);o.position=float4(corner*float2(2,-2)+float2(-1,1),.5,1);o.uv=float2(test.x+corner.x*test.y,corner.y);o.color=1;o.world=float3(corner.x,0,10);o.center=o.world;o.camera=float3(0,0,0);o.view=o.world;o.pointLight=float3(.1+.8*corner.x,0,0);o.tile=(uint)test.z;return o;}
)";
struct Pixel{float r,g,b,a;};
int main(int argc,char** argv)try{
 Require(argc==4,"new, old and observable material PS paths required");ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 ComPtr<ID3D11VertexShader> vs[2];for(unsigned variant=0;variant<2;++variant){std::string text=vertexSource;if(variant){auto at=text.find("float3 pointLight:");text.replace(at,std::strlen("float3 pointLight:"),"nointerpolation float3 pointLight:");}ComPtr<ID3DBlob> vsCode,error;HR(D3DCompile(text.data(),text.size(),"fixture-input",nullptr,nullptr,"main","vs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3|D3DCOMPILE_ENABLE_STRICTNESS,0,&vsCode,&error));HR(device->CreateVertexShader(vsCode->GetBufferPointer(),vsCode->GetBufferSize(),nullptr,&vs[variant]));}
 ComPtr<ID3D11PixelShader> ps[3];for(int i=0;i<3;++i){auto code=Bytes(argv[i+1]);HR(device->CreatePixelShader(code.data(),code.size(),nullptr,&ps[i]));}
 auto buffer=[&](UINT bytes,UINT bind,const void* data,UINT stride=0){D3D11_BUFFER_DESC desc{};desc.ByteWidth=bytes;desc.BindFlags=bind;desc.Usage=D3D11_USAGE_DEFAULT;if(stride){desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.StructureByteStride=stride;}D3D11_SUBRESOURCE_DATA input{};input.pSysMem=data;ComPtr<ID3D11Buffer> result;HR(device->CreateBuffer(&desc,data?&input:nullptr,&result));return result;};
 std::array<unsigned,68> material{};auto putf=[&](size_t index,float value){std::memcpy(&material[index],&value,4);};
 material[40]=0;material[64]=material[65]=material[66]=material[67]=0xFFFFFFFFu;putf(44,1);putf(45,1);putf(52,1);putf(53,1);putf(54,1);putf(55,1);putf(61,24);
 auto materials=buffer(272,D3D11_BIND_SHADER_RESOURCE,material.data(),272);D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};srvDesc.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;srvDesc.Buffer.NumElements=1;ComPtr<ID3D11ShaderResourceView> materialView;HR(device->CreateShaderResourceView(materials.Get(),&srvDesc,&materialView));
 std::array<Pixel,4> mip0{{{0,0,0,1},{1.f/3,0,0,1},{2.f/3,0,0,1},{1,0,0,1}}};std::array<Pixel,2> mip1{{{0,1,0,1},{0,1,0,1}}};Pixel mip2{0,0,1,1};
 D3D11_TEXTURE2D_DESC td{};td.Width=4;td.Height=1;td.MipLevels=3;td.ArraySize=1;td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA sub[3]{{mip0.data(),64,64},{mip1.data(),32,32},{&mip2,16,16}};ComPtr<ID3D11Texture2D> texture;HR(device->CreateTexture2D(&td,sub,&texture));D3D11_SHADER_RESOURCE_VIEW_DESC texDesc{};texDesc.Format=td.Format;texDesc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;texDesc.Texture2DArray.MipLevels=3;texDesc.Texture2DArray.ArraySize=1;ComPtr<ID3D11ShaderResourceView> textureView;HR(device->CreateShaderResourceView(texture.Get(),&texDesc,&textureView));
 D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState> clamp,wrap;HR(device->CreateSamplerState(&sd,&clamp));sd.AddressU=D3D11_TEXTURE_ADDRESS_WRAP;HR(device->CreateSamplerState(&sd,&wrap));
 td.Width=32;td.Height=4;td.MipLevels=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;ComPtr<ID3D11Texture2D> target;HR(device->CreateTexture2D(&td,nullptr,&target));ComPtr<ID3D11RenderTargetView> rtv;HR(device->CreateRenderTargetView(target.Get(),nullptr,&rtv));td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> staging;HR(device->CreateTexture2D(&td,nullptr,&staging));
 std::array<unsigned,4> flags{0,0,0,(1u<<24)|(1u<<15)|(1u<<11)|(1u<<10)};auto frame=buffer(16,D3D11_BIND_CONSTANT_BUFFER,flags.data());auto testCB=buffer(16,D3D11_BIND_CONSTANT_BUFFER,nullptr);std::array<unsigned,16384> zeros{};auto zeroCB=buffer(65536,D3D11_BIND_CONSTANT_BUFFER,zeros.data());
 ID3D11Buffer* cb=frame.Get();context->PSSetConstantBuffers(1,1,&cb);cb=zeroCB.Get();context->PSSetConstantBuffers(5,1,&cb);context->PSSetConstantBuffers(6,1,&cb);context->PSSetConstantBuffers(12,1,&cb);cb=testCB.Get();context->VSSetConstantBuffers(0,1,&cb);
 auto* view=materialView.Get();context->PSSetShaderResources(1,1,&view);view=textureView.Get();context->PSSetShaderResources(0,1,&view);auto* samp=clamp.Get();context->PSSetSamplers(1,1,&samp);samp=wrap.Get();context->PSSetSamplers(2,1,&samp);
 D3D11_VIEWPORT viewport{0,0,32,4,0,1};context->RSSetViewports(1,&viewport);D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;ComPtr<ID3D11RasterizerState> rasterizer;HR(device->CreateRasterizerState(&rd,&rasterizer));context->RSSetState(rasterizer.Get());context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);context->VSSetShader(vs[0].Get(),nullptr,0);
 auto render=[&](unsigned variant,float begin,float range,float tile){context->VSSetShader(vs[variant==1?1:0].Get(),nullptr,0);float test[]{begin,range,tile,0};context->UpdateSubresource(testCB.Get(),0,nullptr,test,0,0);context->UpdateSubresource(materials.Get(),0,nullptr,material.data(),0,0);auto* output=rtv.Get();context->OMSetRenderTargets(1,&output,nullptr);const float clear[4]{};context->ClearRenderTargetView(output,clear);context->PSSetShader(ps[variant].Get(),nullptr,0);context->Draw(4,0);context->OMSetRenderTargets(0,nullptr,nullptr);context->CopyResource(staging.Get(),target.Get());D3D11_MAPPED_SUBRESOURCE mapping{};HR(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapping));std::array<Pixel,32> pixels{};std::memcpy(pixels.data(),static_cast<const char*>(mapping.pData)+mapping.RowPitch,512);context->Unmap(staging.Get(),0);return pixels;};
 auto tiled=render(0,.875f,.25f,1);auto legacy=render(1,.875f,.25f,0);unsigned assertions=0;
 for(unsigned x=0;x<32;++x){float u=.875f+(static_cast<float>(x)+.5f)/32*.25f;float expected=1-(u-.875f)*4;Require(std::abs(tiled[x].r-expected)<.0001f,"actual PS wrap seam sample");Require(std::abs(tiled[x].a-1)<.0001f,"actual PS alpha");++assertions;}
 Require(legacy[24].r>.999f && tiled[24].r<.3f,"old s1 clamp negative control");++assertions;
 auto gradients=render(0,.875f,32,1);Require(gradients[8].b>.999f&&gradients[8].r<.001f,"unwrapped SampleGrad selects actual mip2");++assertions;
 // All four material resources share the production narrow sampling macro. Base/opacity/emission
 // have visible effects here; optical depth has no observable sprite-output consumer.
 for(unsigned slot=20;slot<24;++slot)context->PSSetShaderResources(slot,1,&view);
 material[40]=0xFFFFFFFFu;material[64]=0;material[65]=0;material[66]=0;material[67]=0;putf(61,4);putf(59,1);
 auto explicitMaps=render(0,.875f,.25f,1);Require(explicitMaps[8].r>explicitMaps[24].r,"explicit material texture inputs use wrap sampling");++assertions;
 auto observable=render(2,.875f,.25f,1);for(unsigned x=0;x<32;++x){float expected=1-(static_cast<float>(x)+.5f)/32;Require(std::abs(observable[x].r-expected)<.0001f&&std::abs(observable[x].g-expected)<.0001f&&std::abs(observable[x].b-expected)<.0001f&&std::abs(observable[x].a-expected)<.0001f,"all four real MaterialInputs textures sample correct unwrapped phase");++assertions;}
 material[64]=material[65]=material[66]=material[67]=0xFFFFFFFFu;putf(61,32);putf(59,0);auto radial0=render(0,.25f,.5f,1);auto radial1=render(0,1.25f,.5f,1);Require(radial0[16].a>.5f&&std::abs(radial0[16].a-radial1[16].a)<.0001f,"untextured radial opacity has an explicit local Tile period");++assertions;
 // No ambient/solar resources: real GatherLightingTerms evaluates neutral zero, endpoint point
 // irradiance remains a smooth interpolator rather than provoking-vertex/nointerpolation.
 material[64]=material[65]=material[66]=material[67]=0xFFFFFFFFu;putf(61,0);putf(59,0);putf(52,1);putf(53,1);putf(54,1);putf(55,1);putf(48,1);
 auto lighting=render(0,0,1,0);Require(lighting[24].r>lighting[8].r+.3f,"actual PS endpoint irradiance interpolates spatially");++assertions;
 // Actual public L4 receiver: spatial tau is sampled at the local band surface.
 std::vector<float> tau(16*16*4);for(unsigned slice=0;slice<4;++slice)for(unsigned y=0;y<16;++y)for(unsigned x=0;x<16;++x)tau[slice*256+y*16+x]=std::log(x<8?2.f:4.f)*((slice&1u)?2.f:1.f)/281474976710656.f;
 D3D11_TEXTURE2D_DESC tauDesc{};tauDesc.Width=tauDesc.Height=16;tauDesc.MipLevels=1;tauDesc.ArraySize=4;tauDesc.Format=DXGI_FORMAT_R32_FLOAT;tauDesc.SampleDesc.Count=1;tauDesc.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA tauSub[4]{};for(unsigned slice=0;slice<4;++slice){tauSub[slice].pSysMem=tau.data()+slice*256;tauSub[slice].SysMemPitch=64;}ComPtr<ID3D11Texture2D> tauTexture;HR(device->CreateTexture2D(&tauDesc,tauSub,&tauTexture));ComPtr<ID3D11ShaderResourceView> tauView;D3D11_SHADER_RESOURCE_VIEW_DESC tauSrv{};tauSrv.Format=DXGI_FORMAT_R32_FLOAT;tauSrv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;tauSrv.Texture2DArray.ArraySize=4;tauSrv.Texture2DArray.MipLevels=1;HR(device->CreateShaderResourceView(tauTexture.Get(),&tauSrv,&tauView));auto* rawTau=tauView.Get();context->PSSetShaderResources(126,1,&rawTau);
 std::array<unsigned,80> l4{};auto l4f=[&](size_t i,float v){std::memcpy(&l4[i],&v,4);};for(unsigned cascade=0;cascade<2;++cascade){unsigned base=cascade*16;l4f(base,.5f);l4f(base+12,.25f);l4f(base+13,.5f);l4f(base+14,.5f);l4f(base+15,1);}l4[64]=16;l4[65]=16;l4[66]=2;auto l4CB=buffer(320,D3D11_BIND_CONSTANT_BUFFER,l4.data());cb=l4CB.Get();context->PSSetConstantBuffers(13,1,&cb);
 std::array<unsigned,16384> shared{};auto sharedf=[&](size_t byte,float value){std::memcpy(reinterpret_cast<char*>(shared.data())+byte,&value,4);};sharedf(416,1);sharedf(420,1);sharedf(424,1);sharedf(608,1);sharedf(624,1);sharedf(640,1);auto sharedCB=buffer(65536,D3D11_BIND_CONSTANT_BUFFER,shared.data());cb=sharedCB.Get();context->PSSetConstantBuffers(5,1,&cb);
 putf(48,1);putf(49,1);putf(61,2);putf(56,.2f);putf(57,.3f);putf(58,.4f);putf(59,.5f);
 auto fullSun=render(0,0,1,0);l4[76]=1;context->UpdateSubresource(l4CB.Get(),0,nullptr,l4.data(),0,0);auto attenuatedSun=render(0,0,1,0);
 Require(std::abs(fullSun[8].r-attenuatedSun[8].r-.5f)<.0002f,"L4 multiplies solar exactly once T=0.5");++assertions;
 Require(std::abs(fullSun[24].r-attenuatedSun[24].r-.75f)<.0002f,"local surface samples spatial L4 T=0.25");++assertions;
 sharedf(416,0);sharedf(420,0);sharedf(424,0);context->UpdateSubresource(sharedCB.Get(),0,nullptr,shared.data(),0,0);auto nonSunOn=render(0,0,1,0);l4[76]=0;context->UpdateSubresource(l4CB.Get(),0,nullptr,l4.data(),0,0);auto nonSunOff=render(0,0,1,0);
 Require(nonSunOn[8].r>.1f&&std::abs(nonSunOn[8].r-nonSunOff[8].r)<.0001f&&std::abs(nonSunOn[24].r-nonSunOff[24].r)<.0001f,"L4 leaves nonzero ambient emission and local point unchanged");++assertions;
 ComPtr<ID3D11InfoQueue> info;HR(device.As(&info));unsigned errors=0;for(UINT64 i=0;i<info->GetNumStoredMessages();++i){SIZE_T size=0;HR(info->GetMessage(i,nullptr,&size));std::vector<char> bytes(size);auto* message=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());HR(info->GetMessage(i,message,&size));if(message->Severity==D3D11_MESSAGE_SEVERITY_ERROR||message->Severity==D3D11_MESSAGE_SEVERITY_CORRUPTION){++errors;std::cerr<<message->pDescription<<'\n';}}
 Require(errors==0,"D3D debug error/corruption");std::cout<<"PASS actual offscreen production PS assertions="<<assertions<<" DEBUG_LAYER=ON errors="<<errors<<'\n';return 0;
}catch(const std::exception& error){std::cout<<"ASSERTION: "<<error.what()<<'\n';return 1;}
