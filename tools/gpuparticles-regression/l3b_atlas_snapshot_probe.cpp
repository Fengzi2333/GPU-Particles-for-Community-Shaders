#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <cmath>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>
#include "ParticleShadowAtlasSnapshot.h"
using Microsoft::WRL::ComPtr;
static int checks, failures;
static void Expect(bool value, const char* name) { ++checks; if (!value) { ++failures; std::printf("FAIL %s\n", name); } }
static void Check(HRESULT result) { if (FAILED(result)) throw std::runtime_error("D3D setup/readback failed"); }
static unsigned names, retirementNames;
static void Name(ID3D11DeviceChild* object, const char* name) noexcept
{
 if (std::strcmp(name,"GPUParticles::ShadowAtlasRetirement")==0) ++retirementNames;
 else ++names;
 object->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(std::strlen(name)), name);
}
static ComPtr<ID3D11Texture2D> Texture(ID3D11Device* device, UINT width=8, UINT height=4, UINT slices=3, DXGI_FORMAT format=DXGI_FORMAT_R32_TYPELESS, UINT mips=1)
{
 D3D11_TEXTURE2D_DESC desc{};
 desc.Width=width; desc.Height=height; desc.ArraySize=slices; desc.MipLevels=mips; desc.Format=format;
 desc.SampleDesc.Count=1; desc.Usage=D3D11_USAGE_DEFAULT; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
 ComPtr<ID3D11Texture2D> texture; Check(device->CreateTexture2D(&desc,nullptr,&texture)); return texture;
}
static void Fill(ID3D11DeviceContext* context, ID3D11Texture2D* texture, float base)
{
 D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
 std::vector<float> pixels(static_cast<size_t>(desc.Width)*desc.Height);
 std::vector<uint16_t> pixels16(pixels.size());
 for (UINT slice=0;slice<desc.ArraySize;++slice) {
  for (UINT y=0;y<desc.Height;++y) for (UINT x=0;x<desc.Width;++x) {
   auto index=y*desc.Width+x; pixels[index]=base+slice*0.125f+x*0.001f+y*0.002f;
   pixels16[index]=static_cast<uint16_t>(std::lround(pixels[index]*65535.0f));
  }
  const bool r16=desc.Format==DXGI_FORMAT_R16_TYPELESS;
  context->UpdateSubresource(texture,D3D11CalcSubresource(0,slice,desc.MipLevels),nullptr,r16 ? static_cast<const void*>(pixels16.data()) : pixels.data(),desc.Width*(r16 ? 2:4),0);
 }
}
static bool ReadSnapshot(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11ShaderResourceView* view, float base)
{
 if (!view) return false;
 ComPtr<ID3D11Resource> resource; view->GetResource(&resource);
 ComPtr<ID3D11Texture2D> texture; Check(resource.As(&texture));
 D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
 Expect(desc.Usage==D3D11_USAGE_DEFAULT && desc.BindFlags==D3D11_BIND_SHADER_RESOURCE && desc.CPUAccessFlags==0,"owned texture is DEFAULT SRV-only");
 desc.Usage=D3D11_USAGE_STAGING; desc.BindFlags=0; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
 ComPtr<ID3D11Texture2D> staging; Check(device->CreateTexture2D(&desc,nullptr,&staging)); context->CopyResource(staging.Get(),texture.Get());
 bool equal=true;
 for (UINT slice=0;slice<desc.ArraySize;++slice) {
  D3D11_MAPPED_SUBRESOURCE mapped{}; Check(context->Map(staging.Get(),slice,D3D11_MAP_READ,0,&mapped));
  for (UINT y=0;y<desc.Height;++y) for (UINT x=0;x<desc.Width;++x) {
   auto row=static_cast<const unsigned char*>(mapped.pData)+y*mapped.RowPitch;
   float expected=base+slice*0.125f+x*0.001f+y*0.002f;
   if (desc.Format==DXGI_FORMAT_R16_TYPELESS) {
    if (reinterpret_cast<const uint16_t*>(row)[x]!=static_cast<uint16_t>(std::lround(expected*65535.0f))) equal=false;
   } else if (reinterpret_cast<const float*>(row)[x]!=expected) equal=false;
  }
  context->Unmap(staging.Get(),slice);
 }
 return equal;
}
// Real typed GPU sampling, independent of the raw bit-preservation readback above.
static bool SampleSnapshot(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11ShaderResourceView* view, float base)
{
 if (!view) return false;
 const char* code="Texture2DArray<float> depth : register(t0); SamplerState pointSampler : register(s0); RWStructuredBuffer<float> output : register(u0); [numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID) { uint w,h,n; depth.GetDimensions(w,h,n); output[(id.z*h+id.y)*w+id.x]=depth.SampleLevel(pointSampler,float3((float2(id.xy)+0.5)/float2(w,h),id.z),0); }";
 ComPtr<ID3DBlob> blob, errors; Check(D3DCompile(code,std::strlen(code),nullptr,nullptr,nullptr,"main","cs_5_0",0,0,&blob,&errors));
 ComPtr<ID3D11ComputeShader> shader; Check(device->CreateComputeShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&shader));
 ComPtr<ID3D11Resource> resource; view->GetResource(&resource); ComPtr<ID3D11Texture2D> texture; Check(resource.As(&texture));
 D3D11_TEXTURE2D_DESC td{}; texture->GetDesc(&td); D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; view->GetDesc(&vd);
 D3D11_BUFFER_DESC bd{}; bd.ByteWidth=td.Width*td.Height*vd.Texture2DArray.ArraySize*4; bd.Usage=D3D11_USAGE_DEFAULT; bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS; bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride=4;
 ComPtr<ID3D11Buffer> output; Check(device->CreateBuffer(&bd,nullptr,&output)); ComPtr<ID3D11UnorderedAccessView> uav; Check(device->CreateUnorderedAccessView(output.Get(),nullptr,&uav));
 D3D11_SAMPLER_DESC sd{}; sd.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT; sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD=D3D11_FLOAT32_MAX;
 ComPtr<ID3D11SamplerState> sampler; Check(device->CreateSamplerState(&sd,&sampler)); auto rawSampler=sampler.Get(); auto rawUav=uav.Get();
 context->CSSetShader(shader.Get(),nullptr,0); context->CSSetShaderResources(0,1,&view); context->CSSetSamplers(0,1,&rawSampler); context->CSSetUnorderedAccessViews(0,1,&rawUav,nullptr);
 context->Dispatch(td.Width,td.Height,vd.Texture2DArray.ArraySize);
 ID3D11ShaderResourceView* noView{}; ID3D11UnorderedAccessView* noUav{}; context->CSSetShaderResources(0,1,&noView); context->CSSetUnorderedAccessViews(0,1,&noUav,nullptr); context->CSSetShader(nullptr,nullptr,0);
 bd.Usage=D3D11_USAGE_STAGING; bd.BindFlags=0; bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ; bd.MiscFlags=0; bd.StructureByteStride=0;
 ComPtr<ID3D11Buffer> staging; Check(device->CreateBuffer(&bd,nullptr,&staging)); context->CopyResource(staging.Get(),output.Get());
 D3D11_MAPPED_SUBRESOURCE mapped{}; Check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped)); bool equal=true;
 for (UINT slice=0;slice<vd.Texture2DArray.ArraySize;++slice) for (UINT y=0;y<td.Height;++y) for (UINT x=0;x<td.Width;++x) {
  float expected=base+(slice+vd.Texture2DArray.FirstArraySlice)*0.125f+x*0.001f+y*0.002f;
  if (td.Format==DXGI_FORMAT_R16_TYPELESS) expected=std::round(expected*65535.0f)/65535.0f;
  if (std::fabs(static_cast<const float*>(mapped.pData)[(slice*td.Height+y)*td.Width+x]-expected)>0.000001f) equal=false;
 }
 context->Unmap(staging.Get(),0); return equal;
}
int main()
{
 try {
  ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; D3D_FEATURE_LEVEL level{};
  HRESULT result=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context);
  if (FAILED(result)) Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context));
  ComPtr<ID3D11InfoQueue> queue; device.As(&queue); std::printf("DEBUG_LAYER=%s\n",queue ? "yes":"unavailable");
  auto source=Texture(device.Get()); Fill(context.Get(),source.Get(),0.25f);
  D3D11_SHADER_RESOURCE_VIEW_DESC view{}; view.Format=DXGI_FORMAT_R32_FLOAT; view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
  view.Texture2DArray.MipLevels=1; view.Texture2DArray.FirstArraySlice=1; view.Texture2DArray.ArraySize=2;
  ParticleShadowAtlas::Snapshot snapshot;
  auto capture=[&](uint32_t frame=7,uint64_t epoch=11) { return snapshot.Capture(device.Get(),context.Get(),source.Get(),view,frame,epoch,Name); };
  Expect(!snapshot.Ready(0,0) && !snapshot.View() && snapshot.Bytes()==0,"initially invalid");
  Expect(capture(),"capture actual WARP array");
  Expect(snapshot.Ready(7,11) && !snapshot.Ready(8,11) && !snapshot.Ready(7,12) && !snapshot.Ready(7,0),"frame and epoch exact match");
  Fill(context.Get(),source.Get(),0.0f);
  Expect(ReadSnapshot(device.Get(),context.Get(),snapshot.View(),0.25f),"all snapshot slice texels survive source overwrite");
  Expect(SampleSnapshot(device.Get(),context.Get(),snapshot.View(),0.25f),"R32 private snapshot GPU sampling after source overwrite");
  if (snapshot.View()) {
   D3D11_SHADER_RESOURCE_VIEW_DESC actual{}; snapshot.View()->GetDesc(&actual);
   Expect(actual.Texture2DArray.FirstArraySlice==1 && actual.Texture2DArray.ArraySize==2,"view retains first slice and count");
   ComPtr<ID3D11Resource> own; snapshot.View()->GetResource(&own);
   Expect(own.Get()!=source.Get(),"snapshot does not alias source");
   Expect(!snapshot.Capture(device.Get(),context.Get(),static_cast<ID3D11Texture2D*>(own.Get()),view,7,11,Name) && !snapshot.Ready(7,11),"self copy rejected and invalidates");
  }
  Expect(snapshot.Bytes()==384,"whole array byte count includes unviewed slice");
  Expect(capture(7,12) && snapshot.Ready(7,12) && !snapshot.Ready(7,11),"same-frame replacement epoch invalidates old epoch");
  snapshot.Invalidate(); Expect(!snapshot.Ready(7,12),"Invalidate clears publication");
  Expect(capture(),"recapture after invalidation");
  Expect(!capture(7,0) && !snapshot.Ready(7,11),"zero epoch rejects and invalidates");
  // Each malformed descriptor must invalidate a previously published snapshot.
  auto valid=view;
  for (int i=0;i<6;++i) {
   view=valid; Expect(capture(),"valid setup before malformed view");
   switch(i) { case 0:view.Format=DXGI_FORMAT_R32_UINT;break; case 1:view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;break;
    case 2:view.Texture2DArray.MostDetailedMip=1;break; case 3:view.Texture2DArray.MipLevels=2;break;
    case 4:view.Texture2DArray.ArraySize=0;break; case 5:view.Texture2DArray.FirstArraySlice=0xffffffffu;break; }
   Expect(!capture() && !snapshot.Ready(7,11),"malformed view invalidates");
  }
  view=valid;
  Expect(capture(),"valid before null inputs");
  Expect(!snapshot.Capture(nullptr,context.Get(),source.Get(),view,7,11,Name) && !snapshot.Ready(7,11),"null device invalidates");
  Expect(!snapshot.Capture(device.Get(),nullptr,source.Get(),view,7,11,Name),"null context rejected");
  Expect(!snapshot.Capture(device.Get(),context.Get(),nullptr,view,7,11,Name),"null source rejected");
  Expect(!snapshot.Capture(device.Get(),context.Get(),source.Get(),view,7,11),"missing naming callback rejected");
  ComPtr<ID3D11DeviceContext> deferred; Check(device->CreateDeferredContext(0,&deferred));
  Expect(!snapshot.Capture(device.Get(),deferred.Get(),source.Get(),view,7,11,Name),"deferred context rejected");
  ComPtr<ID3D11Device> other; ComPtr<ID3D11DeviceContext> otherContext;
  Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&other,&level,&otherContext));
  Expect(!snapshot.Capture(device.Get(),otherContext.Get(),source.Get(),view,7,11,Name),"foreign context rejected");
  auto foreign=Texture(other.Get());
  Expect(!snapshot.Capture(device.Get(),context.Get(),foreign.Get(),view,7,11,Name),"foreign source rejected");
  source=Texture(device.Get(),8,4,3,DXGI_FORMAT_R32_FLOAT); Expect(!capture(),"typed source rejected");
  source=Texture(device.Get(),8,4,3,DXGI_FORMAT_R32_TYPELESS,2); Expect(!capture(),"multiple mips rejected");
  source=Texture(device.Get(),1024,1024,4); view.Texture2DArray.FirstArraySlice=0; view.Texture2DArray.ArraySize=4;
  Expect(capture() && snapshot.Bytes()==16777216,"R32 16 MiB accepted");
  source=Texture(device.Get(),1024,1024,8); view.Texture2DArray.FirstArraySlice=0; view.Texture2DArray.ArraySize=8;
  Expect(capture() && snapshot.Bytes()==33554432,"exact 32 MiB accepted");
  source=Texture(device.Get(),1024,1024,9); view.Texture2DArray.ArraySize=9;
  Expect(!capture() && !snapshot.Ready(7,11),"whole array over budget rejected");
  source=Texture(device.Get(),16,8,2); view.Texture2DArray.ArraySize=2; Fill(context.Get(),source.Get(),0.125f);
  Expect(capture(9,21) && snapshot.Bytes()==1024,"dimension and view rebuild");
  Expect(ReadSnapshot(device.Get(),context.Get(),snapshot.View(),0.125f),"rebuilt snapshot owns correct texels");
  view.Texture2DArray.FirstArraySlice=1; view.Texture2DArray.ArraySize=1;
  Expect(capture(9,22),"view-only rebuild");
  if (snapshot.View()) { D3D11_SHADER_RESOURCE_VIEW_DESC actual{}; snapshot.View()->GetDesc(&actual); Expect(actual.Texture2DArray.FirstArraySlice==1 && actual.Texture2DArray.ArraySize==1,"rebuilt view range preserved"); }
  // A valid capture must not alter unrelated caller pipeline bindings/state.
  auto unrelated=Texture(device.Get());
  D3D11_SHADER_RESOURCE_VIEW_DESC unrelatedDescription=valid;
  ComPtr<ID3D11ShaderResourceView> unrelatedView;
  Check(device->CreateShaderResourceView(unrelated.Get(),&unrelatedDescription,&unrelatedView));
  auto bound=unrelatedView.Get(); context->PSSetShaderResources(3,1,&bound);
  D3D11_VIEWPORT viewport{2,3,19,17,0.25f,0.75f}; context->RSSetViewports(1,&viewport);
  Expect(capture(9,22),"capture with unrelated caller state");
  ComPtr<ID3D11ShaderResourceView> afterView; context->PSGetShaderResources(3,1,&afterView);
  UINT viewportCount=1; D3D11_VIEWPORT afterViewport{}; context->RSGetViewports(&viewportCount,&afterViewport);
  Expect(afterView.Get()==unrelatedView.Get() && viewportCount==1 && std::memcmp(&viewport,&afterViewport,sizeof(viewport))==0,"capture leaves caller context state unchanged");
  bound=nullptr; context->PSSetShaderResources(3,1,&bound);
  Fill(otherContext.Get(),foreign.Get(),0.375f);
  Expect(snapshot.Capture(other.Get(),otherContext.Get(),foreign.Get(),valid,10,23,Name) && snapshot.Ready(10,23),"different healthy device rebuilds allocation");
  Expect(ReadSnapshot(other.Get(),otherContext.Get(),snapshot.View(),0.375f),"cross-device rebuild copies correct texels");
  source=Texture(device.Get()); view=valid; Expect(capture(),"R32 setup before same-size format switch");
  auto source16=Texture(device.Get(),8,4,3,DXGI_FORMAT_R16_TYPELESS);
  auto view16=valid; view16.Format=DXGI_FORMAT_R16_UNORM;
  Fill(context.Get(),source16.Get(),0.25f); auto namesBefore=names;
  Expect(snapshot.Capture(device.Get(),context.Get(),source16.Get(),view16,11,24,Name),"legal R16 capture succeeds");
  Expect(names==namesBefore+2 && snapshot.Bytes()==192 && snapshot.Ready(11,24),"same-size R32 to R16 rebuild uses two bytes");
  Fill(context.Get(),source16.Get(),0.0f);
  Expect(ReadSnapshot(device.Get(),context.Get(),snapshot.View(),0.25f),"R16 raw texels survive source overwrite");
  Expect(SampleSnapshot(device.Get(),context.Get(),snapshot.View(),0.25f),"R16 normalized private snapshot GPU sampling");
  Fill(context.Get(),source.Get(),0.375f); namesBefore=names; Expect(capture(),"same-size R16 to R32 capture");
  Expect(names==namesBefore+2 && snapshot.Bytes()==384,"same-size R16 to R32 rebuild uses four bytes");
  Expect(SampleSnapshot(device.Get(),context.Get(),snapshot.View(),0.375f),"R32 GPU samples correct content after same-size format switch");
  auto mismatch=view16; mismatch.Format=DXGI_FORMAT_R32_FLOAT;
  Expect(!snapshot.Capture(device.Get(),context.Get(),source16.Get(),mismatch,11,24,Name) && !snapshot.View() && std::strcmp(snapshot.LastReason(),"source_format_pair")==0,"R16 with R32 view never publishes");
  mismatch=valid; mismatch.Format=DXGI_FORMAT_R16_UNORM;
  Expect(!snapshot.Capture(device.Get(),context.Get(),source.Get(),mismatch,11,24,Name) && !snapshot.View(),"R32 with R16 view never publishes");
  for (UINT slices : {8u,16u,17u}) {
   auto large=Texture(device.Get(),1024,1024,slices,DXGI_FORMAT_R16_TYPELESS);
   auto largeView=view16; largeView.Texture2DArray.FirstArraySlice=0; largeView.Texture2DArray.ArraySize=slices;
   bool ok=snapshot.Capture(device.Get(),context.Get(),large.Get(),largeView,12,25,Name);
   Expect(slices<=16 ? ok && snapshot.Bytes()==uint64_t(slices)*2*1024*1024 : !ok && !snapshot.View(),"R16 real 16/32 MiB accepted and 34 MiB refused");
  }
  D3D11_TEXTURE2D_DESC descriptor{}; source16->GetDesc(&descriptor);
  const auto goodDescriptor=descriptor;
  auto plan=ParticleLighting::DescribeDepthSnapshot(descriptor,view16);
  Expect(plan.accepted && plan.bytesPerTexel==2 && plan.bytes==192 && plan.texture.Format==DXGI_FORMAT_R16_TYPELESS && plan.view.Format==DXGI_FORMAT_R16_UNORM,"pure plan carries exact source and byte count");
  for (int i=0;i<14;++i) {
   descriptor=goodDescriptor; auto malformed=view16;
   switch(i) {
    case 0:descriptor.Width=0;break; case 1:descriptor.Height=0xffffffffu;break;
    case 2:descriptor.ArraySize=0xffffffffu;break; case 3:descriptor.MipLevels=0;break;
    case 4:descriptor.SampleDesc.Count=2;break; case 5:descriptor.SampleDesc.Quality=1;break;
    case 6:descriptor.Usage=D3D11_USAGE_STAGING;break; case 7:descriptor.CPUAccessFlags=D3D11_CPU_ACCESS_READ;break;
    case 8:descriptor.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;break; case 9:descriptor.Format=DXGI_FORMAT_R8_TYPELESS;break;
    case 10:malformed.Texture2DArray.ArraySize=0xffffffffu;break; case 11:malformed.Texture2DArray.FirstArraySlice=3;break;
    case 12:descriptor.Width=16384;descriptor.Height=16384;descriptor.ArraySize=2048;malformed.Texture2DArray.FirstArraySlice=0;break;
    case 13:descriptor.Width=0xffffffffu;descriptor.Height=0xffffffffu;descriptor.ArraySize=0xffffffffu;break;
   }
   plan=ParticleLighting::DescribeDepthSnapshot(descriptor,malformed);
   Expect(!plan.accepted && plan.reason && std::strcmp(plan.reason,"supported")!=0,"adversarial descriptor rejected without D3D command or overflow");
  }
  Expect(names>=2,"resource and view named");
  snapshot.Reset(); Expect(!snapshot.Ready(10,23) && !snapshot.View() && snapshot.Bytes()==0,"Reset releases and invalidates");
  if (queue) {
   unsigned errors=0;
   for (UINT64 i=0;i<queue->GetNumStoredMessages();++i) {
    SIZE_T bytes=0; Check(queue->GetMessage(i,nullptr,&bytes)); std::vector<unsigned char> storage(bytes);
    auto message=reinterpret_cast<D3D11_MESSAGE*>(storage.data()); Check(queue->GetMessage(i,message,&bytes));
    if (message->Severity<=D3D11_MESSAGE_SEVERITY_WARNING) { ++errors; std::printf("D3D: %s\n",message->pDescription); }
   }
   Expect(errors==0,"debug InfoQueue has no warnings/errors");
  }
 } catch(const std::exception& e) { ++failures; std::printf("ERROR %s\n",e.what()); }
 std::printf("ATLAS_SNAPSHOT_CHECKS=%d FAILURES=%d\n",checks,failures); return failures ? 1:0;
}
