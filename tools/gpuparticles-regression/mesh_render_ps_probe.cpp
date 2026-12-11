#define main GeometryProbeUnused
#include "mesh_render_probe.cpp"
#undef main
#include <d3dcompiler.h>
#include <d3d11shader.h>
static void require(bool value,const char* name){++assertions;if(!value)throw std::runtime_error(name);}
static float luminance(F v){return v.x+v.y+v.z;}
int main(int argc,char**argv)try{
 if(argc!=2)throw std::runtime_error("usage: mesh_render_ps_probe evidence-directory");std::string dir=argv[1];D3D g;
 auto pixel=load(dir+"/mesh-ps.bin"),vertex=load(dir+"/fixture-vs.bin");
 ComPtr<ID3D11PixelShader>p;ComPtr<ID3D11VertexShader>v;hr(g.d->CreatePixelShader(pixel.data(),pixel.size(),nullptr,&p));hr(g.d->CreateVertexShader(vertex.data(),vertex.size(),nullptr,&v));g.c->PSSetShader(p.Get(),nullptr,0);g.c->VSSetShader(v.Get(),nullptr,0);
 D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=td.MipLevels=td.ArraySize=1;td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;ComPtr<ID3D11Texture2D>rt;hr(g.d->CreateTexture2D(&td,nullptr,&rt));ComPtr<ID3D11RenderTargetView>rtv;hr(g.d->CreateRenderTargetView(rt.Get(),nullptr,&rtv));auto*target=rtv.Get();g.c->OMSetRenderTargets(1,&target,nullptr);
 td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D>read;hr(g.d->CreateTexture2D(&td,nullptr,&read));
 D3D11_VIEWPORT vp{0,0,1,1,0,1};g.c->RSSetViewports(1,&vp);D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=true;ComPtr<ID3D11RasterizerState>raster;hr(g.d->CreateRasterizerState(&rd,&raster));g.c->RSSetState(raster.Get());g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
 std::array<F,5> fixture{F{0,0,0,0},F{0,0,1,0},F{1,0,0,1},F{.5f,.6f,.7f,.8f},F{.9f,.8f,.7f,.6f}};
 auto fixtureCB=g.buffer(fixture.data(),sizeof(fixture),D3D11_BIND_CONSTANT_BUFFER);auto*b=fixtureCB.Get();g.c->VSSetConstantBuffers(0,1,&b);
 std::array<U,4>pub{U{11,22,7,41},U{33,44,7,1},U{11,22,33,44},U{7,41,1,0}};auto publication=g.buffer(pub.data(),64,D3D11_BIND_CONSTANT_BUFFER);b=publication.Get();g.c->PSSetConstantBuffers(4,1,&b);
 Frame frame{};reinterpret_cast<unsigned*>(&frame.timing)[2]=7;auto frameCB=g.buffer(&frame,sizeof(frame),D3D11_BIND_CONSTANT_BUFFER);b=frameCB.Get();g.c->PSSetConstantBuffers(1,1,&b);
 Render render{};auto renderSRV=g.srv(&render,1,272);auto*srv=renderSRV.Get();g.c->PSSetShaderResources(1,1,&srv);
 SurfaceGpu surface;surface.baseOpacity={.2f,.3f,.4f,.5f};surface.emission={.1f,.2f,.3f,0};surface.channelsAndFlags={0,0,0,7};auto surfaceSRV=g.srv(&surface,1,112);srv=surfaceSRV.Get();g.c->PSSetShaderResources(39,1,&srv);
 std::vector<unsigned>shared(16384,0),feature(16384,0);shared[400/4+2]=0x3f800000;float sun[]={.4f,.6f,.8f,0};std::memcpy(shared.data()+416/4,sun,sizeof(sun));
 ComPtr<ID3D11ShaderReflection>reflect;hr(D3DReflect(pixel.data(),pixel.size(),IID_PPV_ARGS(&reflect)));D3D11_SHADER_DESC sd{};hr(reflect->GetDesc(&sd));unsigned ll=~0u;
 for(unsigned i=0;i<sd.ConstantBuffers;i++){auto cb=reflect->GetConstantBufferByIndex(i);D3D11_SHADER_BUFFER_DESC desc{};hr(cb->GetDesc(&desc));for(unsigned j=0;j<desc.Variables;j++){auto var=cb->GetVariableByIndex(j);D3D11_SHADER_VARIABLE_DESC d{};hr(var->GetDesc(&d));if(std::string(d.Name).find("linearLightingSettings")==std::string::npos)continue;D3D11_SHADER_TYPE_DESC m{};hr(var->GetType()->GetMemberTypeByName("enableLinearLighting")->GetDesc(&m));ll=d.StartOffset+m.Offset;D3D11_SHADER_TYPE_DESC linear{};hr(var->GetType()->GetMemberTypeByName("isDirLightLinear")->GetDesc(&linear));feature[(d.StartOffset+linear.Offset)/4]=1;for(auto name:{"ambientGamma","ambientMult","lightGamma","directionalLightMult","pointLightMult","dirLightMult"}){D3D11_SHADER_TYPE_DESC setting{};hr(var->GetType()->GetMemberTypeByName(name)->GetDesc(&setting));feature[(d.StartOffset+setting.Offset)/4]=0x3f800000u;}}}
 require(ll!=~0u,"LL reflection missing");feature[ll/4]=1;
 // Mirror the real b5 producer; ordinary temporal FrameCount intentionally remains zero.
 unsigned sharedRenderFrameOffset=~0u;
 for(unsigned i=0;i<sd.ConstantBuffers;i++){
  auto*cb=reflect->GetConstantBufferByIndex(i);D3D11_SHADER_BUFFER_DESC description{};hr(cb->GetDesc(&description));
  for(unsigned j=0;j<description.Variables;j++){
   auto*variable=cb->GetVariableByIndex(j);D3D11_SHADER_VARIABLE_DESC field{};hr(variable->GetDesc(&field));
   if(std::string(field.Name).find("FrameCountAlwaysActive")==std::string::npos)continue;
   D3D11_SHADER_INPUT_BIND_DESC binding{};hr(reflect->GetResourceBindingDescByName(description.Name,&binding));
   require(binding.BindPoint==5 && field.Size==4 && field.StartOffset%4==0,"actual always-active CS frame is uint in b5");
   sharedRenderFrameOffset=field.StartOffset;
  }
 }
 require(sharedRenderFrameOffset!=~0u && sharedRenderFrameOffset/4<shared.size(),"shared render frame reflection missing");shared[sharedRenderFrameOffset/4]=7;
 auto sharedCB=g.buffer(shared.data(),65536,D3D11_BIND_CONSTANT_BUFFER),featureCB=g.buffer(feature.data(),65536,D3D11_BIND_CONSTANT_BUFFER);b=sharedCB.Get();g.c->PSSetConstantBuffers(5,1,&b);b=featureCB.Get();g.c->PSSetConstantBuffers(6,1,&b);
 U lightPublication{1,7,0,0};auto lightsCB=g.buffer(&lightPublication,16,D3D11_BIND_CONSTANT_BUFFER);b=lightsCB.Get();g.c->PSSetConstantBuffers(8,1,&b);
 auto updateSurface=[&](){ComPtr<ID3D11Resource>resource;surfaceSRV->GetResource(&resource);g.c->UpdateSubresource(resource.Get(),0,nullptr,&surface,0,0);};
 auto draw=[&](){g.c->UpdateSubresource(fixtureCB.Get(),0,nullptr,fixture.data(),0,0);float zero[4]{};g.c->ClearRenderTargetView(rtv.Get(),zero);g.c->Draw(3,0);g.c->CopyResource(read.Get(),rt.Get());D3D11_MAPPED_SUBRESOURCE m{};hr(g.c->Map(read.Get(),0,D3D11_MAP_READ,0,&m));F result;std::memcpy(&result,m.pData,16);g.c->Unmap(read.Get(),0);return result;};
 std::ofstream numbers(dir+"/ps-numbers.csv");numbers<<"case,r,g,b,a\n";auto record=[&](const char*name,F x){numbers<<name<<','<<x.x<<','<<x.y<<','<<x.z<<','<<x.w<<'\n';};
 F unlit=draw();record("unlit",unlit);float alpha=.5f*.8f*.6f;close(unlit.w,alpha);close(unlit.x,(.2f*.5f*.9f+.1f)*alpha);close(unlit.y,(.3f*.6f*.8f+.2f)*alpha);close(unlit.z,(.4f*.7f*.7f+.3f)*alpha);
 lightPublication={0,99,0,0};g.c->UpdateSubresource(lightsCB.Get(),0,nullptr,&lightPublication,0,0);auto noLights=draw();close(noLights.x,unlit.x);close(noLights.w,unlit.w);
 // Real sRGB-decoding SRV: base alpha=0 MUST NOT erase independent opacity.
 {
  D3D11_TEXTURE2D_DESC colorDesc{};colorDesc.Width=colorDesc.Height=colorDesc.MipLevels=colorDesc.ArraySize=1;colorDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;colorDesc.SampleDesc.Count=1;colorDesc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  unsigned char texel[4]={128,64,255,0};D3D11_SUBRESOURCE_DATA colorInit{texel,4,4};ComPtr<ID3D11Texture2D>colorTexture;hr(g.d->CreateTexture2D(&colorDesc,&colorInit,&colorTexture));D3D11_SHADER_RESOURCE_VIEW_DESC colorViewDesc{};colorViewDesc.Format=colorDesc.Format;colorViewDesc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;colorViewDesc.Texture2DArray.MipLevels=1;colorViewDesc.Texture2DArray.ArraySize=1;ComPtr<ID3D11ShaderResourceView>colorView;hr(g.d->CreateShaderResourceView(colorTexture.Get(),&colorViewDesc,&colorView));srv=colorView.Get();g.c->PSSetShaderResources(40,1,&srv);
  D3D11_SAMPLER_DESC sampleDesc{};sampleDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sampleDesc.AddressU=sampleDesc.AddressV=sampleDesc.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;sampleDesc.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState>colorSampler;hr(g.d->CreateSamplerState(&sampleDesc,&colorSampler));auto*sampleState=colorSampler.Get();g.c->PSSetSamplers(4,1,&sampleState);
  surface.textures0.x=0;updateSurface();F decoded=draw();record("sRGB_base_alpha_zero",decoded);close(decoded.w,alpha);auto decode=[](double s){return s<=.04045?s/12.92:std::pow((s+.055)/1.055,2.4);};close(decoded.x,float((.2*.5*.9*decode(128./255)+.1)*alpha));close(decoded.y,float((.3*.6*.8*decode(64./255)+.2)*alpha));close(decoded.z,unlit.z);surface.textures0.x=~0u;updateSurface();
 }
 // All four independent linear opacity channels, including vanilla NIF diffuse alpha.
 {
  D3D11_TEXTURE2D_DESC opacityDesc{};opacityDesc.Width=opacityDesc.Height=opacityDesc.MipLevels=opacityDesc.ArraySize=1;opacityDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;opacityDesc.SampleDesc.Count=1;opacityDesc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  unsigned char texel[4]={64,128,192,224};D3D11_SUBRESOURCE_DATA initial{texel,4,4};ComPtr<ID3D11Texture2D>opacityTexture;hr(g.d->CreateTexture2D(&opacityDesc,&initial,&opacityTexture));D3D11_SHADER_RESOURCE_VIEW_DESC opacityViewDesc{};opacityViewDesc.Format=opacityDesc.Format;opacityViewDesc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;opacityViewDesc.Texture2DArray.MipLevels=1;opacityViewDesc.Texture2DArray.ArraySize=1;ComPtr<ID3D11ShaderResourceView>opacityView;hr(g.d->CreateShaderResourceView(opacityTexture.Get(),&opacityViewDesc,&opacityView));srv=opacityView.Get();g.c->PSSetShaderResources(41,1,&srv);
  surface.textures0.y=0;
  for(unsigned channel=0;channel<4;++channel){surface.channelsAndFlags.w=7u|(channel<<3);updateSurface();F covered=draw();float factor=float(texel[channel])/255;close(covered.w,alpha*factor);close(covered.x,unlit.x*factor);close(covered.y,unlit.y*factor);close(covered.z,unlit.z*factor);}
  surface.textures0.y=~0u;surface.channelsAndFlags.w=7;updateSurface();
 }
 auto bad=pub;bad[1].y^=1;g.c->UpdateSubresource(publication.Get(),0,nullptr,bad.data(),0,0);auto invalid=draw();close(invalid.x,0);close(invalid.w,0);g.c->UpdateSubresource(publication.Get(),0,nullptr,pub.data(),0,0);
 surface.channelsAndFlags.w=5;updateSurface();fixture[0].w=0;auto singleA=draw();fixture[0].w=1;auto singleB=draw();require((singleA.w==0)!=(singleB.w==0),"Mirror-aware single-sided coverage ignored");fixture[0].w=0;
 surface.channelsAndFlags.w=2;surface.baseOpacity={.6f,.5f,.4f,1};surface.emission={0,0,0,0};fixture[3]=fixture[4]={1,1,1,1};updateSurface();lightPublication={1,7,0,0};g.c->UpdateSubresource(lightsCB.Get(),0,nullptr,&lightPublication,0,0);
 F front=draw();fixture[1].z=-1;F back=draw();record("PBR_normal_positive",front);record("PBR_normal_negative",back);require(std::max(luminance(front),luminance(back))>0,"No actual PBR sun");require(std::min(luminance(front),luminance(back))<1e-6f,"Reversed normal did not reject sun");if(luminance(front)<luminance(back)){fixture[1].z=-1;}else{fixture[1].z=1;}
 F dielectric=draw();surface.parameters.x=1;updateSurface();F metallic=draw();record("dielectric",dielectric);record("metallic",metallic);require(std::abs(luminance(dielectric)-luminance(metallic))>1e-5f,"Metallic path ignored");
 surface.parameters.x=0;surface.parameters.y=.05f;updateSurface();F smooth=draw();surface.parameters.y=.8f;updateSurface();F rough=draw();record("rough_min",smooth);record("rough_high",rough);require(std::abs(luminance(smooth)-luminance(rough))>1e-5f,"Roughness ignored");
 // Real tangent-space normal map, linear data texture. Reverse Z must reject the previously lit sun.
 td.Usage=D3D11_USAGE_DEFAULT;td.CPUAccessFlags=0;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;F map{.5f,.5f,0,1};D3D11_SUBRESOURCE_DATA init{&map,16,16};ComPtr<ID3D11Texture2D>normalTex;hr(g.d->CreateTexture2D(&td,&init,&normalTex));D3D11_SHADER_RESOURCE_VIEW_DESC view{};view.Format=td.Format;view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;view.Texture2DArray.MipLevels=1;view.Texture2DArray.ArraySize=1;ComPtr<ID3D11ShaderResourceView>normalView;hr(g.d->CreateShaderResourceView(normalTex.Get(),&view,&normalView));srv=normalView.Get();g.c->PSSetShaderResources(43,1,&srv);D3D11_SAMPLER_DESC samp{};samp.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;samp.AddressU=samp.AddressV=samp.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;samp.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState>sampler;hr(g.d->CreateSamplerState(&samp,&sampler));auto*ss=sampler.Get();g.c->PSSetSamplers(4,1,&ss);surface.textures0.w=0;updateSurface();F mapped=draw();record("reverse_normalmap",mapped);require(luminance(mapped)<1e-6f,"Linear normal map/TBN ignored");
 surface.normalParameters.y=1;updateSurface();F bc5=draw();record("BC5_reconstructed_Z",bc5);require(luminance(bc5)>1e-5f,"BC5 Z reconstruction ignored");
 surface.textures0.w=~0u;surface.textures1.x=0;surface.parameters.x=1;srv=normalView.Get();g.c->PSSetShaderResources(44,1,&srv);surface.channelsAndFlags.x=0;updateSurface();F scalarR=draw();surface.channelsAndFlags.x=2;updateSurface();F scalarB=draw();record("metal_channel_R",scalarR);record("metal_channel_B",scalarB);require(std::abs(luminance(scalarR)-luminance(scalarB))>1e-5f,"Linear scalar channel ignored");
 surface.textures1.x=~0u;surface.parameters.x=0;updateSurface();lightPublication={0,7,0,0};g.c->UpdateSubresource(lightsCB.Get(),0,nullptr,&lightPublication,0,0);F unavailable=draw();record("missing_PBR_sources",unavailable);close(unavailable.x,0);close(unavailable.y,0);close(unavailable.z,0);close(unavailable.w,1);
 // Exercise the REAL point-light surface path at each fragment, not centre RGB.
 std::memset(shared.data()+416/4,0,16);g.c->UpdateSubresource(sharedCB.Get(),0,nullptr,shared.data(),0,0);
 std::array<F,5> pointLight{F{.4f,.6f,.8f,1},F{100,.01f,0,.1f},F{0,0,2,0},F{},F{}};
 reinterpret_cast<unsigned*>(&pointLight[4])[0]=1u<<11;
 auto pointLights=g.srv(pointLight.data(),1,80);srv=pointLights.Get();g.c->PSSetShaderResources(60,1,&srv);
 std::array<F,6>neutral{};auto neutralRoom=g.srv(neutral.data(),1,96);srv=neutralRoom.Get();g.c->PSSetShaderResources(64,1,&srv);g.c->PSSetShaderResources(63,1,&srv);
 std::array<F,13>pointConstants{};
 reinterpret_cast<unsigned*>(&pointConstants[10])[3]=1;
 reinterpret_cast<unsigned*>(&pointConstants[11])[0]=1;
 reinterpret_cast<unsigned*>(&pointConstants[12])[0]=1;
 std::array<F,5>dummyExtraLight{};
 auto pointExtras=g.srv(dummyExtraLight.data(),1,80);srv=pointExtras.Get();g.c->PSSetShaderResources(66,1,&srv);
 uint32_t totalCountVal=1;
 auto pointTotal=g.srv(&totalCountVal,1,4);srv=pointTotal.Get();g.c->PSSetShaderResources(67,1,&srv);
 struct Owner { uint32_t e,s; } dummyOwner{};
 auto pointOwners=g.srv(&dummyOwner,1,8);srv=pointOwners.Get();g.c->PSSetShaderResources(68,1,&srv);
 auto pointCB=g.buffer(pointConstants.data(),208,D3D11_BIND_CONSTANT_BUFFER);b=pointCB.Get();g.c->PSSetConstantBuffers(7,1,&b);
 lightPublication={17,7,0,0};g.c->UpdateSubresource(lightsCB.Get(),0,nullptr,&lightPublication,0,0);
 F pointPositive=draw();fixture[1].z=-fixture[1].z;F pointNegative=draw();record("point_normal_positive",pointPositive);record("point_normal_negative",pointNegative);
 require(std::max(luminance(pointPositive),luminance(pointNegative))>1e-5f,"Point L lost");require(std::min(luminance(pointPositive),luminance(pointNegative))<1e-6f,"Point normal direction ignored");
 if(luminance(pointPositive)>luminance(pointNegative))fixture[1].z=-fixture[1].z;
 F pointAtOrigin=draw();fixture[0].x=50;F pointAtEdge=draw();record("point_fragment_origin",pointAtOrigin);record("point_fragment_edge",pointAtEdge);require(luminance(pointAtOrigin)>luminance(pointAtEdge),"Point used particle centre instead of fragment position");
 // CS legacy irradiance is converted AFTER summing all diffuse lobes.
 // At head-on N=V=L with dielectric F0=0 the specular/Fresnel lobe is zero,
 // so two identical lights must scale output by 2^1.6, NOT by 2.
 fixture[0].x=0;surface.parameters.w=0;updateSurface();feature[ll/4]=0;g.c->UpdateSubresource(featureCB.Get(),0,nullptr,feature.data(),0,0);
 F oneLegacy=draw();std::array<std::array<F,5>,2>twoLights{pointLight,pointLight};pointLights=g.srv(twoLights.data(),2,80);srv=pointLights.Get();g.c->PSSetShaderResources(60,1,&srv);totalCountVal=2;pointTotal=g.srv(&totalCountVal,1,4);srv=pointTotal.Get();g.c->PSSetShaderResources(67,1,&srv);reinterpret_cast<unsigned*>(&pointConstants[10])[3]=2;reinterpret_cast<unsigned*>(&pointConstants[11])[0]=2;reinterpret_cast<unsigned*>(&pointConstants[12])[0]=2;g.c->UpdateSubresource(pointCB.Get(),0,nullptr,pointConstants.data(),0,0);F twoLegacy=draw();record("LLoff_one_light",oneLegacy);record("LLoff_two_lights",twoLegacy);require(oneLegacy.x>1e-6f,"LLoff light missing");close(twoLegacy.x/oneLegacy.x,float(std::pow(2.,1.6)));close(twoLegacy.y/oneLegacy.y,float(std::pow(2.,1.6)));close(twoLegacy.z/oneLegacy.z,float(std::pow(2.,1.6)));
 std::cout<<"MESH_RENDER_PS_WARP=PASS assertions="<<assertions<<" actual-PS unlit/independent-emission/coverage/full-generation/PBR-normal/metal/roughness/normalmap/missing-source\n";return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 2;}
