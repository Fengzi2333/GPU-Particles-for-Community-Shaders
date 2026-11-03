#include "ParticleLightingFrame.h"
#include <cstdio>
#include <cstring>
#include <type_traits>
using namespace ParticleLighting;
int main()
{
 int failures=0, checks=0;
 auto check=[&](bool ok,const char* name){++checks; if(!ok){++failures;std::printf("FAIL %s\n",name);}};
 static_assert(std::is_trivially_copyable_v<Frame>);
 Frame f(9);
 check(!f.point.available && f.point.frame==9 && !std::strcmp(f.point.reason,"not_evaluated"),"fresh point verdict");
 SetPixelStates(f,true,false,true,true,false,true);
 check(f.ambient.available && f.directional.available && !f.ibl.available,"IBL missing keeps SH/directional");
 check(!f.directionalShadow.available && f.directional.available,"missing shadow keeps colour");
 f.point={false,9,0,"publication_not_ready"};
 check(f.ambient.available && f.directional.available,"point missing isolated");
 f.point={true,9,0,"available"}; f.localShadow={false,9,22,"atlas_not_ready"};
 check(f.point.available,"shadow missing keeps point");
 SetPixelStates(f,true,true,true,true,true,true);
 check(f.ibl.available && f.ibl.epoch==0,"authoritative valid IBL including black");
 check(f.EffectiveLit(.7f)==.7f,"normal configured Lit");
 SetPixelStates(f,false,true,true,true,true,true);
 check(f.EffectiveLit(.7f)==0,"core missing neutral Lit");
 check(!f.ambient.available && !f.directional.available && !f.ibl.available,"core missing context unavailable");
 Frame next(10);
 check(!next.point.available && next.point.frame==10 && !std::strcmp(next.point.reason,"not_evaluated"),"old frame not reused");
 check(!std::strcmp(DirectionalShadowState(9,false,false,false).reason,"no_feature"),"shadow feature precedence");
 check(!std::strcmp(DirectionalShadowState(9,true,false,false).reason,"no_map"),"shadow map precedence");
 check(!std::strcmp(DirectionalShadowState(9,true,true,false).reason,"no_light_data"),"shadow lights precedence");
 check(BeginPointEvaluation(next,true,true,true,true,true,true) && !next.point.available,"admission alone not success");
 check(!BeginPointEvaluation(next,true,true,false,true,true,true) && !std::strcmp(next.point.reason,"publication_not_ready"),"stale publication admission");
 check(!BeginPointEvaluation(next,true,true,true,false,true,true) && !std::strcmp(next.point.reason,"invalid_dimensions"),"dimension admission");
 check(!BeginPointEvaluation(next,true,true,true,true,false,true) && !std::strcmp(next.point.reason,"missing_point_resources"),"resource admission");
 check(!BeginPointEvaluation(next,true,true,true,true,true,false) && !std::strcmp(next.point.reason,"missing_core_constants"),"shared admission");
 check(!next.localShadow.available && next.localShadow.frame==10 && !std::strcmp(next.localShadow.reason,"not_evaluated"),"admission clears previous shadows");
 next.core={true,9,0,"available"};check(next.EffectiveLit(1)==0,"stale core cannot light current frame");
 std::printf("FRAME_CHECKS=%d FRAME_FAILED=%d\n",checks,failures);
 return failures;
}
