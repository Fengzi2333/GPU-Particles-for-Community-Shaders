#pragma once
#include "legacy_regression_mesh_boundary.h"
// Mesh-only GPU ownership is absent. Pure allocation/partition plans are real
// extracted production types, not simulated here. Every ledger operation fails.
namespace GPUParticlesMesh::Integration {
struct PointLedger {
    PointLedger(ID3D11Device*,ID3D11DeviceContext*) { LegacyRegressionMesh::Reject(); }
    void Poll() { LegacyRegressionMesh::Reject(); }
    bool Current(ID3D11Device*,ID3D11DeviceContext*) const { LegacyRegressionMesh::Reject(); }
    void Reserve(size_t) { LegacyRegressionMesh::Reject(); }
    void ReclassifyBaseline(ID3D11Buffer*) { LegacyRegressionMesh::Reject(); }
    void Replace(ID3D11Buffer*,ID3D11Buffer*,uint64_t) { LegacyRegressionMesh::Reject(); }
};
}
