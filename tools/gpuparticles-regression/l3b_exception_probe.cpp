#include "ParticleLightState.h"
#include <vector>
#include <new>
#include <cstdio>
#include <memory>
#include <iterator>
struct ID3D11ShaderResourceView {};
struct View { ID3D11ShaderResourceView* get(){return nullptr;} };
struct Resource { View srv; };
struct Context { unsigned bindings{}; void PSSetShaderResources(unsigned,unsigned,ID3D11ShaderResourceView**){++bindings;} } context;
struct State { int tracyCtx{}; void BeginPerfEvent(const char*){} void EndPerfEvent(){} } state;
namespace globals { namespace d3d { auto* context=&::context; } inline auto* state=&::state; }
#define ZoneScoped
#define TracyD3D11Zone(...)
#define ARRAYSIZE(a) std::size(a)
struct LightLimitFix {
 std::unique_ptr<Resource> lights=std::make_unique<Resource>(),lightIndexList=std::make_unique<Resource>(),lightGrid=std::make_unique<Resource>();
 struct {ParticleLightState::Publication publication;} particleSnapshot;
 bool failOriginal{};
 void UpdateLights(){if(failOriginal)throw std::bad_alloc();}
 void Prepass();
};
// This is extracted verbatim from the REAL production Prepass by the runner.
#include "l3b_prepass_under_test.h"
static int allocationsUntilFailure=-1;
template<class T> struct FailingAllocator {
 using value_type=T;
 FailingAllocator()=default;
 template<class U> FailingAllocator(const FailingAllocator<U>&){}
 T* allocate(std::size_t n){if(allocationsUntilFailure==0)throw std::bad_alloc();if(allocationsUntilFailure>0)--allocationsUntilFailure;return std::allocator<T>{}.allocate(n);}
 void deallocate(T* p,std::size_t n){std::allocator<T>{}.deallocate(p,n);}
};
int main(){unsigned checks=0,failures=0;auto check=[&](bool ok,const char* name){++checks;if(!ok){++failures;printf("FAIL %s\n",name);}};
 LightLimitFix llf;llf.failOriginal=true;bool propagated=false;try{llf.Prepass();}catch(const std::bad_alloc&){propagated=true;}
 check(propagated,"original LLF failure must retain original propagation");check(context.bindings==0,"must not bind old SRVs after original LLF failed");
 llf.failOriginal=false;llf.Prepass();check(context.bindings==1,"normal original Prepass still binds lights");
 // Inject REAL std::vector allocations into the SAME optional-work helper that
 // production uses around identities, extras, camera and publication allocations.
 for(int failAt=0;failAt<5;++failAt){
  allocationsUntilFailure=failAt;ParticleLightState::SidecarWork work;std::vector<int> ordinary;bool escaped=false,published=false;unsigned clusters=0;
  auto optional=[&]{std::vector<int,FailingAllocator<int>> allocated(8,7);if(allocated[0]!=7)throw 1;};
  try{
   for(int light=0;light<3;++light){ordinary.push_back(light);work.Try(optional);}
   work.Try(optional); // camera allocation; original cluster is NOT inside this optional scope
   ++clusters;
   work.Try([&]{optional();published=true;});
  }catch(...){escaped=true;}
  check(!escaped,"particle allocation must not escape");check(ordinary.size()==3&&clusters==1,"ordinary upload input and cluster must complete after optional failure");check(!work.available&&!published,"failed optional publication must remain unavailable");
 }
 allocationsUntilFailure=-1;ParticleLightState::SidecarWork work;bool ran=false;work.Try([&]{ran=true;});check(ran&&work.available,"normal optional work still runs");
 printf("L3B_EXCEPTION_ISOLATION_CHECKS=%u FAILURES=%u\n",checks,failures);return failures?1:0;
}
