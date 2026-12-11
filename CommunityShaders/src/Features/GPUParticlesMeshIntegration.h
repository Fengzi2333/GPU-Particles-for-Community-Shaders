#pragma once
// Included in GPUParticles.cpp after the legacy optional runtime implementations.
#include "ParticleShadowRuntime.h"

void GPUParticles::QueueMeshAssets()
{
    try {
        meshEmissionSurfaces.clear();
        const bool any = std::any_of(emitters.begin(), emitters.end(), [](const auto& e) {
            return (e.renderMode == RenderMode::Mesh || (e.shape.type == ShapeType::Mesh && e.shape.meshSource == MeshShapeSource::File)) && e.quota;
        });
        if (!any && !meshRuntime) return;
        auto candidate = std::make_shared<GPUParticlesMeshMainRuntime>();
        if (meshConfigurationGeneration == UINT64_MAX) throw std::overflow_error("Mesh configuration generation exhausted");
        candidate->generation = ++meshConfigurationGeneration;
        candidate->pointLedger = pointLighting.meshLedger;
        if(globals::d3d::device)candidate->resourceDevice.copy_from(globals::d3d::device);
        if(globals::d3d::context)candidate->resourceContext.copy_from(globals::d3d::context);
        for(const auto& e:emitters) if(e.renderMode==RenderMode::Mesh && e.quota) candidate->mainAdditionalBytes+=68ull*e.quota+8;
        candidate->limits.gpuPeakBytes = settings.MeshGpuPeakBytes;
        candidate->limits.trianglesPerGroup = std::min<uint64_t>(settings.MeshTrianglesPerGroup, GPUParticlesMesh::Geometry::MaximumBufferElements);
        candidate->limits.cpuPeakBytes = settings.MeshCpuPeakBytes;
        candidate->limits.fileBytes = settings.MeshFileBytes;
        candidate->limits.vertices = static_cast<uint32_t>(settings.MeshVertices); candidate->limits.triangles = static_cast<uint32_t>(settings.MeshTriangles);
        candidate->limits.materials = static_cast<uint32_t>(settings.MeshMaterials); candidate->limits.submeshes = static_cast<uint32_t>(settings.MeshSubmeshes);
        candidate->limits.hierarchyDepth = static_cast<uint32_t>(settings.MeshHierarchyDepth); candidate->limits.lineBytes = static_cast<uint32_t>(settings.MeshLineBytes);
        candidate->limits.polygonWork = settings.MeshPolygonWork;
        if (meshRuntime) {
            // Cancellation barrier prevents an old queued game task from allocating after its budget was retired.
            if (meshRuntime->resources) {
                auto cancelled = meshRuntime->loader.Reset(candidate->generation,meshRuntime->resources,meshRuntime->limits);
                if(!cancelled) throw std::runtime_error(cancelled.error().message);
            }
            meshRuntime->loaded.clear(); meshRuntime->pending = 0;
            candidate->coldAtlasCache = meshRuntime->coldAtlasCache;
            candidate->retired.push_back({std::move(meshRuntime), {}});
        }
        meshRuntime = candidate;
        if (!any) { candidate->failed = true; return; }
        // Resolve game content through Skyrim, never through an OS Data directory or a physical-root comparison.
        candidate->resources = GPUParticlesMesh::Resources::CreateEngineProvider();
        if (!candidate->resources) throw std::runtime_error("Skyrim Mesh resource provider unavailable");
        logger::info("[GPU Particles] Mesh asset source: Skyrim resource system (NIF=BSModelDB, OBJ/MTL/DDS=BSResource streams)");
        auto loaderLimits = candidate->limits;
        const auto retainedGPU = candidate->RetainedBytes() + (candidate->pointLedger ? candidate->pointLedger->Bytes() : 0) + ParticleShadowRuntime::MeshSnapshotBytes() + MeshSharedSurfaceBytes(), retainedCPU = candidate->RetainedCPUBytes() + (candidate->pointLedger ? candidate->pointLedger->CPUBytes() : 0);
        if (retainedGPU >= loaderLimits.gpuPeakBytes || candidate->mainAdditionalBytes >= loaderLimits.gpuPeakBytes-retainedGPU || retainedCPU >= loaderLimits.cpuPeakBytes) throw std::runtime_error("Mesh generation overlap leaves no loader budget");
        loaderLimits.gpuPeakBytes -= retainedGPU + candidate->mainAdditionalBytes; loaderLimits.cpuPeakBytes -= retainedCPU;
        auto reset = candidate->loader.Reset(candidate->generation, candidate->resources, loaderLimits);
        if (!reset) throw std::runtime_error(reset.error().message);
        candidate->loaded.resize(emitters.size());
        candidate->emissionLoaded.resize(emitters.size());
        candidate->admitted.resize(emitters.size());
        for (uint32_t index = 0; index < emitters.size(); ++index) {
            const auto& emitter = emitters[index];
            if (emitter.renderMode == RenderMode::Mesh && (emitter.quota || (dynamicSuperblocks > 0 && emitter.maxParticles > 0))) {
                auto result = candidate->loader.Submit({candidate->generation, index, emitter.mesh, emitter.meshMaterials, emitter.meshFallback});
                if (result) ++candidate->pending;
                else logger::warn("[GPU Particles] Mesh '{}': request rejected: {}", emitter.fileName, result.error().message);
            }
            if (emitter.shape.type == ShapeType::Mesh && emitter.shape.meshSource == MeshShapeSource::File && emitter.quota) {
                GPUParticlesMesh::Config cfg{};
                cfg.asset = emitter.shape.cloudPath;
                cfg.format = (cfg.asset.size() >= 4 && EqualsIgnoreCase(cfg.asset.substr(cfg.asset.size() - 4), ".nif"))
                    ? GPUParticlesMesh::AssetFormat::NIF : GPUParticlesMesh::AssetFormat::OBJ;
                cfg.valid = true;
                GPUParticlesMesh::Asset::MaterialSource fallbackMat{};
                fallbackMat.name = "mesh_emission_geometry";
                auto result = candidate->loader.Submit({candidate->generation, (1ull << 32) | index, cfg, {}, fallbackMat});
                if (result) ++candidate->pending;
                else logger::warn("[GPU Particles] Mesh shape '{}': request rejected: {}", emitter.fileName, result.error().message);
            }
        }
        if (meshDataLoaded && candidate->pending) {
            auto scheduled = candidate->loader.ScheduleGameThread();
            if (!scheduled) throw std::runtime_error(scheduled.error().message);
        }
        logger::info("[GPU Particles] Mesh configuration {}: {} owned requests; GPU peak={} tri/group={}", candidate->generation, candidate->pending, candidate->limits.gpuPeakBytes, candidate->limits.trianglesPerGroup);
    } catch (const std::exception& error) {
        if (meshRuntime) meshRuntime->failed = true;
        logger::warn("[GPU Particles] Mesh request generation unavailable: {}; legacy paths retained", error.what());
    } catch (...) { if (meshRuntime) meshRuntime->failed = true; }
}

void GPUParticles::PrepareMeshResources()
{
    ParticleShadowRuntime::PollSnapshotRetirement();
    if (!meshRuntime) return;
    auto& runtime = *meshRuntime;
    try {
        runtime.PollRetired();
        if(runtime.sortRetirementSubmitted && runtime.sortRetirement && runtime.resourceContext) {
            BOOL completed=FALSE;
            if(runtime.resourceContext->GetData(runtime.sortRetirement.get(),&completed,sizeof(completed),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK && completed){runtime.sortOverlapBytes=0;runtime.sortRetirement=nullptr;runtime.sortRetirementSubmitted=false;}
        }
        if (runtime.constructionComplete) {
            BOOL completed = FALSE;
            if (globals::d3d::context->GetData(runtime.constructionComplete.get(), &completed, sizeof(completed), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && completed) {
                runtime.constructionAtlases.clear(); runtime.constructionBytes = 0; runtime.constructionComplete = nullptr;
            }
        }
        if (runtime.failed || runtime.committed || !particleBuffer || particlePoolRebuildPending) return;
        const auto before = runtime.loader.Usage();
        const auto oldBytes = runtime.RetainedBytes();
        if (oldBytes > runtime.limits.gpuPeakBytes || before.retainedBufferBytes > runtime.limits.gpuPeakBytes - oldBytes ||
            before.stagingPeakBytes > runtime.limits.gpuPeakBytes - oldBytes - before.retainedBufferBytes)
            throw std::runtime_error("Mesh retained engine/staging peak budget");
        if(!runtime.resourceDevice){runtime.resourceDevice.copy_from(globals::d3d::device);runtime.resourceContext.copy_from(globals::d3d::context);}
        if(runtime.resourceDevice.get()!=globals::d3d::device || runtime.resourceContext.get()!=globals::d3d::context) throw std::runtime_error("Mesh device identity changed; matched rebuild required");
        auto pumped = runtime.loader.PumpRenderThread(globals::d3d::device, globals::d3d::context);
        if (!pumped) throw std::runtime_error(pumped.error().message);
        for (auto& result : runtime.loader.Drain(runtime.generation)) {
            if (runtime.pending) --runtime.pending;
            const bool isEmission = (result.emitter >> 32) != 0;
            const uint32_t emitterIdx = static_cast<uint32_t>(result.emitter & 0xFFFFFFFFull);
            if (result.generation != runtime.generation || emitterIdx >= emitters.size()) continue;
            if (result.asset) {
                if (isEmission) runtime.emissionLoaded[emitterIdx] = std::move(result.asset);
                else runtime.loaded[emitterIdx] = std::move(result.asset);
            } else {
                logger::warn("[GPU Particles] Mesh '{}': asset rejected: {}", emitters[emitterIdx].fileName, result.error ? result.error->message : "empty asset");
            }
        }
        if (runtime.pending) return; // No partial sidecar publication while asynchronous requests are outstanding.
        if (!runtime.retired.empty()) return; // Drain previous-generation GPU resources before entering build transaction.
        runtime.failed = true; // Same generation never retries partially submitted initialization.
        meshEmissionSurfaces.assign(emitters.size(), nullptr);
        std::map<std::pair<std::string, uint32_t>, std::shared_ptr<GPUParticlesMeshEmission::Surface>> builtEmissionSurfaces;
        for (uint32_t index = 0; index < emitters.size(); ++index) {
            const auto& e = emitters[index];
            if (e.shape.type != ShapeType::Mesh || e.shape.meshSource != MeshShapeSource::File || index >= runtime.emissionLoaded.size()) continue;
            const auto& asset = runtime.emissionLoaded[index];
            if (!asset) continue;
            const auto key = std::pair{ asset->source.path, e.shape.meshMaxTriangles };
            auto found = builtEmissionSurfaces.find(key);
            if (found != builtEmissionSurfaces.end()) {
                meshEmissionSurfaces[index] = found->second;
            } else {
                auto surface = meshEmission.BuildFromAsset(globals::d3d::device, globals::d3d::context, *asset, e.shape.meshMaxTriangles, runtime.generation);
                if (surface) {
                    builtEmissionSurfaces.emplace(key, surface);
                    meshEmissionSurfaces[index] = std::move(surface);
                } else {
                    logger::warn("[GPU Particles] Mesh shape '{}': failed to build GPU area CDF", e.fileName);
                }
            }
        }
        using namespace GPUParticlesMesh;
        const auto usage = runtime.loader.Usage();
        const uint64_t external = oldBytes + runtime.mainAdditionalBytes + (runtime.pointLedger ? runtime.pointLedger->Bytes() : 0) + ParticleShadowRuntime::MeshSnapshotBytes() + MeshSharedSurfaceBytes() + usage.retainedBufferBytes + usage.stagingPeakBytes;
        if (!runtime.limits.trianglesPerGroup || external > runtime.limits.gpuPeakBytes) throw std::runtime_error("Mesh zero triangle/budget allowance");
        std::vector<Asset::Vertex> vertices;
        std::vector<UInt4> triangles;
        std::vector<Atlas::SurfaceInput> materialInputs;
        std::vector<SimulationRange> ranges;
        runtime.drawRows.assign(emitters.size(), {});
        runtime.descriptors.assign(emitters.size(), {});
        runtime.pointEmitterPBR.assign(emitters.size(),false);
        // Match BuildRenderGroups: every sorted emitter uses Alpha; depth is the only key.
        std::array<uint64_t, 2> totals{}, groupEntries{};
        uint64_t legacySortEntries = 0;
        for (uint32_t index = 0; index < emitters.size(); ++index) {
            const auto& e = emitters[index];
            if (e.renderMode == RenderMode::Mesh || e.volume || !e.quota && e.renderMode != RenderMode::Ribbon) continue;
            uint64_t entries = e.quota;
            if (e.renderMode == RenderMode::Ribbon) {
                if (!ribbonRuntime.available || e.ribbonDense >= ribbonRuntime.flows.size()) continue;
                entries = uint64_t(ribbonRuntime.flows[e.ribbonDense].data.ranges.y) * e.ribbon.subdivisions;
            }
            runtime.descriptors[index] = {e.renderMode == RenderMode::CrossBillboard ? 2u : e.renderMode == RenderMode::Ribbon ? 3u : 0u, 0, e.renderMode == RenderMode::CrossBillboard ? e.cross.planeCount : 1u, 1};
            if (!IsUnifiedSortedEmitter(e)) continue;
            const bool key = EmitterOccluded(e);
            totals[key] += entries * (e.renderMode == RenderMode::CrossBillboard ? 2ull * e.cross.planeCount : 2ull);
            groupEntries[key] += entries;
            legacySortEntries = std::max(legacySortEntries, groupEntries[key]);
        }
        const uint64_t sortExisting = sortCapacity > legacySortEntries ? 12ull*sortCapacity + 2ull*kSortBinCount*sizeof(uint32_t) : 0;
        const uint64_t sortFixed = Integration::FixedSortBuffersReusable(globals::d3d::device,sortBinBuffer.get(),sortRankBuffer.get(),kSortBinCount) ? 0 : 2ull*kSortBinCount*sizeof(uint32_t);
        std::map<std::pair<std::string,uint64_t>, std::pair<uint32_t,uint32_t>> sharedGeometry;
        uint64_t meshSlots = 0, opaqueSlots = 0, opaqueEmitters = 0;
        uint64_t maximumTriangles = 0, maximumEntries = 0, meshSortEntries = legacySortEntries;
        const uint32_t dynamicEmitterCount = DynamicInstanceCapacity();
        const uint32_t dynMeshSuperblocks = (dynamicSuperblocks > 0) ? kDefaultDynamicMeshSuperblocks : 0u;
        const uint32_t dynMeshSlots = dynMeshSuperblocks * GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots;
        bool atlasFromColdCache = false;
        // Filename order is stable; all legacy contributions are reserved before considering any Mesh.
        for (uint32_t index = 0; index < emitters.size(); ++index) {
            const auto& e = emitters[index];
            const auto asset = runtime.loaded[index];
            if (e.renderMode != RenderMode::Mesh || !asset || (!e.quota && !(dynamicSuperblocks > 0 && e.maxParticles > 0))) continue;
            const uint64_t faceCount = asset->indices.size() / 3;
            const bool key = EmitterOccluded(e);
            const bool sorted = IsUnifiedSortedEmitter(e);
            const uint64_t contribution = faceCount * e.quota;
            const uint64_t potential = contribution + (sorted ? totals[key] : 0);
            if (!faceCount || faceCount > UINT32_MAX || potential > runtime.limits.trianglesPerGroup ||
                (sorted && !settings.DepthSort)) {
                logger::warn("[GPU Particles] Mesh '{}': triangle/sort admission rejected (potential={}, limit={})", e.fileName, potential, runtime.limits.trianglesPerGroup); continue;
            }
            const auto geometryIdentity = std::pair{asset->source.path,uint64_t(e.mesh.flipV)};
            const auto found = sharedGeometry.find(geometryIdentity);
            const bool shared = found != sharedGeometry.end();
            const uint64_t candidateVertices = vertices.size() + (shared ? 0 : asset->vertices.size());
            const uint64_t candidateTriangles = triangles.size() + (shared ? 0 : faceCount);
            const uint64_t entries = e.quota + (sorted ? groupEntries[key] : 0);
            const uint64_t maxEntries = e.blendMode == BlendMode::Opaque ? maximumEntries : std::max(maximumEntries, entries);
            const uint64_t maxTriangles = e.blendMode == BlendMode::Opaque ? maximumTriangles : std::max(maximumTriangles, potential);
            if (candidateVertices > (1u << 27) || candidateTriangles > (1u << 27) || maxEntries > Geometry::MaximumEntries) {
                logger::warn("[GPU Particles] Mesh '{}': buffer representation admission rejected", e.fileName); continue;
            }
            // Reserve a conservative bridge command-CB upper bound, including every independent chunk and scan level.
            const auto bridgePlan = maxTriangles ? Geometry::Plan(static_cast<uint32_t>(maxEntries), static_cast<uint32_t>(maxTriangles), TotalInstanceTableRows(), maxTriangles, UINT64_MAX) : Geometry::ResourcePlan{};
            if (maxTriangles && !bridgePlan.valid) continue;
            const uint64_t commandReserve = maxTriangles ? (32 + 8 * ((maxEntries + 255) / 256) + 2 * ((maxTriangles + 255) / 256)) * sizeof(Geometry::Constants) : 0;
            const uint64_t totalCandidateStates = meshSlots + e.quota + dynMeshSlots;
            const uint64_t stateReserve = sizeof(GPUParticlesMesh::State) * totalCandidateStates + sizeof(EmitterGpu) * TotalInstanceTableRows() +
                sizeof(EmitterGpu) * (ranges.size() + 1) + 16;
            const uint64_t buffers = candidateVertices * 64 + candidateTriangles * 16 + 352ull * emitters.size() +
                4 * (meshSlots + e.quota) + sizeof(DrawPublication) + sizeof(LightingPublication) + 48;
            const uint64_t candidateSortEntries = sorted ? std::max(meshSortEntries, entries) : meshSortEntries;
            const uint64_t growth = candidateSortEntries > legacySortEntries ? 12 * candidateSortEntries + sortFixed : 0;
            const uint64_t candidateOpaqueSlots = opaqueSlots + (e.blendMode == BlendMode::Opaque ? e.quota : 0);
            const uint64_t candidateOpaqueEmitters = opaqueEmitters + (e.blendMode == BlendMode::Opaque ? 1 : 0);
            const uint64_t maxCaptureChunks = (totalCandidateStates + 63ull) / 64ull + TotalInstanceTableRows();
            const uint64_t historyReserve = candidateOpaqueEmitters ?
                64ull * totalCandidateStates + 8ull * maxCaptureChunks + 32ull + 8192ull : 0ull;
            const uint64_t reserved = external + stateReserve + historyReserve + buffers + bridgePlan.bytes + commandReserve + sortExisting + growth + runtime.constructionBytes + runtime.atlas.gpuBytes;
            if (reserved > runtime.limits.gpuPeakBytes || usage.cpuBytes >= runtime.limits.cpuPeakBytes) {
                logger::warn("[GPU Particles] Mesh '{}': aggregate peak admission rejected (reserved={})", e.fileName, reserved); continue;
            }
            const uint64_t retainedCPU = runtime.RetainedCPUBytes();
            uint64_t sourcePaths = 0;
            for(const auto& material:asset->materials) for(const auto* texture:{&material.baseColorTexture,&material.opacityTexture,&material.emissionTexture,&material.normalTexture,&material.metallicTexture,&material.roughnessTexture,&material.ambientOcclusionTexture}) sourcePaths += texture->path.capacity()+65;
            for(const auto& texture:e.mesh.surface.textures) sourcePaths+=texture.capacity()+65;
            for(const auto& [name,surface]:e.meshSurfaces) for(const auto& texture:surface.textures) sourcePaths+=texture.capacity()+65;
            // Old containers stay live during candidate copies/reserve. Reserve an upper bound before allocation,
            // then use observed capacities when releasing this iteration; loader-owned assets are charged separately.
            const uint64_t hostBase = retainedCPU + runtime.AtlasCPUBytes() + (runtime.pointLedger ? runtime.pointLedger->CPUBytes() : 0) + 4096ull*emitters.size() +
                vertices.capacity()*64ull + triangles.capacity()*16ull + GPUParticlesMeshMainRuntime::InputBytes(materialInputs);
            const uint64_t candidateCPU = candidateVertices*64ull + candidateTriangles*16ull +
                2ull*(materialInputs.size()+asset->materials.size())*sizeof(Atlas::SurfaceInput) +
                GPUParticlesMeshMainRuntime::InputBytes(materialInputs) + 2*sourcePaths;
            const uint64_t cpuVectors = hostBase + candidateCPU;
            if(usage.cpuBytes >= runtime.limits.cpuPeakBytes || cpuVectors > runtime.limits.cpuPeakBytes-usage.cpuBytes) {
                logger::warn("[GPU Particles] Mesh '{}': host CPU old/new capacity peak rejected",e.fileName); continue;
            }
            auto candidateInputs = materialInputs;
            candidateInputs.reserve(materialInputs.size()+asset->materials.size());
            for (const auto& material : asset->materials) {
                const auto override = e.meshSurfaces.find(material.name);
                const auto& surface = override == e.meshSurfaces.end() ? e.mesh.surface : override->second;
                auto resolved = Integration::ResolveMaterial(material,e);
                auto input = GPUParticlesMeshMainRuntime::Surface(resolved,surface);
                // Texture identities above already implement authored-empty and inherited precedence.
                const Asset::TextureSource* textures[]{&resolved.normalTexture,&resolved.metallicTexture,&resolved.roughnessTexture,&resolved.ambientOcclusionTexture};
                for(size_t texture=0;texture<4;++texture) input.textures[texture+3].path=textures[texture]->path;
                input.constants.channelsAndFlags.x=resolved.metallicTexture.channel; input.constants.channelsAndFlags.y=resolved.roughnessTexture.channel; input.constants.channelsAndFlags.z=resolved.ambientOcclusionTexture.channel;
                candidateInputs.push_back(std::move(input));
            }
            const uint64_t observedCPU = hostBase + candidateVertices*64ull + candidateTriangles*16ull + GPUParticlesMeshMainRuntime::InputBytes(candidateInputs);
            if(observedCPU > cpuVectors) throw std::runtime_error("Mesh host allocation exceeded conservative CPU reservation");
            GPUParticlesMesh::Atlas::Prepared reusedAtlas{};
            if (runtime.coldAtlasCache && Atlas::TryReuseColdCache(globals::d3d::device, *runtime.coldAtlasCache, candidateInputs, reusedAtlas)) {
                if (!atlasFromColdCache && runtime.atlas.gpuBytes) {
                    runtime.constructionAtlases.reserve(runtime.constructionAtlases.size() + 1);
                    runtime.constructionBytes += runtime.atlas.gpuBytes;
                    runtime.constructionAtlases.push_back(std::move(runtime.atlas));
                }
                runtime.atlas = std::move(reusedAtlas);
                atlasFromColdCache = true;
                logger::info("[GPU Particles] Mesh '{}': reused cold semantic texture arrays ({} bytes)", e.fileName, runtime.coldAtlasCache->textureBytes);
            } else {
                runtime.constructionAtlases.reserve(runtime.constructionAtlases.size()+1);
                auto nextColdCache = std::make_shared<Atlas::ColdCache>();
                auto atlas = Atlas::Build(globals::d3d::device, globals::d3d::context, candidateInputs,
                    [&](std::string_view path, uint64_t maximumBytes) -> Asset::Result<std::string> {
                        auto stream = runtime.resources->OpenResource(path, maximumBytes);
                        if (!stream) return std::unexpected(stream.error());
                        if (!*stream) return Asset::Fail(Asset::ErrorCode::Path, "Mesh texture provider returned an empty stream");
                        return (*stream)->ReadAll(maximumBytes);
                    }, runtime.limits.gpuPeakBytes - reserved, runtime.limits.cpuPeakBytes - usage.cpuBytes - cpuVectors, runtime.limits.fileBytes, nextColdCache.get());
                if (!atlas) {
                    logger::warn("[GPU Particles] Mesh '{}': material admission rejected: {} (reserved={} external={} old={} snap={} shared={} ledger={} staging={} bridge={})",
                        e.fileName, atlas.error().message, reserved, external, oldBytes,
                        ParticleShadowRuntime::MeshSnapshotBytes(), MeshSharedSurfaceBytes(),
                        runtime.pointLedger ? runtime.pointLedger->Bytes() : 0ull,
                        usage.stagingPeakBytes, bridgePlan.bytes);
                    continue;
                }
                // Build has submitted uploads: transfer ownership into the retirement ledger before any fallible host operation.
                if (!atlasFromColdCache && runtime.atlas.gpuBytes) { runtime.constructionBytes += runtime.atlas.gpuBytes; runtime.constructionAtlases.push_back(std::move(runtime.atlas)); }
                runtime.atlas = std::move(*atlas);
                runtime.coldAtlasCache = std::move(nextColdCache);
                atlasFromColdCache = false;
            }
            const uint32_t firstTriangle = shared ? found->second.second : static_cast<uint32_t>(triangles.size());
            if (!shared) {
                const uint32_t baseVertex = static_cast<uint32_t>(vertices.size());
                vertices.reserve(static_cast<size_t>(candidateVertices)); triangles.reserve(static_cast<size_t>(candidateTriangles));
                vertices.insert(vertices.end(), asset->vertices.begin(), asset->vertices.end());
                for (size_t face = 0; face < faceCount; ++face)
                    triangles.push_back({asset->indices[face*3]+baseVertex, asset->indices[face*3+1]+baseVertex, asset->indices[face*3+2]+baseVertex, asset->triangleMaterials[face]});
                sharedGeometry.emplace(geometryIdentity, std::pair{baseVertex, firstTriangle});
            }
            runtime.drawRows[index] = {firstTriangle, static_cast<uint32_t>(faceCount), static_cast<uint32_t>(materialInputs.size()), 1};
            runtime.pointEmitterPBR[index]=Integration::UsedPBRMaterials(asset->triangleMaterials,static_cast<uint32_t>(asset->materials.size()),
                [&](uint32_t material){return candidateInputs[materialInputs.size()+material].constants.channelsAndFlags.w;});
            materialInputs = std::move(candidateInputs);
            runtime.admitted[index] = true;
            runtime.opaqueRequested = runtime.opaqueRequested || e.blendMode == BlendMode::Opaque;
            runtime.descriptors[index] = {4, static_cast<uint32_t>(faceCount), 1, 1};
            if (e.quota > 0) ranges.push_back({index, e.slotBase, e.quota});
            meshSlots += e.quota;
            opaqueSlots = candidateOpaqueSlots; opaqueEmitters = candidateOpaqueEmitters;
            if (sorted) { totals[key] = potential; groupEntries[key] = entries; }
            maximumEntries = maxEntries; maximumTriangles = maxTriangles; meshSortEntries = candidateSortEntries;
        }
        const bool anyMeshAdmitted = !ranges.empty() || std::any_of(runtime.admitted.begin(), runtime.admitted.end(), [](bool ok) { return ok; });
        if (!anyMeshAdmitted) {
            runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::MeshState, 0u, 0u, sizeof(GPUParticlesMesh::State));
            if (!builtEmissionSurfaces.empty()) {
                runtime.committed = true;
                runtime.failed = false;
            }
            return;
        }
        if (dynamicEmitterCount > 0) {
            runtime.drawRows.resize(TotalInstanceTableRows(), {});
            runtime.descriptors.resize(TotalInstanceTableRows(), {});
            for (uint32_t index = 0; index < emitters.size(); ++index) {
                const auto& e = emitters[index];
                if (e.renderMode != RenderMode::Mesh && !e.volume && (e.quota || e.renderMode == RenderMode::Ribbon)) {
                    runtime.descriptors[index] = {e.renderMode == RenderMode::CrossBillboard ? 2u : e.renderMode == RenderMode::Ribbon ? 3u : 0u, 0, e.renderMode == RenderMode::CrossBillboard ? e.cross.planeCount : 1u, 1};
                }
            }
            const uint64_t dynamicEntryHeadroom = std::min<uint64_t>(kMaxSortPrimitives, std::max<uint64_t>(16384ull, uint64_t(dynamicSuperblocks) * 64ull));
            maximumEntries = std::max<uint64_t>(maximumEntries, std::min<uint64_t>(Geometry::MaximumEntries, legacySortEntries + dynamicEntryHeadroom));
            if (dynMeshSuperblocks > 0 && maximumTriangles > 0 && maximumTriangles < runtime.limits.trianglesPerGroup) {
                maximumTriangles = runtime.limits.trianglesPerGroup;
            } else if (maximumTriangles > 0 && maximumTriangles < runtime.limits.trianglesPerGroup) {
                maximumTriangles = std::min<uint64_t>(runtime.limits.trianglesPerGroup, maximumTriangles + 2ull * dynamicEntryHeadroom + 16384ull);
            }
        }
        runtime.vertices = GPUParticlesMeshMainRuntime::Input<Asset::Vertex>(vertices, "GPUParticles::MeshVertices");
        runtime.triangles = GPUParticlesMeshMainRuntime::Input<UInt4>(triangles, "GPUParticles::MeshTriangles");
        runtime.surfaces = GPUParticlesMeshMainRuntime::Input<SurfaceGpu>(runtime.atlas.surfaces, "GPUParticles::MeshSurfaces");
        runtime.draws = GPUParticlesMeshMainRuntime::DynamicInput<UInt4>(runtime.drawRows, "GPUParticles::MeshDrawEmitters");
        runtime.descriptorBuffer = GPUParticlesMeshMainRuntime::DynamicInput<Geometry::Descriptor>(runtime.descriptors, "GPUParticles::MeshGeometryDescriptors");
        uint64_t listBytes = 0;
        for (const auto& range : ranges) if (emitters[range.emitterIndex].blendMode == BlendMode::Additive || emitters[range.emitterIndex].blendMode == BlendMode::Opaque) {
            std::vector<uint32_t> slots(range.quota);
            for (uint32_t local = 0; local < range.quota; ++local) slots[local] = range.slotBase + local;
            runtime.additiveLists.emplace(range.emitterIndex, GPUParticlesMeshMainRuntime::Input<uint32_t>(slots, "GPUParticles::MeshAdditiveList")); listBytes += 4ull * slots.size();
        }
        std::array<bool, 2> mixedDepth{};
        for (const auto& range : ranges) {
            const auto& emitter = emitters[range.emitterIndex];
            if (IsUnifiedSortedEmitter(emitter)) mixedDepth[EmitterOccluded(emitter)] = true;
        }
        runtime.sortPackets.resize(emitters.size());
        uint64_t sortPacketBytes=0;
        const bool batchedSortReady = (sortBuildBatchedCS && sortBatchedCB);
        for(uint32_t index=0;index<emitters.size();++index){const auto& e=emitters[index];
            if (!IsUnifiedSortedEmitter(e) || !mixedDepth[EmitterOccluded(e)]) continue;
            auto& packet=runtime.sortPackets[index];
            if(!batchedSortReady || e.renderMode==RenderMode::Ribbon){
                packet.emitter=std::make_unique<ConstantBuffer>(GPUParticlesMeshMainRuntime::ExactConstants<EmitterData>(),"GPUParticles::MeshSortEmitter");sortPacketBytes+=sizeof(EmitterData);
            }
            if(e.renderMode==RenderMode::Ribbon){packet.output=std::make_unique<ConstantBuffer>(GPUParticlesMeshMainRuntime::ExactConstants<RibbonSortOutput>(),"GPUParticles::MeshRibbonSortOutput");sortPacketBytes+=sizeof(RibbonSortOutput);}
        }
        const auto plan = StateRuntime::CreatePlan(bufferCapacity, static_cast<uint32_t>(emitters.size()), ranges, runtime.limits.gpuPeakBytes, dynMeshSlots, dynamicEmitterCount);
        const uint32_t totalStates = plan.stateCount + plan.dynamicStateCount;
        const uint32_t totalEmitterRows = std::max(plan.emitterCount, plan.totalEmitterRows);
        std::string error;
        const auto motionPlan = Motion::Runtime::CreatePlan(runtime.opaqueRequested, bufferCapacity,
            static_cast<uint32_t>(emitters.size()), totalEmitterRows, totalStates, runtime.limits.gpuPeakBytes, error);
        if (!motionPlan) throw std::runtime_error(error);
        const uint64_t motionBytes = motionPlan->historyCount == 0 ? 0 : motionPlan->allocatedBytes + 8192ull;
        runtime.residentBytes = vertices.size()*64ull + triangles.size()*16ull + runtime.atlas.gpuBytes + 32ull*emitters.size() + listBytes + sizeof(DrawPublication) + sizeof(LightingPublication) + plan.allocatedBytes + motionBytes + 48 + sortPacketBytes;
        const uint64_t other = external + runtime.residentBytes + runtime.constructionBytes;
        if (other >= runtime.limits.gpuPeakBytes) throw std::runtime_error("Mesh final aggregate state/asset peak");
        runtime.states = StateRuntime::Create(plan, {particleBuffer->resource.get(), deadListBuffer->resource.get(), deadCountBuffer->resource.get(), meshMainGeneration},
            runtime.generation, runtime.limits.gpuPeakBytes - (other - plan.allocatedBytes), true, nullptr, error);
        if (!runtime.states) throw std::runtime_error(error);
        runtime.publication = std::make_unique<ConstantBuffer>(ConstantBufferDesc<DrawPublication>(), "GPUParticles::MeshDrawPublication");
        runtime.lighting = std::make_unique<ConstantBuffer>(GPUParticlesMeshMainRuntime::ExactConstants<LightingPublication>(), "GPUParticles::MeshLightingPublication");
        runtime.legacyCross = std::make_unique<ConstantBuffer>(GPUParticlesMeshMainRuntime::ExactConstants<GPUParticlesCross::UInt4>(), "GPUParticles::MeshLegacyCrossDraw");
        runtime.legacyRibbon = std::make_unique<ConstantBuffer>(GPUParticlesMeshMainRuntime::ExactConstants<RibbonDrawData>(), "GPUParticles::MeshLegacyRibbonDraw");
        // Both legacy draw CBs are included in the nominal resident ledger above.
        const uint64_t sortGrowth = meshSortEntries > legacySortEntries ? 12 * meshSortEntries + sortFixed : 0;
        Geometry::RuntimeReport report{};
        if (maximumTriangles) {
            report = runtime.geometry.CreatePlanResources({static_cast<uint32_t>(maximumEntries), static_cast<uint32_t>(maximumTriangles), static_cast<uint32_t>(runtime.descriptors.size()), maximumTriangles, other + sortExisting + sortGrowth, runtime.limits.gpuPeakBytes});
            if (!report.committed) {
                logger::warn("[GPU Particles] Mesh bridge budget detail: err={} peak={} other={} external={} resident={} snap={} shared={} sortExisting={} sortGrowth={} limit={}",
                    static_cast<uint32_t>(report.error), report.peakBytes, other, external, runtime.residentBytes,
                    ParticleShadowRuntime::MeshSnapshotBytes(), MeshSharedSurfaceBytes(), sortExisting, sortGrowth, runtime.limits.gpuPeakBytes);
                throw std::runtime_error("Mesh post-sort bridge aggregate resource transaction rejected");
            }
        } else {
            // Native Opaque uses a bounded direct stream, not the transparent sort bridge.
            report.committed = true; report.peakBytes = other + sortExisting + sortGrowth;
        }
        runtime.sortOverlapBytes = meshSortEntries > sortCapacity ? sortExisting : 0;
        runtime.sortResidentBytes = meshSortEntries > sortCapacity ? sortGrowth : sortExisting;
        if(runtime.sortOverlapBytes){D3D11_QUERY_DESC query{D3D11_QUERY_EVENT,0};DX::ThrowIfFailed(globals::d3d::device->CreateQuery(&query,runtime.sortRetirement.put()));Util::SetResourceName(runtime.sortRetirement.get(),"GPUParticles::MeshSortRetirement");}
        runtime.bridgeEntries = static_cast<uint32_t>(maximumEntries); runtime.bridgeTriangles = static_cast<uint32_t>(maximumTriangles);
        // The engine view's handedness projects outward asset faces counter-clockwise.
        // Keep CullNone: the PS owns each material's single/double-sided and mirror policy.
        D3D11_RASTERIZER_DESC raster{}; raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.FrontCounterClockwise = TRUE; raster.DepthClipEnable = TRUE;
        DX::ThrowIfFailed(globals::d3d::device->CreateRasterizerState(&raster, runtime.rasterizer.put()));
        Util::SetResourceName(runtime.rasterizer.get(), "GPUParticles::MeshNoCull");
        D3D11_SAMPLER_DESC sampler = Util::MakeLinearClampSamplerDesc(); sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&sampler, runtime.sampler.put()));
        Util::SetResourceName(runtime.sampler.get(), "GPUParticles::MeshLinearWrap");
        if (runtime.constructionBytes) {
            D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0}; DX::ThrowIfFailed(globals::d3d::device->CreateQuery(&query, runtime.constructionComplete.put()));
            Util::SetResourceName(runtime.constructionComplete.get(), "GPUParticles::MeshConstructionCompletion"); globals::d3d::context->End(runtime.constructionComplete.get());
        }
        // Opaque never constructs or compiles a private forward/transparent pipeline.
        bool transparentMesh = false;
        for (uint32_t index = 0; index < emitters.size(); ++index) {
            if (index < runtime.admitted.size() && runtime.admitted[index] && emitters[index].blendMode != BlendMode::Opaque) {
                transparentMesh = true;
                break;
            }
        }
        if (transparentMesh) {
        // Complete all transparent permutations before allowing their births/group consumption.
        std::array<uint32_t, 2> geometryKinds{};
        std::set<uint32_t> neededKinds{0};
        for (const auto& e : emitters) if (IsUnifiedSortedEmitter(e)) {
            auto& kind = geometryKinds[EmitterOccluded(e)];
            if (e.renderMode == RenderMode::CrossBillboard) kind |= 1;
            if (e.renderMode == RenderMode::Ribbon) kind |= 2;
        }
        for (auto index : ranges) if (IsUnifiedSortedEmitter(emitters[index.emitterIndex]))
            neededKinds.insert(geometryKinds[EmitterOccluded(emitters[index.emitterIndex])]);
        if (dynamicEmitterCount > 0)
            neededKinds.insert(1u); // Ensure Cross+Mesh VS permutation is precompiled for dynamic Cross+Mesh groups.
        const auto possibleKinds = neededKinds;
        for (uint32_t kind : possibleKinds) for (uint32_t subset = 0; subset < 4; ++subset) if ((subset & kind) == subset) neededKinds.insert(subset);
        for (uint32_t kind : neededKinds) {
            std::vector<std::pair<const char*,const char*>> defines{{"GPUPARTICLES_SORTED_LIST","1"}};
            if (kind & 1) defines.push_back({"GPUPARTICLES_CROSS_BILLBOARD","1"});
            if (kind & 2) defines.push_back({"GPUPARTICLES_RIBBON_RENDER","1"});
            winrt::com_ptr<ID3D11VertexShader> vertex;
            vertex.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshRenderVS.hlsl",defines,"vs_5_0")));
            if (!vertex) throw std::runtime_error("Mesh vertex variant preparation failed");
            runtime.vertexShaders.emplace(kind,std::move(vertex));
        }
        for (bool ribbon : {false,true}) {
            if (ribbon && std::none_of(neededKinds.begin(),neededKinds.end(),[](uint32_t kind){return (kind&2)!=0;})) continue;
            uint32_t key = 0; std::vector<std::pair<const char*,const char*>> defines{{"GPUPARTICLES_SCENE_VOLUMETRIC_FOG","1"}};
            if (globals::features::exponentialHeightFog.loaded) defines.push_back({"EXP_HEIGHT_FOG",nullptr});
            if (settings.TransparentMotionVectors) defines.push_back({"GPUPARTICLES_TRANSPARENT_MOTION","1"});
            const auto feature = [&](bool enabled,const char* name,uint32_t bit) {if(enabled){key|=bit;defines.push_back({name,nullptr});}};
            feature(ribbon,"GPUPARTICLES_RIBBON_RENDER",1);
            feature(globals::features::ibl.loaded,"IBL",4); feature(globals::features::screenSpaceGI.loaded,"SSGI",8);
            feature(globals::features::volumetricShadows.loaded,"VOLUMETRIC_SHADOWS",16);
            feature(globals::features::skylighting.loaded && globals::features::skylighting.texProbeArray,"SKYLIGHTING",32);
            feature(globals::features::inverseSquareLighting.loaded,"INVERSE_SQUARE_LIGHTING",64);
            feature(globals::features::dynamicCubemaps.loaded,"DYNAMIC_CUBEMAPS",128);
            winrt::com_ptr<ID3D11PixelShader> pixel;
            pixel.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshRenderPS.hlsl",defines,"ps_5_0")));
            if(!pixel) throw std::runtime_error("Mesh pixel variant preparation failed");
            runtime.pixelShaders.emplace(key,std::move(pixel));
        }
        }
        if (motionPlan->historyCount > 0) {
            runtime.motion = Motion::Runtime::Create(*motionPlan,
                {globals::d3d::device, globals::d3d::context, particleBuffer->resource.get(),
                    deadListBuffer->resource.get(), deadCountBuffer->resource.get(),
                    runtime.states->WritableResources()[0], meshMainGeneration, runtime.generation},
                motionPlan->allocatedBytes, error);
            if (!runtime.motion) {
                runtime.residentBytes -= motionBytes;
                logger::warn("[GPU Particles] Opaque Mesh history unavailable: {}; transparent Mesh retained", error);
            }
        }
        runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::MeshState, plan.dynamicStateBase, dynMeshSuperblocks, sizeof(GPUParticlesMesh::State));
        if (dynMeshSuperblocks > 0 || plan.stateCount > 0) {
            const std::vector<std::pair<const char*, const char*>> meshDefines{ { "GPUPARTICLES_MESH", "1" } };
            if (!emitBatchedMeshCS) {
                emitBatchedMeshCS.attach(static_cast<ID3D11ComputeShader*>(
                    Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitBatchedCS.hlsl", meshDefines, "cs_5_0")));
                if (emitBatchedMeshCS)
                    Util::SetResourceName(emitBatchedMeshCS.get(), "GPUParticles::EmitBatchedMeshCS");
            }
            if (!simulateBatchedMeshCS) {
                simulateBatchedMeshCS.attach(static_cast<ID3D11ComputeShader*>(
                    Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateBatchedCS.hlsl", meshDefines, "cs_5_0")));
                if (simulateBatchedMeshCS)
                    Util::SetResourceName(simulateBatchedMeshCS.get(), "GPUParticles::SimulateBatchedMeshCS");
            }
        }
        runtime.mainGeneration = meshMainGeneration; runtime.committed = true; runtime.failed = false;
        logger::info("[GPU Particles] Mesh resource {} matched main {}: emitters={} vertices={} triangles={} resident={} peak={}", runtime.generation, meshMainGeneration, ranges.size(), vertices.size(), triangles.size(), runtime.residentBytes + runtime.geometry.ResidentBytes(), report.peakBytes);
    } catch (const std::exception& error) {
        runtime.failed = true; runtime.committed = false;
        runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::MeshState, 0u, 0u, sizeof(GPUParticlesMesh::State));
        if (runtime.states) runtime.states->Invalidate(error.what());
        logger::warn("[GPU Particles] Mesh resource {} unavailable: {}; legacy paths retained", runtime.generation, error.what());
    } catch (...) {
        runtime.failed = true; runtime.committed = false;
        runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::MeshState, 0u, 0u, sizeof(GPUParticlesMesh::State));
    }
}

void GPUParticles::PrepareMeshFrame()
{
    if (!meshRuntime || !meshRuntime->committed || !meshRuntime->states) return;
    auto& runtime = *meshRuntime;
    try {
        const auto& plan = runtime.states->Plan();
        const uint32_t totalRows = std::max(plan.emitterCount, plan.totalEmitterRows);
        const bool freeze = globals::game::ui && globals::game::ui->GameIsPaused() && runtime.frameMetadata.size() == totalRows;
        std::vector<GPUParticlesMesh::EmitterGpu> metadata = freeze ? runtime.frameMetadata : std::vector<GPUParticlesMesh::EmitterGpu>(totalRows);
        for (const auto& allocation : plan.allocations) {
            if (freeze) { metadata[allocation.main.emitterIndex].publication.z = updateTiming.frameIndex; continue; }
            auto& definition = emitters[allocation.main.emitterIndex];
            GPUParticlesMesh::Quaternion orientation;
            bool validNode = false;
            if (definition.attachNode) {
                const auto& rotate = definition.attachNode->world.rotate;
                const auto x = rotate * RE::NiPoint3(1,0,0), z = rotate * RE::NiPoint3(0,0,1);
                validNode = GPUParticlesCross::NodeOrientation({x.x,x.y,x.z}, {z.x,z.y,z.z}, orientation);
            }
            if (!validNode && definition.mesh.orientationSource == GPUParticlesCross::Source::Emitter && !definition.meshNodeWarning) {
                definition.meshNodeWarning = true;
                logger::warn("[GPU Particles] Mesh '{}': missing/invalid full node rotation; using configured World frame for this generation",definition.fileName);
            }
            metadata[allocation.main.emitterIndex] = GPUParticlesMesh::BuildEmitterGpu(definition.mesh, orientation,
                allocation.auxiliaryBase, allocation.main.quota, allocation.main.slotBase, allocation.main.emitterIndex,
                runtime.generation, updateTiming.frameIndex, static_cast<uint32_t>(meshMainGeneration),
                static_cast<uint32_t>(meshMainGeneration));
        }
        if (totalRows > emitters.size() && runtime.drawRows.size() == totalRows && runtime.descriptors.size() == totalRows) {
            std::fill(runtime.drawRows.begin() + emitters.size(), runtime.drawRows.end(), GPUParticlesMesh::UInt4{});
            std::fill(runtime.descriptors.begin() + emitters.size(), runtime.descriptors.end(), GPUParticlesMesh::Geometry::Descriptor{});
            const auto& kernelInstances = runtimeKernel.Instances();
            for (uint32_t slot = 0; slot < static_cast<uint32_t>(kernelInstances.size()); ++slot) {
                const uint32_t globalId = DynamicInstanceBase() + slot;
                if (globalId >= totalRows)
                    break;
                const auto& rec = kernelInstances[slot];
                if (rec.state != GPUParticlesKernel::InstanceState::Active &&
                    rec.state != GPUParticlesKernel::InstanceState::Draining &&
                    rec.state != GPUParticlesKernel::InstanceState::PendingAsset)
                    continue;
                for (uint32_t presetIdx = 0; presetIdx < static_cast<uint32_t>(emitters.size()); ++presetIdx) {
                    const auto& def = emitters[presetIdx];
                    if (def.name != rec.presetName)
                        continue;
                    if (def.renderMode == RenderMode::Mesh && rec.sidecarKind == GPUParticlesKernel::SidecarKind::MeshState &&
                        rec.sidecarSlab.valid && presetIdx < runtime.admitted.size() && runtime.admitted[presetIdx]) {
                        const auto& staticRow = runtime.drawRows[presetIdx];
                        runtime.drawRows[globalId] = staticRow;
                        runtime.descriptors[globalId] = { 4u, staticRow.y, 1u, 1u };
                        if (freeze) {
                            metadata[globalId].publication.z = updateTiming.frameIndex;
                        } else {
                            metadata[globalId] = GPUParticlesMesh::BuildEmitterGpu(def.mesh, GPUParticlesMesh::Quaternion{},
                                rec.sidecarSlab.slotBase, rec.EffectiveQuota(), rec.slab.slotBase, globalId,
                                runtime.generation, updateTiming.frameIndex, static_cast<uint32_t>(meshMainGeneration),
                                static_cast<uint32_t>(rec.token >> 32));
                        }
                    } else if (def.renderMode == RenderMode::CrossBillboard) {
                        runtime.descriptors[globalId] = { 2u, 0u, std::max(1u, def.cross.planeCount), 1u };
                    } else if (def.renderMode == RenderMode::Ribbon) {
                        runtime.descriptors[globalId] = { 3u, 0u, 1u, 1u };
                    } else if (def.renderMode == RenderMode::Billboard) {
                        runtime.descriptors[globalId] = { 0u, 0u, 1u, 1u };
                    }
                    break;
                }
            }
            if (runtime.draws && runtime.draws->resource && globals::d3d::context) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(globals::d3d::context->Map(runtime.draws->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    std::memcpy(mapped.pData, runtime.drawRows.data(), runtime.drawRows.size() * sizeof(GPUParticlesMesh::UInt4));
                    globals::d3d::context->Unmap(runtime.draws->resource.get(), 0);
                }
            }
            if (runtime.descriptorBuffer && runtime.descriptorBuffer->resource && globals::d3d::context) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(globals::d3d::context->Map(runtime.descriptorBuffer->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    std::memcpy(mapped.pData, runtime.descriptors.data(), runtime.descriptors.size() * sizeof(GPUParticlesMesh::Geometry::Descriptor));
                    globals::d3d::context->Unmap(runtime.descriptorBuffer->resource.get(), 0);
                }
            }
        }
        if (!runtime.states->PrepareFrame(metadata, meshMainGeneration, updateTiming.frameIndex)) {
            logger::warn("[GPU Particles] Mesh frame upload unavailable: {}", runtime.states->LastError());
            return;
        }
        runtime.frameMetadata = std::move(metadata);
        runtime.frame = globals::state->frameCount;
        if (runtime.motion) {
            // Only size/colour/slot fields are used by history/native geometry. Reuse
            // the existing render table; the late transparent window uploads its own light verdicts.
            UploadEmitterRenderData(ParticleLighting::Frame(runtime.frame));
            const GPUParticlesMesh::Motion::Identity identity{meshMainGeneration, runtime.generation, runtime.frame, updateTiming.frameIndex};
            if (!runtime.motion->PrepareFrame(identity, {particleBuffer->srv.get(), runtime.states->StateSRV(),
                runtime.states->MetaSRV(), emitterRenderDataBuffer ? emitterRenderDataBuffer->srv.get() : nullptr}) &&
                !runtime.opaqueFailureLogged) {
                runtime.opaqueFailureLogged = true;
                logger::warn("[GPU Particles] Opaque Mesh history frame unavailable: {}; transparent Mesh retained", runtime.motion->LastError());
            }
        }
    } catch (...) { runtime.states->Invalidate("Mesh frame metadata exception"); }
}

bool GPUParticles::MeshReady(uint32_t index) const
{
    return meshRuntime && meshRuntime->committed && meshRuntime->states && index < meshRuntime->admitted.size() &&
        meshRuntime->admitted[index] && meshRuntime->mainGeneration == meshMainGeneration &&
        meshRuntime->frame == globals::state->frameCount && meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex);
}

bool GPUParticles::PrepareMeshSortPackets()
{
    if(!meshRuntime || !meshRuntime->committed || !globals::state)return false;
    auto& runtime=*meshRuntime;
    const uint32_t frame=globals::state->frameCount;
    const bool reuse=runtime.sortPacketsAttempt==frame;
    if(reuse && (!runtime.sortPacketsReady || runtime.sortPacketsFrame!=frame))return false;
    runtime.sortPacketsAttempt=frame;runtime.sortPacketsReady=false;
    try {
        for(const auto& group:renderGroups)if(group.hasMesh){
            const bool batchedSort = (sortBuildBatchedCS && sortBatchedCB && !group.batchedSpans.empty());
            uint64_t base=0;
            for(auto index:group.emitters){
                if(index>=emitters.size() || index>=runtime.sortPackets.size())return false;
                const auto& e=emitters[index];const bool ribbon=e.renderMode==RenderMode::Ribbon;
                if(ribbon && e.ribbonDense>=ribbonRuntime.flows.size())return false;
                const uint32_t entries=EmitterSortEntryCount(e);
                const uint64_t entryBase = batchedSort ? e.groupEntryBase : base;
                if(entryBase>group.totalEntries || entries>group.totalEntries-entryBase)return false;
                if(!batchedSort || ribbon){
                    auto& packet=runtime.sortPackets[index];if(!packet.emitter || (ribbon&&!packet.output))return false;
                    if(reuse){if(packet.base!=entryBase || packet.entries!=entries)return false;}
                    else {
                        if(runtime.beforeSortUpload)runtime.beforeSortUpload(index);
                        auto data=BuildEmitterData(e,e.previousWorldPosition,index,e.slotBase,0);
                        data.groupParams=uint4(static_cast<uint32_t>(entryBase),entries,e.renderMode==RenderMode::CrossBillboard?std::max(1u,e.cross.planeCount):0u,kMaxSortPrimitives);
                        if(ribbon)data.maxParticles=entries;
                        packet.emitter->Update(data);
                        if(ribbon){const auto& flow=ribbonRuntime.flows[e.ribbonDense].data;packet.output->Update(RibbonSortOutput{static_cast<uint32_t>(entryBase),flow.render.y,entries,e.ribbonDense});}
                        packet.base=static_cast<uint32_t>(entryBase);packet.entries=entries;
                    }
                }
                base+=entries;
            }
            if(!batchedSort && base!=group.totalEntries)return false;
        }
        runtime.sortPacketsFrame=frame;runtime.sortPacketsReady=true;return true;
    }catch(...){return false;}
}

ID3D11Buffer* GPUParticles::MeshSortEmitterCB(uint32_t emitterIndex) const
{
    if(!meshRuntime || !globals::state || !meshRuntime->sortPacketsReady || meshRuntime->sortPacketsFrame!=globals::state->frameCount || emitterIndex>=meshRuntime->sortPackets.size())return nullptr;
    const auto& packet=meshRuntime->sortPackets[emitterIndex];return packet.emitter?packet.emitter->CB():nullptr;
}

ID3D11Buffer* GPUParticles::MeshSortRibbonOutputCB(uint32_t emitterIndex) const
{
    if(!MeshSortEmitterCB(emitterIndex))return nullptr;
    const auto& packet=meshRuntime->sortPackets[emitterIndex];return packet.output?packet.output->CB():nullptr;
}

bool GPUParticles::PrepareMeshGroups()
{
    if(!meshRuntime || !meshRuntime->committed || !globals::state)return false;
    auto& runtime=*meshRuntime;
    if(runtime.groupsAttempt==globals::state->frameCount && !runtime.sortPacketsReady)return false;
    runtime.groupsAttempt=globals::state->frameCount;
    runtime.groupAdmission=true;
    try {
        if(!PrepareMeshSortPackets())throw std::runtime_error("Mesh final sort packet publication failed");
        uint32_t required=0;for(const auto& group:renderGroups)required=std::max(required,group.totalEntries);
        if(required>sortCapacity){
            CreateSortResources(); // Last fallible preparation; the replacement is transactional itself.
            if(runtime.sortOverlapBytes && runtime.sortRetirement){runtime.resourceContext->End(runtime.sortRetirement.get());runtime.sortRetirementSubmitted=true;}
        }
        return true;
    }catch(...){
        runtime.sortPacketsReady=false;runtime.groupAdmission=false;
        BuildRenderGroups();
        return false;
    }
}

bool GPUParticles::NeedsLegacyPointShadows() const
{
    return loaded && settings.Enabled && LegacyWantsPointLighting();
}

bool GPUParticles::NeedsMeshPointShadows() const
{
    if(!loaded || !settings.Enabled || !meshRuntime || !meshRuntime->committed || !globals::d3d::device ||
        meshRuntime->resourceDevice.get()!=globals::d3d::device || meshRuntime->mainGeneration!=meshMainGeneration)return false;
    for(uint32_t index=0;index<emitters.size();++index){
        if(index>=meshRuntime->admitted.size() || !meshRuntime->admitted[index] || index>=meshRuntime->pointEmitterPBR.size() || !meshRuntime->pointEmitterPBR[index])continue;
        const auto& e=emitters[index];if(e.renderMode!=RenderMode::Mesh || !e.quota)continue;
        if(e.blendMode!=BlendMode::Additive && e.blendMode!=BlendMode::Opaque && (!settings.DepthSort || !sortBuildCS || !sortHistogramCS || !sortScanCS || !sortScatterCS || !renderVSSorted || !renderPS || !premultipliedBlendState))continue;
        return true;
    }
    for (const auto& p : dynamicRenderParticipants) {
        if (p.renderMode != static_cast<uint32_t>(RenderMode::Mesh) || !p.quota || p.presetEmitterIndex >= emitters.size() ||
            p.presetEmitterIndex >= meshRuntime->admitted.size() || !meshRuntime->admitted[p.presetEmitterIndex] ||
            p.presetEmitterIndex >= meshRuntime->pointEmitterPBR.size() || !meshRuntime->pointEmitterPBR[p.presetEmitterIndex])
            continue;
        const auto& e = emitters[p.presetEmitterIndex];
        if (e.blendMode != BlendMode::Additive && e.blendMode != BlendMode::Opaque &&
            (!settings.DepthSort || !sortBuildCS || !sortHistogramCS || !sortScanCS || !sortScatterCS || !renderVSSorted || !renderPS || !premultipliedBlendState))
            continue;
        return true;
    }
    return false;
}

bool GPUParticles::AdmitMeshPointShadowSnapshot(uint64_t residentBytes, uint64_t candidateBytes) noexcept
{
    try {
        if(!NeedsMeshPointShadows())return false;
        const uint64_t core=meshRuntime->ActualGpuBytes()+MeshSharedSurfaceBytes(),retired=meshRuntime->RetainedBytes(),budget=meshRuntime->limits.gpuPeakBytes;
        const bool accepted=core<=budget && retired<=budget-core && residentBytes<=budget-core-retired && candidateBytes<=budget-core-retired-residentBytes;
        if(!accepted && !meshRuntime->pointShadowBudgetWarning){meshRuntime->pointShadowBudgetWarning=true;logger::warn("[GPU Particles] Mesh shadow snapshot rejected: core={} retired={} snapshot={} candidate={} limit={}",core,retired,residentBytes,candidateBytes,budget);}
        return accepted;
    }catch(...){return false;}
}

void GPUParticles::InvalidateMeshPointShadowPublication(bool failed) noexcept
{
    if(!meshRuntime)return;
    meshRuntime->point={};
    if(failed && globals::state)meshRuntime->pointShadowFailureFrame=globals::state->frameCount;
}

bool GPUParticles::LegacyWantsPointLighting() const
{
    if (std::any_of(emitters.begin(),emitters.end(),[](const auto& e){return e.renderMode!=RenderMode::Mesh && e.litAmount>0;}))
        return true;
    return std::any_of(dynamicRenderParticipants.begin(), dynamicRenderParticipants.end(), [](const auto& p) {
        const uint32_t entries = p.renderMode == static_cast<uint32_t>(RenderMode::Ribbon) ? p.ribbonEntries : p.quota;
        return p.renderMode != static_cast<uint32_t>(RenderMode::Mesh) && entries > 0 && p.litAmount > 0.0f;
    });
}

uint32_t GPUParticles::LegacyPointSlotCount() const
{
    uint32_t count = 0;
    for (const auto& e : emitters) {
        if (e.renderMode == RenderMode::Mesh || !e.quota || e.litAmount <= 0.0f) continue;
        if (e.slotBase >= bufferCapacity || e.quota > bufferCapacity - e.slotBase) return UINT32_MAX;
        count = std::max(count, e.slotBase + e.quota);
    }
    for (const auto& p : dynamicRenderParticipants) {
        if (p.renderMode == static_cast<uint32_t>(RenderMode::Mesh) || !p.quota || p.litAmount <= 0.0f) continue;
        if (p.slotBase >= bufferCapacity || p.quota > bufferCapacity - p.slotBase) return UINT32_MAX;
        count = std::max(count, p.slotBase + p.quota);
    }
    return count;
}

bool GPUParticles::MeshWantsPointLighting() const
{
    if(!globals::state || !meshRuntime || !meshRuntime->committed || meshRuntime->pointShadowFailureFrame==globals::state->frameCount)return false;
    for(uint32_t index=0;index<emitters.size();++index) {
        if(index>=meshRuntime->pointEmitterPBR.size() || !meshRuntime->pointEmitterPBR[index] || !MeshReady(index))continue;
        const auto& e=emitters[index];
        if(e.blendMode!=BlendMode::Additive && e.blendMode!=BlendMode::Opaque && (!settings.DepthSort || !sortBuildCS || !sortHistogramCS || !sortScanCS || !sortScatterCS || !renderVSSorted || !renderPS || !premultipliedBlendState))continue;
        return true;
    }
    for (const auto& p : dynamicRenderParticipants) {
        if (p.renderMode != static_cast<uint32_t>(RenderMode::Mesh) || !p.quota || p.presetEmitterIndex >= emitters.size() ||
            p.presetEmitterIndex >= meshRuntime->pointEmitterPBR.size() || !meshRuntime->pointEmitterPBR[p.presetEmitterIndex] ||
            !MeshReady(p.presetEmitterIndex))
            continue;
        const auto& e = emitters[p.presetEmitterIndex];
        if (e.blendMode != BlendMode::Additive && e.blendMode != BlendMode::Opaque &&
            (!settings.DepthSort || !sortBuildCS || !sortHistogramCS || !sortScanCS || !sortScatterCS || !renderVSSorted || !renderPS || !premultipliedBlendState))
            continue;
        return true;
    }
    return false;
}

void GPUParticles::RevokeMeshPointInputs()
{
    if(meshRuntime)meshRuntime->point={};
}

bool GPUParticles::AdmitMeshPointAllocation(uint64_t bytes, uint64_t cpuBytes)
{
    if(!meshRuntime)return bytes==0 && cpuBytes==0;
    meshRuntime->pointLedger=pointLighting.meshLedger;
    if(!bytes && !cpuBytes)return true; // Baseline-required allocations remain baseline-owned.
    const uint64_t current=meshRuntime->ActualGpuBytes()+ParticleShadowRuntime::MeshSnapshotBytes() + MeshSharedSurfaceBytes(),retired=meshRuntime->RetainedBytes();
    const uint64_t budget=meshRuntime->limits.gpuPeakBytes;
    const uint64_t residentCPU=meshRuntime->loader.Usage().cpuBytes+meshRuntime->RetainedCPUBytes()+meshRuntime->AtlasCPUBytes()+4096ull*emitters.size()+meshRuntime->frameMetadata.capacity()*sizeof(GPUParticlesMesh::EmitterGpu)+(meshRuntime->pointLedger?meshRuntime->pointLedger->CPUBytes():0);
    const bool admitted=current<=budget && retired<=budget-current && bytes<=budget-current-retired &&
        residentCPU<=meshRuntime->limits.cpuPeakBytes && cpuBytes<=meshRuntime->limits.cpuPeakBytes-residentCPU;
    if(!admitted && !meshRuntime->pointBudgetWarning) {
        meshRuntime->pointBudgetWarning=true;
        logger::warn("[GPU Particles] Mesh point inputs rejected by aggregate peak: resident={} retired={} candidate={} limit={}; local-light term neutral",current,retired,bytes,budget);
    }
    return admitted;
}

void GPUParticles::PublishMeshPointInputs(ID3D11Buffer* constants, std::span<ID3D11ShaderResourceView* const, 9> views, ID3D11SamplerState* sampler, uint32_t frame)
{
    if (!meshRuntime || !meshRuntime->committed || meshRuntime->pointShadowFailureFrame==frame) return;
    auto& point = meshRuntime->point;
    point = {}; point.constants = constants; point.sampler = sampler; point.frame = frame;
    for (size_t index = 0; index < point.resources.size(); ++index) point.resources[index] = views[index];
    point.uploaded = constants && sampler;
}

bool GPUParticles::BindMeshLegacyGeometry(const RenderGroup& group, uint32_t& instances)
{
    if (!meshRuntime || !meshRuntime->legacyCross || !meshRuntime->legacyRibbon || !group.planeBudget ||
        uint64_t(group.totalEntries) * group.planeBudget > UINT32_MAX) return false;
    auto* context = globals::d3d::context;
    if (group.hasCross) {
        if (!CrossReady() || !crossEmitterBuffer || !crossStateBuffer) return false;
        meshRuntime->legacyCross->Update(GPUParticlesCross::UInt4{group.planeBudget,group.totalEntries,crossResourceGeneration,0});
        auto* constants = meshRuntime->legacyCross->CB(); context->VSSetConstantBuffers(2,1,&constants);
        ID3D11ShaderResourceView* views[]{crossEmitterBuffer->srv.get(),crossStateBuffer->srv.get()}; context->VSSetShaderResources(4,2,views);
    }
    if (group.hasRibbon) {
        RibbonFrameState frame;
        if (!ribbonConsumer.ready || !QueryRibbonFrameState(globals::state->frameCount,frame) ||
            frame.resourceGeneration != ribbonConsumer.generation || frame.mainGeneration != ribbonConsumer.mainGeneration) return false;
        meshRuntime->legacyRibbon->Update(RibbonDrawData{group.totalEntries,group.planeBudget,uint32_t(frame.resourceGeneration),uint32_t(frame.resourceGeneration>>32),frame.frame,uint32_t(frame.mainGeneration),uint32_t(frame.mainGeneration>>32),1u|(ribbonConsumer.pointReady?2u:0u)});
        auto* constants = meshRuntime->legacyRibbon->CB(); context->VSSetConstantBuffers(3,1,&constants);
        ID3D11ShaderResourceView* views[]{ribbonRuntime.endpoints->srv.get(),ribbonRuntime.segments->srv.get(),ribbonRuntime.emitters->srv.get(),ribbonConsumer.pointReady?ribbonConsumer.points->srv.get():nullptr}; context->VSSetShaderResources(6,4,views);
        auto* sampler = ribbonConsumer.sampler.get(); context->PSSetSamplers(2,1,&sampler);
    }
    instances = group.totalEntries * group.planeBudget;
    return true;
}

bool GPUParticles::DrawMeshGroup(const RenderGroup& group, bool sorted, ParticleLighting::Frame& lightingFrame)
{
    if (!meshRuntime || !meshRuntime->committed || (group.emitters.empty() && !group.hasDynamic)) return false;
    auto& runtime = *meshRuntime;
    for (auto index : group.emitters) {
        // Opaque Mesh is exclusively owned by the native surface window.
        if (sorted ? !IsUnifiedSortedEmitter(emitters[index]) : (emitters[index].blendMode != BlendMode::Additive)) return false;
        if (emitters[index].renderMode == RenderMode::Mesh && !MeshReady(index)) return false;
    }
    using namespace GPUParticlesMesh;
    try {
        if (!group.totalEntries || group.totalEntries > runtime.bridgeEntries || !group.meshTriangles ||
            group.meshTriangles > runtime.bridgeTriangles || group.meshTriangles > runtime.limits.trianglesPerGroup) return false;
        if (sorted && (!settings.DepthSort || !SortResourcesUsable(group.totalEntries))) return false;
        auto* context = globals::d3d::context;
        ID3D11ShaderResourceView* entries = sorted ? sortSortedSlotBuffer->srv.get() : runtime.additiveLists.at(group.emitters.front())->srv.get();
        if (runtime.bridgeEpoch == UINT32_MAX) throw std::overflow_error("Mesh bridge epoch exhausted");
        Geometry::Constants constants{};
        constants.entryCount = group.totalEntries; constants.particleCount = bufferCapacity;
        constants.descriptorCount = static_cast<uint32_t>(runtime.descriptors.size());
        if (group.hasRibbon && ribbonRuntime.segments && ribbonRuntime.segments->srv) {
            D3D11_SHADER_RESOURCE_VIEW_DESC view{}; ribbonRuntime.segments->srv->GetDesc(&view); constants.ribbonCount = view.Buffer.NumElements;
        }
        constants.outputCapacity = static_cast<uint32_t>(group.meshTriangles);
        constants.triangleLimit = static_cast<uint32_t>(runtime.limits.trianglesPerGroup);
        constants.epoch = constants.expectedEpoch = ++runtime.bridgeEpoch; constants.ready = 1;
        const auto bridge = runtime.geometry.Execute(entries, particleBuffer->srv.get(), runtime.descriptorBuffer->srv.get(), constants, globals::state->frameCount);
        if (!bridge.submitted) return false;
        const uint32_t geometryKey = (group.hasCross ? 1u : 0u) | (group.hasRibbon ? 2u : 0u);
        const auto vertex = runtime.vertexShaders.find(geometryKey);
        const uint32_t pixelKey = (group.hasRibbon ? 1u : 0u) |
            (globals::features::ibl.loaded ? 4u : 0u) | (globals::features::screenSpaceGI.loaded ? 8u : 0u) |
            (globals::features::volumetricShadows.loaded ? 16u : 0u) |
            (globals::features::skylighting.loaded && globals::features::skylighting.texProbeArray ? 32u : 0u) |
            (globals::features::inverseSquareLighting.loaded ? 64u : 0u) | (globals::features::dynamicCubemaps.loaded ? 128u : 0u);
        const auto pixel = runtime.pixelShaders.find(pixelKey);
        ID3D11PixelShader* pixelShader = pixel == runtime.pixelShaders.end() ? nullptr : pixel->second.get();
        if (vertex == runtime.vertexShaders.end() || !pixelShader) {
            runtime.committed = false; particlePoolRebuildPending = true;
            return false;
        }
        MainDrawBindings restore(context);
        const auto inputs = CaptureMeshPixelInputs(context, lightingFrame, runtime.point);
        MeshPixelBindings lightingBindings(context, inputs, linearClampSampler.get());
        runtime.lighting->Update(inputs.publication);
        ID3D11Buffer* lighting = runtime.lighting->CB(); context->PSSetConstantBuffers(8, 1, &lighting);
        DrawPublication publication;
        const auto mesh = runtime.generation, main = meshMainGeneration;
        publication.publication = {static_cast<uint32_t>(mesh),static_cast<uint32_t>(mesh>>32),updateTiming.frameIndex,static_cast<uint32_t>(main)};
        publication.main = {static_cast<uint32_t>(main),static_cast<uint32_t>(main>>32),updateTiming.frameIndex,1};
        publication.expected = {static_cast<uint32_t>(mesh),static_cast<uint32_t>(mesh>>32),static_cast<uint32_t>(main),static_cast<uint32_t>(main>>32)};
        publication.control = {updateTiming.frameIndex,static_cast<uint32_t>(main),constants.outputCapacity,0};
        runtime.publication->Update(publication);
        ID3D11Buffer* draw = runtime.publication->CB(); context->VSSetConstantBuffers(4,1,&draw); context->PSSetConstantBuffers(4,1,&draw);
        ID3D11Buffer* frame = perFrameCB->CB(); context->VSSetConstantBuffers(1,1,&frame); context->PSSetConstantBuffers(1,1,&frame);
        ID3D11ShaderResourceView* common[]{particleBuffer->srv.get(), entries, emitterRenderDataBuffer->srv.get()}; context->VSSetShaderResources(0,3,common);
        ID3D11ShaderResourceView* views[]{bridge.triangleReferences,runtime.vertices->srv.get(),runtime.triangles->srv.get(),runtime.states->MetaSRV(),runtime.states->StateSRV(),runtime.draws->srv.get()};
        context->VSSetShaderResources(10,6,views);
        ID3D11ShaderResourceView* materials[8]{runtime.surfaces->srv.get()};
        for(size_t index=0;index<7;++index) materials[index+1]=runtime.atlas.arrays[index].view.Get();
        context->PSSetShaderResources(39,8,materials);
        ID3D11SamplerState* sampler = runtime.sampler.get(); context->PSSetSamplers(4,1,&sampler);
        uint32_t ignored = 0;
        if ((group.hasCross || group.hasRibbon) && !BindMeshLegacyGeometry(group, ignored)) return false;
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); context->IASetInputLayout(nullptr);
        context->RSSetState(runtime.rasterizer.get());
        context->VSSetShader(vertex->second.get(),nullptr,0); context->PSSetShader(pixelShader,nullptr,0);
        context->DrawInstancedIndirect(bridge.indirectArguments,0);
        return true;
    } catch (const std::exception& error) {
        runtime.geometry.Invalidate();
        logger::warn("[GPU Particles] Mesh draw unavailable: {}; no Mesh fallback", error.what());
    } catch (...) { runtime.geometry.Invalidate(); }
    return false;
}


