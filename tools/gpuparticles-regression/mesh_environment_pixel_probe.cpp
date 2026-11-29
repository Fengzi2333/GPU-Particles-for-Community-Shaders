// Test-only actual MeshRenderPS execution. Existing D3D utilities remain read-only.
#define main UnusedGeometryProbeMain
#include "mesh_render_probe.cpp"
#undef main
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <d3d11sdklayers.h>
#include <iomanip>
#include <map>
#include <algorithm>

struct Vec { double x,y,z; double operator[](unsigned i)const{return (&x)[i];} };
static Vec unit(Vec a){double l=std::sqrt(a.x*a.x+a.y*a.y+a.z*a.z);return {a.x/l,a.y/l,a.z/l};}
static double dot(Vec a,Vec b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static Vec cross(Vec a,Vec b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static double luma(Vec v){return .2125*v.x+.7154*v.y+.0721*v.z;}
static Vec cubeValue(unsigned face,double mip,bool full){
 Vec a{(8+2*face+mip)/64.,(12+face+2*mip)/64.,(16+3*face+mip)/64.};
 if(full){a.x+=(4+face+mip)/64.;a.y+=(6+2*face+mip)/64.;a.z+=(3+face+2*mip)/64.;}return a;
}
// Independent double reference of the public Lazarov approximation, not a shader oracle.
static std::array<double,2> envBRDF(double rough,double nv){double x=1-rough,y=.0425-.0275*rough,z=1.04-.572*rough,w=.022*rough-.04;double a=std::min(x*x,std::exp2(-9.28*nv))*x+y;return {-1.04*a+z,1.04*a+w};}
static Vec materialWorking(bool ll){Vec base{.2,.4,.6};if(!ll){base.x=std::pow(base.x,1/2.2);base.y=std::pow(base.y,1/2.2);base.z=std::pow(base.z,1/2.2);}return base;}
static const Vec ambient{.8,.9,1.1};
static Vec specularReference(unsigned face,double rough,double nv,bool ll,unsigned mode){
 Vec base=cubeValue(face,8*rough,false),full=cubeValue(face,8*rough,true),lastBase=cubeValue(face,8,false),lastFull=cubeValue(face,8,true);
 auto ab=envBRDF(rough,nv);Vec f0=materialWorking(ll),result{};double norm=ll?1:.65,scale=ll?1:.65;
 for(unsigned i=0;i<3;i++){
  double irradiance;
  if(mode==2){ // IBL disabled: normalized t30 fallback, not t31 or sky difference.
   double value=full[i]/luma(lastFull)*luma(ambient)*norm;
   irradiance=ll?value:std::pow(value,1.6);
  }else{
   double env=base[i]/luma(lastBase)*luma(ambient)*norm;
   double sky=std::max(0.,full[i]-base[i]);
   irradiance=(ll?env:std::pow(env,1.6))*.7;
   if(mode==0)irradiance+=(ll?sky:std::pow(sky,1.6))*.4;
  }
  (&result.x)[i]=(f0[i]*ab[0]+ab[1])*irradiance*scale;
 }
 return result;
}
static void require(bool value,const std::string& label){++assertions;if(!value)throw std::runtime_error(label);}
static void expect(double actual,double expected,const std::string& label){++assertions;double tolerance=3e-5+8e-4*std::abs(expected);if(!std::isfinite(actual)||std::abs(actual-expected)>tolerance)throw std::runtime_error(label+" actual="+std::to_string(actual)+" expected="+std::to_string(expected));}
struct Field {unsigned slot,offset,size;};
struct Reflection {
 ComPtr<ID3D11ShaderReflection> shader;std::ofstream fields;
 Reflection(const std::vector<char>&bytes,const std::string&out):fields(out+"/reflection.csv"){hr(D3DReflect(bytes.data(),bytes.size(),IID_PPV_ARGS(&shader)));fields<<"variable,member,slot,offset,size\n";}
 Field find(const char* variable,const char* member=nullptr){D3D11_SHADER_DESC sd{};hr(shader->GetDesc(&sd));for(unsigned i=0;i<sd.ConstantBuffers;i++){auto*cb=shader->GetConstantBufferByIndex(i);D3D11_SHADER_BUFFER_DESC cbd{};hr(cb->GetDesc(&cbd));D3D11_SHADER_INPUT_BIND_DESC binding{};hr(shader->GetResourceBindingDescByName(cbd.Name,&binding));for(unsigned j=0;j<cbd.Variables;j++){auto*v=cb->GetVariableByIndex(j);D3D11_SHADER_VARIABLE_DESC d{};hr(v->GetDesc(&d));if(std::string(d.Name).find(variable)==std::string::npos)continue;unsigned offset=d.StartOffset,size=d.Size;if(member){D3D11_SHADER_TYPE_DESC md{};hr(v->GetType()->GetMemberTypeByName(member)->GetDesc(&md));offset+=md.Offset;size=4;}fields<<variable<<','<<(member?member:"")<<','<<binding.BindPoint<<','<<offset<<','<<size<<'\n';return {binding.BindPoint,offset,size};}}throw std::runtime_error(std::string("Reflection field missing: ")+variable+(member?member:""));}
};
struct Constants {
 D3D&g;std::array<std::vector<unsigned>,14>data;std::array<ComPtr<ID3D11Buffer>,14>buffers;
 Constants(D3D&device):g(device){for(auto&v:data)v.resize(16384);}
 template<class T>void set(Field field,const T&v){if(field.slot>=14||field.offset+sizeof(T)>65536)throw std::runtime_error("Bad reflected field");std::memcpy(reinterpret_cast<char*>(data[field.slot].data())+field.offset,&v,sizeof(T));}
 void flush(unsigned slot){if(!buffers[slot])buffers[slot]=g.buffer(data[slot].data(),65536,D3D11_BIND_CONSTANT_BUFFER);else g.c->UpdateSubresource(buffers[slot].Get(),0,nullptr,data[slot].data(),0,0);auto*b=buffers[slot].Get();g.c->PSSetConstantBuffers(slot,1,&b);}
};
static ComPtr<ID3D11ShaderResourceView> makeCube(D3D&g,bool full){
 std::array<std::vector<F>,54>pixels;std::array<D3D11_SUBRESOURCE_DATA,54>init{};
 for(unsigned face=0;face<6;face++)for(unsigned mip=0;mip<9;mip++){unsigned n=256u>>mip,sub=mip+face*9;Vec c=cubeValue(face,mip,full);pixels[sub].assign(n*n,F{float(c.x),float(c.y),float(c.z),1});init[sub]={pixels[sub].data(),n*16,n*n*16};}
 D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=256;d.ArraySize=6;d.MipLevels=9;d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_IMMUTABLE;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;d.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;ComPtr<ID3D11Texture2D>texture;hr(g.d->CreateTexture2D(&d,init.data(),&texture));ComPtr<ID3D11ShaderResourceView>view;hr(g.d->CreateShaderResourceView(texture.Get(),nullptr,&view));return view;
}
static ComPtr<ID3D11ShaderResourceView> makePrefix(D3D&g){
 std::vector<float>pixels(16*16,float(std::log(4.)/281474976710656.));std::array<D3D11_SUBRESOURCE_DATA,16>init;for(auto&i:init)i={pixels.data(),16*4,16*16*4};D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=16;d.ArraySize=16;d.MipLevels=1;d.Format=DXGI_FORMAT_R32_FLOAT;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_IMMUTABLE;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;ComPtr<ID3D11Texture2D>texture;hr(g.d->CreateTexture2D(&d,init.data(),&texture));ComPtr<ID3D11ShaderResourceView>view;hr(g.d->CreateShaderResourceView(texture.Get(),nullptr,&view));return view;
}
int main(int argc,char**argv)try{
 if(argc!=4)throw std::runtime_error("usage: mesh_environment_pixel_probe PS.bin fixture-VS.bin new-output-directory");std::string out=argv[3];auto psBytes=load(argv[1]),vsBytes=load(argv[2]);D3D g;
 ComPtr<ID3D11Device>debugDevice;ComPtr<ID3D11DeviceContext>debugContext;D3D_FEATURE_LEVEL level;HRESULT debugResult=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&debugDevice,&level,&debugContext);if(SUCCEEDED(debugResult)){g.d=debugDevice;g.c=debugContext;}
 ComPtr<ID3D11InfoQueue>queue;g.d.As(&queue);std::ofstream debug(out+"/d3d-debug.txt");debug<<"WARP debug device HRESULT="<<std::hex<<unsigned(debugResult)<<std::dec<<" (SDK-component-missing fallback allowed)\n";
 ComPtr<ID3D11PixelShader>ps;ComPtr<ID3D11VertexShader>vs;hr(g.d->CreatePixelShader(psBytes.data(),psBytes.size(),nullptr,&ps));hr(g.d->CreateVertexShader(vsBytes.data(),vsBytes.size(),nullptr,&vs));g.c->PSSetShader(ps.Get(),nullptr,0);g.c->VSSetShader(vs.Get(),nullptr,0);
 D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=td.ArraySize=td.MipLevels=1;td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;ComPtr<ID3D11Texture2D>rt,read;hr(g.d->CreateTexture2D(&td,nullptr,&rt));ComPtr<ID3D11RenderTargetView>rtv;hr(g.d->CreateRenderTargetView(rt.Get(),nullptr,&rtv));auto*target=rtv.Get();g.c->OMSetRenderTargets(1,&target,nullptr);td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;hr(g.d->CreateTexture2D(&td,nullptr,&read));
 D3D11_VIEWPORT viewport{0,0,1,1,0,1};g.c->RSSetViewports(1,&viewport);D3D11_RASTERIZER_DESC rs{};rs.FillMode=D3D11_FILL_SOLID;rs.CullMode=D3D11_CULL_NONE;rs.FrontCounterClockwise=false;rs.DepthClipEnable=true;ComPtr<ID3D11RasterizerState>raster;hr(g.d->CreateRasterizerState(&rs,&raster));g.c->RSSetState(raster.Get());g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
 std::array<F,5>fixture{F{0,0,0,0},F{0,0,1,0},F{1,0,0,1},F{1,1,1,1},F{1,1,1,1}};auto fixtureCB=g.buffer(fixture.data(),sizeof(fixture),D3D11_BIND_CONSTANT_BUFFER);auto*b=fixtureCB.Get();g.c->VSSetConstantBuffers(0,1,&b);
 Frame frame{};reinterpret_cast<unsigned*>(&frame.timing)[2]=7;auto frameCB=g.buffer(&frame,sizeof(frame),D3D11_BIND_CONSTANT_BUFFER);b=frameCB.Get();g.c->PSSetConstantBuffers(1,1,&b);
 std::array<U,4>pub{U{11,22,7,41},U{33,44,7,1},U{11,22,33,44},U{7,41,1,0}};auto publication=g.buffer(pub.data(),64,D3D11_BIND_CONSTANT_BUFFER);b=publication.Get();g.c->PSSetConstantBuffers(4,1,&b);
 Render render{};render.light.y=1;auto renderView=g.srv(&render,1,272);auto*s=renderView.Get();g.c->PSSetShaderResources(1,1,&s);
 SurfaceGpu surface;surface.baseOpacity={.2f,.4f,.6f,1};surface.emission={0,0,0,0};surface.parameters={1,.5f,1,.04f};surface.channelsAndFlags={0,0,0,0};auto surfaceView=g.srv(&surface,1,112);s=surfaceView.Get();g.c->PSSetShaderResources(39,1,&s);ComPtr<ID3D11Resource>surfaceResource;surfaceView->GetResource(&surfaceResource);
 U lightPub{9,7,0,0};auto lightCB=g.buffer(&lightPub,16,D3D11_BIND_CONSTANT_BUFFER);b=lightCB.Get();g.c->PSSetConstantBuffers(8,1,&b);
 D3D11_SAMPLER_DESC samplerDesc{};samplerDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;samplerDesc.AddressU=samplerDesc.AddressV=samplerDesc.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;samplerDesc.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState>sampler;hr(g.d->CreateSamplerState(&samplerDesc,&sampler));auto*sam=sampler.Get();for(unsigned slot:{0u,1u,3u,4u})g.c->PSSetSamplers(slot,1,&sam);
 auto baseCube=makeCube(g,false),fullCube=makeCube(g,true),prefix=makePrefix(g);s=fullCube.Get();g.c->PSSetShaderResources(30,1,&s);s=baseCube.Get();g.c->PSSetShaderResources(31,1,&s);s=prefix.Get();g.c->PSSetShaderResources(126,1,&s);
 Reflection reflection(psBytes,out);Constants constants(g);
 const auto renderFrame=reflection.find("FrameCountAlwaysActive");require(renderFrame.slot==5 && renderFrame.size==4,"always-active CS render frame is uint in b5");constants.set(renderFrame,7u);
 auto shR=reflection.find("AmbientSHR"),shG=reflection.find("AmbientSHG"),shB=reflection.find("AmbientSHB");require(shR.slot==5&&shG.slot==5&&shB.slot==5,"Actual SH slot is not b5");
 const double a0=.28209479177387814347,a1=.48860251190291992159;
 constants.set(shR,F{float(ambient.x/a0),0,0,0});constants.set(shG,F{float(ambient.y/a0),0,0,0});constants.set(shB,F{float(ambient.z/a0),0,0,0});
 auto sun=reflection.find("DirLightColor"),sunDirection=reflection.find("DirLightDirection"),interior=reflection.find("InInterior");constants.set(sun,F{});constants.set(sunDirection,F{0,0,1,0});
 auto ll=reflection.find("linearLightingSettings","enableLinearLighting");require(ll.slot==6,"Actual LL slot is not b6");for(auto name:{"ambientGamma","ambientMult","lightGamma","directionalLightMult","pointLightMult","dirLightMult"})constants.set(reflection.find("linearLightingSettings",name),1.f);constants.set(reflection.find("linearLightingSettings","isDirLightLinear"),1u);
 auto iblEnable=reflection.find("iblSettings","EnableIBL");constants.set(reflection.find("iblSettings","DALCMode"),2u);constants.set(reflection.find("iblSettings","DALCAmount"),.7f);constants.set(reflection.find("iblSettings","SkyIBLScale"),.4f);
 auto tProjection=reflection.find("GPUParticlesTransmittanceProjection"),tConfig=reflection.find("GPUParticlesTransmittanceConfiguration"),tDepth=reflection.find("GPUParticlesTransmittanceSourceDepth"),tControl=reflection.find("GPUParticlesTransmittanceControl");require(tProjection.slot==13&&tControl.slot==13,"L4 slot moved");std::array<float,32>matrices{};for(unsigned i=0;i<2;i++){matrices[i*16+12]=matrices[i*16+13]=matrices[i*16+14]=.5f;matrices[i*16+15]=1;}
 constants.set(tProjection,matrices);constants.set(tConfig,U{16,16,8,1});constants.set(tDepth,F{});constants.set(tControl,U{});constants.flush(5);constants.flush(6);constants.flush(12);constants.flush(13);
 std::ofstream numbers(out+"/pixels.csv");numbers<<std::setprecision(10)<<"case,LL,mode,face,roughness,NdotV,channel,actual,expected\n";
 auto draw=[&](){g.c->UpdateSubresource(fixtureCB.Get(),0,nullptr,fixture.data(),0,0);g.c->UpdateSubresource(surfaceResource.Get(),0,nullptr,&surface,0,0);g.c->UpdateSubresource(lightCB.Get(),0,nullptr,&lightPub,0,0);float clear[4]{};g.c->ClearRenderTargetView(rtv.Get(),clear);g.c->Draw(3,0);g.c->CopyResource(read.Get(),rt.Get());D3D11_MAPPED_SUBRESOURCE mapped{};hr(g.c->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped));F value;std::memcpy(&value,mapped.pData,16);g.c->Unmap(read.Get(),0);return value;};
 auto compare=[&](const std::string&label,F actual,Vec expected,unsigned enabled,unsigned mode,unsigned face,double rough,double nv){for(unsigned c=0;c<3;c++){numbers<<label<<','<<enabled<<','<<mode<<','<<face<<','<<rough<<','<<nv<<','<<c<<','<<(&actual.x)[c]<<','<<expected[c]<<'\n';expect((&actual.x)[c],expected[c],label+" channel="+std::to_string(c));}expect(actual.w,1,label+" alpha");};
 auto pose=[&](Vec n,Vec v){n=unit(n);v=unit(v);Vec tangent=unit(cross(std::abs(n.z)<.9?Vec{0,0,1}:Vec{0,1,0},n));fixture[0]={float(-10*v.x),float(-10*v.y),float(10-10*v.z),0};fixture[1]={float(n.x),float(n.y),float(n.z),0};fixture[2]={float(tangent.x),float(tangent.y),float(tangent.z),1};};
 // Fixed single-sided front calibration; no adaptive normal/sign oracle.
 surface.channelsAndFlags.w=1;F calibration=draw();expect(calibration.w,1,"Fixture is authored front face");surface.channelsAndFlags.w=0;
 struct Pose{Vec N,V;unsigned face;};double h=std::sqrt(.5);std::array<Pose,8>poses{{{{h,0,h},{0,0,1},0},{{-h,0,h},{0,0,1},1},{{0,h,h},{0,0,1},2},{{0,-h,h},{0,0,1},3},{{0,0,1},{0,0,1},4},{{1,0,0},{0,0,1},5},{{0,0,1},{1,0,0},1},{{0,0,1},{0,1,0},3}}};
 unsigned cases=0;
 for(unsigned enabled=0;enabled<2;enabled++){
  constants.set(ll,enabled);constants.flush(6);
  for(unsigned mode=0;mode<3;mode++){
   constants.set(iblEnable,mode==2?0u:1u);constants.set(interior,mode==1?1u:0u);constants.flush(5);constants.flush(6);
   for(auto p:poses)for(double rough:{.125,.25,.5,.75,.875,.2,.63}){
    pose(p.N,p.V);surface.parameters.y=float(rough);double nv=std::clamp(dot(unit(p.N),unit(p.V)),0.,1.);Vec expected=specularReference(p.face,float(rough),nv,enabled!=0,mode);lightPub={9,7,0,0};constants.set(tControl,U{});constants.flush(13);F baseline=draw();compare("environment",baseline,expected,enabled,mode,p.face,rough,nv);++cases;
    lightPub.x=1;compare("missing_specular_authorization",draw(),{},enabled,mode,p.face,rough,nv);
    lightPub={9,8,0,0};compare("wrong_lighting_frame",draw(),{},enabled,mode,p.face,rough,nv);
    lightPub={9,7,0,0};constants.set(tControl,U{1,0,0,0});constants.flush(13);compare("environment_L4_T_quarter",draw(),expected,enabled,mode,p.face,rough,nv);
   }
  }
  // Positive T control and mixed sun+environment: T must affect sun, NEVER environment.
  pose({0,0,1},{0,0,1});surface.parameters.y=.5f;constants.set(iblEnable,1u);constants.set(interior,0u);constants.set(sun,F{.3f,.4f,.5f,0});constants.flush(5);constants.flush(6);lightPub={1,7,0,0};constants.set(tControl,U{});constants.flush(13);F sunClear=draw();require(sunClear.x>1e-5,"Positive sun/T control has no light");constants.set(tControl,U{1,0,0,0});constants.flush(13);F sunQuarter=draw();Vec sunQuarterExpected{sunClear.x*.25,sunClear.y*.25,sunClear.z*.25};compare("positive_sun_T_quarter",sunQuarter,sunQuarterExpected,enabled,0,4,.5,1);
  Vec env=specularReference(4,.5,1,enabled!=0,0);lightPub.x=9;F mixed=draw();compare("environment_plus_attenuated_sun",mixed,{env.x+sunQuarter.x,env.y+sunQuarter.y,env.z+sunQuarter.z},enabled,0,4,.5,1);constants.set(sun,F{});constants.flush(5);
  // Optional diffuse SH test: same NdotV / roughness / F0, only authored N changes.
  constants.set(shR,F{float(ambient.x/a0),0,0,float(-.2/a1)});constants.set(shG,F{float(ambient.y/a0),0,0,float(-.3/a1)});constants.set(shB,F{float(ambient.z/a0),0,0,float(-.1/a1)});constants.flush(5);surface.parameters.x=0;surface.parameters.y=.5f;lightPub.x=1;
  for(int sign:{-1,1}){Vec n{sign*h,0,h};pose(n,{0,0,1});auto ab=envBRDF(.5,h);double spec=.04*ab[0]+ab[1];Vec base=materialWorking(enabled!=0),expected{};for(unsigned c=0;c<3;c++){double sh=ambient[c]+Vec{.2,.3,.1}[c]*n.x;double diffuse=base[c]*(1-spec)*sh;(&expected.x)[c]=(enabled?diffuse:std::pow(diffuse,1.6))*(enabled?1:.65);}compare("diffuse_SH_real_surface_N",draw(),expected,enabled,0,0,.5,h);}
  surface.parameters.x=1;constants.set(shR,F{float(ambient.x/a0),0,0,0});constants.set(shG,F{float(ambient.y/a0),0,0,0});constants.set(shB,F{float(ambient.z/a0),0,0,0});constants.flush(5);
 }
 if(queue){UINT64 count=queue->GetNumStoredMessagesAllowedByRetrievalFilter();debug<<"stored="<<count<<" discarded="<<queue->GetNumMessagesDiscardedByMessageCountLimit()<<'\n';for(UINT64 i=0;i<count;i++){SIZE_T bytes=0;hr(queue->GetMessage(i,nullptr,&bytes));std::vector<char>storage(bytes);auto*m=reinterpret_cast<D3D11_MESSAGE*>(storage.data());hr(queue->GetMessage(i,m,&bytes));debug<<"severity="<<m->Severity<<" id="<<m->ID<<" "<<m->pDescription<<'\n';}debug.flush();}
 std::cout<<"MESH_ENVIRONMENT_PIXEL=PASS assertions="<<assertions<<" environment_cases="<<cases<<" LL=0,1 faces=6 mip_levels=integer+fractional modes=IBL_exterior/IBL_interior/fallback; actual Mesh PS+DynamicCubemaps; sun-T positive control; no producer/frame-window claim\n";return 0;
}catch(const std::exception&e){std::cerr<<"MESH_ENVIRONMENT_PIXEL=FAIL assertions="<<assertions<<" "<<e.what()<<'\n';return 2;}
