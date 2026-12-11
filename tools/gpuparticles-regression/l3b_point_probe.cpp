// WARP runs the actual production PointLightingCS. Oracle below is independent CPU arithmetic.
#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
static void Check(HRESULT hr) {if(FAILED(hr))throw hr;}
struct V {float x{},y{},z{},w{};};
struct U {uint32_t x{},y{},z{},w{};};
struct M {float a[16]{};};
static M Identity(){M m;for(int i=0;i<4;i++)m.a[i*5]=1;return m;}
struct Particle {V position,velocity,sizeColor;U emitter;};
struct Light {V color;float radius{},invRadius{},fadeZone{},sizeBias{};V position;U rooms;U flags;};
struct Shadow {M transform;V params;U metadata;};
struct Room {V center,extent,axis[3];U metadata;};
struct Params {M view,projection;V camera,depth;U cluster,counts,particleLights;};
static_assert(sizeof(Particle)==64 && sizeof(Light)==80 && sizeof(Shadow)==96 && sizeof(Room)==96 && sizeof(Params)==208);
static double Distance(V a,V b){return std::sqrt(std::pow(double(a.x)-b.x,2)+std::pow(double(a.y)-b.y,2)+std::pow(double(a.z)-b.z,2));}
static float Clamp(float v){return std::max(0.f,std::min(1.f,v));}
int main(int argc,char** argv) try {
 if(argc<2)return 2; bool isl=argc>2;
 ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
 Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx));
 std::ifstream in(argv[1],std::ios::binary);std::vector<char> code((std::istreambuf_iterator<char>(in)),{});
 ComPtr<ID3D11ComputeShader> shader;Check(dev->CreateComputeShader(code.data(),code.size(),nullptr,&shader));ctx->CSSetShader(shader.Get(),nullptr,0);
 ComPtr<ID3D11ShaderReflection> reflect;Check(D3DReflect(code.data(),code.size(),IID_PPV_ARGS(&reflect)));
 auto memberOffset=[&](const char* member) {
  D3D11_SHADER_DESC sd{};Check(reflect->GetDesc(&sd));
  for(UINT b=0;b<sd.ConstantBuffers;++b){auto* cb=reflect->GetConstantBufferByIndex(b);D3D11_SHADER_BUFFER_DESC bd{};Check(cb->GetDesc(&bd));
   if(std::string(bd.Name).find("FeatureData")==std::string::npos)continue;
   for(UINT v=0;v<bd.Variables;++v){auto* var=cb->GetVariableByIndex(v);D3D11_SHADER_VARIABLE_DESC vd{};Check(var->GetDesc(&vd));
    if(std::string(vd.Name).find("linearLightingSettings")==std::string::npos)continue;
    auto* type=var->GetType();D3D11_SHADER_TYPE_DESC td{};Check(type->GetDesc(&td));
    for(UINT m=0;m<td.Members;++m)if(std::string(type->GetMemberTypeName(m))==member){D3D11_SHADER_TYPE_DESC md{};Check(type->GetMemberTypeByIndex(m)->GetDesc(&md));return vd.StartOffset+md.Offset;}
   }
  }throw std::runtime_error(std::string("missing reflected member ")+member);
 };
 auto cb=[&](UINT bytes){D3D11_BUFFER_DESC d{};d.ByteWidth=bytes;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ComPtr<ID3D11Buffer>b;Check(dev->CreateBuffer(&d,nullptr,&b));return b;};
 auto constants=cb(sizeof(Params)),features=cb(16384),clusterCamera=cb(720);
 auto* c=constants.Get();ctx->CSSetConstantBuffers(0,1,&c);c=features.Get();ctx->CSSetConstantBuffers(6,1,&c);c=clusterCamera.Get();ctx->CSSetConstantBuffers(12,1,&c);
 std::vector<uint8_t> featureData(16384);
 auto setFeature=[&](const char* name,float value){auto off=memberOffset(name);std::memcpy(featureData.data()+off,&value,4);};
 auto setLinear=[&](bool enabled){std::fill(featureData.begin(),featureData.end(),0);uint32_t on=enabled;auto off=memberOffset("enableLinearLighting");std::memcpy(featureData.data()+off,&on,4);setFeature("lightGamma",2);setFeature("pointLightMult",1.3f);ctx->UpdateSubresource(features.Get(),0,nullptr,featureData.data(),0,0);};
 struct Structured {ComPtr<ID3D11Buffer>buffer;ComPtr<ID3D11ShaderResourceView>view;};
 auto structured=[&](const void* data,UINT stride,UINT count){D3D11_BUFFER_DESC d{};d.ByteWidth=stride*count;d.StructureByteStride=stride;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA init{data};Structured s;Check(dev->CreateBuffer(&d,&init,&s.buffer));Check(dev->CreateShaderResourceView(s.buffer.Get(),nullptr,&s.view));return s;};
 D3D11_TEXTURE2D_DESC td{};td.Width=16;td.Height=16;td.MipLevels=1;td.ArraySize=2;td.Format=DXGI_FORMAT_R32_FLOAT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
 float map[2][256];for(int s=0;s<2;++s)for(int y=0;y<16;++y)for(int x=0;x<16;++x)map[s][y*16+x]=(y<8) == (s==0) ? .25f:.75f;
 D3D11_SUBRESOURCE_DATA init[2]={{map[0],64,0},{map[1],64,0}};ComPtr<ID3D11Texture2D>texture;Check(dev->CreateTexture2D(&td,init,&texture));
 ComPtr<ID3D11ShaderResourceView> mapView;Check(dev->CreateShaderResourceView(texture.Get(),nullptr,&mapView));
 D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState> sampler;Check(dev->CreateSamplerState(&sd,&sampler));auto* sam=sampler.Get();ctx->CSSetSamplers(0,1,&sam);
 D3D11_BUFFER_DESC od{};od.ByteWidth=8*sizeof(V);od.StructureByteStride=sizeof(V);od.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;od.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
 ComPtr<ID3D11Buffer> output,staging;Check(dev->CreateBuffer(&od,nullptr,&output));ComPtr<ID3D11UnorderedAccessView> uav;Check(dev->CreateUnorderedAccessView(output.Get(),nullptr,&uav));
 od.Usage=D3D11_USAGE_STAGING;od.BindFlags=0;od.MiscFlags=0;od.StructureByteStride=0;od.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Check(dev->CreateBuffer(&od,nullptr,&staging));
 unsigned checks=0,failures=0,cases=0;
 auto run=[&](const char* name,std::vector<Particle> particles,std::vector<Light> lights,std::vector<Shadow> shadows,std::vector<Room> rooms,bool linear=false,bool haveMap=true,bool clustered=false,bool invalidGrid=false,bool thirdPerson=true,unsigned clusterCell=7) {
  ++cases;setLinear(linear);Params p{};p.view=Identity();p.projection=Identity();p.camera={100,200,300,0};p.depth={1,16,thirdPerson?1.f:0.f,0};p.cluster={2,2,2,uint32_t(lights.size())};p.counts={uint32_t(lights.size()),uint32_t(rooms.size()),uint32_t(particles.size()),77};p.particleLights={uint32_t(lights.size()),0,0,0};
  // A non-symmetric camera rotation, and a shifted projection. CPU oracle below still
  // works in absolute world distance; a wrong cluster projection selects an empty cell.
  p.view.a[0]=0;p.view.a[1]=-1;p.view.a[4]=1;p.view.a[5]=0;p.projection.a[3]=.1f;
  // Deliberately bind a different late draw view in b0; only captured b12 is the producer camera.
  float cameraData[180]{};std::memcpy(cameraData,p.view.a,64);std::memcpy(cameraData+16,p.projection.a,64);cameraData[169]=thirdPerson?1.f:0.f;
  ctx->UpdateSubresource(clusterCamera.Get(),0,nullptr,cameraData,0,0);
  p.view=Identity();p.projection=Identity();
  if(shadows.empty())shadows.resize(lights.size());if(rooms.empty())rooms.resize(1);
  struct Grid {uint32_t offset,count,pad[2];};std::vector<Grid> grid(8);std::vector<uint32_t> list(16);
  if(clustered){grid[clusterCell]={0,uint32_t(lights.size()),{0,0}};for(unsigned i=0;i<lights.size();++i)list[i]=i;}
  else for(auto& g:grid)g={0,256,{0,0}}; // full cluster selects checked all-table fallback
  if(invalidGrid)for(auto& g:grid)g={1000,2,{0,0}};
  std::vector<Light> dummyExtra(1);
  uint32_t totalLightCountVal = uint32_t(lights.size());
  struct Owner { uint32_t e, s; } dummyOwner{};
  struct RenderDataRow { V data[17]; } renderRow{};
  renderRow.data[12] = { 1.f, 1.f, 0.f, 0.f }; // lightParams: lit=1, shadow=1, policy=Other, isMesh=0
  std::vector<RenderDataRow> renderRows(16, renderRow);
  auto a=structured(particles.data(),sizeof(Particle),UINT(particles.size()));auto b=structured(lights.data(),sizeof(Light),UINT(lights.size()));auto d=structured(list.data(),4,UINT(list.size()));auto e=structured(grid.data(),sizeof(Grid),8);auto f=structured(shadows.data(),sizeof(Shadow),UINT(shadows.size()));auto g=structured(rooms.data(),sizeof(Room),UINT(rooms.size()));
  auto ex=structured(dummyExtra.data(),sizeof(Light),1);auto tc=structured(&totalLightCountVal,4,1);auto ow=structured(&dummyOwner,sizeof(Owner),1);auto rd=structured(renderRows.data(),sizeof(RenderDataRow),UINT(renderRows.size()));
  ID3D11ShaderResourceView* views[]={a.view.Get(),b.view.Get(),d.view.Get(),e.view.Get(),f.view.Get(),g.view.Get(),haveMap?mapView.Get():nullptr,ex.view.Get(),tc.view.Get(),ow.view.Get(),rd.view.Get()};ctx->CSSetShaderResources(0,11,views);ctx->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0);
  auto* out=uav.Get();ctx->CSSetUnorderedAccessViews(0,1,&out,nullptr);const UINT sentinel[4]={0x7fc00000,0x7fc00000,0x7fc00000,0};ctx->ClearUnorderedAccessViewUint(out,sentinel);ctx->Dispatch(1,1,1);
  ID3D11UnorderedAccessView* noOut{};ctx->CSSetUnorderedAccessViews(0,1,&noOut,nullptr);ctx->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE m{};Check(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));
  for(unsigned slot=0;slot<particles.size();++slot){auto particle=particles[slot];double expected[3]{};
   if(particle.velocity.w>0 && particle.position.w<particle.velocity.w && particle.sizeColor.x>0 && std::isfinite(particle.position.x))for(unsigned i=0;i<lights.size();++i){auto light=lights[i];
    if((light.flags.x&512)||!std::isfinite(light.radius)||light.radius<=0||!std::isfinite(light.color.w)||light.color.w<=0)continue;
    uint32_t roomBits[4]{};for(auto room:rooms){float delta[3]={particle.position.x-room.center.x,particle.position.y-room.center.y,particle.position.z-room.center.z};bool inside=true;for(int axis=0;axis<3;++axis){auto v=room.axis[axis];double q=delta[0]*v.x+delta[1]*v.y+delta[2]*v.z;float extent=axis==0?room.extent.x:axis==1?room.extent.y:room.extent.z;inside&=std::abs(q)<=extent;}if(inside&&room.metadata.x<128)roomBits[room.metadata.x/32]|=1u<<(room.metadata.x%32);}
    auto* bits=&light.rooms.x;bool known=false,intersects=false;for(int k=0;k<4;++k){known|=roomBits[k]!=0;intersects|=(roomBits[k]&bits[k])!=0;}if((light.flags.x&1)&&known&&!intersects)continue;
    V lightWorld{light.position.x+p.camera.x,light.position.y+p.camera.y,light.position.z+p.camera.z,0};double distance=Distance(particle.position,lightWorld);if(!std::isfinite(distance)||distance>=light.radius)continue;
    double attenuation=std::max(0.,1-distance*distance/(light.radius*light.radius));
    if(isl&&(light.flags.x&1024)){double t=std::max(0.,std::min(1.,(light.radius-distance)*light.fadeZone));double metres=70;attenuation=.8*metres*metres/(distance*distance+std::max(light.sizeBias,.0001f))*t*t*(3-2*t);}
    double shadow=1;auto s=shadows[i];if(haveMap&&s.params.w!=0&&s.metadata.y==77&&s.metadata.x<2&&s.params.y>0){double point[4]={particle.position.x,particle.position.y,particle.position.z,1},q[4]{};for(int row=0;row<4;++row)for(int col=0;col<4;++col)q[row]+=s.transform.a[col*4+row]*point[col];
     if(std::abs(q[3])>1e-6){double x=q[0]/q[3],y=q[1]/q[3],z=q[2]/q[3];bool covered=true;double uvY=0,depth=0,falloff=1;
      if(s.params.x==0){covered=q[3]>0&&std::abs(x)<=1&&std::abs(y)<=1&&z>=0&&z<=1;uvY=y*.5+.5;depth=z-s.params.z;falloff=std::max(0.,1-x*x-y*y);}
      else{bool lower=q[2]<0,dual=s.params.x==2;double len=std::sqrt(x*x+y*y+z*z);covered=(dual||!lower)&&len>1e-6;if(covered){double uv=y/(len+std::abs(z))*(lower?-.5:.5)+.5;uvY=dual?(lower?1-.5*uv:.5*uv):uv;depth=std::min(1.,len/s.params.y)-s.params.z;}}
      if(covered){
       const double offsetsY[8]={0,.253,-.56,.524,-.131,-.445,.869,-.861};double sum=0;
       double lo=.5/16,hi=1-.5/16;
       if(s.params.x==2){if(q[2]<0)lo=.5+.5/16;else hi=.5-.5/16;}
       for(double offset:offsetsY){double sample=std::max(lo,std::min(hi,uvY+offset*.002));int row=int(std::floor(sample*16-.5));
        for(int r=0;r<2;++r){int y=std::max(0,std::min(15,row+r));double stored=(y<8)==(s.metadata.x==0)?.25:.75;sum+=(stored>depth?1.:0.)*.5;}}
       shadow=sum/8*falloff;
      }
     }
    }
    float colors[3]={light.color.x,light.color.y,light.color.z};for(int channel=0;channel<3;++channel){double color=colors[channel];if(linear){if(light.flags.x&2048)color/=3.141592653589793;else color=color*color*1.3;}expected[channel]+=color*attenuation*light.color.w*shadow;}
   }
   const auto got=static_cast<V*>(m.pData)[slot];float values[4]={got.x,got.y,got.z,got.w};for(int channel=0;channel<4;++channel){++checks;double want=channel==3?0:expected[channel];if(!std::isfinite(values[channel])||std::abs(values[channel]-want)>2e-4*std::max(1.,std::abs(want))){++failures;printf("FAIL %s slot=%u channel=%d got=%g oracle=%g\n",name,slot,channel,values[channel],want);}}
  }
  ctx->Unmap(staging.Get(),0);ID3D11ShaderResourceView* empty[11]{};ctx->CSSetShaderResources(0,11,empty);
 };
 auto particle=[](float x=100,float y=200,float z=304){Particle p{};p.position={x,y,z,0};p.velocity.w=10;p.sizeColor.x=1;return p;};
 auto light=[](){Light l{};l.color={.4f,.6f,.8f,.5f};l.radius=10;l.invRadius=.1f;l.fadeZone=.2f;l.sizeBias=4;l.position={0,0,4,0};return l;};
 auto box=[](uint32_t index){Room r{};r.center={100,200,304,0};r.extent={2,3,4,0};r.axis[0].x=r.axis[1].y=r.axis[2].z=1;r.metadata.x=index;return r;};
 auto shadow=[](float type,uint32_t slice,float w=1){Shadow s{};s.transform=Identity();s.transform.a[12]=-100;s.transform.a[13]=-200;s.transform.a[14]=-300;s.transform.a[15]=w;s.params={type,10,0,1};s.metadata={slice,77,0,0};return s;};
 auto a=light();run("single-centre",{particle()},{a},{},{});run("distance-boundaries",{particle(105),particle(110),particle(111),particle(100,200,300)},{a},{},{});
 auto b=a;b.position.x=3;b.color={.8f,.1f,.2f,.75f};run("multiple-additive",{particle(),particle(103)},{a,b},{},{});
 run("cluster-list",{particle()},{a,b},{},{},false,true,true);run("invalid-grid-fallback",{particle()},{a,b},{},{},false,true,true,true);
 run("asymmetric-view-projection",{particle(100.2f,200.4f)},{a},{},{},false,true,true,false,true,4);
 run("first-person",{particle(100.2f,200.4f)},{a},{},{},false,true,true,false,false);
 run("offscreen-near-far",{particle(103),particle(100,200,300),particle(100,200,301),particle(100,200,316),particle(100,200,317)},{a},{},{});
 auto bad=a;bad.radius=0;run("zero-radius",{particle()},{bad},{},{});bad=a;bad.radius=NAN;run("nan-radius",{particle()},{bad},{},{});bad=a;bad.flags.x=512;run("disabled",{particle()},{bad},{},{});bad=a;bad.color.w=0;run("zero-fade",{particle()},{bad},{},{});
 auto dead=particle();dead.velocity.w=0;auto expired=particle();expired.position.w=11;auto sizeZero=particle();sizeZero.sizeColor.x=0;auto nanParticle=particle();nanParticle.position.x=NAN;run("dead-and-invalid-slots",{dead,expired,sizeZero,nanParticle},{a},{},{});
 a.flags.x=1;a.rooms.x=1;run("per-particle-room",{particle(),particle(106)},{a},{},{box(1)});run("known-room-match",{particle()},{a},{},{box(0)});
 auto unionBox=box(0);unionBox.center.x=106;run("room-union",{particle(),particle(106)},{a},{},{box(1),unionBox});
 auto rotated=box(1);rotated.extent={1,5,4,0};rotated.axis[0]={0,1,0,0};rotated.axis[1]={-1,0,0,0};run("obb-rotation",{particle(104),particle(100,202)},{a},{},{rotated});
 auto invalidRoom=box(129);run("room-bitmap-bound",{particle()},{a},{},{invalidRoom});a.flags.x=0;
 run("linear-off",{particle()},{a},{},{});run("linear-on",{particle()},{a},{},{},true);a.flags.x=2048;run("linear-flag",{particle()},{a},{},{},true);a.flags.x=1024;run("inverse-square-centre",{particle(),particle(105),particle(109),particle(110)},{a},{},{});
 a.sizeBias=0;run("inverse-square-zero-bias",{particle()},{a},{},{});a.sizeBias=4;a.flags.x=0;
 for(float type:{1.f,2.f})for(uint32_t slice:{0u,1u}){auto s=shadow(type,slice,2);run(type==1?"hemi-nonunit-w":"dual-nonunit-w",{particle(104,200,300.001f),particle(104,200,299.999f),particle(100,200,308),particle(100,200,292)},{a},{s},{});}
 auto spot=shadow(0,1,2);run("spot-nonunit-w",{particle(100.4f,200.6f,301),particle(103,200,301)},{a},{spot},{});
 spot.transform.a[4]=.2f;spot.params.z=.01f;run("spot-asymmetric-matrix-bias",{particle(100.4f,200.6f,301)},{a},{spot},{});
 auto s=shadow(2,0);run("shadow-no-map",{particle()},{a},{s},{},false,false);s.metadata.y=76;run("shadow-stale-epoch",{particle()},{a},{s},{});s=shadow(2,2);run("shadow-invalid-slice",{particle()},{a},{s},{});s=shadow(2,0);s.transform.a[15]=0;run("shadow-invalid-w",{particle()},{a},{s},{});
 printf("L3B_POINT_CASES=%u CHECKS=%u FAILURES=%u ISL=%d\n",cases,checks,failures,isl);return failures?1:0;
} catch(HRESULT h){printf("HRESULT=%08x\n",unsigned(h));return 2;}catch(const std::exception& e){printf("ERROR=%s\n",e.what());return 2;}
