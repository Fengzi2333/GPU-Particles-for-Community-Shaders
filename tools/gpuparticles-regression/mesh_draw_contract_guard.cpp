// Real production guard, real WARP context; no replacement guard or mock draw.
#define main UnusedMeshLeafMain
#include "mesh_render_probe.cpp"
#undef main
#include "../../CommunityShaders/src/Features/GPUParticlesMeshDrawBindings.h"
#include <d3dcompiler.h>
#include <d3d11sdklayers.h>
#include <string>
static void require(bool x,const char* s){++assertions;if(!x)throw std::runtime_error(s);}
static ComPtr<ID3DBlob> compile(const std::string& text,const char* entry,const char* profile){ComPtr<ID3DBlob>b,e;HRESULT r=D3DCompile(text.data(),text.size(),nullptr,nullptr,nullptr,entry,profile,D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_SKIP_OPTIMIZATION,0,&b,&e);if(FAILED(r)&&e)std::cerr<<(char*)e->GetBufferPointer();hr(r);return b;}
struct Snapshot {
 std::vector<uintptr_t> values;
 template<class T>void pointer(T*p){if(!p)throw std::runtime_error("nonempty Get* sentinel missing at index="+std::to_string(values.size()));++assertions;values.push_back(reinterpret_cast<uintptr_t>(p));if(p)p->Release();}
 Snapshot(ID3D11DeviceContext*c){
  ID3D11VertexShader*v{};ID3D11PixelShader*p{};ID3D11GeometryShader*g{};ID3D11HullShader*h{};ID3D11DomainShader*d{};ID3D11ClassInstance*i[256]{};UINT n=256;
  c->VSGetShader(&v,i,&n);pointer(v);instances(i,n);n=256;c->PSGetShader(&p,i,&n);pointer(p);instances(i,n);n=256;c->GSGetShader(&g,i,&n);pointer(g);instances(i,n);n=256;c->HSGetShader(&h,i,&n);pointer(h);instances(i,n);n=256;c->DSGetShader(&d,i,&n);pointer(d);instances(i,n);
  ID3D11Buffer*b[9]{};c->VSGetConstantBuffers(0,5,b);for(unsigned j=0;j<5;j++)pointer(b[j]);c->PSGetConstantBuffers(0,9,b);for(auto*x:b)pointer(x);
  ID3D11ShaderResourceView*s[16]{};c->VSGetShaderResources(0,16,s);for(auto*x:s)pointer(x);c->PSGetShaderResources(39,8,s);for(unsigned j=0;j<8;j++)pointer(s[j]);
  ID3D11SamplerState*t{};for(UINT slot:{2u,4u}){c->PSGetSamplers(slot,1,&t);pointer(t);}ID3D11RasterizerState*r{};c->RSGetState(&r);pointer(r);ID3D11InputLayout*l{};c->IAGetInputLayout(&l);pointer(l);D3D11_PRIMITIVE_TOPOLOGY topology;c->IAGetPrimitiveTopology(&topology);values.push_back(topology);
 }
 void instances(ID3D11ClassInstance**i,UINT n){require(n==1,"real dynamic linkage instance count must be one");values.push_back(n);for(UINT j=0;j<n;j++)pointer(i[j]);}
};
#ifndef MESH_DRAW_CONTRACT_GUARD_NO_MAIN
int main(int argc,char**argv)try{
 if(argc!=2)throw std::runtime_error("evidence directory required");std::string out=argv[1];D3D g;D3D_FEATURE_LEVEL level;g.c.Reset();g.d.Reset();hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&g.d,&level,&g.c));ComPtr<ID3D11InfoQueue>queue;hr(g.d.As(&queue));
 const std::string common="interface IValue{float Value();};class ValueClass:IValue{float Value(){return .75;}};IValue selected;struct V{float4 p:SV_Position;};";
 auto vb=compile(common+"V vertex(float3 p:POSITION){V o;o.p=float4(p,selected.Value());return o;}","vertex","vs_5_0");
 auto pb=compile(common+"float4 pixel(V i):SV_Target{return selected.Value();}","pixel","ps_5_0");
 auto gb=compile(common+"[maxvertexcount(3)]void geometry(triangle V v[3],inout TriangleStream<V>s){for(uint i=0;i<3;i++){v[i].p.w=selected.Value();s.Append(v[i]);}}","geometry","gs_5_0");
 auto hb=compile(common+"struct H{float e[3]:SV_TessFactor;float i:SV_InsideTessFactor;};H patch(InputPatch<V,3>p){H h;h.e[0]=h.e[1]=h.e[2]=h.i=selected.Value();return h;}[domain(\"tri\")][partitioning(\"integer\")][outputtopology(\"triangle_cw\")][outputcontrolpoints(3)][patchconstantfunc(\"patch\")]V hull(InputPatch<V,3>p,uint i:SV_OutputControlPointID){return p[i];}","hull","hs_5_0");
 auto db=compile(common+"struct H{float e[3]:SV_TessFactor;float i:SV_InsideTessFactor;};[domain(\"tri\")]V domain(H h,float3 u:SV_DomainLocation,const OutputPatch<V,3>p){V o;o.p=p[0].p*u.x+p[1].p*u.y+p[2].p*u.z;o.p.w=selected.Value();return o;}","domain","ds_5_0");
 ComPtr<ID3D11ClassLinkage>link;hr(g.d->CreateClassLinkage(&link));ComPtr<ID3D11ClassInstance>instance;
 ComPtr<ID3D11VertexShader>vs;ComPtr<ID3D11PixelShader>ps;ComPtr<ID3D11GeometryShader>gs;ComPtr<ID3D11HullShader>hs;ComPtr<ID3D11DomainShader>ds;
 hr(g.d->CreateVertexShader(vb->GetBufferPointer(),vb->GetBufferSize(),link.Get(),&vs));hr(g.d->CreatePixelShader(pb->GetBufferPointer(),pb->GetBufferSize(),link.Get(),&ps));hr(g.d->CreateGeometryShader(gb->GetBufferPointer(),gb->GetBufferSize(),link.Get(),&gs));hr(g.d->CreateHullShader(hb->GetBufferPointer(),hb->GetBufferSize(),link.Get(),&hs));hr(g.d->CreateDomainShader(db->GetBufferPointer(),db->GetBufferSize(),link.Get(),&ds));
 hr(link->CreateClassInstance("ValueClass",0,0,0,0,&instance));
 D3D11_INPUT_ELEMENT_DESC element{"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0};ComPtr<ID3D11InputLayout>layout;hr(g.d->CreateInputLayout(&element,1,vb->GetBufferPointer(),vb->GetBufferSize(),&layout));
 std::array<ComPtr<ID3D11Buffer>,14>buffers;for(auto&b:buffers)b=g.buffer(nullptr,64,D3D11_BIND_CONSTANT_BUFFER);std::array<ComPtr<ID3D11ShaderResourceView>,24>views;U data{1,2,3,4};for(auto&v:views)v=g.srv(&data,1,16);
 D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_MIRROR;sd.MaxLOD=3;ComPtr<ID3D11SamplerState>s2,s4;hr(g.d->CreateSamplerState(&sd,&s2));sd.MaxLOD=5;hr(g.d->CreateSamplerState(&sd,&s4));D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_WIREFRAME;rd.CullMode=D3D11_CULL_FRONT;rd.DepthBias=3;rd.DepthClipEnable=true;ComPtr<ID3D11RasterizerState>rs;hr(g.d->CreateRasterizerState(&rd,&rs));
 auto set=[&](){auto*i=instance.Get();g.c->VSSetShader(vs.Get(),&i,1);g.c->PSSetShader(ps.Get(),&i,1);g.c->GSSetShader(gs.Get(),&i,1);g.c->HSSetShader(hs.Get(),&i,1);g.c->DSSetShader(ds.Get(),&i,1);for(UINT j=0;j<5;j++){auto*b=buffers[j].Get();g.c->VSSetConstantBuffers(j,1,&b);}for(UINT j=0;j<9;j++){auto*b=buffers[5+j].Get();g.c->PSSetConstantBuffers(j,1,&b);}for(UINT j=0;j<16;j++){auto*v=views[j].Get();g.c->VSSetShaderResources(j,1,&v);}for(UINT j=0;j<8;j++){auto*v=views[16+j].Get();g.c->PSSetShaderResources(39+j,1,&v);}auto*s=s2.Get();g.c->PSSetSamplers(2,1,&s);s=s4.Get();g.c->PSSetSamplers(4,1,&s);g.c->RSSetState(rs.Get());g.c->IASetInputLayout(layout.Get());g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);};
 auto aliasBuffer=g.buffer(&data,16,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,16);ComPtr<ID3D11ShaderResourceView>alias;ComPtr<ID3D11UnorderedAccessView>uav;hr(g.d->CreateShaderResourceView(aliasBuffer.Get(),nullptr,&alias));hr(g.d->CreateUnorderedAccessView(aliasBuffer.Get(),nullptr,&uav));
 std::ofstream debug(out+"/guard-debug.txt"),report(out+"/guard-checks.txt");
 for(unsigned path=0;path<3;path++){
  g.c->ClearState();queue->ClearStoredMessages();set();
  for(UINT64 j=0;j<queue->GetNumStoredMessages();j++){SIZE_T size=0;queue->GetMessage(j,nullptr,&size);std::vector<char>bytes(size);auto*m=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());hr(queue->GetMessage(j,m,&size));debug<<"sentinel,"<<m->Severity<<','<<m->pDescription<<'\n';if(m->Severity<=D3D11_MESSAGE_SEVERITY_WARNING)throw std::runtime_error(std::string("sentinel bind: ")+m->pDescription);}
  Snapshot before(g.c.Get());queue->ClearStoredMessages();bool caught=false;
  try{MainDrawBindings actual(g.c.Get());ID3D11Buffer*b[9]{};ID3D11ShaderResourceView*v[16]{};ID3D11SamplerState*s=nullptr;g.c->VSSetShader(nullptr,nullptr,0);g.c->PSSetShader(nullptr,nullptr,0);g.c->VSSetConstantBuffers(0,5,b);g.c->PSSetConstantBuffers(0,9,b);g.c->VSSetShaderResources(0,16,v);g.c->PSSetShaderResources(39,8,v);g.c->PSSetSamplers(2,1,&s);g.c->PSSetSamplers(4,1,&s);g.c->RSSetState(nullptr);g.c->IASetInputLayout(nullptr);g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   if(path==2){auto*a=alias.Get();g.c->VSSetShaderResources(10,1,&a);g.c->PSSetShaderResources(39,1,&a);}if(path==1)throw std::runtime_error("intentional unwind");
  }catch(const std::runtime_error&e){if(std::string(e.what())!="intentional unwind")throw;caught=true;}
  require(caught==(path==1),"exception route");Snapshot after(g.c.Get());require(before.values==after.values,"production MainDrawBindings Get* restoration mismatch");
  if(path==2){auto*u=uav.Get();g.c->CSSetUnorderedAccessViews(0,1,&u,nullptr);ComPtr<ID3D11UnorderedAccessView>actual;g.c->CSGetUnorderedAccessViews(0,1,&actual);require(actual.Get()==u,"alias SRVs released before UAV bind");u=nullptr;g.c->CSSetUnorderedAccessViews(0,1,&u,nullptr);Snapshot final(g.c.Get());require(final.values==before.values,"alias UAV bind changed restored state");}
  unsigned warnings=0;for(UINT64 j=0;j<queue->GetNumStoredMessages();j++){SIZE_T size=0;queue->GetMessage(j,nullptr,&size);std::vector<char>bytes(size);auto*m=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());hr(queue->GetMessage(j,m,&size));debug<<path<<','<<m->Severity<<','<<m->ID<<','<<m->pDescription<<'\n';if(m->Severity<=D3D11_MESSAGE_SEVERITY_WARNING)warnings++;}require(warnings==0,"D3D warning/error in guard path");report<<"path="<<path<<" Get* entries="<<before.values.size()<<" warning_error="<<warnings<<" PASS\n";
 }
 g.c->ClearState();std::cout<<"MESH_MAIN_DRAW_REAL_GUARD=PASS assertions="<<assertions<<" normal/exception/alias; all touched slots; VS/PS/GS/HS/DS real class instances\n";return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 2;}
#endif
