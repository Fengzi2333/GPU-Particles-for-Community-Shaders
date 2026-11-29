#pragma once
#include <array>
#include <cstdint>
#include <d3d11.h>
#include <stdexcept>
#include <vector>

// Declaration-only compatibility for non-Mesh CPU fixtures. Never construct a
// runtime or emulate Mesh behavior; real Mesh production has its own GPU suite.
namespace GPUParticlesMesh::Motion {
struct Identity {
    uint64_t mainGeneration = 0, meshGeneration = 0;
    uint32_t csFrame = 0, simulationFrame = 0;
};
}
namespace LegacyRegressionMesh {
inline unsigned forbiddenOperations = 0, resourceVisits = 0, frameVisits = 0, assetVisits = 0, readinessVisits = 0, snapshotQueryVisits = 0;
inline unsigned motionVisits = 0, surfaceVisits = 0, sharedSurfaceQueryVisits = 0;
[[noreturn]] inline void Reject() {
    ++forbiddenOperations;
    throw std::runtime_error("Mesh production operation outside legacy fixture scope");
}
struct States {
    void Invalidate(const char*) { Reject(); }
    std::array<ID3D11Resource*, 1> WritableResources() { Reject(); }
    ID3D11ComputeShader* EmitShader() { Reject(); }
    ID3D11ComputeShader* SimShader() { Reject(); }
    bool BindEmitter(ID3D11DeviceContext*, uint32_t, uint64_t, uint32_t) { Reject(); }
};
struct Motion {
    bool Ready(const GPUParticlesMesh::Motion::Identity&) const { ++motionVisits; Reject(); }
    std::array<ID3D11Resource*, 1> WritableResources() { ++motionVisits; Reject(); }
    ID3D11ComputeShader* EmitShader() { ++motionVisits; Reject(); }
    bool BindEmitter(ID3D11DeviceContext*, uint32_t, const GPUParticlesMesh::Motion::Identity&) { ++motionVisits; Reject(); }
};
struct Surface { void EndFrame() { ++surfaceVisits; Reject(); } };
struct MatchedMain { template<class T> void copy_from(T*) { Reject(); } };
struct Runtime {
    Runtime() = delete;
    bool committed = false, groupAdmission = false;
    uint64_t generation = 0;
    Motion* motion = nullptr;
    Surface* surface = nullptr;
    struct DrawRow { uint32_t y = 0; };
    std::vector<DrawRow> drawRows;
    States* states = nullptr;
    uint64_t mainAdditionalBytes = 0;
    std::array<MatchedMain, 4> matchedMain;
    uint64_t ActualGpuBytes() const { Reject(); }
    uint64_t RetainedBytes() const { Reject(); }
};
}
// SDK boundary: no native surface/consumer allocation exists in these fixtures.
// This global budget is distinct from the shadow snapshot query below.
inline uint64_t MeshSharedSurfaceBytes() noexcept { ++LegacyRegressionMesh::sharedSurfaceQueryVisits; return 0; }
// Old fixtures own no Mesh shadow snapshot. Observe this unconditional budget
// query without allocating/polling/retiring any real shadow resource.
namespace ParticleShadowRuntime {
inline uint64_t MeshSnapshotBytes() noexcept { ++LegacyRegressionMesh::snapshotQueryVisits; return 0; }
}
