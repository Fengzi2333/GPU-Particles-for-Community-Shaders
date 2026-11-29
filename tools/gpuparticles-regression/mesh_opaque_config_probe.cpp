#include "GPUParticlesMeshOpaqueFog.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include "opaque-modes.generated.h"

template <class Mode> concept HasSeparatePremultipliedMode = requires { Mode::Premultiplied; };
static_assert(!HasSeparatePremultipliedMode<BlendMode>);

namespace { unsigned assertions=0, failures=0, warnings=0; std::ofstream rows;
void check(bool value,const std::string& name){++assertions;if(!value)++failures;rows<<name<<','<<(value?1:0)<<'\n';}
struct FixtureIni {std::string blend,render;};
struct Parsed {std::string name="fixture",fileName="fixture.ini";BlendMode blendMode=BlendMode::Additive;RenderMode renderMode=RenderMode::Billboard;};
// Named adapters for INI retrieval and diagnostics; the real production mode-selection body is extracted below.
std::string GetIniString(const FixtureIni& ini,const char*,const char* key,const char*){return std::string_view(key)=="BlendMode"?ini.blend:ini.render;}
bool EqualsIgnoreCase(std::string_view a,std::string_view b){return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](unsigned char x,unsigned char y){return std::tolower(x)==std::tolower(y);});}
template<class... T>void WarnUnimplementedValue(T&&...){++warnings;}
namespace logger {template<class... T>void warn(T&&...){++warnings;}}
bool parse(const FixtureIni& ini,Parsed& parsed){
#ifdef OPAQUE_CONFIG_NEGATIVE
#include "opaque-modes-negative.generated.inl"
#else
#include "opaque-modes.generated.inl"
#endif
return true;}
}
int main(int argc,char** argv)try{
 if(argc!=2)throw std::runtime_error("evidence directory required");
 rows.open(std::filesystem::path(argv[1])/"assertions.csv");rows<<"case,pass\n";
 for(const std::string blend:{"Additive","Alpha","Premultiplied","Premult","aLpHa","pReMuLtIpLiEd","pReMuLt"}){
  for(const auto& render:{"Billboard","CrossBillboard","Ribbon","Volume","Mesh"}){
   Parsed p;warnings=0;check(parse({blend,render},p),"old_mode_accepted_"+blend+render);
   const auto expected=blend=="Additive"?BlendMode::Additive:BlendMode::Alpha;
   check(p.blendMode==expected&&warnings==0,"old_mode_identity_"+blend+render);
  }
 }
 for(const auto& name:{"Opaque","opaque","oPaQuE"}){Parsed p;warnings=0;check(parse({name,"mesh"},p)&&p.blendMode==BlendMode::Opaque&&p.renderMode==RenderMode::Mesh&&warnings==0,std::string("opaque_mesh_")+name);}
 for(const auto& render:{"Billboard","CrossBillboard","Ribbon","Volume","unknown"}){Parsed p;warnings=0;check(!parse({"Opaque",render},p)&&warnings==1,std::string("opaque_nonmesh_rejected_")+render);}
 {Parsed p;warnings=0;check(parse({"unknown","Billboard"},p)&&p.blendMode==BlendMode::Additive&&warnings==1,"legacy_unknown_blend_fallback");}
 using namespace GPUParticlesMesh;using namespace GPUParticlesMesh::Opaque;
 const Float4 nearColor{.1f,.2f,.3f,99},farColor{.7f,.8f,.9f,99};
 for(uint32_t frame:{0u,1u,0x7fffffffu,0x80000000u,0xffffffffu}){
  const auto data=BuildFogData(nearColor,farColor,100,1100,2,.8f,frame);
  check(data.publication.x==frame&&data.publication.y==1&&data.publication.z==0&&data.publication.w==0,"fog_full_uint_frame_"+std::to_string(frame));
  check(std::abs(data.parameters.x-.1f)<1e-7f&&std::abs(data.parameters.y-.001f)<1e-9f&&data.parameters.z==2&&data.parameters.w==.8f,"fog_native_equation_parameters_"+std::to_string(frame));
  check(data.nearColor.x==nearColor.x&&data.farColor.z==farColor.z&&data.nearColor.w==0&&data.farColor.w==0,"fog_color_copy_"+std::to_string(frame));
 }
 const float nan=std::numeric_limits<float>::quiet_NaN(),inf=std::numeric_limits<float>::infinity();
 const auto invalid=[&](Float4 a,Float4 b,float n,float f,float p,float c,const char* name){const auto data=BuildFogData(a,b,n,f,p,c,17);check(data.publication.x==17&&data.publication.y==0,name);};
 invalid(nearColor,farColor,10,10,1,1,"fog_equal_distances");invalid(nearColor,farColor,11,10,1,1,"fog_reversed_distances");
 invalid(nearColor,farColor,nan,10,1,1,"fog_nan_near");invalid(nearColor,farColor,1,inf,1,1,"fog_infinite_far");
 invalid(nearColor,farColor,1,10,-1,1,"fog_negative_power");invalid(nearColor,farColor,1,10,nan,1,"fog_nan_power");
 invalid(nearColor,farColor,1,10,1,1.1f,"fog_excess_clamp");invalid(nearColor,farColor,1,10,1,-.1f,"fog_negative_clamp");
 invalid({-1,0,0,0},farColor,1,10,1,1,"fog_negative_color");invalid(nearColor,{0,inf,0,0},1,10,1,1,"fog_infinite_color");
 check(sizeof(FogData)==64&&offsetof(FogData,publication)==48,"fog_cpu_hlsl_layout");
 rows.close();std::cout<<"MESH_OPAQUE_CONFIG="<<(failures?"FAIL":"PASS")<<" assertions="<<assertions<<" failures="<<failures<<" scope=production-mode-prefix-and-FogData named-INI-adapters\n";
 return failures?2:0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 3;}
