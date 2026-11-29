// Executes wrappers extracted verbatim from Hooks.cpp; no vtable patch or GPU required.
#define CINTERFACE
#define D3D11_NO_HELPERS
#include <d3d11.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
// Only the current production enum declaration is shared; this host has no Mesh lease,
// native receiver, shader metadata queries, decal bridge, or D3D resource access.
#include "l3b_shadow_hook_draw_kind.h"
namespace LegacySurfaceBoundary {
struct Observations {
 unsigned drawCalls = 0, mirrorCalls = 0, writeCalls = 0, viewWriteCalls = 0;
 unsigned receiverQueries = 0, activeQueries = 0, decalWindowQueries = 0;
 std::size_t activeEventCount = 0, drawEventCount = 0, mirrorEventCount = 0, writeEventCount = 0, viewWriteEventCount = 0;
 ID3D11DeviceContext* drawContext = nullptr;
 ID3D11DeviceContext* writeContext = nullptr;
 ID3D11DeviceContext* viewWriteContext = nullptr;
 ID3D11Resource* destination = nullptr;
 ID3D11DepthStencilView* view = nullptr;
 DeferredSurfaceShadowReceiver::DrawKind kind{};
 UINT elements = 0, instances = 0;
};
Observations observed;
unsigned nativeMeshCalls = 0;
[[noreturn]] void RejectMeshBehavior(const char* operation) noexcept {
 ++nativeMeshCalls;
 std::fprintf(stderr, "UNSUPPORTED_MESH_BEHAVIOR=%s\n", operation);
 std::exit(2);
}
struct Receiver {
 bool Active() const noexcept { ++observed.activeQueries; observed.activeEventCount = events.size(); return false; }
 void UnknownCommands(ID3D11DeviceContext*, std::uint32_t) noexcept { RejectMeshBehavior("receiver.UnknownCommands"); }
};
struct Deferred {
 Receiver receiver;
 Receiver& GetSurfaceShadowReceiver() noexcept { ++observed.receiverQueries; return receiver; }
 bool IsSurfaceDecalWindow() const noexcept { ++observed.decalWindowQueries; return false; }
};
struct State { std::uint32_t frameCount = 17; };
Deferred deferred;
State state;
template<class Signature> struct MirrorObservation;
template<class... A> struct MirrorObservation<void(STDMETHODCALLTYPE*)(A...)> {
 static inline std::tuple<A...> arguments;
 static inline void(STDMETHODCALLTYPE* original)(A...) = nullptr;
};
}
namespace globals {
auto* deferred = &LegacySurfaceBoundary::deferred;
auto* state = &LegacySurfaceBoundary::state;
}
static void ObserveSurfaceShadowReceiverDraw(ID3D11DeviceContext* context,
 DeferredSurfaceShadowReceiver::DrawKind kind, UINT elements, UINT instances = 1) noexcept {
 auto& observation = LegacySurfaceBoundary::observed;
 ++observation.drawCalls; observation.drawContext = context; observation.kind = kind;
 observation.elements = elements; observation.instances = instances; observation.drawEventCount = events.size();
 if (!globals::deferred->GetSurfaceShadowReceiver().Active()) return;
 LegacySurfaceBoundary::RejectMeshBehavior("ObserveSurfaceShadowReceiverDraw");
}
template<class Original, class... Args>
static void MirrorSurfaceDecalNativeDraw(ID3D11DeviceContext* context, const Original& original, Args... arguments) noexcept {
 auto& observation = LegacySurfaceBoundary::observed;
 ++observation.mirrorCalls; observation.mirrorEventCount = events.size();
 using Mirror = LegacySurfaceBoundary::MirrorObservation<Original>;
 Mirror::arguments = {context, arguments...}; Mirror::original = original;
 // Observing the callback is not permission to invoke it: the extracted wrapper alone
 // owns its one original call. A real native mirror is outside this legacy host.
 if (!globals::deferred->IsSurfaceDecalWindow()) return;
 LegacySurfaceBoundary::RejectMeshBehavior("MirrorSurfaceDecalNativeDraw");
}
static void ObserveSurfaceReceiverWrite(ID3D11DeviceContext* context, ID3D11Resource* destination) noexcept {
 auto& observation = LegacySurfaceBoundary::observed;
 ++observation.writeCalls; observation.writeContext = context; observation.destination = destination; observation.writeEventCount = events.size();
 if (!globals::deferred->GetSurfaceShadowReceiver().Active()) return;
 LegacySurfaceBoundary::RejectMeshBehavior("ObserveSurfaceReceiverWrite");
}
// CINTERFACE view structs do not have the C++ ID3D11View base conversion.
static void ObserveSurfaceReceiverViewWrite(ID3D11DeviceContext* context, ID3D11DepthStencilView* view) noexcept {
 auto& observation = LegacySurfaceBoundary::observed;
 ++observation.viewWriteCalls; observation.viewWriteContext = context; observation.view = view; observation.viewWriteEventCount = events.size();
 if (!globals::deferred->GetSurfaceShadowReceiver().Active()) return;
 LegacySurfaceBoundary::RejectMeshBehavior("ObserveSurfaceReceiverViewWrite");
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
 template<class W> static bool Run(int mode, bool enabled, const std::tuple<A...> args = Arguments(std::index_sequence_for<A...>{})) {
  particleShadowHooksInstalled = enabled;
  calls = 0; events.clear(); observedContext = nullptr; observedDestination = nullptr; observedView = nullptr; observedFlags = 0;
  LegacySurfaceBoundary::observed = {};
  using Mirror = LegacySurfaceBoundary::MirrorObservation<decltype(&W::thunk)>;
  Mirror::arguments = {}; Mirror::original = nullptr;
  W::func = &Original;
  std::apply(&W::thunk, args);
  const std::vector<int> expected = enabled ? (mode == 0 ? std::vector<int>{1, 2, 3} : std::vector<int>{2, 3}) : (mode == 0 ? std::vector<int>{1, 3} : std::vector<int>{3});
  bool ok = calls == 1 && received == args && events == expected && observedContext == (enabled || mode == 0 ? std::get<0>(args) : nullptr);
  if constexpr (sizeof...(A) >= 2) {
   using Second = std::tuple_element_t<1, std::remove_cv_t<decltype(args)>>;
   if constexpr (std::is_same_v<Second, ID3D11Resource*>) ok = ok && observedDestination == (enabled ? std::get<1>(args) : nullptr);
   if constexpr (std::is_same_v<Second, ID3D11DepthStencilView*>) ok = ok && observedView == (enabled ? std::get<1>(args) : nullptr) && observedFlags == (enabled ? std::get<2>(args) : 0);
  }
  const auto& surface = LegacySurfaceBoundary::observed;
  const auto beforeOriginal = expected.size() - 1;
  unsigned receiverQueries = 1;
  ok = ok && LegacySurfaceBoundary::nativeMeshCalls == 0;
  if (mode == 0) {
   using Kind = DeferredSurfaceShadowReceiver::DrawKind;
   auto kind = Kind::Direct;
   UINT elements = 0, instances = 1;
   if constexpr (std::is_same_v<W, UtilityProbeDrawIndexed>) kind = Kind::Indexed;
   if constexpr (std::is_same_v<W, UtilityProbeDrawInstanced>) kind = Kind::Instanced;
   if constexpr (std::is_same_v<W, UtilityProbeDrawIndexedInstanced>) kind = Kind::IndexedInstanced;
   if constexpr (std::is_same_v<W, UtilityProbeDrawAuto>) kind = Kind::Auto;
   if constexpr (std::is_same_v<W, UtilityProbeDrawIndirect<39>>) kind = Kind::IndexedIndirect;
   if constexpr (std::is_same_v<W, UtilityProbeDrawIndirect<40>>) kind = Kind::Indirect;
   if constexpr (std::is_same_v<W, UtilityProbeDraw> || std::is_same_v<W, UtilityProbeDrawIndexed> ||
                 std::is_same_v<W, UtilityProbeDrawInstanced> || std::is_same_v<W, UtilityProbeDrawIndexedInstanced>) elements = std::get<1>(args);
   if constexpr (std::is_same_v<W, UtilityProbeDrawInstanced> || std::is_same_v<W, UtilityProbeDrawIndexedInstanced>) instances = std::get<2>(args);
   ok = ok && surface.drawCalls == 1 && surface.mirrorCalls == 1 && surface.decalWindowQueries == 1 &&
    surface.writeCalls == 0 && surface.viewWriteCalls == 0 && surface.drawContext == std::get<0>(args) &&
    surface.kind == kind && surface.elements == elements && surface.instances == instances &&
    surface.drawEventCount == beforeOriginal && surface.mirrorEventCount == beforeOriginal &&
    Mirror::arguments == args && Mirror::original == &Original;
  } else {
   ok = ok && surface.drawCalls == 0 && surface.mirrorCalls == 0 && surface.decalWindowQueries == 0;
   if constexpr (sizeof...(A) >= 2) {
    using Second = std::tuple_element_t<1, std::remove_cv_t<decltype(args)>>;
    if constexpr (std::is_same_v<Second, ID3D11Resource*>) {
     ok = ok && surface.writeCalls == 1 && surface.viewWriteCalls == 0 && surface.writeContext == std::get<0>(args) &&
      surface.destination == std::get<1>(args) && surface.writeEventCount == beforeOriginal;
    } else if constexpr (std::is_same_v<Second, ID3D11DepthStencilView*>) {
     receiverQueries = (std::get<2>(args) & D3D11_CLEAR_DEPTH) ? 1u : 0u;
     ok = ok && surface.writeCalls == 0 && surface.viewWriteCalls == receiverQueries &&
      surface.viewWriteContext == (receiverQueries ? std::get<0>(args) : nullptr) &&
      surface.view == (receiverQueries ? std::get<1>(args) : nullptr) && (!receiverQueries || surface.viewWriteEventCount == beforeOriginal);
    } else {
     ok = ok && surface.writeCalls == 0 && surface.viewWriteCalls == 0;
    }
   }
  }
  ok = ok && surface.receiverQueries == receiverQueries && surface.activeQueries == receiverQueries &&
   (!receiverQueries || surface.activeEventCount == beforeOriginal);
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
 // Stencil-only and no-op clears must not query or write a Mesh receiver.
 using Clear = Exercise<decltype(&ParticleShadowClearDepthStencilView::thunk)>;
 auto clearArgs = Clear::Arguments(std::make_index_sequence<5>{});
 for (const UINT flags : {UINT(D3D11_CLEAR_STENCIL), 0u}) {
  std::get<2>(clearArgs) = flags;
  check(flags ? "stencil-only clear" : "zero-flags clear", Clear::Run<ParticleShadowClearDepthStencilView>(1, true, clearArgs));
  check(flags ? "stencil-only clear incomplete-install gate" : "zero-flags clear incomplete-install gate", Clear::Run<ParticleShadowClearDepthStencilView>(1, false, clearArgs));
 }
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
 std::printf("HOOK_SCOPE=legacy_non_mesh RECEIVER_ACTIVE=0 DECAL_WINDOW=0 NATIVE_MESH_CALLS=%u\n", LegacySurfaceBoundary::nativeMeshCalls);
 std::printf("HOOK_ABI_STATIC_CHECKS=13 DRAW=7 WRITE_OR_COMMAND=6\n");
 std::printf("HOOK_PROBE_PASS=%u HOOK_PROBE_FAIL=%u\n", passed, failed);
 return failed ? 1 : 0;
}
