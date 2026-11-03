// Executes wrappers extracted verbatim from Hooks.cpp; no vtable patch or GPU required.
#define CINTERFACE
#define D3D11_NO_HELPERS
#include <d3d11.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace REL { template<class T> using Relocation = T*; }
namespace {
std::vector<int> events;
ID3D11DeviceContext* observedContext;
ID3D11Resource* observedDestination;
ID3D11DepthStencilView* observedView;
unsigned observedFlags;
}
namespace GPUParticlesUtilityProbe {
void BeforeDraw(ID3D11DeviceContext* context) { events.push_back(1); observedContext = context; }
}
namespace ParticleShadowRuntime {
void BeforeDraw(ID3D11DeviceContext* context) noexcept { events.push_back(2); observedContext = context; }
void BeforeClear(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, unsigned flags) noexcept {
 events.push_back(2); observedContext = context; observedView = view; observedFlags = flags;
}
void BeforeWrite(ID3D11DeviceContext* context, ID3D11Resource* destination) noexcept {
 events.push_back(2); observedContext = context; observedDestination = destination;
}
void UnknownCommands(ID3D11DeviceContext* context) noexcept { events.push_back(2); observedContext = context; }
}
#include "l3b_shadow_hooks_extracted.h"

// The Windows SDK's C vtable includes the inherited IUnknown/DeviceChild slots.
#define ABI(Wrapper, Method, Index) \
 static_assert(offsetof(ID3D11DeviceContextVtbl, Method) / sizeof(void*) == Index); \
 static_assert(std::is_same_v<decltype(&Wrapper::thunk), decltype(ID3D11DeviceContextVtbl::Method)>)
ABI(UtilityProbeDrawIndexed, DrawIndexed, 12);
ABI(UtilityProbeDraw, Draw, 13);
ABI(UtilityProbeDrawIndexedInstanced, DrawIndexedInstanced, 20);
ABI(UtilityProbeDrawInstanced, DrawInstanced, 21);
ABI(UtilityProbeDrawAuto, DrawAuto, 38);
ABI(UtilityProbeDrawIndirect<39>, DrawIndexedInstancedIndirect, 39);
ABI(UtilityProbeDrawIndirect<40>, DrawInstancedIndirect, 40);
#ifdef HAS_ParticleShadowClearDepthStencilView
ABI(ParticleShadowClearDepthStencilView, ClearDepthStencilView, 53);
#endif
#ifdef HAS_ParticleShadowCopySubresourceRegion
ABI(ParticleShadowCopySubresourceRegion, CopySubresourceRegion, 46);
#endif
#ifdef HAS_ParticleShadowCopyResource
ABI(ParticleShadowCopyResource, CopyResource, 47);
#endif
#ifdef HAS_ParticleShadowUpdateSubresource
ABI(ParticleShadowUpdateSubresource, UpdateSubresource, 48);
#endif
#ifdef HAS_ParticleShadowResolveSubresource
ABI(ParticleShadowResolveSubresource, ResolveSubresource, 57);
#endif
#ifdef HAS_ParticleShadowExecuteCommandList
ABI(ParticleShadowExecuteCommandList, ExecuteCommandList, 58);
#endif

template<class T> T Argument(std::size_t index) {
 if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(std::uintptr_t(0x1000 + index * 0x100));
 else if constexpr (std::is_enum_v<T>) return static_cast<T>(DXGI_FORMAT_R32_FLOAT);
 else if constexpr (std::is_floating_point_v<T>) return static_cast<T>(0.375);
 else if constexpr (std::is_signed_v<T>) return static_cast<T>(-17 - static_cast<int>(index));
 else return static_cast<T>(31 + index);
}

template<class> struct Exercise;
template<class... A> struct Exercise<void(STDMETHODCALLTYPE*)(A...)> {
 static inline std::tuple<A...> received;
 static inline unsigned calls;
 static void STDMETHODCALLTYPE Original(A... args) { events.push_back(3); received = {args...}; ++calls; }
 template<std::size_t... I> static auto Arguments(std::index_sequence<I...>) { return std::tuple<A...>{Argument<A>(I)...}; }
 template<class W> static bool Run(int mode, bool enabled) {
  particleShadowHooksInstalled = enabled;
  const auto args = Arguments(std::index_sequence_for<A...>{});
  calls = 0; events.clear(); observedContext = nullptr; observedDestination = nullptr; observedView = nullptr; observedFlags = 0;
  W::func = &Original;
  std::apply(&W::thunk, args);
  const std::vector<int> expected = enabled ? (mode == 0 ? std::vector<int>{1, 2, 3} : std::vector<int>{2, 3}) : (mode == 0 ? std::vector<int>{1, 3} : std::vector<int>{3});
  bool ok = calls == 1 && received == args && events == expected && observedContext == (enabled || mode == 0 ? std::get<0>(args) : nullptr);
  if constexpr (sizeof...(A) >= 2) {
   using Second = std::tuple_element_t<1, std::remove_cv_t<decltype(args)>>;
   if constexpr (std::is_same_v<Second, ID3D11Resource*>) ok = ok && observedDestination == (enabled ? std::get<1>(args) : nullptr);
   if constexpr (std::is_same_v<Second, ID3D11DepthStencilView*>) ok = ok && observedView == (enabled ? std::get<1>(args) : nullptr) && observedFlags == (enabled ? std::get<2>(args) : 0);
  }
  return ok;
 }
};
int main() {
 unsigned passed = 0, failed = 0;
 const auto check = [&](const char* name, bool ok) { std::printf("%s %s\n", ok ? "PASS" : "FAIL", name); ok ? ++passed : ++failed; };
#define RUN(W, Mode) check(#W, Exercise<decltype(&W::thunk)>::Run<W>(Mode, true)); check(#W " incomplete-install gate", Exercise<decltype(&W::thunk)>::Run<W>(Mode, false))
 RUN(UtilityProbeDrawIndexed, 0);
 RUN(UtilityProbeDraw, 0);
 RUN(UtilityProbeDrawIndexedInstanced, 0);
 RUN(UtilityProbeDrawInstanced, 0);
 RUN(UtilityProbeDrawAuto, 0);
 RUN(UtilityProbeDrawIndirect<39>, 0);
 RUN(UtilityProbeDrawIndirect<40>, 0);
#ifdef HAS_ParticleShadowClearDepthStencilView
 RUN(ParticleShadowClearDepthStencilView, 1);
#else
 check("ClearDepthStencilView wrapper missing", false);
#endif
#ifdef HAS_ParticleShadowCopySubresourceRegion
 RUN(ParticleShadowCopySubresourceRegion, 1);
#else
 check("CopySubresourceRegion wrapper missing", false);
#endif
#ifdef HAS_ParticleShadowCopyResource
 RUN(ParticleShadowCopyResource, 1);
#else
 check("CopyResource wrapper missing", false);
#endif
#ifdef HAS_ParticleShadowUpdateSubresource
 RUN(ParticleShadowUpdateSubresource, 1);
#else
 check("UpdateSubresource wrapper missing", false);
#endif
#ifdef HAS_ParticleShadowResolveSubresource
 RUN(ParticleShadowResolveSubresource, 1);
#else
 check("ResolveSubresource wrapper missing", false);
#endif
#ifdef HAS_ParticleShadowExecuteCommandList
 RUN(ParticleShadowExecuteCommandList, 1);
#else
 check("ExecuteCommandList wrapper missing", false);
#endif
 std::printf("HOOK_PROBE_PASS=%u HOOK_PROBE_FAIL=%u\n", passed, failed);
 return failed ? 1 : 0;
}
