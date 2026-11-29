// Existing SO helpers only. Original scenarios/assertions remain untouched in the old file.
#include "../../CommunityShaders/src/Features/GPUParticlesMeshNif.h"
#define main MeshRenderOriginalEntry
#include "mesh_render_probe.cpp"
#undef main
#include "../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshFiles.h"
#include <iomanip>
#include <d3d11sdklayers.h>
#include <sstream>
#include "mesh_lifecycle_contract_finish.h"
static void demand(bool b,const char* m){++assertions;if(!b)throw std::runtime_error(m);}
template<class T>static void put(std::vector<std::byte>& b,size_t p,T v){std::memcpy(b.data()+p,&v,sizeof(v));}
int main(int argc,char** argv)try{
 demand(argc==2,"evidence argument");std::filesystem::path dir=argv[1];D3D g;g.c.Reset();g.d.Reset();hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&g.d,nullptr,&g.c));
 auto content=dir/"content";std::filesystem::create_directories(content/"meshes");
 std::ostringstream obj;obj<<std::setprecision(9)<<"mtllib twin.mtl\n";
 Asset::Data nif;std::vector<std::byte> indices(6);for(unsigned i=0;i<3;i++)put(indices,i*2,uint16_t(i));
 constexpr uint64_t descriptor=(uint64_t(1|2|8|16|1024)<<44)|7|(uint64_t(16)<<6)|(uint64_t(20)<<14)|(uint64_t(24)<<18);
 auto layout=Nif::Describe(descriptor);demand(bool(layout),"actual packed descriptor");
 const std::array<Asset::Float3,3> local{Asset::Float3{2,3,1},Asset::Float3{4,3,1},Asset::Float3{2,6,1}};
 const std::array<std::array<uint16_t,2>,3> uv{{{0x3400,0x3800},{0x3a00,0x3800},{0x3400,0x3b00}}};
 for(unsigned child=0;child<2;child++){
  std::vector<std::byte> vertices(layout->stride*3);
  for(unsigned i=0;i<3;i++){size_t b=i*layout->stride;for(unsigned a=0;a<3;a++)put(vertices,b+a*4,local[i][a]);put(vertices,b+12,1.f);put(vertices,b+layout->uv,uv[i][0]);put(vertices,b+layout->uv+2,uv[i][1]);
   for(unsigned a=0;a<4;a++){put(vertices,b+layout->normal+a,uint8_t(a==2?255:128));put(vertices,b+layout->bitangent+a,uint8_t(a==1?255:128));}}
  Nif::Transform root;root.translation={1,2,3};Nif::Transform node;node.translation={float(child*7),float(child*5),float(child*2)};node.scale=child?2.f:1.f;
  Asset::MaterialSource material;material.name=child?"blue":"red";material.baseColor=child?std::array<float,4>{.1f,.2f,.8f,1}:std::array<float,4>{.8f,.2f,.1f,1};
  material.metallic=.3f;material.roughness=.6f;material.explicitMetallicRoughness=true;
  Nif::PackedShape shape{vertices,indices,descriptor,3,1,0,0,false,Nif::Compose(root,node),material.name,material};demand(bool(Nif::Append(nif,shape)),"actual NIF Append child transform");
  // Independent authored OBJ coordinates, NOT copied from Append output (transform bugs must fail parity).
  for(unsigned i=0;i<3;i++){const float scale=child?2.f:1.f;obj<<"v "<<local[i][0]*scale+1+float(child*7)<<' '<<local[i][1]*scale+2+float(child*5)<<' '<<local[i][2]*scale+3+float(child*2)<<'\n';}
 }
 // OBJ is separately serialized, parsed from disk by the real Loader. Geometry uses the same authored basis/pivot, never recentered.
 for(unsigned c=0;c<2;c++)for(unsigned i=0;i<3;i++)obj<<"vt "<<Nif::Half(uv[i][0])<<' '<<Nif::Half(uv[i][1])<<'\n';
 const float quantizedXY=1.f/255.f,normalLength=std::sqrt(1+2*quantizedXY*quantizedXY);
 for(unsigned c=0;c<2;c++)for(unsigned i=0;i<3;i++)obj<<"vn "<<quantizedXY/normalLength<<' '<<quantizedXY/normalLength<<' '<<1.f/normalLength<<'\n';
 for(unsigned c=0;c<2;c++){obj<<"g "<<(c?"blue":"red")<<"\nusemtl "<<(c?"blue":"red")<<"\nf";for(unsigned i=0;i<3;i++){auto k=c*3+i+1;obj<<' '<<k<<'/'<<k<<'/'<<k;}obj<<'\n';}
 std::ofstream(content/"meshes/twin.obj")<<obj.str();std::ofstream(content/"meshes/twin.mtl")<<"newmtl red\nKd 0.8 0.2 0.1\nPm 0.3\nPr 0.6\nnewmtl blue\nKd 0.1 0.2 0.8\nPm 0.3\nPr 0.6\n";
 auto opened=Files::ContentRoot::Open(content);demand(bool(opened),"real content root");auto root=std::make_shared<Files::ContentRoot>(std::move(*opened));
 std::array<Asset::Data,2> normalized;std::ofstream numbers(dir/"asset-vs-numbers.csv");numbers<<"flip,corner,x,y,z,u,v,nx,ny,nz,tx,ty,tz,handedness,material\n";
 const auto shader=load((dir/"vs-sorted.bin").string());
 for(unsigned flip=0;flip<2;flip++){
  auto n=ContractFinish(nif,flip!=0);demand(bool(n),"extracted actual Loader Finish FlipV Normalize block");normalized[flip]=*n;
  Config config;config.valid=true;config.asset="meshes/twin.obj";config.format=AssetFormat::OBJ;config.flipV=flip!=0;MeshLoader loader;
  demand(bool(loader.Reset(1,root)),"OBJ loader reset");demand(bool(loader.Submit({1,0,config,{},{}})),"OBJ loader submit");demand(bool(loader.PumpGameThread()),"actual OBJ Loader->Normalize");auto results=loader.Drain(1);demand(results.size()==1&&bool(results[0].asset),"OBJ loaded result");const auto& o=*results[0].asset;
  demand(n->submeshes.size()==2&&o.submeshes.size()==2,"same double submesh count");demand(n->indices.size()==6&&o.indices.size()==6,"two triangles");
  for(unsigned tri=0;tri<2;tri++){
   demand(n->triangleMaterials[tri]==tri&&o.triangleMaterials[tri]==tri+1,"numeric slots preserve each format default-slot convention");
   const auto& nm=n->materials[n->triangleMaterials[tri]];const auto& om=o.materials[o.triangleMaterials[tri]];
   demand(nm.name==om.name,"semantic material slot name (OBJ has unused default slot)");close(nm.metallic,om.metallic);close(nm.roughness,om.roughness);for(unsigned a=0;a<4;a++)close(nm.baseColor[a],om.baseColor[a]);
   demand(n->submeshes[tri].materialSlot==n->triangleMaterials[tri]&&o.submeshes[tri].materialSlot==o.triangleMaterials[tri],"submesh triangle material slot agreement");
  }
  for(unsigned i=0;i<6;i++){const auto& a=n->vertices[n->indices[i]];const auto& b=o.vertices[o.indices[i]];for(unsigned j=0;j<3;j++){close(a.position[j],b.position[j]);close(a.normal[j],b.normal[j]);}for(unsigned j=0;j<2;j++)close(a.uv[j],b.uv[j]);for(unsigned j=0;j<4;j++){// UNORM8 authored tangent has a small quantization difference until regenerated.
    if(flip)close(a.tangent[j],b.tangent[j]);else demand(std::abs(a.tangent[j]-b.tangent[j])<.01f,"authored packed tangent within UNORM8 quantization");}}
  close(n->vertices[0].position[0],3);close(n->vertices[0].position[1],5);close(n->vertices[0].position[2],4); // nonzero pivot preserved
  Particle particle{{10,20,30},.25f,{0,0,0},1,1,{1,1,1},0,{}};auto particles=g.srv(&particle,1,64);g.vs(0,particles.Get());unsigned slot=0;auto list=g.srv(&slot,1,4);g.vs(1,list.Get());
  Render render{};for(auto& s:render.sizes)s={1,0,0,0};for(auto& c:render.colors)c={1,1,1,1};auto renders=g.srv(&render,1,272);g.vs(2,renders.Get());Frame frame{};reinterpret_cast<unsigned*>(&frame.timing)[2]=7;for(auto& m:frame.matrix)for(unsigned a=0;a<4;a++)m[a*5]=1;auto cb=g.buffer(&frame,sizeof(frame),D3D11_BIND_CONSTANT_BUFFER);g.cb(1,cb.Get());
  std::array<U,4> publication{U{1,1,7,41},U{41,1,7,1},U{1,1,41,1},U{7,41,2,0}};auto pub=g.buffer(publication.data(),64,D3D11_BIND_CONSTANT_BUFFER);g.cb(4,pub.Get());
  State state{{0,0,0,1},{0,0,0,1},{0,0,0},1};auto states=g.srv(&state,1,48);g.vs(14,states.Get());U draw{0,2,0,1};auto draws=g.srv(&draw,1,16);g.vs(15,draws.Get());
  std::array<unsigned,4> ref{0,0,0,1};auto refs=g.srv(ref.data(),2,8);g.vs(10,refs.Get());auto vertices=g.srv(n->vertices.data(),unsigned(n->vertices.size()),64);g.vs(11,vertices.Get());std::array<U,2> tris;for(unsigned t=0;t<2;t++)tris[t]={n->indices[t*3],n->indices[t*3+1],n->indices[t*3+2],n->triangleMaterials[t]};auto tv=g.srv(tris.data(),2,16);g.vs(12,tv.Get());
  auto packet=BuildEmitterGpu(config,{0,0,0,1},0,1,0,0,0x100000001ull,7,41);close(packet.axisScale.w,0);
#ifdef CONTRACT_NEGATIVE_DOUBLE_FLIP
  packet.axisScale.w=flip?1.f:0.f;
#endif
  auto configuration=g.srv(&packet,1,192);g.vs(13,configuration.Get());auto output=g.draw(shader,3,2);
  for(unsigned i=0;i<6;i++){const auto& v=n->vertices[n->indices[i]];const auto& a=output[i];for(unsigned j=0;j<3;j++){close(a.world[j],v.position[j]+particle.position[j]);close(a.normal[j],v.normal[j]);}for(unsigned j=0;j<2;j++)close(a.uv[j],v.uv[j]);for(unsigned j=0;j<4;j++)close(a.tangent[j],v.tangent[j]);numbers<<flip<<','<<i;for(float p:a.world)numbers<<','<<p;for(float u:a.uv)numbers<<','<<u;for(float p:a.normal)numbers<<','<<p;for(float p:a.tangent)numbers<<','<<p;numbers<<','<<n->triangleMaterials[i/3]<<'\n';}
 }
 for(unsigned i=0;i<6;i++){close(normalized[1].vertices[i].uv[1],1-normalized[0].vertices[i].uv[1]);demand(normalized[1].vertices[i].tangent[3]==-normalized[0].vertices[i].tangent[3],"NIF FlipV changes handedness once");}
 g.c->ClearState();ComPtr<ID3D11InfoQueue> info;hr(g.d.As(&info));unsigned serious=0;for(UINT64 i=0;i<info->GetNumStoredMessages();i++){SIZE_T length=0;info->GetMessage(i,nullptr,&length);std::vector<uint8_t> bytes(length);auto* msg=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());hr(info->GetMessage(i,msg,&length));std::cout<<"DEBUG severity="<<msg->Severity<<' '<<msg->pDescription<<'\n';if(msg->Severity<=D3D11_MESSAGE_SEVERITY_ERROR)serious++;}demand(serious==0,"VS SO D3D debug corruption/errors");std::cout<<"ASSET_DEBUG_ERRORS="<<serious<<'\n';
 std::cout<<"ASSET_CONTRACT=PASS ASSERTIONS="<<assertions<<" NIF_GAME_DEMAND_EXECUTED=0\nSCOPE=synthetic descriptor actual Append + extracted Finish UV/Normalize; real disk OBJ Loader; actual unchanged MeshRenderVS SO; no BSModelDB Demand claim\n";return 0;
}catch(const std::exception& e){std::cerr<<"ASSET_CONTRACT_FAIL "<<e.what()<<'\n';return 1;}
