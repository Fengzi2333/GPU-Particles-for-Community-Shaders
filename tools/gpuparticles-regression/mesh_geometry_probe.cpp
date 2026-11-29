// Actual production CS execution on D3D11 WARP; no renderer/game dependencies.
#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include "../../CommunityShaders/src/Features/GPUParticlesMeshGeometry.h"
using Microsoft::WRL::ComPtr;
namespace G = GPUParticlesMesh::Geometry;
using U = std::uint32_t;
static void check(HRESULT h) { if(FAILED(h)) throw std::runtime_error("HRESULT="+std::to_string(U(h))); }
struct Particle {
 float position[3]{},life=0,velocity[3]{},maxLife=1,size=1,color[3]{1,1,1};
 U emitterIndex=0; float padding[3]{};
};
static_assert(sizeof(Particle)==64 && offsetof(Particle,emitterIndex)==48);
static_assert((1u << D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP)==G::MaximumBufferElements);
static_assert(D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION==G::MaximumDispatchGroups);
struct Buffer {
 ComPtr<ID3D11Buffer> buffer;
 ComPtr<ID3D11ShaderResourceView> srv;
 ComPtr<ID3D11UnorderedAccessView> uav;
 U bytes;
};
struct Device {
 ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
 ComPtr<ID3D11Buffer> cb;
 std::array<ComPtr<ID3D11ComputeShader>,5> shaders;
 explicit Device(const std::filesystem::path& path) {
  D3D_FEATURE_LEVEL fl;
  check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&fl,&context));
  if(fl<D3D_FEATURE_LEVEL_11_0) throw std::runtime_error("WARP FL11 required");
  const char* names[]={"Count","Scan","Add","Expand","Args"};
  for(int i=0;i<5;++i) {
   std::ifstream f(path/(std::string(names[i])+".bin"),std::ios::binary);
   std::vector<char> b((std::istreambuf_iterator<char>(f)),{});
   if(b.empty()) throw std::runtime_error("missing compiled CS");
   check(device->CreateComputeShader(b.data(),b.size(),nullptr,&shaders[i]));
  }
  D3D11_BUFFER_DESC d{};d.ByteWidth=sizeof(G::Constants);d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
  check(device->CreateBuffer(&d,nullptr,&cb));
  std::cout<<"D3D_DRIVER_TYPE_WARP FL="<<std::hex<<fl<<std::dec<<"\n";
 }
 Buffer make(U count,U stride,const void* input=nullptr,bool raw=false,bool indirect=false) {
  Buffer b{};b.bytes=std::max(count,1u)*stride;
  D3D11_BUFFER_DESC d{};d.ByteWidth=b.bytes;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
  d.MiscFlags=raw?D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS:D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  if(indirect)d.MiscFlags|=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
  d.StructureByteStride=raw?0:stride;
  D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=input;
  check(device->CreateBuffer(&d,input?&initial:nullptr,&b.buffer));
  D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.ViewDimension=D3D11_SRV_DIMENSION_BUFFEREX;
  s.Format=raw?DXGI_FORMAT_R32_TYPELESS:DXGI_FORMAT_UNKNOWN;s.BufferEx.NumElements=raw?b.bytes/4:std::max(count,1u);s.BufferEx.Flags=raw?D3D11_BUFFEREX_SRV_FLAG_RAW:0;
  check(device->CreateShaderResourceView(b.buffer.Get(),&s,&b.srv));
  D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;u.Format=s.Format;u.Buffer.NumElements=s.BufferEx.NumElements;u.Buffer.Flags=raw?D3D11_BUFFER_UAV_FLAG_RAW:0;
  check(device->CreateUnorderedAccessView(b.buffer.Get(),&u,&b.uav));
  const U poison[4]={0xdeadbeef,0xdeadbeef,0xdeadbeef,0xdeadbeef};
  if(!input)context->ClearUnorderedAccessViewUint(b.uav.Get(),poison);
  return b;
 }
 void dispatch(int stage,G::Constants c,std::array<ID3D11ShaderResourceView*,5> srvs,
  std::array<ID3D11UnorderedAccessView*,5> uavs,U groups) {
  // Explicitly unbind EVERY view before rebinding SRV/UAV roles between levels.
  std::array<ID3D11ShaderResourceView*,5> emptyS{};std::array<ID3D11UnorderedAccessView*,5> emptyU{};
  context->CSSetShaderResources(0,5,emptyS.data());context->CSSetUnorderedAccessViews(0,5,emptyU.data(),nullptr);
  context->UpdateSubresource(cb.Get(),0,nullptr,&c,0,0);ID3D11Buffer* p=cb.Get();context->CSSetConstantBuffers(0,1,&p);
  context->CSSetShader(shaders[stage].Get(),nullptr,0);
  context->CSSetShaderResources(0,5,srvs.data());context->CSSetUnorderedAccessViews(0,5,uavs.data(),nullptr);
  context->Dispatch(groups,1,1);
 }
 std::vector<U> read(const Buffer& b,const std::filesystem::path& path) {
  context->ClearState();D3D11_BUFFER_DESC d{};b.buffer->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;d.StructureByteStride=0;
  ComPtr<ID3D11Buffer> staging;check(device->CreateBuffer(&d,nullptr,&staging));context->CopyResource(staging.Get(),b.buffer.Get());
  D3D11_MAPPED_SUBRESOURCE m{};check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));
  std::vector<U> result(b.bytes/4);std::memcpy(result.data(),m.pData,b.bytes);context->Unmap(staging.Get(),0);
  std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<const char*>(result.data()),b.bytes);return result;
 }
};
struct Fixture {
 std::string name;std::vector<U> references;std::vector<Particle> particles{Particle{}};
 std::vector<G::Descriptor> descriptors{{0,0,0,1}};U ribbonCount=0,capacity=1048576;
 U triangleLimit=G::DefaultTriangleLimit,dispatchGroupLimit=G::MaximumDispatchGroups;
 bool ready=true,epoch=true,skipInit=false,injectFault=false,dimensionFault=false;
};
static U oracleCount(const Fixture& f,U r,bool& fault) {
 if(r==0xffffffffu)return 0;
 if(r&0x80000000u)return (r&0x7fffffffu)<f.ribbonCount?2:0;
 if(r>=f.particles.size())return 0;
 const auto& p=f.particles[r];
 // Count submitted triangles, not the stricter per-shape VS visibility test.
 if(!std::isfinite(p.maxLife) || p.maxLife<=0)return 0;
 if(p.emitterIndex>=f.descriptors.size()){fault=true;return 0;}
 const auto& d=f.descriptors[p.emitterIndex];
 if(d.valid!=1){fault=true;return 0;}
 switch(d.type) {
 case 0:return 2;
 case 2:if(d.crossPlaneCount && d.crossPlaneCount<=0x7fffffffu)return 2*d.crossPlaneCount;break;
 case 4:if(d.meshTriangleCount)return d.meshTriangleCount;break;
 }
 fault=true;return 0;
}
static int failures=0;
static void expect(bool ok,const std::string& message) {
 if(!ok){++failures;if(failures<=25)std::cerr<<"ASSERT "<<message<<"\n";}
}
static void execute(Device& d,const Fixture& f,const std::filesystem::path& out) {
 const U n=U(f.references.size());
 const auto plan=G::Plan(n,f.capacity,U(f.descriptors.size()),0);
 if(!plan.valid)throw std::runtime_error("invalid test allocation");
 auto refs=d.make(n,4,n?f.references.data():nullptr);
 auto particles=d.make(U(f.particles.size()),64,f.particles.data());
 auto descriptors=d.make(U(f.descriptors.size()),16,f.descriptors.data());
 auto counts=d.make(std::max(n,1u),4);
 auto triangles=d.make(f.capacity,8);
 auto status=d.make(4,4,nullptr,true),args=d.make(4,4,nullptr,true,true);
 std::vector<Buffer> prefix,sums;
 for(auto level:plan.levels){prefix.push_back(d.make(level.count,4));sums.push_back(d.make(level.blocks,4));}
 G::Constants c{};c.entryCount=n;c.particleCount=U(f.particles.size())+(f.dimensionFault?1:0);c.descriptorCount=U(f.descriptors.size());c.ribbonCount=f.ribbonCount;
 c.outputCapacity=f.capacity;c.triangleLimit=f.triangleLimit;c.epoch=17;c.expectedEpoch=f.epoch?17:18;c.ready=f.ready?1:0;
 std::array<ID3D11ShaderResourceView*,5> s{};std::array<ID3D11UnorderedAccessView*,5> u{};u[3]=status.uav.Get();u[4]=args.uav.Get();
 if(!f.skipInit)d.dispatch(4,c,s,u,1);
 if(f.injectFault){U data[4]={64,17,0,1};d.context->UpdateSubresource(status.buffer.Get(),0,nullptr,data,0,0);}
 // Same entry-base chunking for Count, Scan, Add and Expand; Args stays one group.
 auto dispatchRange=[&](int stage,U count) {
  for(auto chunk:G::Dispatches(count,f.dispatchGroupLimit)) {
   auto chunkConstants=c;chunkConstants.baseIndex=chunk.baseIndex;
   d.dispatch(stage,chunkConstants,s,u,chunk.groups);
  }
 };
 s[0]=refs.srv.Get();s[1]=particles.srv.Get();s[2]=descriptors.srv.Get();u[0]=counts.uav.Get();u[4]=nullptr;
 dispatchRange(0,n);
 s={};u={};u[3]=status.uav.Get();
 if(n) {
  for(size_t l=0;l<plan.levels.size();++l){c.scanCount=plan.levels[l].count;s[3]=l?sums[l-1].srv.Get():counts.srv.Get();u[0]=prefix[l].uav.Get();u[1]=sums[l].uav.Get();dispatchRange(1,plan.levels[l].count);}
  u[1]=nullptr;
  for(int l=int(plan.levels.size())-2;l>=0;--l){c.scanCount=plan.levels[l].count;s[3]=prefix[l+1].srv.Get();u[0]=prefix[l].uav.Get();dispatchRange(2,plan.levels[l].count);}
 }
 s={};u={};u[3]=status.uav.Get();s[3]=prefix[0].srv.Get();s[4]=sums.back().srv.Get();u[2]=triangles.uav.Get();
 c.scanCount=0;dispatchRange(3,f.capacity);
 s={};u={};s[3]=sums.back().srv.Get();u[3]=status.uav.Get();u[4]=args.uav.Get();c.phase=1;d.dispatch(4,c,s,u,1);
 auto stem=out/f.name;
 auto a=d.read(args,stem.string()+".args.raw");auto st=d.read(status,stem.string()+".status.raw");
 auto co=d.read(counts,stem.string()+".counts.raw");auto pr=d.read(prefix[0],stem.string()+".prefix.raw");
 auto total=d.read(sums.back(),stem.string()+".total.raw");
 auto tr=d.read(triangles,stem.string()+".triangles.raw");
 bool fault=!f.ready||!f.epoch||f.skipInit||f.injectFault||f.dimensionFault;
 std::vector<U> expected(n);std::uint64_t sum=0;
 for(U i=0;i<n;++i){expected[i]=oracleCount(f,f.references[i],fault);sum+=expected[i];}
 bool rejected=fault||sum>f.capacity||sum>f.triangleLimit||f.triangleLimit==0||f.capacity>f.triangleLimit;
 expect(a[0]==3&&a[1]==(rejected?0:sum)&&a[2]==0&&a[3]==0,f.name+" indirect args incl old poison");
 expect((st[0]!=0)==rejected,f.name+" diagnostic fault");
 if(!fault && sum<=0xffffffffull) {
  std::uint64_t prefixValue=0;
  for(U i=0;i<n;++i){expect(co[i]==expected[i],f.name+" count["+std::to_string(i)+"]");expect(pr[i]==prefixValue,f.name+" prefix["+std::to_string(i)+"]");prefixValue+=expected[i];}
  if(n)expect(total[0]==sum,f.name+" root total");
 }
 if(!rejected) {
  U tri=0;
  for(U i=0;i<n;++i)for(U j=0;j<expected[i];++j,++tri)expect(tr[2*tri]==i&&tr[2*tri+1]==j,f.name+" ordered triangle["+std::to_string(tri)+"]");
 }
 std::cout<<f.name<<" entries="<<n<<" oracleTriangles="<<sum<<" args="<<a[1]<<" fault="<<st[0]<<" failures="<<failures<<"\n";
}
int main(int argc,char**argv) try {
 if(argc!=3)throw std::runtime_error("usage: mesh_geometry_probe compiled-directory raw-output-directory");
 std::filesystem::create_directories(argv[2]);
 std::uint64_t bound=0;
 expect(G::PotentialTriangles({{{0,0,0,1},3},{{2,0,8,1},2},{{3,0,0,1},4},{{4,101,0,1},5}},bound)&&bound==551,"CPU all-form upper bound");
 expect(!G::PotentialTriangles({{{1,0,0,1},1}},bound),"CPU rejects Volume");
 expect(!G::PotentialTriangles({{{2,0,0xffffffffu,1},1}},bound),"CPU rejects cross multiplication overflow");
 expect(!G::PotentialTriangles({{{4,0xffffffffu,0,1},0xffffffffu},{{4,0xffffffffu,0,1},0xffffffffu}},bound),"CPU uint64 accumulation overflow");
 auto plan=G::Plan(4194304,1048576,4,0xffffffffull);
 expect(plan.valid&&plan.levels.size()==3&&plan.bytes==42074788,"CPU full scratch byte formula");
 expect(!G::Plan(G::MaximumEntries+1,1,1,0).valid&&!G::Plan(1,1,1,0x100000000ull).valid&&!G::Plan(1,1,1,0,1).valid,"CPU limits and budget");
 expect(G::Plan(4194304+65536,1,1,2ull*(4194304+65536)).valid,"CPU mixed pool + SourceHistory Ribbon entries above 4M");
 expect(G::Plan(1,1048577,1,1048577).valid&&G::Plan(1,4194305,1,4194305).valid,"CPU configurable triangle budget above 1M and 4M");
 const auto unlimitedBudget=std::numeric_limits<std::uint64_t>::max();
 expect(G::Plan(G::MaximumEntries,G::MaximumBufferElements,G::MaximumBufferElements,0xffffffffull,unlimitedBudget).valid,"CPU real buffer representation edge");
 expect(!G::Plan(1,G::MaximumBufferElements+1,1,0,unlimitedBudget).valid&&!G::Plan(1,1,G::MaximumBufferElements+1,0,unlimitedBudget).valid,"CPU ByteWidth/element protection");
 for(U count:{65535u*256,65535u*256+1,G::MaximumEntries}) {
  auto chunks=G::Dispatches(count);U base=0;
  for(auto chunk:chunks){expect(chunk.baseIndex==base&&chunk.groups>0&&chunk.groups<=65535,"CPU dispatch continuous/bounded");base+=chunk.groups*256;}
  expect(base>=count&&base-count<256&&chunks.size()>=(count>65535u*256?2u:1u),"CPU dispatch boundary coverage");
 }
 std::cout<<"CPU_PLANNING_LIMITS=PASS representationElements="<<G::MaximumEntries<<" mixedHistoryEntries="<<(4194304+65536)<<"\n";
 Device d(argv[1]);std::vector<Fixture> fixtures;
 Fixture f;f.name="mixed_bucket_order";f.descriptors={{0,0,0,1},{2,0,3,1},{4,1,0,1},{4,7,0,1}};f.particles.resize(7);
 for(U i=0;i<7;++i)f.particles[i].emitterIndex=i%4;
 f.particles[4].maxLife=0;f.particles[5].life=1;f.particles[6].size=0;
 f.references={3,0x80000002,1,0,2,4,0xffffffff,0x80000003,999,5,6,2,1};f.ribbonCount=3;fixtures.push_back(f);
 for(U n:{1u,255u,256u,257u,65535u,65536u,65537u}){f=Fixture{};f.name="billboard_scan_"+std::to_string(n);f.references.resize(n,0);fixtures.push_back(f);}
 f=Fixture{};f.name="cross_65537";f.references.resize(65537,0);f.descriptors={{2,0,3,1}};fixtures.push_back(f);
 f=Fixture{};f.name="ribbon_257";f.ribbonCount=257;for(U i=0;i<257;++i)f.references.push_back(0x80000000|i);fixtures.push_back(f);
 f=Fixture{};f.name="mesh_variable_1025";f.particles.resize(3);f.particles[0].emitterIndex=0;f.particles[1].emitterIndex=1;f.particles[2].emitterIndex=2;f.descriptors={{4,1,0,1},{4,17,0,1},{4,9,0,1}};for(U i=0;i<1025;++i)f.references.push_back((i*7)%3);fixtures.push_back(f);
 f=Fixture{};f.name="empty_poisoned_args";fixtures.push_back(f);
 f=Fixture{};f.name="billboard_terminal_frame";f.references={0,1,2};f.particles.resize(3);f.particles[0].life=1;f.particles[1].life=1.1f;f.particles[2].size=0;fixtures.push_back(f);
 f=Fixture{};f.name="dead_zero";f.references={0,0xffffffff,100,0x80000000};f.particles[0].maxLife=0;fixtures.push_back(f);
 for(U count:{1048575u,1048576u,1048577u}){f=Fixture{};f.name="triangle_boundary_"+std::to_string(count);f.references={0};f.descriptors={{4,count,0,1}};fixtures.push_back(f);}
 f=Fixture{};f.name="capacity_plus_one";f.capacity=1;f.references={0};fixtures.push_back(f);
 f=Fixture{};f.name="uint_overflow";f.references={0,0};f.descriptors={{4,0xffffffffu,0,1}};fixtures.push_back(f);
 f=Fixture{};f.name="cross_overflow";f.references={0};f.descriptors={{2,0,0x80000000u,1}};fixtures.push_back(f);
 f=Fixture{};f.name="unknown_descriptor";f.references={0};f.descriptors[0].type=9;fixtures.push_back(f);
 f.name="volume_rejected";f.descriptors[0].type=1;fixtures.push_back(f);
 f=Fixture{};f.name="descriptor_unready";f.references={0};f.descriptors[0].valid=0;fixtures.push_back(f);
 f=Fixture{};f.name="descriptor_oob";f.references={0};f.particles[0].emitterIndex=1;fixtures.push_back(f);
 f=Fixture{};f.name="epoch_mismatch";f.references={0};f.epoch=false;fixtures.push_back(f);
 f=Fixture{};f.name="unready";f.references={0};f.ready=false;fixtures.push_back(f);
 f=Fixture{};f.name="old_status_no_init";f.references={0};f.skipInit=true;fixtures.push_back(f);
 f=Fixture{};f.name="fault_injection";f.references={0};f.injectFault=true;fixtures.push_back(f);
 f=Fixture{};f.name="input_dimensions";f.references={0};f.dimensionFault=true;fixtures.push_back(f);
 f=Fixture{};f.name="pool_4M_sparse";f.references.resize(4194304,0xffffffffu);f.references.back()=0;fixtures.push_back(f);
 for(U triangles:{1048577u,4194305u}) {
  f=Fixture{};f.name="configured_triangle_limit_"+std::to_string(triangles);f.references={0};f.capacity=triangles;f.triangleLimit=triangles;f.descriptors={{4,triangles,0,1}};fixtures.push_back(f);
 }
 f=Fixture{};f.name="mixed_history_above_4M";f.references.resize(4194304+257,0xffffffffu);f.references[4194304]=0;f.references.back()=0x80000000u;f.ribbonCount=1;fixtures.push_back(f);
 f=Fixture{};f.name="chunked_mixed_scan_expand";f.references.resize(65537);f.ribbonCount=1;f.dispatchGroupLimit=64;
 for(U i=0;i<65537;++i)f.references[i]=i%2?0:0x80000000u;fixtures.push_back(f);
 for(const auto& fixture:fixtures)execute(d,fixture,argv[2]);
 std::cout<<"MESH_GEOMETRY_ASSERTIONS="<<(failures?"FAIL":"PASS")<<" failures="<<failures<<" cases="<<fixtures.size()<<"\n";
 return failures?2:0;
} catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
