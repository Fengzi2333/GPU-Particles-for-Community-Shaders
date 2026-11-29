// Isolated platform dependencies; methods under test are compiled verbatim from production.
#define NOMINMAX
#include "../../CommunityShaders/src/Features/GPUParticlesCross.h"
#include "../../CommunityShaders/src/Features/GPUParticlesFrameLifecycle.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <d3d11.h>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "../../CommunityShaders/src/Features/GPUParticlesRibbon.h"
#include "legacy_regression_mesh_boundary.h"
#include "cross_fix1_layout.inc"

#if CROSS_FIXTURE_NATIVE_CONTACT
static unsigned unexpectedNativeContactCalls = 0;
[[noreturn]] static void RejectNativeContact() {
  ++unexpectedNativeContactCalls;
  throw std::runtime_error("Native Contact is outside the Cross fixture scope");
}
namespace GPUParticlesContact {
inline unsigned CurrentScene() { RejectNativeContact(); }
}
#endif

// Cross owns no engine input source. Only the frame's revocation edge is available.
namespace GPUParticlesNativeInputs {
struct Inputs {
  static Inputs &Get() { static Inputs inputs; return inputs; }
  void Invalidate() noexcept { ++invalidations; }
  unsigned invalidations = 0;
};
}

static bool failSnapshot = false, failDrawUpload = false, failShader = false;
static uint32_t failDrawEntries = 0;
static int drawUploads = 0;
template <class T> struct Allocator : std::allocator<T> {
  using value_type = T;
  template <class U> struct rebind {
    using other = Allocator<U>;
  };
  Allocator() = default;
  template <class U> Allocator(const Allocator<U> &) {}
  T *allocate(size_t count) {
    if (failSnapshot) {
      failSnapshot = false;
      throw std::bad_alloc();
    }
    return std::allocator<T>{}.allocate(count);
  }
};
template <class T> struct Pointer {
  T *value = reinterpret_cast<T *>(uintptr_t(16));
  T *get() const {
    return value;
  }
  T **put() {
    value = nullptr;
    return &value;
  }
  void attach(T *pointer) {
    value = pointer;
  }
  explicit operator bool() const {
    return value != nullptr;
  }
  Pointer &operator=(std::nullptr_t) {
    value = nullptr;
    return *this;
  }
};
namespace eastl {
using std::make_unique;
using std::unique_ptr;
} // namespace eastl
namespace logger {
template <class... T> void error(const char *, T &&...) {}
template <class... T> void warn(const char *, T &&...) {}
template <class... T> void info(const char *, T &&...) {}
} // namespace logger
struct Context {
  ID3D11Buffer *lastBound = nullptr;
  void VSSetConstantBuffers(UINT slot, UINT, ID3D11Buffer *const *buffers) {
    if (slot == 2)
      lastBound = *buffers;
  }
  void VSSetShaderResources(UINT, UINT, ID3D11ShaderResourceView *const *) {}
  void RSSetState(ID3D11RasterizerState *) {}
  void CopySubresourceRegion(ID3D11Resource *, UINT, UINT, UINT, UINT, ID3D11Resource *, UINT, const D3D11_BOX *) {}
  HRESULT Map(ID3D11Resource *, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE *) {
    return E_FAIL;
  }
  void Unmap(ID3D11Resource *, UINT) {}
};
struct Device {
  HRESULT CreateRasterizerState(const D3D11_RASTERIZER_DESC *, ID3D11RasterizerState **value) {
    *value = reinterpret_cast<ID3D11RasterizerState *>(uintptr_t(16));
    return S_OK;
  }
};
struct GlobalState {
  uint32_t frameCount = 1;
  bool IsMainOrLoadingMenuOpen() const {
    return false;
  }
};
struct Menu {
  bool IsEnabled = false;
};
struct UI {
  bool paused = false;
  bool GameIsPaused() const {
    return paused;
  }
};
namespace globals {
inline GlobalState stateValue;
inline GlobalState *state = &stateValue;
inline Menu menuValue;
inline Menu *menu = &menuValue;
namespace d3d {
inline Context contextValue;
inline Context *context = &contextValue;
inline Device deviceValue;
inline Device *device = &deviceValue;
} // namespace d3d
namespace game {
inline UI uiValue;
inline UI *ui = &uiValue;
inline float delta = .1f;
inline float *deltaTime = &delta;
} // namespace game
} // namespace globals
namespace RE {
struct NiPoint3 {
  float x, y, z;
  NiPoint3(float a, float b, float c) : x(a), y(b), z(c) {}
};
struct Main {
  static void *WorldRootCamera() {
    return reinterpret_cast<void *>(uintptr_t(16));
  }
};
} // namespace RE
struct Rotation {
  RE::NiPoint3 operator*(RE::NiPoint3 p) const {
    return p;
  }
};
struct Node {
  struct {
    Rotation rotate;
  } world;
};
namespace Util {
inline void *CompileShader(const wchar_t *, const std::vector<std::pair<const char *, const char *>> &, const char *) {
  if (failShader)
    throw std::runtime_error("injected compile failure");
  return reinterpret_cast<void *>(uintptr_t(16));
}
template <class T> void SetResourceName(T *, const char *) {}
} // namespace Util
namespace DX {
inline void ThrowIfFailed(HRESULT value) {
  if (FAILED(value))
    throw std::runtime_error("HRESULT");
}
} // namespace DX
struct ConstantBuffer {
  GPUParticlesCross::UInt4 stored{};
  explicit ConstantBuffer(D3D11_BUFFER_DESC = {}, const char * = nullptr) {}
  template <class T> void Update(const T &value) {
    if constexpr (std::is_same_v<T, GPUParticlesCross::UInt4>) {
      ++drawUploads;
      if (failDrawUpload && (!failDrawEntries || value.y == failDrawEntries)) {
        failDrawUpload = false;
        throw std::runtime_error("injected Map failure");
      }
      stored = value;
    }
  }
  ID3D11Buffer *CB() const {
    return reinterpret_cast<ID3D11Buffer *>(const_cast<ConstantBuffer *>(this));
  }
};
template <class T> D3D11_BUFFER_DESC ConstantBufferDesc() {
  return {};
}
struct Buffer {
  Pointer<ID3D11Resource> resource;
  Pointer<ID3D11ShaderResourceView> srv;
  Pointer<ID3D11UnorderedAccessView> uav;
  explicit Buffer(D3D11_BUFFER_DESC = {}, const D3D11_SUBRESOURCE_DATA * = nullptr, const char * = nullptr) {}
  void CreateSRV(D3D11_SHADER_RESOURCE_VIEW_DESC) {}
  void CreateUAV(D3D11_UNORDERED_ACCESS_VIEW_DESC) {}
};
namespace GPUParticlesRibbon {
struct ProducerBindings { ProducerBindings(Context*, std::array<ID3D11Resource*,9>) { throw std::runtime_error("Unexpected Ribbon production binding in Cross fixture"); } };
}
namespace RibbonProduction {
inline ID3D11Resource* Resource(const std::unique_ptr<Buffer>& buffer) { if (buffer) throw std::runtime_error("Unexpected Ribbon resource in Cross fixture"); return nullptr; }
}
struct StructuredBuffer {
  StructuredBuffer(D3D11_BUFFER_DESC = {}, UINT = 0, const char * = nullptr) {}
  void CreateSRV() {}
  void Update(const void *, size_t) {}
  ID3D11ShaderResourceView *SRV() {
    return reinterpret_cast<ID3D11ShaderResourceView *>(uintptr_t(16));
  }
};
struct float2 {
  float x = 0, y = 0;
  float2() = default;
  float2(float a, float b) : x(a), y(b) {}
};
namespace GPUParticlesFrame {
struct UpdateBindings {
  UpdateBindings(Context *, std::array<ID3D11Resource *, 4>) {}
};
} // namespace GPUParticlesFrame

struct GPUParticles {
  enum class RenderMode { Billboard, Volume, CrossBillboard, Ribbon, Mesh };
  enum class BlendMode {
    Additive, Alpha,
#if CROSS_FIXTURE_LEGACY_PIXEL_SHADERS
    Premultiplied, // Historical RED snapshots only.
#endif
    Opaque
  };
  struct EmitterDefinition {
    RenderMode renderMode = RenderMode::Billboard;
    bool volume = false;
    uint32_t quota = 1, slotBase = 0, crossAuxiliaryBase = 0, groupEntryBase = 0;
    BlendMode blendMode = BlendMode::Alpha;
    GPUParticlesCross::Config cross;
    GPUParticlesRibbon::Config ribbon;
    uint32_t ribbonDense = UINT32_MAX;
    std::shared_ptr<Node> attachNode;
    bool crossNodeWarning = false, crossArithmeticWarning = false;
    std::string fileName = "fixture";
  };
  struct RenderGroup {
#if !CROSS_FIXTURE_SORTED_EMITTERS
    BlendMode blendMode = BlendMode::Alpha;
#endif
    bool occlude = false;
    std::vector<uint32_t> emitters;
    uint32_t totalEntries = 0, planeBudget = 1;
    uint64_t effectivePlanes = 0;
    bool hasCross = false, hasRibbon = false, hasMesh = false;
    uint64_t meshTriangles = 0;
  };
  struct ParticleData {
    float maxLife = 1, life = 0;
  };
  struct Timing {
    float2 deltaTimeAndTime;
    uint32_t frameIndex = 0;
  };
  Timing updateTiming;
  struct Settings {
    bool Enabled = true, DepthSort = true;
  } settings;
  std::vector<EmitterDefinition> emitters;
#include "legacy_regression_mesh_members.h"
  // Ribbon remains absent in the original seven Cross cases.
  struct RibbonFlow { GPUParticlesRibbon::EmitterData data; };
  struct { bool available = false; std::vector<RibbonFlow> flows; std::unique_ptr<Buffer> slots,streams,receipts,endpoints,segments,counters; } ribbonRuntime;
  uint32_t sortCapacity = 0;
  void CreateSortResources() { throw std::runtime_error("Unexpected Mesh sort allocation in Cross fixture"); }
  bool PrepareRibbonDraws() { InvalidateRibbon(false); return false; }
  struct { bool ready = false; } ribbonConsumer;
  void InvalidateRibbon(bool) { if (ribbonConsumer.ready || !ribbonRuntime.flows.empty()) throw std::runtime_error("Unexpected Ribbon in Cross fixture"); }
  void PublishRibbonFrame(bool) { InvalidateRibbon(false); }
  void AdvanceRibbonSources(float,bool) { InvalidateRibbon(false); }
  std::vector<RenderGroup> renderGroups;
  std::vector<GPUParticlesCross::EmitterData, Allocator<GPUParticlesCross::EmitterData>> crossSnapshot;
  eastl::unique_ptr<Buffer> crossStateBuffer = std::make_unique<Buffer>(), crossProbeStaging;
  eastl::unique_ptr<StructuredBuffer> crossEmitterBuffer = std::make_unique<StructuredBuffer>();
  eastl::unique_ptr<ConstantBuffer> crossEmitterCB = std::make_unique<ConstantBuffer>(),
                                    crossDrawCB = std::make_unique<ConstantBuffer>();
// FIX1_EXTRA_MEMBERS is generated from the real product declaration when present.
#include "cross_fix1_members.inc"
  uint32_t crossResourceGeneration = 1;
  uint64_t crossSnapshotGeneration = 0;
  bool crossAvailable = true, crossSnapshotValid = true, crossShaderCompilationAttempted = false;
  Pointer<ID3D11ComputeShader> crossEmitCS, crossSimulateCS;
  Pointer<ID3D11VertexShader> crossRenderVS, crossRenderVSSorted;
  Pointer<ID3D11RasterizerState> crossRasterizer;
  GPUParticlesFrame::Lifecycle frameLifecycle;
  bool loaded = true, updatePanelVisible = false, diagnosticsPanelVisible = false, sourcesWerePaused = false,
       particlePoolRebuildPending = false;
  uint32_t frameIndex = 0;
  int baselineUpdates = 0, physicalPreparations = 0, l4Productions = 0, pausedSynchronizations = 0;
  eastl::unique_ptr<ConstantBuffer> perFrameCB = std::make_unique<ConstantBuffer>();
  eastl::unique_ptr<Buffer> particleBuffer = std::make_unique<Buffer>(), deadListBuffer = std::make_unique<Buffer>(),
                            deadCountBuffer = std::make_unique<Buffer>();
  struct {
    struct {
      void Poll(Context *, uint32_t) {}
    } capture;
  } transmittance;
  struct {
    void ClearShaders() {}
  } volumeRenderer;
  bool shaderCompilationAttempted = false, updateShaderCompilationAttempted = false;
  struct {
    bool compilationAttempted = false;
    Pointer<ID3D11ComputeShader> shader;
  } pointLighting;
  Pointer<ID3D11VertexShader> renderVS, renderVSCulled, renderVSSorted, anchorProbeVS;
  Pointer<ID3D11PixelShader> renderPS, renderPSProbe, anchorProbePS;
#if CROSS_FIXTURE_LEGACY_PIXEL_SHADERS
  Pointer<ID3D11PixelShader> renderPSPremultiplied, renderPSPremultipliedProbe;
#endif
  Pointer<ID3D11ComputeShader> simulateCS, emitCS, cullCS, sortBuildCS, sortHistogramCS, sortScanCS, sortScatterCS;
  bool premultipliedBlendState = true, emitterTextureArray = true, sortFallbackReported = false;
  eastl::unique_ptr<StructuredBuffer> emitterRenderDataBuffer = std::make_unique<StructuredBuffer>();
  enum class ShadowAvailability { Available };
  ShadowAvailability lastFrameShadowAvailability = ShadowAvailability::Available;
  struct {
    bool haveValues = false;
  } shadowAnchorDiagnostics;
#if CROSS_FIXTURE_DEFERRED_CLEAR
  std::atomic_bool shaderCacheClearRequested = false;
  void ApplyShaderCacheClear();
#endif
#if CROSS_FIXTURE_NATIVE_CONTACT
  struct NativeContactBoundary {
    bool attempted = false, resetRanges = false;
    unsigned publishShaders = 0, scene = 0;
    uint64_t pool = 0;
  } *nativeContact = nullptr;
  uint32_t nativeContactSlots = 0;
  bool nativeContactSuspended = false;
  void InvalidateNativeContact(bool) { RejectNativeContact(); }
  void RetireNativeContact() { RejectNativeContact(); }
  void ObserveNativeContactPause(bool) { RejectNativeContact(); }
  bool PrepareNativeContactFrame(float, bool) { RejectNativeContact(); }
#endif
#if CROSS_FIXTURE_SCREEN_SPACE_BOUNCE
  struct {} screenSpaceBounce;
#endif
  bool drawCrossReady = false;
#if CROSS_FIXTURE_SORTED_EMITTERS
  std::vector<bool> drawSortedEmitters;
  bool GroupAdmitted(size_t i) const {
    const auto &ids = renderGroups.at(i).emitters;
    return !ids.empty() && std::all_of(ids.begin(), ids.end(), [&](uint32_t id) { return drawSortedEmitters.at(id); });
  }
  bool IsAlphaGroup(const RenderGroup &group) const {
    return std::all_of(group.emitters.begin(), group.emitters.end(), [&](uint32_t id) {
      return emitters.at(id).blendMode == BlendMode::Alpha;
    });
  }
#else
  std::vector<bool> drawGroupUsable;
  bool GroupAdmitted(size_t i) const { return drawGroupUsable.at(i); }
  bool IsAlphaGroup(const RenderGroup &group) const { return group.blendMode == BlendMode::Alpha; }
#endif
  static constexpr uint32_t kProbeSlots = 32;
  void CreateCrossShaders();
  void CreateCrossResources();
  void BuildCrossSnapshot();
  bool UploadCrossSnapshot(bool disableDisplayOnFailure = true);
  bool BindCrossDraw(uint32_t, uint32_t, uint32_t &);
  void DiagnoseCrossState(EmitterDefinition &, const ParticleData *, uint32_t, uint32_t);
#include "cross_fix1_methods.inc"
  void ClearShaderCache();
  void BuildRenderGroups();
  void EnsureUpdatedForFrame(GPUParticlesFrame::Phase);
  void ExecuteDrawPreparation();
  bool EmitterOccluded(const EmitterDefinition &) const {
    return false;
  }
  bool SortResourcesUsable(uint32_t) const {
    return true;
  }
  void InvalidateTransmittance() {}
  void ClearTransmittanceShaders() {}
  void CreateShaders() {
    renderVSSorted.attach(reinterpret_cast<ID3D11VertexShader *>(uintptr_t(16)));
    renderPS.attach(reinterpret_cast<ID3D11PixelShader *>(uintptr_t(16)));
#if CROSS_FIXTURE_LEGACY_PIXEL_SHADERS
    renderPSPremultiplied.attach(reinterpret_cast<ID3D11PixelShader *>(uintptr_t(16)));
#endif
    sortBuildCS.attach(reinterpret_cast<ID3D11ComputeShader *>(uintptr_t(16)));
    sortHistogramCS = sortBuildCS;
    sortScanCS = sortBuildCS;
    sortScatterCS = sortBuildCS;
  }
  bool PrepareParticleUpdate() {
    CreateCrossShaders();
    return true;
  }
  void AdvanceParticles(float) {
    ++baselineUpdates;
  }
  void SynchronizePausedSources() {
    ++pausedSynchronizations;
  }
  void PreparePhysicalInputs() {
    ++physicalPreparations;
  }
  void ProduceTransmittance() {
    ++l4Productions;
  }
  GPUParticles() {
    emitters.resize(2);
    emitters[1].renderMode = RenderMode::CrossBillboard;
    emitters[1].slotBase = 1;
    crossSnapshot.resize(2);
  }
};
#include "cross_fix1_production.inc"
#include "cross_fix1_runtime.inc"

static bool expect(bool condition, const char *message) {
  if (!condition)
    std::printf("FAIL %s\n", message);
  return condition;
}
int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  const std::string finding = argv[1];
  bool passed = true;
  GPUParticles p;
  if (finding == "F1") {
    p.crossSnapshot.clear();
    p.crossSnapshot.shrink_to_fit();
    failSnapshot = true;
    p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
    passed &= expect(p.baselineUpdates == 1, "F1 baseline update survives snapshot bad_alloc");
    passed &= expect(p.frameLifecycle.IsReady(1, true) && p.l4Productions == 1, "F1 frame and L4 publication survive");
    passed &= expect(!p.crossAvailable && !p.crossSnapshotValid, "F1 Cross failure is latched");
    failSnapshot = true;
    ++globals::state->frameCount;
    p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
    passed &=
        expect(p.baselineUpdates == 2 && failSnapshot, "F1 repeated frame does not retry failed Cross allocation");
    failSnapshot = false;
  } else if (finding == "F2" || finding == "F2-additive") {
    if (finding == "F2-additive") {
      p.emitters.push_back(p.emitters[1]);
      p.emitters.back().blendMode = GPUParticles::BlendMode::Additive;
      p.emitters.back().quota = 3;
      p.crossSnapshot.resize(3);
    }
    failDrawEntries = finding == "F2-additive" ? 3u : 2u;
    failDrawUpload = true;
    p.ExecuteDrawPreparation();
    if (finding == "F2-additive") {
      uint32_t instances = 0;
      (void)p.BindCrossDraw(3, 2, instances);
    }
    bool oldVisible = false, stillGrouped = false;
    for (size_t i = 0; i < p.renderGroups.size(); ++i) {
      if (!p.GroupAdmitted(i))
        continue;
      const auto &group = p.renderGroups[i];
      uint32_t instances = 0;
      bool submitted =
          !group.hasCross || (p.drawCrossReady && p.BindCrossDraw(group.totalEntries, group.planeBudget, instances));
      for (auto id : group.emitters)
        if (id == 0) {
          oldVisible |= submitted;
          stillGrouped |= submitted && p.IsAlphaGroup(group);
        }
    }
    passed &= expect(oldVisible && stillGrouped, "F2 old Billboard survives in original sorted alpha group");
    passed &= expect(!p.crossAvailable, "F2 Cross upload failure latched before consumption");
  } else if (finding == "F2-cache") {
    p.emitters.push_back(p.emitters[1]);
    p.emitters.back().blendMode = GPUParticles::BlendMode::Additive;
    p.emitters.back().quota = 3;
    p.crossSnapshot.resize(3);
    p.ExecuteDrawPreparation();
    const int prepared = drawUploads;
    failDrawUpload = true;
    uint32_t additiveInstances = 0, groupInstances = 0;
    passed &= expect(p.BindCrossDraw(3, 2, additiveInstances) && p.BindCrossDraw(2, 2, groupInstances),
                     "F2 submitted draws only bind prepared constants");
    const auto *bound = reinterpret_cast<const ConstantBuffer *>(globals::d3d::contextValue.lastBound);
    passed &=
        expect(bound && bound->stored.x == 2 && bound->stored.y == 2 && bound->stored.z == p.crossResourceGeneration,
               "F2 binds the correct per-draw constant contents");
    p.ExecuteDrawPreparation();
    passed &= expect(failDrawUpload && drawUploads == prepared && additiveInstances == 6 && groupInstances == 4,
                     "F2 unchanged draw plan does not allocate or Map again");
  } else if (finding == "F3") {
    p.crossSnapshot[1].baseOrientation = GPUParticlesCross::Euler({0, 0, 37});
    const auto original = p.crossSnapshot[1].baseOrientation;
    p.ClearShaderCache();
    globals::game::uiValue.paused = true;
    p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
    p.CreateShaders();
    p.ExecuteDrawPreparation();
    bool visible = false;
    for (size_t i = 0; i < p.renderGroups.size(); ++i)
      for (auto id : p.renderGroups[i].emitters)
        if (id == 0)
          visible |= p.GroupAdmitted(i) && (!p.renderGroups[i].hasCross || p.drawCrossReady);
    passed &= expect(visible, "F3 paused shader clear cannot swallow old Billboard");
    passed &= expect(p.baselineUpdates == 0 && p.crossSnapshot[1].baseOrientation.w == original.w,
                     "F3 pause does not advance pose");
  } else if (finding == "F3-stale") {
    p.frameLifecycle.Invalidate();
    p.ExecuteDrawPreparation();
    bool oldOnly = false;
    for (size_t i = 0; i < p.renderGroups.size(); ++i)
      for (auto id : p.renderGroups[i].emitters)
        if (id == 0)
          oldOnly |= p.GroupAdmitted(i) && !p.renderGroups[i].hasCross;
    passed &= expect(oldOnly, "F3 unmatched snapshot cannot participate in a mixed group");
  } else if (finding == "F4") {
    p.ClearShaderCache();
    failShader = true;
#if CROSS_FIXTURE_DEFERRED_CLEAR
    globals::game::uiValue.paused = true;
    p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
#endif
    p.CreateCrossShaders();
    failShader = false;
    passed &= expect(!p.crossAvailable && !p.crossSnapshotValid, "F4 shader failure quarantines stale auxiliary state");
    p.ClearShaderCache();
#if CROSS_FIXTURE_DEFERRED_CLEAR
    ++globals::state->frameCount;
    p.EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
#endif
    passed &= expect(p.particlePoolRebuildPending, "F4 retry requests matching main/aux pool rebuild");
  } else
    return 2;
  passed &= expect(!p.meshRuntime && LegacyRegressionMesh::forbiddenOperations == 0 && LegacyRegressionMesh::readinessVisits == 0, "Cross case never creates or calls Mesh production");
#if CROSS_FIXTURE_NATIVE_CONTACT
  passed &= expect(!p.nativeContact && unexpectedNativeContactCalls == 0, "Cross case never calls Native Contact");
#endif
  std::printf("%s_%s\n", finding.c_str(), passed ? "PASS" : "FAIL");
  return passed ? 0 : 1;
}
