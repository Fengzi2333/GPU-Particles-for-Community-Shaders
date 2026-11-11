// Test-only WARP root draw host. No production upload/readback paths are changed.
#define NOMINMAX
#include <algorithm>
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
template<class T> using Ptr = ComPtr<T>;
static void HR(HRESULT h){if(FAILED(h))throw std::runtime_error("HRESULT="+std::to_string(unsigned(h)));}
static void Check(bool ok,const std::string& s){if(!ok)throw std::runtime_error(s);}
static Ptr<ID3D11Device> device;
static Ptr<ID3D11DeviceContext> context;
static float probeLit=1,probeStrength=1,nativeShadow=1;
static bool nativeEnabled=false,largeCamera=false,invalidField=false,invalidTau=false,invalidNan=false;
static bool gpu=false,unlit=false,spatial=false,waterSpatial=false,preview=false,reflectionPass=false,vegetation=false,refractionPass=false;
static std::string leaf(std::string s){auto p=s.rfind("::");return p==std::string::npos?s:s.substr(p+2);}
static void Variable(ID3D11ShaderReflectionType* type,const std::string& path,unsigned offset,std::vector<unsigned char>& bytes,bool sun){
 D3D11_SHADER_TYPE_DESC t{};HR(type->GetDesc(&t));
 if(t.Members){for(unsigned i=0;i<t.Members;++i){auto* m=type->GetMemberTypeByIndex(i);D3D11_SHADER_TYPE_DESC d{};HR(m->GetDesc(&d));Variable(m,path+"."+type->GetMemberTypeName(i),offset+d.Offset,bytes,sun);}return;}
 auto n=leaf(path);auto p=n.rfind('.');if(p!=std::string::npos)n=n.substr(p+1);
 std::array<float,16> v{};
 if(t.Class==D3D_SVC_MATRIX_ROWS||t.Class==D3D_SVC_MATRIX_COLUMNS){for(unsigned i=0;i<4;++i)v[i*4+i]=1;}
 if(n=="DirLightColor"||n=="SunColor")v={sun?.6f:0,sun?.6f:0,sun?.6f:0,1};
 if(n=="DLightColor"){float input=(sun?.6f:0)+.056419f;v={input,input,input,1};}
 if(n=="DirLightDirection"||n=="SunDir")v={0,0,vegetation?-1.f:1.f,1};
 if(n=="AmbientColor")v={.2f,.2f,.2f,1};
 if(n=="AmbientSHR"||n=="AmbientSHG"||n=="AmbientSHB")v={.2f,0,0,0};
 if(n=="DirectionalAmbient")v={0,0,0,.2f,0,0,0,.2f,0,0,0,.2f};
 if(n=="CameraPosAdjust")v=largeCamera?std::array<float,16>{1e9f,1e9f,1e9f,0}:std::array<float,16>{10000,20000,30000,0};
 if(n=="BufferDim")v={4,4,.25f,.25f};
 if(n=="FrameParams"||n=="DynamicResolutionParams1"||n=="DynamicResolutionParams2"||n=="MaterialObjectRGBScale"||n=="ColourOutputClamp"||n=="TintColor"||n=="ColorScale"||n=="BaseColor"||n=="HDRData")v={1,1,1,1};
 if(n=="MaterialData")v={1,1,1,1};
 if(n=="FogNearColor")v={0,0,0,1};
 if(n=="CameraData")v={1,10000,1,1};
 if(n=="SpecularColor")v={.1f,.1f,.1f,8};
 if(n=="PBRParams1")v={1,0,.1f,0};
 if(n=="PBRParams2")v={.2f,.2f,.2f,.2f};
 if(n=="LightingEffectParams")v={1,2,0,0};
 if(n=="DeepColor"||n=="ShallowColor"){float input=(sun?.6f:0)+.056419f;v={input,input,input,1};}
 if(n=="VarAmounts")v={8,1,refractionPass?.5f:1.f,0};
 if(n=="LightPos")v={0,0,1,10};
 if(n=="LightColor")v={.1f,.1f,.1f,1};
 if(refractionPass && n=="VPOSOffset")v={.25f,.25f,0,0};
 if(refractionPass && n=="FogParam")v={0,0,1,1};
 if(n=="EnableTerrainShadow"){unsigned u=1;std::memcpy(v.data(),&u,4);}
 if(path.find("terraOccSettings")!=std::string::npos&&n=="Offset")v={.5f,.5f,0,0};
 if(n=="FresnelRI")v={.1f,1,8,0};
 if(n=="WaterParams"||n=="DepthControl")v={1,1,1,1};
 if(path.find("cloudShadowsSettings")!=std::string::npos&&n=="Opacity")v[0]=.5f;
 if(n=="BasicGrassBrightness"||n=="MidLODBrightness"||n=="FarLODBrightness"||n=="LODTerrainBrightness"||n=="LODObjectBrightness"||n=="LODTerrainGamma"||n=="LODObjectGamma")v={1,0,0,0};
 if(n=="BaseColorScale"||n=="LightingInfluence")v={1,1,1,1};
 if(n=="PropertyColor")v={.1f,.1f,.1f,1};
 if(n=="ProbeLit")v[0]=probeLit;
 if(n=="ProbeStrength")v[0]=probeStrength;
 if(n=="ProbeAbsolutePosition")v=largeCamera?std::array<float,16>{1,2,3}:std::array<float,16>{10000.025f,20000.025f,29999};
 if(n=="HasDirectionalShadows"){unsigned u=nativeEnabled?1:0;std::memcpy(v.data(),&u,4);}
 if(unlit && (n=="EnableRain"||n=="Enable"||n=="EnableRaindrops")){unsigned u=1;std::memcpy(v.data(),&u,4);}
 if(n=="EmitColor")v={.1f,.1f,.1f,0};
 if(n=="NumLightNumShadowLight")v={1,0,0,0};
 if(n=="PointLightPosition")v={0,0,1,10};
 if(n=="PointLightColor")v={.1f,.1f,.1f,1};
 if(n=="PLightColorR"||n=="PLightColorG"||n=="PLightColorB")v={.025f,.025f,.025f,.025f};
 if(n=="ExtraShaderDescriptor"){unsigned u=preview?0:(reflectionPass?2:1);std::memcpy(v.data(),&u,4);}
 unsigned count=t.Elements?t.Elements:1;
 unsigned size=(t.Class==D3D_SVC_MATRIX_ROWS||t.Class==D3D_SVC_MATRIX_COLUMNS)?16*t.Rows:4*t.Columns;
 for(unsigned i=0;i<count;++i){unsigned at=offset+i*((size+15)/16*16);if(at+size<=bytes.size())std::memcpy(bytes.data()+at,v.data(),size);}
}
static void BindConstants(ID3D11ShaderReflection* reflection,bool sun){
 D3D11_SHADER_DESC desc{};HR(reflection->GetDesc(&desc));
 for(unsigned i=0;i<desc.ConstantBuffers;++i){auto* cb=reflection->GetConstantBufferByIndex(i);D3D11_SHADER_BUFFER_DESC d{};HR(cb->GetDesc(&d));if(d.Type!=D3D_CT_CBUFFER)continue;D3D11_SHADER_INPUT_BIND_DESC binding{};HR(reflection->GetResourceBindingDescByName(d.Name,&binding));if(binding.BindPoint==13)continue;Check(binding.BindPoint<14,"reflected constant buffer slot out of range");
 std::vector<unsigned char> data((d.Size+15)&~15u);
 for(unsigned j=0;j<d.Variables;++j){auto* var=cb->GetVariableByIndex(j);D3D11_SHADER_VARIABLE_DESC vd{};HR(var->GetDesc(&vd));Variable(var->GetType(),vd.Name,vd.StartOffset,data,sun);}
 D3D11_BUFFER_DESC b{};b.ByteWidth=unsigned(data.size());b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA init{data.data(),0,0};Ptr<ID3D11Buffer> buffer;HR(device->CreateBuffer(&b,&init,&buffer));auto* raw=buffer.Get();context->PSSetConstantBuffers(binding.BindPoint,1,&raw);
 }
}
struct Consumer {float projection[32]{};float inverse[32]{};unsigned config[4]{32,32,32,1};unsigned batch[4]{};float source[4]{};unsigned control[4]{1,0,0,0};};
static void BindField(float transmittance,bool enabled){
 Consumer constants;float scale=waterSpatial?128.f:4096.f;for(unsigned c=0;c<2;++c){auto* m=constants.projection+16*c;m[0]=1.f/scale;m[5]=1.f/4096;m[12]=.5f-10000.f/scale;m[13]=.5f-20000.f/4096;m[14]=.5f;m[15]=1;}
 if(largeCamera){for(unsigned c=0;c<2;++c){auto* m=constants.projection+16*c;m[0]=1;m[5]=1;m[12]=-.5f;m[13]=-1.5f;}}
 if(invalidField&&!invalidTau&&!invalidNan)constants.config[0]=0;
 constants.control[0]=enabled?1:0;
 D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(constants);b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA cbdata{&constants,0,0};Ptr<ID3D11Buffer> buffer;HR(device->CreateBuffer(&b,&cbdata,&buffer));auto* cb=buffer.Get();context->PSSetConstantBuffers(13,1,&cb);
 float tau=-std::log(transmittance)/281474976710656.f;
 if(invalidTau)tau=-1;if(invalidNan)tau=std::nanf("");
 std::vector<float> pixels(32*32,tau);if(spatial)for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x)pixels[y*32+x]*=.25f+.75f*(x+.5f)/32;
 std::vector<D3D11_SUBRESOURCE_DATA> data(64);for(auto& s:data)s={pixels.data(),128,4096};
 D3D11_TEXTURE2D_DESC t{};t.Width=t.Height=32;t.MipLevels=1;t.ArraySize=64;t.Format=DXGI_FORMAT_R32_FLOAT;t.SampleDesc.Count=1;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;Ptr<ID3D11Texture2D> texture;HR(device->CreateTexture2D(&t,data.data(),&texture));Ptr<ID3D11ShaderResourceView> srv;HR(device->CreateShaderResourceView(texture.Get(),nullptr,&srv));auto* raw=srv.Get();context->PSSetShaderResources(126,1,&raw);
}
static void BindTextures(ID3D11ShaderReflection* reflection){
 D3D11_SHADER_DESC desc{};HR(reflection->GetDesc(&desc));
 for(unsigned i=0;i<desc.BoundResources;++i){D3D11_SHADER_INPUT_BIND_DESC b{};HR(reflection->GetResourceBindingDesc(i,&b));
 if(b.Type==D3D_SIT_SAMPLER){D3D11_SAMPLER_DESC s{};s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;s.MaxLOD=D3D11_FLOAT32_MAX;Ptr<ID3D11SamplerState> state;HR(device->CreateSamplerState(&s,&state));auto* p=state.Get();context->PSSetSamplers(b.BindPoint,1,&p);}
 if(b.Type==D3D_SIT_STRUCTURED && b.BindPoint==98){
 std::array<float,68> light{};for(unsigned c=0;c<2;++c){light[c*16+12]=.5f;light[c*16+13]=.5f;light[c*16+14]=.5f;light[c*16+15]=1;}
 light[64]=light[65]=10000;D3D11_BUFFER_DESC bd{};bd.ByteWidth=272;bd.BindFlags=D3D11_BIND_SHADER_RESOURCE;bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;bd.StructureByteStride=272;D3D11_SUBRESOURCE_DATA sd{light.data(),0,0};Ptr<ID3D11Buffer> buffer;HR(device->CreateBuffer(&bd,&sd,&buffer));Ptr<ID3D11ShaderResourceView> view;HR(device->CreateShaderResourceView(buffer.Get(),nullptr,&view));auto* p=view.Get();context->PSSetShaderResources(98,1,&p);continue;}
 if(b.Type!=D3D_SIT_TEXTURE||b.BindPoint==126)continue;
 Check(b.Dimension==D3D_SRV_DIMENSION_TEXTURE2D||b.Dimension==D3D_SRV_DIMENSION_TEXTURECUBE,"fixture requires explicit resource adapter: "+std::string(b.Name));
 std::array<float,4> value{.8f,.8f,.8f,1};std::string name=b.Name;if(name.find("Normal")!=std::string::npos)value={.5f,.5f,1,1};if(name.find("Glow")!=std::string::npos)value={.1f,.1f,.1f,1};if(name.find("RMAOS")!=std::string::npos)value={1,0,1,.1f};if(name.find("ShadowMask")!=std::string::npos)value={1,1,1,1};
 if(b.BindPoint==18)value=nativeShadow>=1?std::array<float,4>{1,1,0,0}:std::array<float,4>{nativeShadow<=0?-1e20f:0,nativeShadow<=0?0:.25f,0,0};
 std::vector<std::array<float,4>> pixels(16,value);
 D3D11_TEXTURE2D_DESC t{};t.Width=t.Height=4;t.MipLevels=t.ArraySize=t.SampleDesc.Count=1;t.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;if(b.Dimension==D3D_SRV_DIMENSION_TEXTURECUBE){t.ArraySize=6;t.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;}
 std::array<D3D11_SUBRESOURCE_DATA,6> data;for(auto& s:data)s={pixels.data(),64,256};Ptr<ID3D11Texture2D> texture;HR(device->CreateTexture2D(&t,data.data(),&texture));Ptr<ID3D11ShaderResourceView> view;HR(device->CreateShaderResourceView(texture.Get(),nullptr,&view));auto* p=view.Get();context->PSSetShaderResources(b.BindPoint,1,&p);
 }
}
static std::array<float,4> Draw(ID3D11ShaderReflection* reflection,float t,bool enabled,bool sun){
 BindTextures(reflection);BindConstants(reflection,sun);BindField(t,enabled);context->Draw(3,0);
 Ptr<ID3D11RenderTargetView> target;context->OMGetRenderTargets(1,&target,nullptr);Ptr<ID3D11Resource> resource;target->GetResource(&resource);Ptr<ID3D11Texture2D> texture;HR(resource.As(&texture));D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Ptr<ID3D11Texture2D> staging;HR(device->CreateTexture2D(&d,nullptr,&staging));context->CopyResource(staging.Get(),texture.Get());D3D11_MAPPED_SUBRESOURCE mapped{};HR(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));std::array<float,4> value;std::memcpy(value.data(),static_cast<char*>(mapped.pData)+mapped.RowPitch*2+32,16);context->Unmap(staging.Get(),0);return value;
}
int main(int argc,char** argv){try{
 std::cout.precision(9);
 Check(argc>=2,"usage: host fixture.bin [red]");bool red=argc>2;std::string fixture=argv[1];gpu=fixture.find("gpu")!=std::string::npos;unlit=fixture.find("unlit")!=std::string::npos;spatial=fixture.find("spatial")!=std::string::npos;waterSpatial=fixture.find("water-spatial")!=std::string::npos;nativeEnabled=fixture.find("vsm")!=std::string::npos;preview=fixture.find("preview")!=std::string::npos;reflectionPass=fixture.find("reflection")!=std::string::npos;vegetation=fixture.find("vegetation")!=std::string::npos;refractionPass=fixture.find("refraction")!=std::string::npos;
 HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
 std::ifstream file(argv[1],std::ios::binary);std::vector<char> code((std::istreambuf_iterator<char>(file)),{});Check(!code.empty(),"missing DXBC");Ptr<ID3D11PixelShader> shader;HR(device->CreatePixelShader(code.data(),code.size(),nullptr,&shader));context->PSSetShader(shader.Get(),nullptr,0);Ptr<ID3D11ShaderReflection> reflection;HR(D3DReflect(code.data(),code.size(),IID_PPV_ARGS(&reflection)));BindTextures(reflection.Get());
 const char* vs="float4 main(uint i:SV_VertexID):SV_Position{return float4(i==1?3:-1,i==2?3:-1,.5,1);}";Ptr<ID3DBlob> vb,error;HR(D3DCompile(vs,std::strlen(vs),nullptr,nullptr,nullptr,"main","vs_5_0",0,0,&vb,&error));Ptr<ID3D11VertexShader> vertex;HR(device->CreateVertexShader(vb->GetBufferPointer(),vb->GetBufferSize(),nullptr,&vertex));context->VSSetShader(vertex.Get(),nullptr,0);context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.DepthClipEnable=TRUE;Ptr<ID3D11RasterizerState> rasterState;HR(device->CreateRasterizerState(&raster,&rasterState));context->RSSetState(rasterState.Get());
 D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=4;d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.BindFlags=D3D11_BIND_RENDER_TARGET;Ptr<ID3D11Texture2D> output;HR(device->CreateTexture2D(&d,nullptr,&output));Ptr<ID3D11RenderTargetView> target;HR(device->CreateRenderTargetView(output.Get(),nullptr,&target));auto* raw=target.Get();context->OMSetRenderTargets(1,&raw,nullptr);D3D11_VIEWPORT viewport{0,0,4,4,0,1};context->RSSetViewports(1,&viewport);
 if(fixture.find("api-")!=std::string::npos){
 largeCamera=fixture.find("large")!=std::string::npos;invalidField=fixture.find("invalid")!=std::string::npos;
 invalidTau=fixture.find("invalid-tau")!=std::string::npos;invalidNan=fixture.find("invalid-nan")!=std::string::npos;
 nativeEnabled=fixture.find("vsm")!=std::string::npos && !largeCamera;
 const float transmittance[]={1,.5f,.25f,1e-12f};
 const float products[][4]={{0,0,0,0},{.5f,.25f,.125f,5e-13f},{1,.5f,.25f,1e-12f}};
 const float natives[]={0,.5f,1}, detailed[]={0,.375f,1};
 for(unsigned ni=0;ni<3;++ni){nativeShadow=natives[ni];for(unsigned ti=0;ti<4;++ti){
 auto value=Draw(reflection.Get(),transmittance[ti],true,true);
 float wantT=invalidField?1:transmittance[ti];float wantNative=nativeEnabled?natives[ni]:1;
 float wantLighting=invalidField?wantNative:(nativeEnabled?products[ni][ti]:transmittance[ti]);
 float wantDetailed=nativeEnabled?detailed[ni]:1;
 std::cout<<"API T="<<transmittance[ti]<<" native="<<wantNative<<" values="<<value[0]<<","<<value[1]<<","<<value[2]<<","<<value[3]<<'\n';
 auto close=[](float a,float b){return std::isfinite(a)&&std::abs(a-b)<=std::max(1e-30f,std::abs(b)*3e-5f);};
 Check(close(value[0],wantT),"literal T-only including tiny T and invalid field");
 Check(close(value[1],largeCamera?1:wantT),"world opt-in uses matching pass offset once");
 Check(close(value[2],wantLighting),"literal native*T exactly once with original absolute input");
 Check(close(value[3],wantDetailed),"literal detailed shadow remains native-only");
 auto disabled=Draw(reflection.Get(),transmittance[ti],false,true);
 Check(close(disabled[0],1)&&close(disabled[1],1)&&close(disabled[2],wantNative)&&close(disabled[3],wantDetailed),"L4 off retains native-only contract");
 }}context->ClearState();context->Flush();std::cout<<"API_LITERAL_GREEN=PASS\n";return 0;}
 if(spatial){
 float n=52.9829189f*std::fmod(2.5f*.06711056f+2.5f*.00583715f,1.f);n-=std::floor(n);
 for(float trans:{1.f,.5f,.25f}){auto value=Draw(reflection.Get(),trans,true,true);Check(std::abs(value[3]-n)<2e-5f,"actual sampling noise matches independent pixel oracle");
 auto at=[&](float x){float u=.5f+x/(waterSpatial?128.f:4096.f);if(u<0||u>1)return 1.f;float pixel=std::max(0.f,std::min(31.f,u*32-.5f));float t=std::pow(trans,.25f+.75f*(pixel+.5f)/32);float edge=std::min(1.f,std::min(u,1-u)*8);float w=edge*edge*(3-2*edge);return (1-w)*(1-w)+(2*w-w*w)*t;};
 unsigned samples=waterSpatial?4:8;float average=0;for(unsigned i=0;i<samples;++i){float t=(i+n)/samples;float x=waterSpatial?64-128*t:-1536+2050*t;average+=at(x)/samples;}
 float expected=waterSpatial?average:.056419f+.6f*average;
 std::cout<<"SPATIAL T="<<trans<<" actual="<<value[0]<<" expected="<<expected<<" nativeOut="<<value[1]<<" sun="<<value[2]<<'\n';
 Check(std::abs(value[0]-expected)<3e-5f,"actual complete spatial consumer samples every path position exactly once");
 if(waterSpatial){Check(std::abs(value[1]-1)<1e-6f,"water native surface out excludes path T");Check(std::abs(value[2]-.6f*(1-std::exp(-1.f))*at(-32))<3e-5f,"water sun samples actual surface, not last path endpoint");}
 }context->ClearState();context->Flush();std::cout<<"SPATIAL_ACTUAL_FUNCTION_GREEN=PASS\n";return 0;}
 for(float native: (gpu?std::vector<float>{0,.5f,1}:std::vector<float>{1}))for(float strength:(gpu?std::vector<float>{0,.5f,1}:std::vector<float>{1}))for(float lit:(gpu?std::vector<float>{0,1}:std::vector<float>{1})){
 nativeShadow=native;probeStrength=strength;probeLit=lit;
 auto full=Draw(reflection.Get(),1,false,true),ambient=Draw(reflection.Get(),1,false,false);
 auto neutral=Draw(reflection.Get(),1,true,true),half=Draw(reflection.Get(),.5f,true,true),quarter=Draw(reflection.Get(),.25f,true,true),ambientHalf=Draw(reflection.Get(),.5f,true,false);
 for(unsigned i=0;i<3;++i)Check(std::abs(neutral[i]-full[i])<2e-5f,"valid T1 is exactly native baseline");
 std::cout<<argv[1]<<" root full="<<full[0]<<" ambient="<<ambient[0]<<" half="<<half[0]<<" quarter="<<quarter[0]<<" ambientHalf="<<ambientHalf[0]<<'\n';
 Check(std::isfinite(full[0])&&((gpu||unlit)?full[0]-ambient[0]>=-1e-6f:full[0]-ambient[0]>1e-4f),"fixture has nonzero actual directional contribution");
 // Native 0 uses finite synthetic moments (-1e20,0): the actual VSM d*d overflows
 // to +infinity, giving an exact zero bound. Native .5 uses moments (0,.25).
 float n=nativeEnabled?native:1;
 float factor1=1-strength+strength*n, factorHalf=gpu?(factor1>0?(1-strength+strength*n*.5f)/factor1:0):.5f, factorQuarter=gpu?(factor1>0?(1-strength+strength*n*.25f)/factor1:0):.25f;
 if(preview){factorHalf=1;factorQuarter=1;}
 bool correct=true;for(unsigned i=0;i<3;++i){correct&=std::abs(half[i]-(ambient[i]+factorHalf*(full[i]-ambient[i])))<2e-4f;correct&=std::abs(quarter[i]-(ambient[i]+factorQuarter*(full[i]-ambient[i])))<2e-4f;correct&=std::abs(ambientHalf[i]-ambient[i])<2e-4f;}
 if(gpu){Check(std::abs(full[3]-(strength>0?n:1))<1e-4f,"real VSM native input fixture");if(!red)Check(std::abs(half[3]-(strength>0?n*.5f:1))<1e-4f,"real particle center native*T exactly once");std::cout<<"GPU lit="<<lit<<" strength="<<strength<<" native="<<n<<" expectedShadowFactorHalf="<<(1-strength+strength*n*.5f)<<'\n';}
 if(red){Check(!correct&&std::abs(half[0]-full[0])<1e-5f,"baseline must compile, execute and miss actual consumer T");std::cout<<"ACTUAL_CONSUMER_BASELINE_BEHAVIOR_RED=PASS\n";}else{Check(correct,"actual root directional T1/.5/.25 and ambient invariance");std::cout<<"ACTUAL_CONSUMER_GREEN=PASS\n";}
 }
 context->ClearState();context->Flush();std::cout.flush();
 return 0;
 }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
