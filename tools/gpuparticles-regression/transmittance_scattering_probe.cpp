// WARP executes production entry/functions. Synthetic engine resources only.
#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <vector>
#include <string>
#include <fstream>
#include <iostream>
#include <cmath>
#include <cstring>
#include <stdexcept>
using Microsoft::WRL::ComPtr;
template<class T> using Ptr=ComPtr<T>;
static void HR(HRESULT h){if(FAILED(h))throw std::runtime_error("HRESULT="+std::to_string(unsigned(h)));}
static void Check(bool b,const char* s){if(!b)throw std::runtime_error(s);}
static Ptr<ID3D11Device> device;
static Ptr<ID3D11DeviceContext> context;
static bool compute=false,engine=false,analytic=false,history=false,sun=true;
static float fieldT=1,falloff=0,exclude=0;
static int spatial=0;
static unsigned mathCase=0;
static bool dispatchProbe=false;
static unsigned probeGridZ=16;
static float probeHistoryWeight=.8f;
static bool localLights=false,spatialApply=false,depthEdge=false,publication=false;
static void Variable(ID3D11ShaderReflectionType* type,std::string name,unsigned offset,std::vector<unsigned char>& bytes){
 D3D11_SHADER_TYPE_DESC t{};HR(type->GetDesc(&t));
 if(t.Members){for(unsigned i=0;i<t.Members;++i){auto* m=type->GetMemberTypeByIndex(i);D3D11_SHADER_TYPE_DESC md{};HR(m->GetDesc(&md));Variable(m,type->GetMemberTypeName(i),offset+md.Offset,bytes);}return;}
 auto colon=name.rfind("::");if(colon!=std::string::npos)name=name.substr(colon+2);
 std::array<float,16> v{};
 if(t.Class==D3D_SVC_MATRIX_ROWS||t.Class==D3D_SVC_MATRIX_COLUMNS)for(unsigned i=0;i<4;++i)v[5*i]=1;
 if(name=="DirLightColor"||name=="SunColor")v={sun?.6f:0,sun?.6f:0,sun?.6f:0,1};
 if(name=="DirLightDirection"||name=="SunDirection")v={0,0,1,0};
 if(name=="CameraPosAdjust"||name=="CameraPreviousPosAdjust"||name=="PosAdjust")v={10000,20000,30000,0};
 if(name=="BufferDim")v={4,4,.25f,.25f};
 if(name=="CameraData")v={10000,1,10000,1};
 if(name=="ScreenSize")v={2,2,0,0};
 if(name=="ScreenSizeMin1")v={1,1,0,0};
 if(name=="VolumetricRaysExtinction")v[0]=spatialApply?.007f:.875f;
 if(spatialApply&&name=="CameraViewProjInverse")v[10]=125;
 if(name=="Opacity")v[0]=.5f;
 if(name=="VolumetricRaysIntensity"||name=="VolumetricRaysSkyColorAmount"||name=="directionalInscatteringMultiplier"||name=="originalFogColorAmount"||name=="volumetricDirectionalScatteringIntensity"||name=="volumetricSkyLightingIntensity"||name=="volumetricLocalLightScatteringIntensity")v[0]=1;
 if(name=="fogDensity")v[0]=10;
 if(publication&&name=="volumetricFogDistance")v[0]=100;
 if(name=="fogHeightFalloff")v[0]=falloff;
 if(name=="startDistance")v[0]=exclude;
 if(name=="fogInscatteringColor")v={.2f,.3f,.4f,1};
 if(name=="volumetricFogEmissive")v={.1f,.15f,.2f,1};
 if(name=="VolumetricFogInvGridSizeAndNearFade")v={1,1,1,1};
 if(name=="VolumetricFogGridZParams")v={1,0,1,0};
 if(name=="TextureDimensions")v={32,32,1,0};
 if(history&&name=="VolumetricFogHistoryParameters")v={probeHistoryWeight,4,0,0};
 if(dispatchProbe&&name=="VolumetricFogInvGridSizeAndNearFade")v={1.f/3,.5f,1.f/probeGridZ,1};
 if(history&&name=="VolumetricFogFrameJitterOffsets")v={.5f,.5f,.5f,0};
 if(name=="EndSplitDistances")v={-1,-1,-1,0};
 if(name=="PhaseScattering"||name=="PhaseContribution"||name=="DensityContribution")v[0]=0;
 if(name=="EnableShadowCasting")v[0]=1;
 if(t.Type==D3D_SVT_UINT||t.Type==D3D_SVT_INT||t.Type==D3D_SVT_BOOL){std::array<unsigned,4> u{};if(name=="ScreenSize")u={2,2,0,0};if(name=="ScreenSizeMin1")u={1,1,0,0};if(name=="VolumetricFogGridSizeAndFlags")u={1,1,16,localLights?32u:0u};if(name=="ClusterSize")u={1,1,1,0};if(dispatchProbe&&name=="VolumetricFogGridSizeAndFlags")u={3,2,probeGridZ,localLights?32u:0u};if(name=="ProbeCase")u[0]=mathCase;if(publication&&(name=="enabled"||name=="volumetricFogEnabled"))u[0]=1;std::memcpy(v.data(),u.data(),16);}
 unsigned size=(t.Class==D3D_SVC_MATRIX_ROWS||t.Class==D3D_SVC_MATRIX_COLUMNS)?16*t.Rows:4*t.Columns;
 for(unsigned i=0;i<(t.Elements?t.Elements:1);++i){unsigned at=offset+i*((size+15)/16*16);if(at+size<=bytes.size())std::memcpy(bytes.data()+at,v.data(),size);}
}
static void Constants(ID3D11ShaderReflection* r){D3D11_SHADER_DESC d{};HR(r->GetDesc(&d));for(unsigned i=0;i<d.ConstantBuffers;++i){auto* c=r->GetConstantBufferByIndex(i);D3D11_SHADER_BUFFER_DESC cd{};HR(c->GetDesc(&cd));if(cd.Type!=D3D_CT_CBUFFER)continue;D3D11_SHADER_INPUT_BIND_DESC b{};HR(r->GetResourceBindingDescByName(cd.Name,&b));if(b.BindPoint==13)continue;std::vector<unsigned char> bytes((cd.Size+15)&~15u);for(unsigned j=0;j<cd.Variables;++j){auto* v=c->GetVariableByIndex(j);D3D11_SHADER_VARIABLE_DESC vd{};HR(v->GetDesc(&vd));Variable(v->GetType(),vd.Name,vd.StartOffset,bytes);}D3D11_BUFFER_DESC bd{};bd.ByteWidth=unsigned(bytes.size());bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA sd{bytes.data(),0,0};Ptr<ID3D11Buffer> cb;HR(device->CreateBuffer(&bd,&sd,&cb));auto* p=cb.Get();if(compute)context->CSSetConstantBuffers(b.BindPoint,1,&p);else context->PSSetConstantBuffers(b.BindPoint,1,&p);}}
struct Consumer{float projection[32]{},inverse[32]{};unsigned config[4]{32,32,32,1},batch[4]{};float source[4]{};unsigned control[4]{1,0,0,0};};
static void Field(bool enabled){Consumer c;for(unsigned k=0;k<2;++k){auto* m=c.projection+k*16;m[0]=1.f/4096;m[5]=1.f/4096;m[12]=.5f-10000.f/4096;m[13]=.5f-20000.f/4096;m[14]=.5f;m[15]=1;if(spatial){m[0]=0; m[8]=.01f; m[12]=-300;}}
 c.control[0]=enabled?1:0;D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(c);b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA sd{&c,0,0};Ptr<ID3D11Buffer> cb;HR(device->CreateBuffer(&b,&sd,&cb));auto* p=cb.Get();if(compute)context->CSSetConstantBuffers(13,1,&p);else context->PSSetConstantBuffers(13,1,&p);
 float tau=-std::log(fieldT)/281474976710656.f;std::vector<float> pixels(1024,tau);if(spatial)for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x)pixels[y*32+x]=(spatial==1?(x<16):(x<8))?tau:0;
 std::vector<D3D11_SUBRESOURCE_DATA> data(64);for(auto& a:data)a={pixels.data(),128,4096};D3D11_TEXTURE2D_DESC t{};t.Width=t.Height=32;t.MipLevels=1;t.ArraySize=64;t.SampleDesc.Count=1;t.Format=DXGI_FORMAT_R32_FLOAT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;Ptr<ID3D11Texture2D> texture;HR(device->CreateTexture2D(&t,data.data(),&texture));Ptr<ID3D11ShaderResourceView> srv;HR(device->CreateShaderResourceView(texture.Get(),nullptr,&srv));auto* raw=srv.Get();if(compute)context->CSSetShaderResources(126,1,&raw);else context->PSSetShaderResources(126,1,&raw);
}
static void Textures(ID3D11ShaderReflection* r){D3D11_SHADER_DESC d{};HR(r->GetDesc(&d));for(unsigned i=0;i<d.BoundResources;++i){D3D11_SHADER_INPUT_BIND_DESC b{};HR(r->GetResourceBindingDesc(i,&b));if(b.Type==D3D_SIT_SAMPLER){D3D11_SAMPLER_DESC s{};s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;s.MaxLOD=D3D11_FLOAT32_MAX;Ptr<ID3D11SamplerState> sampler;HR(device->CreateSamplerState(&s,&sampler));auto* p=sampler.Get();if(compute)context->CSSetSamplers(b.BindPoint,1,&p);else context->PSSetSamplers(b.BindPoint,1,&p);}
 if(b.Type==D3D_SIT_STRUCTURED&&b.BindPoint>=35&&b.BindPoint<=37){
  unsigned stride=b.BindPoint==35?80:(b.BindPoint==36?4:16);std::vector<unsigned char> bytes(stride);if(b.BindPoint==35){float v[20]{.4f,.4f,.4f,1,100,.01f,1,1,0,0,10,1};std::memcpy(bytes.data(),v,80);}if(b.BindPoint==37){unsigned one=1;std::memcpy(bytes.data()+4,&one,4);}D3D11_BUFFER_DESC bd{};bd.ByteWidth=bd.StructureByteStride=stride;bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;bd.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA sd{bytes.data(),0,0};Ptr<ID3D11Buffer> buffer;HR(device->CreateBuffer(&bd,&sd,&buffer));Ptr<ID3D11ShaderResourceView> srv;HR(device->CreateShaderResourceView(buffer.Get(),nullptr,&srv));auto* p=srv.Get();context->CSSetShaderResources(b.BindPoint,1,&p);continue;
 }
 if(b.Type!=D3D_SIT_TEXTURE||b.BindPoint==126)continue;
 std::array<float,4> value{.8f,.8f,.8f,1};std::string n=b.Name;if(n.find("IBLTexture")!=std::string::npos)value={.8f,.01f,.01f,.01f};if(n=="BlurredShadowTexture")value={.1f,.1f,.1f,.1f};if(n=="VBufferA")value={.2f,.3f,.4f,.5f};if(n=="LightScatteringHistory")value={.4f,.4f,.4f,.4f};if(n.find("Depth")!=std::string::npos)value={.8f,.8f,.8f,.8f};std::vector<std::array<float,4>> pixels(4*4*4,value);
 if(depthEdge&&(n=="BlurredShadowTexture"||n=="RaymarchDepthTexture")){for(unsigned y=0;y<4;++y)for(unsigned x=0;x<4;++x){float a=n=="BlurredShadowTexture"?(((x+y)&1)?.9f:.1f):(((x+y)&1)?.8f:.2f);pixels[y*4+x]={a,a,a,a};}}
 Ptr<ID3D11Resource> resource;
 if(b.Dimension==D3D_SRV_DIMENSION_TEXTURE3D){D3D11_TEXTURE3D_DESC t{};t.Width=t.Height=t.Depth=4;t.MipLevels=1;t.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA sd{pixels.data(),64,256};Ptr<ID3D11Texture3D> tex;HR(device->CreateTexture3D(&t,&sd,&tex));HR(tex.As(&resource));}
 else if(b.Dimension==D3D_SRV_DIMENSION_TEXTURE1D){D3D11_TEXTURE1D_DESC t{};t.Width=4;t.MipLevels=t.ArraySize=1;t.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA sd{pixels.data(),64,256};Ptr<ID3D11Texture1D> tex;HR(device->CreateTexture1D(&t,&sd,&tex));HR(tex.As(&resource));}
 else{D3D11_TEXTURE2D_DESC t{};t.Width=t.Height=4;t.MipLevels=t.ArraySize=t.SampleDesc.Count=1;t.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;if(b.Dimension==D3D_SRV_DIMENSION_TEXTURECUBE){t.ArraySize=6;t.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;}if(b.Dimension==D3D_SRV_DIMENSION_TEXTURE2DARRAY)t.ArraySize=3;std::array<D3D11_SUBRESOURCE_DATA,6> data;for(auto& a:data)a={pixels.data(),64,256};Ptr<ID3D11Texture2D> tex;HR(device->CreateTexture2D(&t,data.data(),&tex));HR(tex.As(&resource));}
 Ptr<ID3D11ShaderResourceView> srv;HR(device->CreateShaderResourceView(resource.Get(),nullptr,&srv));auto* p=srv.Get();if(compute)context->CSSetShaderResources(b.BindPoint,1,&p);else context->PSSetShaderResources(b.BindPoint,1,&p);
 }}
static Ptr<ID3D11Resource> output,staging;
static std::array<float,4> Execute(ID3D11ShaderReflection* r,float t,bool enabled,bool solar){fieldT=t;sun=solar;Constants(r);Field(enabled);if(compute)context->Dispatch(1,1,1);else context->Draw(3,0);context->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE m{};HR(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));std::array<float,4> v{};auto* address=static_cast<const unsigned char*>(m.pData);if(!compute)address+=m.RowPitch*2+32;std::memcpy(v.data(),address,engine?4:16);context->Unmap(staging.Get(),0);return v;}
int main(int argc,char** argv){try{Check(argc>=3,"host fixture mode [red]");std::string mode=argv[2];bool red=argc>3;engine=mode=="engine";history=mode=="history";localLights=mode=="froxel-local";compute=engine||history||mode=="froxel"||localLights;analytic=mode=="analytic";spatialApply=mode=="apply-spatial";depthEdge=mode=="apply-edge";if(spatialApply)spatial=1;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));std::ifstream in(argv[1],std::ios::binary);std::vector<char> code((std::istreambuf_iterator<char>(in)),{});Check(!code.empty(),"DXBC missing");Ptr<ID3D11ShaderReflection> r;HR(D3DReflect(code.data(),code.size(),IID_PPV_ARGS(&r)));Textures(r.Get());
 if(compute){Ptr<ID3D11ComputeShader> shader;HR(device->CreateComputeShader(code.data(),code.size(),nullptr,&shader));context->CSSetShader(shader.Get(),nullptr,0);if(engine||history){D3D11_TEXTURE3D_DESC d{};d.Width=d.Height=history?1:32;d.Depth=history?16:1;d.MipLevels=1;d.Format=history?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R32_FLOAT;d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;Ptr<ID3D11Texture3D> a,b;HR(device->CreateTexture3D(&d,nullptr,&a));Ptr<ID3D11UnorderedAccessView> u;HR(device->CreateUnorderedAccessView(a.Get(),nullptr,&u));auto* p=u.Get();context->CSSetUnorderedAccessViews(0,1,&p,nullptr);HR(a.As(&output));d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;HR(device->CreateTexture3D(&d,nullptr,&b));HR(b.As(&staging));}else{D3D11_BUFFER_DESC d{};d.ByteWidth=16;d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.StructureByteStride=16;Ptr<ID3D11Buffer> a,b;HR(device->CreateBuffer(&d,nullptr,&a));Ptr<ID3D11UnorderedAccessView> u;HR(device->CreateUnorderedAccessView(a.Get(),nullptr,&u));auto* p=u.Get();context->CSSetUnorderedAccessViews(1,1,&p,nullptr);HR(a.As(&output));d.BindFlags=d.MiscFlags=d.StructureByteStride=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;HR(device->CreateBuffer(&d,nullptr,&b));HR(b.As(&staging));}}
 else{Ptr<ID3D11PixelShader> shader;HR(device->CreatePixelShader(code.data(),code.size(),nullptr,&shader));context->PSSetShader(shader.Get(),nullptr,0);const char* vs="float4 main(uint i:SV_VertexID):SV_Position{return float4(i==1?3:-1,i==2?3:-1,.5,1);}";Ptr<ID3DBlob> blob,error;HR(D3DCompile(vs,std::strlen(vs),nullptr,nullptr,nullptr,"main","vs_5_0",0,0,&blob,&error));Ptr<ID3D11VertexShader> vertex;HR(device->CreateVertexShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&vertex));context->VSSetShader(vertex.Get(),nullptr,0);context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;Ptr<ID3D11RasterizerState> rs;HR(device->CreateRasterizerState(&rd,&rs));context->RSSetState(rs.Get());D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=4;d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.BindFlags=D3D11_BIND_RENDER_TARGET;Ptr<ID3D11Texture2D> a,b;HR(device->CreateTexture2D(&d,nullptr,&a));Ptr<ID3D11RenderTargetView> v;HR(device->CreateRenderTargetView(a.Get(),nullptr,&v));auto* p=v.Get();context->OMSetRenderTargets(1,&p,nullptr);HR(a.As(&output));d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;HR(device->CreateTexture2D(&d,nullptr,&b));HR(b.As(&staging));D3D11_VIEWPORT vp{0,0,4,4,0,1};context->RSSetViewports(1,&vp);}
 if(mode=="raymarch"){
  auto baseline=Execute(r.Get(),1,false,true),attenuated=Execute(r.Get(),.25f,true,true);double expected=(1-std::exp(-.7))*.6*.6;std::cout<<"NATIVE_SQUARED baseline="<<baseline[0]<<" oracle="<<expected<<'\n';Check(std::abs(baseline[0]-expected)<2e-5,"original native h squared remains in R16 raymarch, not T");Check(std::abs(baseline[0]-attenuated[0])<1e-6,"shared scalar baseline must not consume L4");return 0;
 }
 if(spatialApply){
  auto base=Execute(r.Get(),1,false,true);double noise=52.9829189*std::fmod(2.5*.06711056+2.5*.00583715,1.);noise-=std::floor(noise);double sum=0,loss=0,view=1;
  for(unsigned i=0;i<16;++i){double a=double(i)/16,b=double(i+1)/16;a*=a;b*=b;double t=a+(b-a)*noise;double transmission=std::exp(-.7*(b-a));double w=(1-transmission)*view;sum+=w;if(t<.5)loss+=.75*w;view*=transmission;}
  auto value=Execute(r.Get(),.25f,true,true);double ratio=value[0]/base[0],oracle=1-loss/sum,continuous=1-.75*(1-std::exp(-.35))/(1-std::exp(-.7));std::cout<<"APPLY_STEP ratio="<<ratio<<" discrete_double="<<oracle<<" continuous_double="<<continuous<<'\n';Check(std::isfinite(ratio)&&ratio>=0&&ratio<=1&&std::abs(ratio-oracle)<3e-5,"Apply 16 native-weighted samples match independent double step oracle");Check(std::abs(ratio-continuous)<.07,"16 sample quadrature bounded against continuous step integral");return 0;
 }
 if(mode=="math"){
  for(mathCase=7;mathCase<13;++mathCase){const double fs[]{.009,.011,-.009,-.011,.4,-.4};double f=fs[mathCase-7];spatial=1;auto v=Execute(r.Get(),.25f,true,true);auto q=[&](double u){return std::exp(-std::log(2.)*.01*80*(-std::expm1(-std::log(2.)*f*u))/f);};double expected=1-.75*(1-q(.5))/(1-q(1));std::cout<<"NONZERO_F_STEP F="<<f<<" excluded=10 length=80 actual="<<v[0]<<" independent_double="<<expected<<'\n';Check(std::abs(v[0]-expected)<3e-5,"nonzero positive/negative falloff spatial Q difference oracle");}
  spatial=0;
  for(mathCase=0;mathCase<7;++mathCase){auto v=Execute(r.Get(),.5f,true,true);float expected=mathCase<3?.5f:1.f;std::cout<<"ANALYTIC_MATH case="<<mathCase<<" T="<<v[0]<<" Q="<<v[1]<<'\n';Check(std::isfinite(v[0])&&std::abs(v[0]-expected)<2e-5f,"analytic stable zero/large positive/large negative/empty/nonfinite/zero-weight fallback");if(mathCase==1)Check(std::abs(v[1]-std::exp2(-.001))<1e-6,"large positive falloff log oracle");if(mathCase==2)Check(v[1]==0,"large negative falloff bounded zero Q without overflow");}
  std::cout<<"ANALYTIC_MATH_GREEN=PASS\n";return 0;
 }
 auto full=Execute(r.Get(),1,false,true),ambient=Execute(r.Get(),1,false,false),neutral=Execute(r.Get(),1,true,true),half=Execute(r.Get(),.5f,true,true),quarter=Execute(r.Get(),.25f,true,true),ambientHalf=Execute(r.Get(),.5f,true,false);if(engine){ambient={};ambientHalf={};}std::cout<<mode<<" full="<<full[0]<<" ambient="<<ambient[0]<<" half="<<half[0]<<" quarter="<<quarter[0]<<" alpha="<<full[3]<<'\n';Check(full[0]-ambient[0]>1e-5f,"nonzero actual solar fixture required");if(mode=="apply-ibl")Check(ambient[0]>1e-4f,"IBL fixture must be nonzero, not a vacuous isolation check");bool correct=true;for(unsigned i=0;i<(engine?1u:3u);++i){Check(std::abs(neutral[i]-full[i])<2e-5f,"T1 neutral");correct&=std::abs(half[i]-(ambient[i]+.5f*(full[i]-ambient[i])))<2e-5f;correct&=std::abs(quarter[i]-(ambient[i]+.25f*(full[i]-ambient[i])))<2e-5f;Check(std::abs(ambientHalf[i]-ambient[i])<2e-5f,"environment/emissive unchanged");}if(analytic)Check(std::abs(half[3]-full[3])<1e-7f&&full[3]>0,"fog opacity preserved and nonzero");if(red){Check(!correct&&std::abs(half[0]-full[0])<1e-6f,"executable baseline must miss T");std::cout<<"SCATTERING_BEHAVIOR_RED=PASS\n";}else{Check(correct,"actual solar T1/.5/.25 exactly once");std::cout<<"SCATTERING_BEHAVIOR_GREEN=PASS\n";
 if(mode=="apply"){Check(std::abs(full[0]/.6f-.1f)<1e-6&&std::abs(half[0]/.6f-.05f)<1e-6,"B differs from S: B=.1, S=.503414696209, T=.5 gives Bsun=.05 not max(B-D,0)");}
 if(depthEdge){Check(full[0]>.4f,"depth-edge fixture has distinct upsampled blurred baseline");double ratio=(half[0]-ambient[0])/(full[0]-ambient[0]);Check(std::isfinite(ratio)&&ratio>=0&&ratio<=1,"depth-edge solar ratio remains finite and bounded");std::cout<<"APPLY_DEPTH_EDGE=PASS ratio="<<ratio<<" B="<<full[0]/.6f<<'\n';}
 if(mode=="froxel-local"){localLights=false;auto without=Execute(r.Get(),1,false,false);Check(ambient[0]-without[0]>1e-4f,"local lighting nonzero and independently isolated");std::cout<<"LOCAL_LIGHT_INVARIANCE=PASS local="<<ambient[0]-without[0]<<" sky/emissive="<<without[0]<<'\n';}
 if(history){double current=.09+.6*.2/(4*3.141592653589793);Check(std::abs(full[0]-(.8*.4+.2*current))<2e-5,"actual history entry retains original h weight");Check(std::abs(half[0]-(.8*.4+.2*(.09+.5*(current-.09))))<2e-5,"moving T step mixes old processed fog, permits trailing");Check(half[0]>.3,"history tail is deliberately not continually suppressed");std::cout<<"ACTUAL_TEMPORAL_ENTRY=PASS h=.8 original processed history plus current T step\n";}
 if(analytic){
  spatial=1;auto step=Execute(r.Get(),.25f,true,true);double qHalf=std::exp(-.01*50*std::log(2.)*std::log(2.)),qEnd=std::exp(-.01*100*std::log(2.)*std::log(2.));double expected=1-.75*(1-qHalf)/(1-qEnd);double ratio=(step[0]-ambient[0])/(full[0]-ambient[0]);std::cout<<"ANALYTIC_STEP actual="<<ratio<<" oracle="<<expected<<'\n';Check(std::abs(ratio-expected)<2e-4,"analytic half-path Q integral oracle, not endpoint");
  exclude=50;spatial=2;auto excludedFull=Execute(r.Get(),1,false,true),excluded=Execute(r.Get(),.25f,true,true);Check(std::abs(excluded[0]-excludedFull[0])<2e-5f,"shadow in excluded segment must not attenuate remaining fog");
  spatial=0;exclude=0;
 }
 }return 0;}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
