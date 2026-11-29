#define NOMINMAX
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
#include "legacy_regression_mesh_boundary.h"
#include "../../CommunityShaders/src/Features/GPUParticlesFrameLifecycle.h"
#include "../../CommunityShaders/src/Features/GPUParticlesRibbon.h"
namespace eastl { template<class T> using vector = std::vector<T>; }
namespace logger { template<class... T> void warn(T&&...) {} template<class... T> void error(T&&...) {} }
namespace globals { namespace d3d { inline void* context = reinterpret_cast<void*>(1); } namespace game { inline void* renderer = reinterpret_cast<void*>(1); } }
struct ParticleData { float x, y, z, maxLife; };
enum class RenderMode { Billboard, Volume, CrossBillboard, Ribbon, Mesh };
enum class BlendMode { Additive, Premultiplied, Alpha, Opaque };
struct Emitter { uint32_t maxParticles = 1, quota = 1, slotBase = 0; const char* name = "cloud08"; uint32_t parsedRevision = 0; RenderMode renderMode = RenderMode::Billboard; GPUParticlesRibbon::Config ribbon; const char* fileName = "legacy-billboard.ini"; BlendMode blendMode = BlendMode::Additive; };
static unsigned assertions = 0, crossResourceVisits = 0, unexpectedCrossCalls = 0;
static unsigned ribbonPrepareVisits = 0, ribbonInvalidateVisits = 0, unexpectedRibbonCalls = 0;
struct GPUParticles {
    GPUParticlesFrame::Lifecycle frameLifecycle;
    void InvalidateTransmittance() {} // Real L4 behavior is exercised by production probe.
    struct {} physicalInputs; // Physical consumer invalidation; full contract tested separately.
    bool loaded = true, failCreate = false;
#include "emitter_reload_state.h"
    struct { bool Enabled = true; uint64_t MeshGpuPeakBytes = UINT64_MAX; } settings;
    struct { void ResetAssets() {} } volumeRenderer;
    std::vector<Emitter> emitters{{}}, disk{{}};
#include "legacy_regression_mesh_members.h"
    // Optional resource/invalidation call boundaries, not Ribbon producer behavior.
    void ObserveNoRibbon()const {
        if (std::any_of(emitters.begin(), emitters.end(), [](const auto& e) { return e.renderMode == RenderMode::Ribbon; })) {
            ++unexpectedRibbonCalls;
            throw std::runtime_error("Ribbon outside Billboard reload fixture scope");
        }
    }
    void InvalidateRibbon(bool) { ++ribbonInvalidateVisits; ObserveNoRibbon(); }
    void PrepareRibbonResources() { ++ribbonPrepareVisits; ObserveNoRibbon(); }
    bool crossAvailable = false, crossSnapshotValid = false;
    void *crossStateBuffer = nullptr, *crossEmitterBuffer = nullptr;
    // Resource-creation boundary only. No Cross allocation or Cross behavior is
    // simulated: Billboard/empty pools must keep this optional subsystem absent.
    void CreateCrossResources() {
        ++crossResourceVisits;
        if (crossAvailable || crossSnapshotValid || crossStateBuffer || crossEmitterBuffer ||
            std::any_of(emitters.begin(), emitters.end(), [](const auto& e) { return e.renderMode == RenderMode::CrossBillboard; })) {
            ++unexpectedCrossCalls;
            throw std::runtime_error("Cross allocation outside Billboard reload fixture scope");
        }
    }
    uint32_t poolLimit = 1, bufferCapacity = 1, bufferEmitterCount = 1, deadCountStagingCapacity = 1;
    // Only declarations for unreachable Mesh ownership matching; no D3D owner is created.
    struct MainBufferBoundary { struct Resource { ID3D11Buffer* get() const { LegacyRegressionMesh::Reject(); } } resource; };
    MainBufferBoundary *particleBuffer = nullptr, *deadListBuffer = nullptr, *deadCountBuffer = nullptr, *deadCountStaging = nullptr;
    void* particleProbeStaging = nullptr;
    std::vector<ParticleData> pool{{0, 0, 0, 3600}};
    std::vector<uint32_t> freeSlots{0}, heads{0};
    int rebuilds = 0, continued = 0, invalidations = 0;
    bool sourceOverride = true;
    int attachmentRestoreCalls = 0;
    bool attachmentRestoreSawNewDefinitions = true;
    void ClearEmitterTextures() {} void ClearPointClouds() {}
    void LoadEmitterTextures() {} void LoadMaterialTextures() {} void LoadPointClouds() {}
    // Observe the production call boundary only; do not simulate engine node resolution.
    void ApplyAttachments() {
        ++attachmentRestoreCalls;
        attachmentRestoreSawNewDefinitions &= emitters.size() == disk.size();
        for (size_t i = 0; i < emitters.size() && i < disk.size(); ++i)
            attachmentRestoreSawNewDefinitions &= emitters[i].parsedRevision == disk[i].parsedRevision;
    }
    void InvalidateParticleProbes() { ++invalidations; }
    uint32_t GetParticleCapacity() const { return poolLimit; }
    uint32_t ComputeTotalSlots() const;
    void LoadEmitters(bool); void CreateParticleBuffer(); void PrepareUpdateResources();
    // Emission is a narrow CPU consumer stub, NOT a GPU/HLSL correctness test.
    bool Spawn(size_t index, float x) {
        auto& e = emitters[index];
        if (!heads[index]) return false;
        auto slot = e.slotBase + freeSlots[e.slotBase + --heads[index]];
        if (slot >= pool.size()) throw std::runtime_error("slot out of bounds");
        pool[slot] = {x, -189.71f, 192.29f, 3600};
        return true;
    }
};
#include "emitter_reload_under_test.h"
static void Check(bool value, const char* message) { ++assertions; if (!value) throw std::runtime_error(message); }
template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
static void HR(HRESULT result) { if (FAILED(result)) throw std::runtime_error("WARP/D3D operation failed"); }
// Dispatch the unchanged production EmitCS, with the free-list initializers executed
// above. Reflection addresses the production cbuffer fields, not a mirrored layout.
static void WarpSpawn(const GPUParticles& reset) {
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, &context));
    ComPtr<ID3DBlob> shader, errors;
    auto result = D3DCompileFromFile(L"EmitCS.hlsl", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
    if (errors) std::cerr.write(static_cast<const char*>(errors->GetBufferPointer()), static_cast<std::streamsize>(errors->GetBufferSize()));
    HR(result);
    ComPtr<ID3D11ComputeShader> compute; HR(device->CreateComputeShader(shader->GetBufferPointer(), shader->GetBufferSize(), nullptr, &compute));
    ComPtr<ID3D11ShaderReflection> reflection;
    HR(D3DReflect(shader->GetBufferPointer(), shader->GetBufferSize(), __uuidof(ID3D11ShaderReflection), reinterpret_cast<void**>(reflection.GetAddressOf())));
    auto cb = reflection->GetConstantBufferByName("EmitterCB"); D3D11_SHADER_BUFFER_DESC cbd{}; HR(cb->GetDesc(&cbd));
    std::vector<unsigned char> emitter(cbd.Size, 0);
    auto type = cb->GetVariableByName("emitter")->GetType();
    auto set = [&](const char* name, auto value) {
        D3D11_SHADER_TYPE_DESC desc{}; HR(type->GetMemberTypeByName(name)->GetDesc(&desc));
        Check(desc.Offset + sizeof(value) <= emitter.size(), "reflected member exceeds cbuffer");
        memcpy(emitter.data() + desc.Offset, &value, sizeof(value));
    };
    const std::array<float, 3> source{78.42f, -189.71f, 192.29f};
    set("position", source); set("prevPosition", source); set("direction", std::array<float, 3>{0, 0, 1});
    set("lifeMin", 3600.0f); set("lifeMax", 3600.0f);
    set("maxParticles", 1u); set("maxSpawnPerFrame", 1u); set("spawnCount", 1u);
    auto makeCB = [&](const void* data, UINT size) {
        D3D11_BUFFER_DESC desc{}; desc.ByteWidth = size; desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = data; ComPtr<ID3D11Buffer> buffer;
        HR(device->CreateBuffer(&desc, &initial, &buffer)); return buffer;
    };
    auto emitterCB = makeCB(emitter.data(), cbd.Size);
    std::array<float, 76> frame{}; frame[0] = 1.0f / 60; auto frameCB = makeCB(frame.data(), static_cast<UINT>(sizeof(frame)));
    ID3D11Buffer* constants[]{emitterCB.Get(), frameCB.Get()}; context->CSSetConstantBuffers(0, 2, constants);
    struct GpuParticle { float position[3], life, velocity[3], maxLife, size, color[3]; uint32_t emitterIndex; float padding[3]; };
    static_assert(sizeof(GpuParticle) == 64);
    auto buffer = [&](const void* data, UINT stride) {
        D3D11_BUFFER_DESC desc{}; desc.ByteWidth = stride; desc.StructureByteStride = stride;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = data; ComPtr<ID3D11Buffer> value;
        HR(device->CreateBuffer(&desc, &initial, &value)); return value;
    };
    GpuParticle old{}; old.maxLife = 3600; uint32_t full = 0;
    auto particles = buffer(&old, sizeof(old)); auto list = buffer(reset.freeSlots.data(), sizeof(uint32_t)); auto heads = buffer(&full, sizeof(uint32_t));
    ComPtr<ID3D11UnorderedAccessView> views[3]; ID3D11Buffer* buffers[]{particles.Get(), list.Get(), heads.Get()};
    for (int i = 0; i < 3; ++i) { D3D11_UNORDERED_ACCESS_VIEW_DESC desc{}; desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; desc.Buffer.NumElements = 1; HR(device->CreateUnorderedAccessView(buffers[i], &desc, &views[i])); }
    ID3D11UnorderedAccessView* raw[]{views[0].Get(), views[1].Get(), views[2].Get()};
    context->CSSetShader(compute.Get(), nullptr, 0); context->CSSetUnorderedAccessViews(0, 3, raw, nullptr);
    auto read = [&]() {
        D3D11_BUFFER_DESC desc{}; particles->GetDesc(&desc); desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> staging; HR(device->CreateBuffer(&desc, nullptr, &staging)); context->CopyResource(staging.Get(), particles.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{}; HR(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        GpuParticle value{}; memcpy(&value, mapped.pData, sizeof(value)); context->Unmap(staging.Get(), 0); return value;
    };
    context->Dispatch(1, 1, 1);
    Check(read().position[0] == 0, "production shader cannot emit into old full pool");
    GpuParticle clean{}; context->UpdateSubresource(particles.Get(), 0, nullptr, &clean, 0, 0);
    context->UpdateSubresource(heads.Get(), 0, nullptr, reset.heads.data(), 0, 0);
    context->Dispatch(1, 1, 1); auto emitted = read();
    Check(std::abs(emitted.position[0] - source[0]) < 0.001f && std::abs(emitted.position[1] - source[1]) < 0.001f && std::abs(emitted.position[2] - source[2]) < 0.001f && emitted.maxLife == 3600,
        "production EmitCS first spawn after free reset must use nonzero world source");
    std::cout << "PASS: WARP unchanged production EmitCS rejects old full pool; reset freelist permits first nonzero world-source spawn\n";
}
int main() {
    try {
        GPUParticles p;
        p.LoadEmitters(true); p.PrepareUpdateResources();
        Check(p.rebuilds == 1, "same-count same-total reload must rebuild old full pool on next Draw");
        WarpSpawn(p);
        Check(p.Spawn(0, 78.42f), "reloaded full pool must permit first emission");
        Check(p.pool[0].x == 78.42f && p.pool[0].y == -189.71f, "first emission uses nonzero source");
        p.PrepareUpdateResources(); p.PrepareUpdateResources(); Check(p.rebuilds == 1, "steady frames must not rebuild");
        p.LoadEmitters(true); p.LoadEmitters(true); p.PrepareUpdateResources();
        Check(p.rebuilds == 2, "consecutive reloads coalesce");
        Check(p.sourceOverride, "reload leaves enabled source override unchanged");
        GPUParticles bindingBoundary; bindingBoundary.sourceOverride = false;
        bindingBoundary.emitters[0].parsedRevision = 1; bindingBoundary.disk[0].parsedRevision = 2;
        bindingBoundary.LoadEmitters(true);
        Check(bindingBoundary.attachmentRestoreCalls == 1 && bindingBoundary.attachmentRestoreSawNewDefinitions && bindingBoundary.emitters[0].parsedRevision == 2,
            "explicit reload calls production attachment restore interface after replacing definitions");
        bindingBoundary.disk[0].parsedRevision = 3; bindingBoundary.LoadEmitters(false);
        Check(bindingBoundary.attachmentRestoreCalls == 2 && bindingBoundary.attachmentRestoreSawNewDefinitions && bindingBoundary.emitters[0].parsedRevision == 3,
            "capacity reload calls production attachment restore interface after replacing definitions");
        Check(!bindingBoundary.sourceOverride, "reload leaves disabled source override unchanged");
        p.settings.Enabled = false; p.LoadEmitters(true); p.PrepareUpdateResources();
        Check(p.rebuilds == 2 && p.particlePoolRebuildPending, "disabled feature defers reload");
        p.settings.Enabled = true; p.failCreate = true; auto visits = p.continued;
        p.PrepareUpdateResources(); Check(p.particlePoolRebuildPending && p.continued == visits, "failed rebuild retains pending and stops current frame");
        p.failCreate = false; p.PrepareUpdateResources(); Check(!p.particlePoolRebuildPending && p.continued == visits + 1, "retry succeeds before continuation");
        GPUParticles q; q.poolLimit = 4; q.disk = {{1}, {3}}; q.LoadEmitters(true); q.PrepareUpdateResources();
        Check(q.Spawn(0, 10) && q.Spawn(1, 20), "initial partitions emit");
        q.disk = {{3}, {1}}; q.LoadEmitters(true); q.PrepareUpdateResources();
        Check(q.pool.size() == 4 && q.heads[0] == 3 && q.heads[1] == 1, "same-total quota exchange resets freelist heads");
        Check(std::all_of(q.pool.begin(), q.pool.end(), [](auto& v) { return v.maxLife == 0; }), "quota exchange removes all old live slots");
        Check(q.Spawn(0, 30) && q.Spawn(1, 40) && q.pool[3].x == 40, "new partitions cannot cross-talk");
        q.poolLimit = 2; q.LoadEmitters(true); q.poolLimit = 1; q.PrepareUpdateResources();
        Check(q.emitters[0].quota == 1 && q.emitters[1].quota == 0 && q.pool.size() == 1, "poolLimit shrink with pending reallocates FCFS before creation");
        q.disk.clear(); q.LoadEmitters(true); q.PrepareUpdateResources();
        Check(!q.particlePoolRebuildPending && q.bufferCapacity == 0 && q.bufferEmitterCount == 0, "empty reload commits clear successfully");
        auto invalidations = q.invalidations; q.PrepareUpdateResources(); Check(q.invalidations == invalidations, "empty list stays settled");
        GPUParticles grow; grow.poolLimit = 2; grow.disk = {{3}, {2}}; grow.LoadEmitters(true); grow.PrepareUpdateResources();
        Check(!grow.particlePoolRebuildPending && grow.emitters[0].quota == 2 && grow.emitters[1].quota == 0, "growth starts settled with truncated FCFS quotas");
        auto growthRebuilds = grow.rebuilds; grow.poolLimit = 5;
        Check(!grow.particlePoolRebuildPending && grow.ComputeTotalSlots() == 5, "capacity growth detected from requested maxParticles without reload pending");
        grow.PrepareUpdateResources();
        Check(grow.rebuilds == growthRebuilds + 1 && grow.pool.size() == 5 && grow.emitters[0].quota == 3 && grow.emitters[1].quota == 2 && grow.emitters[1].slotBase == 3,
            "capacity growth alone triggers FCFS reallocation before expanded pool creation");
        Check(grow.heads[0] == 3 && grow.heads[1] == 2 && grow.Spawn(1, 50), "previously truncated emitter can emit after capacity growth");
        grow.PrepareUpdateResources(); Check(grow.rebuilds == growthRebuilds + 1 && !grow.particlePoolRebuildPending, "capacity growth settles after one rebuild");
        GPUParticles zero; zero.poolLimit = 0; zero.LoadEmitters(true); zero.PrepareUpdateResources();
        auto zeros = zero.invalidations; zero.PrepareUpdateResources(); Check(zero.invalidations == zeros, "nonempty zero-quota list stays settled");
        GPUParticles setup; setup.LoadEmitters(true); setup.CreateParticleBuffer(); setup.PrepareUpdateResources();
        Check(setup.rebuilds == 1 && !setup.particlePoolRebuildPending, "resource setup commits same pending state");
        std::cout << "PASS: production resource-preparation/reload/FCFS/pool initializers (not full Draw): same-size, first nonzero spawn (CPU consumer stub), one-shot, coalescing, partition swap, shrink, growth without pending, empty, zero-quota, disabled, failure/retry, setup, attachment restore call boundary only (no engine node resolution)\n";
        Check(crossResourceVisits > 0 && unexpectedCrossCalls == 0, "Billboard reload observes optional Cross creation boundary without enabling Cross");
        Check(ribbonPrepareVisits > 0 && ribbonInvalidateVisits > 0 && unexpectedRibbonCalls == 0, "Billboard reload observes Ribbon boundaries without enabling Ribbon");
        Check(!p.meshRuntime && LegacyRegressionMesh::forbiddenOperations == 0 && LegacyRegressionMesh::resourceVisits > 0 && LegacyRegressionMesh::assetVisits > 0 && LegacyRegressionMesh::readinessVisits == 0, "Billboard reload keeps Mesh absent without production state calls");
        Check(LegacyRegressionMesh::motionVisits == 0 && LegacyRegressionMesh::surfaceVisits == 0 && LegacyRegressionMesh::sharedSurfaceQueryVisits > 0 && LegacyRegressionMesh::snapshotQueryVisits > 0, "Billboard reload observes separate zero native-surface/shadow budgets without Mesh operations");
        std::cout << "LEGACY_MESH_SHARED_SURFACE_QUERIES=" << LegacyRegressionMesh::sharedSurfaceQueryVisits << "; SNAPSHOT_QUERIES=" << LegacyRegressionMesh::snapshotQueryVisits << '\n';
        std::cout << "LEGACY_MESH_BOUNDARY=PASS (inert fake only; not Mesh coverage)\n";
        std::cout << "RIBBON_PREPARE_VISITS=" << ribbonPrepareVisits << "; RIBBON_INVALIDATE_VISITS=" << ribbonInvalidateVisits << "; UNEXPECTED_RIBBON_CALLS=" << unexpectedRibbonCalls << '\n';
        std::cout << "ASSERTIONS=" << assertions << "; CROSS_RESOURCE_VISITS=" << crossResourceVisits << "; UNEXPECTED_CROSS_CALLS=" << unexpectedCrossCalls << '\n';
        return 0;
    } catch (const std::exception& e) { std::cout << "FAIL: " << e.what() << '\n'; return 1; }
}
