#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <vector>
#include <fstream>
#include <iostream>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include "../../CommunityShaders/src/Features/GPUParticlesMeshGpu.h"
using Microsoft::WRL::ComPtr;
using namespace GPUParticlesMesh;
using F=Float4; using U=UInt4;
static unsigned assertions=0;
static void hr(HRESULT r){if(FAILED(r))throw std::runtime_error("HRESULT "+std::to_string(unsigned(r)));}
static void close(float a,float b){++assertions;if(!std::isfinite(a)||std::abs(a-b)>3e-5f)throw std::runtime_error("actual="+std::to_string(a)+" expected="+std::to_string(b));}
static std::vector<char> load(const std::string& p){std::ifstream f(p,std::ios::binary);std::vector<char>b((std::istreambuf_iterator<char>(f)),{});if(b.empty())throw std::runtime_error("missing "+p);return b;}
struct Particle {float position[3],life,velocity[3],maxLife,size,color[3];unsigned emitter,padding[3];};
struct Vertex {float p[3],n[3],uv[2],t[4],c[4];};
struct Frame {F timing,camera,debug;float matrix[4][16];};
struct Render {F sizes[4],colors[4],position,soft;U slots;F uv,light,base,emission,parameters;U textures;};
static_assert(sizeof(Particle)==64&&sizeof(Vertex)==64&&sizeof(Frame)==304&&sizeof(Render)==272);
struct Output {float clip[4],uv[2],color[4],world[3],normal[3],tangent[4];};
static_assert(sizeof(Output)==80);
struct D3D {
 ComPtr<ID3D11Device>d;ComPtr<ID3D11DeviceContext>c;
 D3D(){D3D_FEATURE_LEVEL fl;hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,&fl,&c));}
 ComPtr<ID3D11Buffer> buffer(const void* p,unsigned bytes,unsigned bind,unsigned stride=0){D3D11_BUFFER_DESC b{};b.ByteWidth=bytes;b.BindFlags=bind;b.Usage=D3D11_USAGE_DEFAULT;if(stride){b.StructureByteStride=stride;b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;}D3D11_SUBRESOURCE_DATA s{};s.pSysMem=p;ComPtr<ID3D11Buffer>v;hr(d->CreateBuffer(&b,p?&s:nullptr,&v));return v;}
 ComPtr<ID3D11ShaderResourceView> srv(const void*p,unsigned count,unsigned stride){auto b=buffer(p,count*stride,D3D11_BIND_SHADER_RESOURCE,stride);ComPtr<ID3D11ShaderResourceView>v;hr(d->CreateShaderResourceView(b.Get(),nullptr,&v));return v;}
 void vs(unsigned slot,ID3D11ShaderResourceView*v){c->VSSetShaderResources(slot,1,&v);}
 void cb(unsigned slot,ID3D11Buffer*b){c->VSSetConstantBuffers(slot,1,&b);}
 std::vector<Output> draw(const std::vector<char>& bin,unsigned vertices,unsigned instances,bool extended=true,unsigned firstInstance=0){
  ComPtr<ID3D11VertexShader>vs;hr(d->CreateVertexShader(bin.data(),bin.size(),nullptr,&vs));
  D3D11_SO_DECLARATION_ENTRY decl[]={{0,"SV_POSITION",0,0,4,0},{0,"TEXCOORD",0,0,2,0},{0,"COLOR",0,0,4,0},{0,"TEXCOORD",2,0,3,0},{0,"TEXCOORD",9,0,3,0},{0,"TEXCOORD",10,0,4,0}};
  unsigned stride=extended?80:52;ComPtr<ID3D11GeometryShader>gs;hr(d->CreateGeometryShaderWithStreamOutput(bin.data(),bin.size(),decl,extended?6:4,&stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&gs));
  auto so=buffer(nullptr,4096,D3D11_BIND_STREAM_OUTPUT);auto* target=so.Get();unsigned offset=0;c->SOSetTargets(1,&target,&offset);
  c->VSSetShader(vs.Get(),nullptr,0);c->GSSetShader(gs.Get(),nullptr,0);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->DrawInstanced(vertices,instances,0,firstInstance);
  ID3D11Buffer*nil=nullptr;c->SOSetTargets(1,&nil,&offset);c->GSSetShader(nullptr,nullptr,0);
  D3D11_BUFFER_DESC desc{};so->GetDesc(&desc);desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer>read;hr(d->CreateBuffer(&desc,nullptr,&read));c->CopyResource(read.Get(),so.Get());D3D11_MAPPED_SUBRESOURCE mapped{};hr(c->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped));
  std::vector<Output> result(vertices*instances);for(unsigned i=0;i<result.size();++i)std::memcpy(&result[i],static_cast<char*>(mapped.pData)+i*stride,stride);c->Unmap(read.Get(),0);return result;
 }
};
int main(int argc,char**argv)try{
 if(argc!=2)throw std::runtime_error("usage: mesh_render_probe compiled-directory");std::string dir=argv[1];D3D g;
 auto shader=load(dir+"/vs-sorted.bin"),old=load(dir+"/legacy-vs.bin");
 Particle p{{10,20,30},.25f,{0,0,0},1,2,{.5f,.6f,.7f},0,{}};
 std::array<Particle,2> ps{p,p};ps[1].emitter=1;ps[1].position[0]=2;ps[1].position[1]=4;ps[1].position[2]=6;
 auto particle=g.srv(ps.data(),2,64);g.vs(0,particle.Get());
 unsigned list[2]={0,1};auto ls=g.srv(list,2,4);g.vs(1,ls.Get());
 Render r{};for(auto&s:r.sizes)s={.5f,0,0,0};for(auto&s:r.colors)s={.8f,.7f,.6f,.4f};std::array<Render,2>rs{r,r};auto renders=g.srv(rs.data(),2,272);g.vs(2,renders.Get());
 Frame f{};reinterpret_cast<unsigned*>(&f.timing)[2]=7;for(auto&m:f.matrix)for(int i=0;i<4;i++)m[i*5]=1;
 auto frame=g.buffer(&f,sizeof(f),D3D11_BIND_CONSTANT_BUFFER);g.cb(1,frame.Get());
 std::array<U,4>publication{U{0xabcdef01u,0x12345678u,7,41},U{0x87654321u,0xfedcba98u,7,1},U{0xabcdef01u,0x12345678u,0x87654321u,0xfedcba98u},U{7,41,1,0}};
 auto pub=g.buffer(publication.data(),64,D3D11_BIND_CONSTANT_BUFFER);g.cb(4,pub.Get());
 Vertex vertices[]={{{1,0,0},{1,1,1},{.2f,.3f},{1,-1,0,1},{.9f,.8f,.7f,.6f}},{{0,1,0},{1,1,1},{.4f,.5f},{1,-1,0,1},{1,1,1,1}},{{0,0,1},{1,1,1},{.6f,.7f},{1,-1,0,1},{1,1,1,1}}};
 auto vb=g.srv(vertices,3,64);g.vs(11,vb.Get());U face{0,1,2,0};auto faces=g.srv(&face,1,16);g.vs(12,faces.Get());
 Config config;config.valid=true;config.axisScale={2,3,4};config.flipV=false;
 EmitterGpu mesh=BuildEmitterGpu(config,{0,0,0,1},0,1,0,0,0x12345678abcdef01ull,7,41);
 std::array<EmitterGpu,2>configs{mesh,{}};auto cfg=g.srv(configs.data(),2,208);g.vs(13,cfg.Get());
 State state{{0,0,0,1},{0,0,.7071067811865475f,.7071067811865475f},{0,0,0},1};auto states=g.srv(&state,1,48);g.vs(14,states.Get());
 std::array<U,2>draws{U{0,1,0,1},U{}};auto drawsView=g.srv(draws.data(),2,16);g.vs(15,drawsView.Get());
 std::array<unsigned,2>ref{0,0};auto refs=g.srv(ref.data(),1,8);g.vs(10,refs.Get());
 std::ofstream evidence(dir+"/vs-numbers.csv");evidence<<"case,vertex,x,y,z,nx,ny,nz,uvx,uvy,handedness\n";
 for(int mirror=0;mirror<2;mirror++)for(int reverse=0;reverse<2;reverse++)for(int flip=0;flip<2;flip++){
  configs[0].axisScale={mirror?-2.f:2.f,3,4,float(flip)};cfg=g.srv(configs.data(),2,208);g.vs(13,cfg.Get());
  for(auto&v:vertices)for(auto&n:v.n)n=reverse?-1.f:1.f;vb=g.srv(vertices,3,64);g.vs(11,vb.Get());
  auto actual=g.draw(shader,3,1);
  double sx=mirror?-2:2,ny=1/sx,nx=-1./3,nz=.25;double norm=std::sqrt(nx*nx+ny*ny+nz*nz);double sign=reverse?-1:1;
  for(int i=0;i<3;i++){
   close(actual[i].world[0],float(10-vertices[i].p[1]*3));close(actual[i].world[1],float(20+vertices[i].p[0]*sx));close(actual[i].world[2],30+vertices[i].p[2]*4);
   close(actual[i].normal[0],float(sign*nx/norm));close(actual[i].normal[1],float(sign*ny/norm));close(actual[i].normal[2],float(sign*nz/norm));
   close(actual[i].uv[0],vertices[i].uv[0]);close(actual[i].uv[1],flip?1-vertices[i].uv[1]:vertices[i].uv[1]);
   close(actual[i].color[0],.4f);close(actual[i].color[1],.42f);close(actual[i].color[2],.42f);close(actual[i].color[3],.4f);
   close(actual[i].tangent[3],float((mirror?-1:1)*(flip?-1:1)));
   float ortho=0,tl=0;for(int a=0;a<3;a++){ortho+=actual[i].normal[a]*actual[i].tangent[a];tl+=actual[i].tangent[a]*actual[i].tangent[a];}close(ortho,0);close(tl,1);
   evidence<<mirror<<reverse<<flip<<','<<i;for(auto x:actual[i].world)evidence<<','<<x;for(auto x:actual[i].normal)evidence<<','<<x;evidence<<','<<actual[i].uv[0]<<','<<actual[i].uv[1]<<','<<actual[i].tangent[3]<<'\n';
  }
 }
 // Mutate each independent 64-bit identity half/frame/token, keeping the expected side immutable.
 for(auto address:std::array<std::pair<int,int>,9>{{{0,0},{0,1},{1,0},{1,1},{0,2},{1,2},{3,0},{0,3},{3,1}}}){
  auto bad=publication;reinterpret_cast<unsigned*>(&bad[address.first])[address.second]^=1;g.c->UpdateSubresource(pub.Get(),0,nullptr,bad.data(),0,0);auto result=g.draw(shader,3,1);for(auto v:result){close(v.clip[0],0);close(v.clip[1],0);close(v.clip[2],0);close(v.clip[3],1);close(v.normal[0],0);}
 }
 g.c->UpdateSubresource(pub.Get(),0,nullptr,publication.data(),0,0);
 // Same sorted list contains a real Mesh entry and legacy Billboard entry. Compare actual old VS output.
 ref={1,0};refs=g.srv(ref.data(),1,8);g.vs(10,refs.Get());auto mixed=g.draw(shader,3,1,false);auto legacy=g.draw(old,3,2,false);
 for(int i=0;i<3;i++)for(int a=0;a<13;a++)close(reinterpret_cast<float*>(&mixed[i])[a],reinterpret_cast<float*>(&legacy[3+i])[a]);
 // Cross branch uses the old plane budget mapping, including a second plane.
 struct CrossConfig{U mode,states;F scale,angles,orientation,rotation,velocity;U identity;};
 std::array<CrossConfig,2>cross{};cross[0].mode.x=~0u;cross[1].mode={0,0,2,0};cross[1].states={0,1,1,9};cross[1].scale={2,3,4,0};cross[1].identity.x=1;
 auto crossCfg=g.srv(cross.data(),2,128);g.vs(4,crossCfg.Get());std::array<F,2>crossState{F{0,0,0,1},F{.3f,0,0,0}};reinterpret_cast<unsigned*>(&crossState[1])[2]=1;auto crossStates=g.srv(crossState.data(),1,32);g.vs(5,crossStates.Get());U crossDraw{3,2,9,0};auto crossCB=g.buffer(&crossDraw,16,D3D11_BIND_CONSTANT_BUFFER);g.cb(2,crossCB.Get());
 auto crossShader=load(dir+"/vs-cross.bin"),oldCross=load(dir+"/legacy-cross.bin");
 for(unsigned plane=0;plane<2;plane++){ref={1,plane*2};refs=g.srv(ref.data(),1,8);g.vs(10,refs.Get());auto actual=g.draw(crossShader,3,1,false);auto expected=g.draw(oldCross,3,6,false);for(int i=0;i<3;i++)for(int a=0;a<13;a++)close(reinterpret_cast<float*>(&actual[i])[a],reinterpret_cast<float*>(&expected[(3+plane)*3+i])[a]);}
 // Ribbon references retain the high-bit segment identity and original endpoint/subdivision evaluator.
 struct Endpoint{float position[3],age,tangent[3],normalizedLength,arc[2],twist;unsigned valid,dense,previous,next,connected;};static_assert(sizeof(Endpoint)==64);
 std::array<Endpoint,2>endpoints{Endpoint{{0,0,0},0,{0,1,0},0,{0,0},0,1,0,~0u,1,0},Endpoint{{0,4,0},.5f,{0,1,0},1,{4,0},0,1,0,0,~0u,1}};
 auto endpointView=g.srv(endpoints.data(),2,64);g.vs(6,endpointView.Get());U segment{0,1,0,1};auto segmentView=g.srv(&segment,1,16);g.vs(7,segmentView.Get());
 std::array<F,12>ribbon{};reinterpret_cast<U&>(ribbon[0])={0,1,0,0};reinterpret_cast<U&>(ribbon[1])={0,1,0,0};reinterpret_cast<U&>(ribbon[2])={0,0,1,1};reinterpret_cast<U&>(ribbon[3])={0,0,71,72};ribbon[5]={0,1,1,0};ribbon[6]={1,0,0,0};ribbon[7]={0,0,0,1};reinterpret_cast<U&>(ribbon[11])={15,16,17,1};auto ribbonView=g.srv(ribbon.data(),1,192);g.vs(8,ribbonView.Get());
 std::array<U,2>ribbonDraw{U{2,3,71,72},U{15,16,17,1}};auto ribbonCB=g.buffer(ribbonDraw.data(),32,D3D11_BIND_CONSTANT_BUFFER);g.cb(3,ribbonCB.Get());
 list[1]=0x80000000u;ls=g.srv(list,2,4);g.vs(1,ls.Get());rs[1].slots.y=1;renders=g.srv(rs.data(),2,272);g.vs(2,renders.Get());ref={1,0};refs=g.srv(ref.data(),1,8);g.vs(10,refs.Get());
 auto ribbonShader=load(dir+"/vs-ribbon.bin"),oldRibbon=load(dir+"/legacy-ribbon.bin");auto actualRibbon=g.draw(ribbonShader,3,1,false),expectedRibbon=g.draw(oldRibbon,3,6,false);
 for(int i=0;i<3;i++)for(int a=0;a<13;a++)close(reinterpret_cast<float*>(&actualRibbon[i])[a],reinterpret_cast<float*>(&expectedRibbon[9+i])[a]);close(actualRibbon[2].world[1],4);
 std::cout<<"MESH_RENDER_VS_WARP=PASS assertions="<<assertions<<" nonuniform/mirror/reverse-normal/UV/TBN/curve/full-generation+frame/legacy SO\n";
 return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 2;}
