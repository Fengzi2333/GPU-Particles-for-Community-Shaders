#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#undef near
#undef far
using Microsoft::WRL::ComPtr;
static void HR(HRESULT h){if(FAILED(h))throw std::runtime_error("HRESULT "+std::to_string(h));}
struct Includes : ID3DInclude {
 std::string privateRoot,publicRoot;
 HRESULT __stdcall Open(D3D_INCLUDE_TYPE,LPCSTR name,LPCVOID,LPCVOID* data,UINT* bytes)override{
  std::ifstream f(privateRoot+"/"+name,std::ios::binary);if(!f){f.clear();f.open(publicRoot+"/"+name,std::ios::binary);}if(!f)return E_FAIL;
  std::string text((std::istreambuf_iterator<char>(f)),{});char* p=new char[text.size()];std::memcpy(p,text.data(),text.size());*data=p;*bytes=UINT(text.size());return S_OK;
 }
 HRESULT __stdcall Close(LPCVOID p)override{delete[] static_cast<const char*>(p);return S_OK;}
};
struct Constants {float projection[2][16]{},inverse[2][16]{};unsigned configuration[4]{},batch[4]{};float source[4]{};unsigned control[4]{1,0,0,0};};
static_assert(sizeof(Constants)==320);
struct Query {float point[4];unsigned options[4]{};};
static constexpr double scale=1./281474976710656.;
static constexpr double tolerance=3e-6; // Absolute T error; fixed before baseline RED.
struct Fixture {
 unsigned width,height,layers;std::vector<float> values;Constants cb;
 Fixture(unsigned w,unsigned h,unsigned z):width(w),height(h),layers(z),values(w*h*z*2){cb.configuration[0]=w;cb.configuration[1]=h;cb.configuration[2]=z;for(int c=0;c<2;++c)for(int i=0;i<4;++i)cb.projection[c][i*5]=cb.inverse[c][i*5]=1;}
 double Tap(int x,int y,double depth,unsigned cascade)const{
  x=std::clamp(x,0,int(width)-1);y=std::clamp(y,0,int(height)-1);
  double physical=cb.source[cascade]==0?depth:1-depth;double d=physical*layers;unsigned layer=std::min(unsigned(d),layers-1);double fraction=d-layer;
  auto at=[&](unsigned z){return double(values[((cascade*layers+z)*height+unsigned(y))*width+unsigned(x)]);};
  double previous=layer?at(layer-1):0,current=at(layer);
  if(!std::isfinite(previous)||!std::isfinite(current)||previous<0||current<0)return 1;
  if(previous>=80*scale)return std::exp(-80.);
  return std::exp(-std::min(80.,(previous+fraction*std::max(0.,current-previous))/scale));
 }
 double Oracle(const Query& q)const{
  unsigned c=q.options[0];double u=q.point[0],v=q.point[1],z=q.point[2];
  if(c>=2||q.options[2]||q.options[3]||!std::isfinite(u)||!std::isfinite(v)||!std::isfinite(z)||u<0||v<0||z<0||u>1||v>1||z>1)return 1;
  double x=u*width-.5,y=v*height-.5,fx=x-std::floor(x),fy=y-std::floor(y);int ix=int(std::floor(x)),iy=int(std::floor(y));
  return (1-fx)*(1-fy)*Tap(ix,iy,z,c)+fx*(1-fy)*Tap(ix+1,iy,z,c)+(1-fx)*fy*Tap(ix,iy+1,z,c)+fx*fy*Tap(ix+1,iy+1,z,c);
 }
 double Scene(const Query& q)const{
  if(cb.control[0]!=1)return 1;
  Query near=q,far=q;near.options[0]=0;far.options[0]=1;near.options[2]=near.options[3]=far.options[2]=far.options[3]=0;
  near.point[0]+=cb.projection[0][12];far.point[0]+=cb.projection[1][12];
  auto valid=[](const Query& p){for(int i=0;i<3;++i)if(!std::isfinite(p.point[i])||p.point[i]<0||p.point[i]>1)return false;return true;};
  bool n=valid(near),f=valid(far);if(!n)return f?Oracle(far):1;if(!f)return Oracle(near);
  double e=1;for(int i=0;i<3;++i)e=std::min(e,std::min(double(near.point[i]),1-double(near.point[i]))*(i==2?double(layers):double(cb.configuration[i])/4));
  e=std::clamp(e,0.,1.);double weight=e*e*(3-2*e);return Oracle(far)*(1-weight)+Oracle(near)*weight;
 }
};
static Query Q(float x,float y,float z,unsigned c=0){return {{x,y,z,0},{c,0,0,0}};}
static unsigned failures=0,checks=0;static double maxError=0;
static void Check(float got,double expected,const char* label){++checks;double error=std::abs(double(got)-expected);maxError=std::max(maxError,error);if(!std::isfinite(got)||got<0||got>1||error>tolerance){if(failures++<24)std::cout<<"FAIL: "<<label<<" got="<<got<<" expected="<<expected<<'\n';}}
int main(int argc,char** argv){try{
 if(argc!=5)throw std::runtime_error("args: shader private-root public-root csv");
 Includes include;include.privateRoot=argv[2];include.publicRoot=argv[3];ComPtr<ID3DBlob> compute;
 for(auto stage: {std::pair{"COMPUTESHADER","cs_5_0"},std::pair{"VSHADER","vs_5_0"},std::pair{"PSHADER","ps_5_0"}}){
  D3D_SHADER_MACRO macros[]{{stage.first,"1"},{"WINPC",""},{"DX11",""},{nullptr,nullptr}};ComPtr<ID3DBlob> code,errors;std::wstring path(argv[1],argv[1]+std::strlen(argv[1]));auto hr=D3DCompileFromFile(path.c_str(),macros,&include,"main",stage.second,D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_WARNINGS_ARE_ERRORS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);if(errors)std::cout<<static_cast<const char*>(errors->GetBufferPointer());HR(hr);if(stage.first==std::string("COMPUTESHADER"))compute=code;std::cout<<"SHADER_COMPILE="<<stage.second<<" PASS roots="<<include.privateRoot<<";"<<include.publicRoot<<'\n';
 }
 std::cout<<"COMPILE_EXIT=0\n";
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));ComPtr<ID3D11ComputeShader> shader;HR(device->CreateComputeShader(compute->GetBufferPointer(),compute->GetBufferSize(),nullptr,&shader));
 std::ofstream csv(argv[4]);csv<<"fixture,x,y,z,cascade,T,oracle,scene,sceneOracle\n"<<std::setprecision(10);
 auto run=[&](const char* name,Fixture& fixture,const std::vector<Query>& queries){
  D3D11_TEXTURE2D_DESC td{};td.Width=fixture.width;td.Height=fixture.height;td.ArraySize=fixture.layers*2;td.MipLevels=td.SampleDesc.Count=1;td.Format=DXGI_FORMAT_R32_FLOAT;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  std::vector<D3D11_SUBRESOURCE_DATA> initial(td.ArraySize);for(unsigned i=0;i<td.ArraySize;++i){initial[i].pSysMem=fixture.values.data()+i*fixture.width*fixture.height;initial[i].SysMemPitch=fixture.width*4;}
  ComPtr<ID3D11Texture2D> texture;ComPtr<ID3D11ShaderResourceView> prefix;HR(device->CreateTexture2D(&td,initial.data(),&texture));HR(device->CreateShaderResourceView(texture.Get(),nullptr,&prefix));
  auto buffer=[&](unsigned bytes,unsigned stride,unsigned flags,const void* data,ComPtr<ID3D11Buffer>& b){D3D11_BUFFER_DESC d{};d.ByteWidth=bytes;d.BindFlags=flags;d.StructureByteStride=stride;d.MiscFlags=stride?D3D11_RESOURCE_MISC_BUFFER_STRUCTURED:0;D3D11_SUBRESOURCE_DATA s{};s.pSysMem=data;HR(device->CreateBuffer(&d,data?&s:nullptr,&b));};
  ComPtr<ID3D11Buffer> input,output,constants;buffer(unsigned(queries.size()*sizeof(Query)),sizeof(Query),D3D11_BIND_SHADER_RESOURCE,queries.data(),input);buffer(unsigned(queries.size()*8),8,D3D11_BIND_UNORDERED_ACCESS,nullptr,output);buffer(sizeof(Constants),0,D3D11_BIND_CONSTANT_BUFFER,&fixture.cb,constants);
  ComPtr<ID3D11ShaderResourceView> inputView;ComPtr<ID3D11UnorderedAccessView> outputView;HR(device->CreateShaderResourceView(input.Get(),nullptr,&inputView));HR(device->CreateUnorderedAccessView(output.Get(),nullptr,&outputView));auto* a=inputView.Get();auto* b=prefix.Get();auto* u=outputView.Get();auto* cb=constants.Get();context->CSSetShaderResources(0,1,&a);context->CSSetShaderResources(126,1,&b);context->CSSetUnorderedAccessViews(0,1,&u,nullptr);context->CSSetConstantBuffers(13,1,&cb);context->CSSetShader(shader.Get(),nullptr,0);context->Dispatch(unsigned((queries.size()+63)/64),1,1);context->ClearState();
  D3D11_BUFFER_DESC rd{};output->GetDesc(&rd);rd.BindFlags=rd.MiscFlags=rd.StructureByteStride=0;rd.Usage=D3D11_USAGE_STAGING;rd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer> staging;HR(device->CreateBuffer(&rd,nullptr,&staging));context->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE mapped{};HR(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));const float* values=static_cast<const float*>(mapped.pData);
  for(size_t i=0;i<queries.size();++i){const auto& q=queries[i];double expected=fixture.Oracle(q),scene=fixture.Scene(q);const bool outside=q.point[0]<0||q.point[0]>1||q.point[1]<0||q.point[1]>1;Check(values[2*i],expected,outside?"outside coverage neutral":"bilinear T oracle");Check(values[2*i+1],scene,"public scene cascade oracle");csv<<name<<','<<q.point[0]<<','<<q.point[1]<<','<<q.point[2]<<','<<q.options[0]<<','<<values[2*i]<<','<<expected<<','<<values[2*i+1]<<','<<scene<<'\n';}
  context->Unmap(staging.Get(),0);std::cout<<"FIXTURE="<<name<<" cases="<<queries.size()<<'\n';
 };
 Fixture nonlinear(2,2,2);for(unsigned c=0;c<2;++c)for(unsigned z=0;z<2;++z)for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x)nonlinear.values[((c*2+z)*2+y)*2+x]=float((x?std::log(4.):0)*(z+1)/2*scale);
 std::vector<Query> queries{Q(.5f,.5f,1),Q(-.00001f,.5f,1),Q(1.00001f,.5f,1)};
 for(int y=0;y<=40;++y)for(int x=0;x<=40;++x)queries.push_back(Q(x/40.f,y/40.f,.73f));
 for(float x:{0.f,.24999f,.25f,.25001f,.49999f,.5f,.50001f,.75f,1.f})for(float depth:{0.f,.001f,.25f,.5f,.999f,1.f,-.001f,1.001f})for(unsigned c=0;c<2;++c)queries.push_back(Q(x,.25f,depth,c));
 queries.push_back(Q(.5f,.5f,.5f,2));queries.push_back(Q(std::numeric_limits<float>::quiet_NaN(),.5f,.5f));queries.push_back(Q(.5f,std::numeric_limits<float>::infinity(),.5f));queries.push_back(Q(.5f,.5f,std::numeric_limits<float>::quiet_NaN()));
 for(unsigned i=1;i<=2;++i){auto q=Q(.5f,.5f,.5f);q.options[2]=i;queries.push_back(q);q.options[2]=0;q.options[3]=i;queries.push_back(q);}run("nonlinear",nonlinear,queries);
 nonlinear.cb.source[0]=nonlinear.cb.source[1]=1;run("reversed",nonlinear,queries);
 nonlinear.cb.projection[0][12]=2;run("far-only",nonlinear,queries);nonlinear.cb.projection[1][12]=-2;run("no-coverage",nonlinear,queries);nonlinear.cb.control[0]=0;run("unauthorized",nonlinear,queries);
 for(unsigned width:{1u,3u})for(unsigned height:{1u,3u}){
  Fixture f(width,height,4);for(unsigned c=0;c<2;++c)for(unsigned z=0;z<4;++z)for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x)f.values[((c*4+z)*height+y)*width+x]=float((.2+x*.7+y*.3+c*.4)*(z+1)/4*scale);
  std::vector<Query> grid;for(int y=0;y<=32;++y)for(int x=0;x<=32;++x)for(float z:{0.f,.125f,.375f,1.f})grid.push_back(Q(x/32.f,y/32.f,z));for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x)grid.push_back(Q((x+.5f)/width,(y+.5f)/height,1));run("asymmetric",f,grid);
  for(float tau:{0.f,1.f,80.f,160.f,100000.f}){for(unsigned c=0;c<2;++c)for(unsigned z=0;z<4;++z)for(unsigned i=0;i<width*height;++i)f.values[(c*4+z)*width*height+i]=float(double(tau)*(z+1)/4*scale);run("uniform-cap",f,grid);}
 }
 Fixture invalid(2,2,2);for(float bad:{-1.f,std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity()}){std::fill(invalid.values.begin(),invalid.values.end(),float(std::log(4.)*scale));invalid.values[0]=bad;invalid.values[4]=bad;run("invalid-tap",invalid,{Q(.5f,.5f,1),Q(.75f,.75f,1),Q(.25f,.25f,0),Q(.25f,.25f,1)});}
 std::cout<<std::setprecision(10)<<"CHECKS="<<checks<<" FAILURES="<<failures<<" MAX_ABSOLUTE_ERROR="<<maxError<<" TOLERANCE="<<tolerance<<"\nEXECUTION_EXIT="<<(failures?1:0)<<'\n';return failures?1:0;
 }catch(const std::exception& e){std::cout<<"ERROR: "<<e.what()<<'\n';return 2;}}
