#include "ParticleLightState.h"
#include <cstdio>
int main() {
 unsigned checks=0,failures=0;
 auto check=[&](bool condition){++checks;if(!condition)++failures;};
 ParticleLightState::Publication p{12,3,true};
 check(p.Ready(12,1024)); check(!p.Ready(13,1024)); check(!p.Ready(12,2));
 p.complete=false;check(!p.Ready(12,1024));p={12,0,true};check(p.Ready(12,1024));
 ParticleLightState::ShadowOwnership s{123,456,12,7,true};
 check(s.Ready(123,456,12,4,4)); check(!s.Ready(124,456,12,4,4));
 check(!s.Ready(123,457,12,4,4));check(!s.Ready(123,456,13,4,4));
 check(!s.Ready(123,456,12,8,4));check(!s.Ready(123,456,12,4,3));
 check(!s.Ready(123,456,12,4,0));s.rendered=false;check(!s.Ready(123,456,12,4,4));
 s={0,456,12,7,true};check(!s.Ready(0,456,12,4,4));
 s={123,0,12,7,true};check(!s.Ready(123,0,12,4,4));
 printf("L3B_PRODUCTION_STATE_CHECKS=%u FAILURES=%u\n",checks,failures);return failures?1:0;
}
