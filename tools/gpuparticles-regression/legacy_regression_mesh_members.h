// Included inside the two Billboard-only fixture hosts. No Mesh owner exists.
LegacyRegressionMesh::Runtime* meshRuntime = nullptr;
uint64_t meshMainGeneration = 0;
void ObserveNoMesh() const {
    if (meshRuntime) LegacyRegressionMesh::Reject();
    for (const auto& emitter : emitters)
        if (emitter.renderMode == RenderMode::Mesh) LegacyRegressionMesh::Reject();
}
bool MeshReady(uint32_t) const { ++LegacyRegressionMesh::readinessVisits; ObserveNoMesh(); return false; }
void PrepareMeshResources() { ++LegacyRegressionMesh::resourceVisits; ObserveNoMesh(); }
void PrepareMeshFrame() { ++LegacyRegressionMesh::frameVisits; ObserveNoMesh(); }
void QueueMeshAssets() { ++LegacyRegressionMesh::assetVisits; ObserveNoMesh(); }
bool PrepareMeshGroups() { LegacyRegressionMesh::Reject(); }
ID3D11Buffer* MeshSortEmitterCB(uint32_t) { LegacyRegressionMesh::Reject(); }
ID3D11Buffer* MeshSortRibbonOutputCB(uint32_t) { LegacyRegressionMesh::Reject(); }
