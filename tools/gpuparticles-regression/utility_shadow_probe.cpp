#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
using Microsoft::WRL::ComPtr;
void check(HRESULT h){if(FAILED(h))throw std::runtime_error("D3D failure");}
struct V{float x,y,z,w;};
struct P{V anchor; float transform[16]; unsigned available[4];};
int main(){try{
 ComPtr<ID3D11Device>d;ComPtr<ID3D11DeviceContext>c;D3D_FEATURE_LEVEL fl;
 check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,&fl,&c));
 ComPtr<ID3DBlob>code,errors;
 check(D3DReadFileToBlob(L"tools/gpuparticles-regression/build/utility-shadow/probe.cso",&code));
 ComPtr<ID3DBlob>utility;check(D3DReadFileToBlob(L"tools/gpuparticles-regression/build/utility-shadow/utility.cso",&utility));
 ComPtr<ID3D11ShaderReflection>reflection;check(D3DReflect(utility->GetBufferPointer(),utility->GetBufferSize(),IID_PPV_ARGS(&reflection)));
 D3D11_SHADER_INPUT_BIND_DESC binding{};check(reflection->GetResourceBindingDescByName("FrameBuffer::PerFrame",&binding));if(binding.BindPoint!=12)throw std::runtime_error("b12 contract");
 D3D11_SHADER_VARIABLE_DESC variable{};check(reflection->GetConstantBufferByName("FrameBuffer::PerFrame")->GetVariableByName("FrameBuffer::CameraPosAdjust")->GetDesc(&variable));if(variable.StartOffset!=640)throw std::runtime_error("camera layout");
 check(reflection->GetConstantBufferByName("PerGeometry")->GetVariableByName("ShadowMapProj")->GetDesc(&variable));if(variable.StartOffset!=256||variable.Size!=144)throw std::runtime_error("official layout");
 ComPtr<ID3D11ComputeShader>cs;check(d->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&cs));
 auto buffer=[&](UINT size,UINT flags,UINT misc,UINT stride,const void* data){D3D11_BUFFER_DESC b{};b.ByteWidth=size;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=flags;b.MiscFlags=misc;b.StructureByteStride=stride;D3D11_SUBRESOURCE_DATA init{};init.pSysMem=data;ComPtr<ID3D11Buffer>r;check(d->CreateBuffer(&b,data?&init:nullptr,&r));return r;};
 std::array<float,100>geo{}; // c16-c18: three columns of a non-symmetric 4x3 matrix
 float columns[]{.01f,.02f,.03f,.1f,.04f,.05f,.06f,.2f,.07f,.08f,.09f,.3f};
 for(int i=0;i<12;++i)geo[64+i]=columns[i];geo[9]=.125f;
 std::array<float,180>frame{};frame[160]=10;frame[161]=20;frame[162]=30;
 P p{};p.anchor={11,22,33,1};float m[]{.01f,.02f,.03f,.1f,.04f,.05f,.06f,.2f,.07f,.08f,.09f,.3f,0,0,0,1};for(int i=0;i<16;++i)p.transform[i]=m[i];
 auto g=buffer(400,D3D11_BIND_CONSTANT_BUFFER,0,0,geo.data()),f=buffer(720,D3D11_BIND_CONSTANT_BUFFER,0,0,frame.data()),pb=buffer(sizeof(P),D3D11_BIND_CONSTANT_BUFFER,0,0,&p);
 auto out=buffer(12*sizeof(V),D3D11_BIND_UNORDERED_ACCESS,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,sizeof(V),nullptr);
 D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;ud.Buffer.NumElements=12;ComPtr<ID3D11UnorderedAccessView>u;check(d->CreateUnorderedAccessView(out.Get(),&ud,&u));
 D3D11_BUFFER_DESC sd{};out->GetDesc(&sd);sd.Usage=D3D11_USAGE_STAGING;sd.BindFlags=0;sd.MiscFlags=0;sd.StructureByteStride=0;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer>stage;check(d->CreateBuffer(&sd,nullptr,&stage));
 ID3D11Buffer*b=pb.Get();c->CSSetConstantBuffers(0,1,&b);b=g.Get();c->CSSetConstantBuffers(2,1,&b);b=f.Get();c->CSSetConstantBuffers(12,1,&b);auto*uv=u.Get();c->CSSetUnorderedAccessViews(0,1,&uv,nullptr);c->CSSetShader(cs.Get(),nullptr,0);c->Dispatch(1,1,1);uv=nullptr;c->CSSetUnorderedAccessViews(0,1,&uv,nullptr);c->CopyResource(stage.Get(),out.Get());
 D3D11_MAPPED_SUBRESOURCE map{};check(c->Map(stage.Get(),0,D3D11_MAP_READ,0,&map));auto*v=(V*)map.pData;
 auto assertNear=[](float a,float b){if(std::abs(a-b)>1e-5f){printf("actual=%f expected=%f\n",a,b);throw std::runtime_error("oracle mismatch");}};
 assertNear(v[0].x,.24f);assertNear(v[0].y,.52f);assertNear(v[0].z,.8f);assertNear(v[1].x,3.30f);assertNear(v[1].y,3.96f);assertNear(v[1].z,4.62f);assertNear(v[2].w,.125f);assertNear(v[5].w,0);assertNear(v[6].w,0);
 c->Unmap(stage.Get(),0);
 // Distinct array slices and mip values exercise the actual production sampler reads.
 float depths[]{.25f,.75f}; D3D11_SUBRESOURCE_DATA ti[2]{};for(int i=0;i<2;++i){ti[i].pSysMem=depths+i;ti[i].SysMemPitch=4;}
 D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=1;td.MipLevels=1;td.ArraySize=2;td.Format=DXGI_FORMAT_R32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
 ComPtr<ID3D11Texture2D>depth;check(d->CreateTexture2D(&td,ti,&depth));ComPtr<ID3D11ShaderResourceView>dv;check(d->CreateShaderResourceView(depth.Get(),nullptr,&dv));
 std::array<float,8> mip0{};mip0.fill(.9f);float mip1[]{.4f,.2f};D3D11_SUBRESOURCE_DATA mi[2]{};mi[0].pSysMem=mip0.data();mi[0].SysMemPitch=16;mi[1].pSysMem=mip1;mi[1].SysMemPitch=8;
 td.Width=td.Height=2;td.MipLevels=2;td.ArraySize=1;td.Format=DXGI_FORMAT_R32G32_FLOAT;ComPtr<ID3D11Texture2D>mom;check(d->CreateTexture2D(&td,mi,&mom));ComPtr<ID3D11ShaderResourceView>mv;check(d->CreateShaderResourceView(mom.Get(),nullptr,&mv));
 D3D11_SAMPLER_DESC ss{};ss.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;ss.AddressU=ss.AddressV=ss.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;ss.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState>sam;check(d->CreateSamplerState(&ss,&sam));auto* sp=sam.Get();c->CSSetSamplers(0,1,&sp);
 p.available[0]=p.available[2]=1;c->UpdateSubresource(pb.Get(),0,nullptr,&p,0,0);ID3D11ShaderResourceView*sr[]{dv.Get(),nullptr,mv.Get()};c->CSSetShaderResources(0,3,sr);uv=u.Get();c->CSSetUnorderedAccessViews(0,1,&uv,nullptr);c->Dispatch(1,1,1);uv=nullptr;c->CSSetUnorderedAccessViews(0,1,&uv,nullptr);c->CopyResource(stage.Get(),out.Get());check(c->Map(stage.Get(),0,D3D11_MAP_READ,0,&map));v=(V*)map.pData;
 assertNear(v[4].x,.25f);assertNear(v[4].y,.25f);assertNear(v[5].w,0);assertNear(v[6].x,.4f);assertNear(v[6].y,.2f);assertNear(v[6].z,.04f);c->Unmap(stage.Get(),0);
 puts("UTILITY_PRODUCTION_CS: asymmetric matrix / nonzero camera / slice0 / mip1 / null ESRAM PASS");return 0;
 }catch(const std::exception&e){puts(e.what());return 1;}}
