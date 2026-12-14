#pragma once
// Included once in GPUParticles.cpp, after the shared Mesh/point runtime definitions.
#include "GPUParticlesMeshSurfaceBindings.h"
#include "../Utils/SceneDepthPublication.h"

namespace GPUParticlesMesh::NativeSurface
{
    inline bool IsWorldDepthCameraCandidate(ID3D11DeviceContext* context, const globals::FrameBuffer& fb) noexcept
    {
        if (!std::isfinite(fb.CameraProj._11) || !std::isfinite(fb.CameraProj._22) || !std::isfinite(fb.CameraProj._44) ||
            fb.CameraProj._11 <= 0.0f || fb.CameraProj._22 <= 0.0f || std::abs(fb.CameraProj._44) > 1e-4f)
            return false;
        if (!std::isfinite(fb.CameraPosAdjust.x) || !std::isfinite(fb.CameraPosAdjust.y) || !std::isfinite(fb.CameraPosAdjust.z))
            return false;
        const auto* inverseMatrix = reinterpret_cast<const float*>(&fb.CameraViewProjInverse);
        bool nonzeroInverse = false;
        for (size_t i = 0; i < 16; ++i) {
            if (!std::isfinite(inverseMatrix[i])) return false;
            nonzeroInverse |= (inverseMatrix[i] != 0.0f);
        }
        if (!nonzeroInverse) return false;
        if (context) {
            UINT vpCount = 1;
            D3D11_VIEWPORT vp{};
            context->RSGetViewports(&vpCount, &vp);
            if (vpCount == 1 && (vp.MinDepth > 0.01f || vp.MaxDepth < 0.99f))
                return false;
        }
        const auto* worldCam = RE::Main::WorldRootCamera();
        if (!worldCam) return false;
        const float dx = fb.CameraPosAdjust.x - worldCam->world.translate.x;
        const float dy = fb.CameraPosAdjust.y - worldCam->world.translate.y;
        const float dz = fb.CameraPosAdjust.z - worldCam->world.translate.z;
        return std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz) && (dx * dx + dy * dy + dz * dz) <= 1e-2f;
    }

    inline bool TryDescribeCameraBuffer(ID3D11Buffer* buffer, uint32_t minimumBytes, D3D11_BUFFER_DESC& desc) noexcept
    {
        if (!buffer || !globals::d3d::device) return false;
        buffer->GetDesc(&desc);
        winrt::com_ptr<ID3D11Device> owner;
        buffer->GetDevice(owner.put());
        if (owner.get() != globals::d3d::device || !(desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) ||
            desc.ByteWidth < minimumBytes || (desc.ByteWidth % 16) != 0 ||
            desc.ByteWidth > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16)
            return false;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.CPUAccessFlags = 0;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.MiscFlags = 0;
        desc.StructureByteStride = 0;
        return true;
    }

    inline bool TryLatchWorldDepthCamera(GPUParticlesMeshMainRuntime& runtime, ID3D11DeviceContext* context,
        ID3D11Buffer* perFrame, const globals::FrameBuffer& fb, uint64_t sharedSurfaceBytes) noexcept
    {
        D3D11_BUFFER_DESC desc{};
        if (!context || !perFrame || !TryDescribeCameraBuffer(perFrame, sizeof(globals::FrameBuffer), desc))
            return false;
        auto& latch = runtime.worldDepthCamera;
        bool needAlloc = !latch.buffer;
        if (!needAlloc) {
            D3D11_BUFFER_DESC currentDesc{};
            latch.buffer->GetDesc(&currentDesc);
            if (currentDesc.ByteWidth != desc.ByteWidth) {
                latch.buffer = nullptr;
                needAlloc = true;
            }
        }
        if (needAlloc) {
            const uint64_t owned = runtime.ActualGpuBytes() + runtime.RetainedBytes() +
                ParticleShadowRuntime::MeshSnapshotBytes() + sharedSurfaceBytes;
            if (owned > runtime.limits.gpuPeakBytes || desc.ByteWidth > runtime.limits.gpuPeakBytes - owned)
                return false;
            winrt::com_ptr<ID3D11Buffer> copyBuffer;
            if (FAILED(globals::d3d::device->CreateBuffer(&desc, nullptr, copyBuffer.put())) || !copyBuffer)
                return false;
            Util::SetResourceName(copyBuffer.get(), "GPUParticles::MeshWorldDepthCamera");
            latch.buffer = std::move(copyBuffer);
        }
        context->CopyResource(latch.buffer.get(), perFrame);
        static_assert(sizeof(globals::FrameBuffer) == sizeof(latch.receiverCamera));
        std::memcpy(latch.receiverCamera.data(), &fb, sizeof(latch.receiverCamera));
        latch.source = perFrame;
        latch.latched = true;
        return true;
    }

    inline uint64_t FeatureKey()
    {
        return (globals::features::lightLimitFix.loaded ? 1ull : 0) | (globals::features::ibl.loaded ? 2ull : 0) |
            (globals::features::skylighting.loaded ? 4ull : 0) | (globals::features::volumetricShadows.loaded ? 8ull : 0) |
            (globals::features::screenSpaceShadows.loaded ? 16ull : 0) | (globals::features::terrainShadows.loaded ? 32ull : 0) |
            (globals::features::cloudShadows.loaded ? 64ull : 0) | (globals::features::exponentialHeightFog.loaded ? 128ull : 0) |
            (globals::features::inverseSquareLighting.loaded ? 256ull : 0);
    }
    inline std::vector<std::pair<const char*, const char*>> FeatureDefines(uint64_t key)
    {
        std::vector<std::pair<const char*, const char*>> result;
        for (const auto& [bit, name] : std::array<std::pair<uint64_t, const char*>, 9>{{
            {1, "LIGHT_LIMIT_FIX"}, {2, "IBL"}, {4, "SKYLIGHTING"}, {8, "VOLUMETRIC_SHADOWS"},
            {16, "SCREEN_SPACE_SHADOWS"}, {32, "TERRAIN_SHADOWS"}, {64, "CLOUD_SHADOWS"},
            {128, "EXP_HEIGHT_FOG"}, {256, "ISL"}}})
            if (key & bit) result.push_back({name, "1"});
        return result;
    }
    inline D3D11_BUFFER_DESC SnapshotDescription(ID3D11Buffer* buffer, uint32_t minimumBytes)
    {
        if (!buffer) throw std::runtime_error("Native surface constant-buffer source missing");
        D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc);
        winrt::com_ptr<ID3D11Device> owner; buffer->GetDevice(owner.put());
        if (owner.get() != globals::d3d::device || !(desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) ||
            desc.ByteWidth < minimumBytes || desc.ByteWidth % 16 ||
            desc.ByteWidth > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16)
            throw std::runtime_error("Native surface constant-buffer descriptor/device mismatch");
        desc.Usage = D3D11_USAGE_DEFAULT; desc.CPUAccessFlags = 0;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER; desc.MiscFlags = 0; desc.StructureByteStride = 0;
        return desc;
    }
    inline winrt::com_ptr<ID3D11Buffer> SnapshotBuffer(const D3D11_BUFFER_DESC& desc, const char* name)
    {
        winrt::com_ptr<ID3D11Buffer> result;
        DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&desc, nullptr, result.put()));
        Util::SetResourceName(result.get(), "%s", name);
        return result;
    }
    inline uint32_t WorldGeometry(GeometryConstants& data)
    {
        uint32_t terms = 0;
        auto* manager = globals::game::smState;
        if (!manager) return terms;
        const auto& ambient = manager->directionalAmbientTransform;
        bool ambientFinite = true;
        const std::array<float, 3> translation{ambient.translate.x, ambient.translate.y, ambient.translate.z};
        for (size_t row = 0; row < 3; ++row) {
            data.directionalAmbient[row] = {ambient.rotate.entry[row][0], ambient.rotate.entry[row][1],
                ambient.rotate.entry[row][2], translation[row]};
            const auto& value = data.directionalAmbient[row];
            ambientFinite &= std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
        }
        if (ambientFinite) terms |= Ambient;
        else data.directionalAmbient = {};
        const auto scene = manager->shadowSceneNode[0];
        const auto sun = scene ? scene->GetRuntimeData().sunLight : nullptr;
        auto* directional = sun && sun->light ? skyrim_cast<RE::NiDirectionalLight*>(sun->light.get()) : nullptr;
        if (directional) {
            const auto& light = directional->GetLightRuntimeData();
            const auto direction = directional->GetWorldDirection();
            const double length = std::sqrt(double(direction.x) * direction.x + double(direction.y) * direction.y + double(direction.z) * direction.z);
            float scale = light.fade;
            if (globals::game::imageSpaceManager)
                scale *= globals::game::imageSpaceManager->GetRuntimeData().data.baseData.hdr.sunlightScale;
            if (std::isfinite(length) && length > 1e-8 && std::isfinite(scale) &&
                std::isfinite(light.diffuse.red) && std::isfinite(light.diffuse.green) && std::isfinite(light.diffuse.blue)) {
                data.directionalLightDirection = {float(-direction.x / length), float(-direction.y / length), float(-direction.z / length), 0};
                data.directionalLightColor = {light.diffuse.red * scale, light.diffuse.green * scale, light.diffuse.blue * scale, 0};
                terms |= Sun;
            }
        }
        // No BSRenderPass belongs to these GPU instances. b2's seven lights and
        // mask selectors stay neutral; source-aware LLF supplies explicit receiver identity.
        return terms;
    }
    inline void BindGeometry(GPUParticlesMeshMainRuntime& runtime, State& state, const Packet& packet,
        ID3D11ShaderResourceView* particles, ID3D11ShaderResourceView* renderData, ID3D11Buffer* sourcePublication,
        ID3D11ShaderResourceView* instancePoses = nullptr) noexcept
    {
        auto* context = globals::d3d::context;
        ID3D11Buffer* vertexConstants[14]{};
        vertexConstants[0] = packet.emitter->CB(); vertexConstants[4] = packet.geometryPublication->CB();
        vertexConstants[5] = state.shared.get(); vertexConstants[6] = state.features.get();
        vertexConstants[9] = sourcePublication; vertexConstants[12] = state.camera.get();
        context->VSSetConstantBuffers(0, 14, vertexConstants);
        ID3D11ShaderResourceView* common[]{particles, nullptr, renderData};
        context->VSSetShaderResources(0, 3, common);
        ID3D11ShaderResourceView* previousMotion = runtime.motion ? runtime.motion->SRV() : nullptr;
        ID3D11ShaderResourceView* geometry[]{runtime.vertices->srv.get(), runtime.triangles->srv.get(), runtime.states->MetaSRV(),
            runtime.states->StateSRV(), runtime.draws->srv.get(), previousMotion};
        context->VSSetShaderResources(11, 6, geometry);
        context->VSSetShaderResources(19, 1, &instancePoses);
        auto* surfaces = runtime.surfaces->srv.get(); context->VSSetShaderResources(110, 1, &surfaces);
        ID3D11Buffer* pixelConstants[14]{};
        pixelConstants[0] = state.nativeShadowAuthorized ? state.nativeTechniqueSnapshot.get() : state.technique->CB();
        pixelConstants[1] = state.material->CB();
        pixelConstants[2] = state.geometry->CB(); pixelConstants[3] = state.strictLights->CB();
        pixelConstants[4] = state.permutation->CB(); pixelConstants[5] = state.shared.get(); pixelConstants[6] = state.features.get();
        pixelConstants[7] = packet.geometryPublication->CB(); pixelConstants[8] = state.emission->CB();
        pixelConstants[9] = sourcePublication; pixelConstants[10] = state.pointConstants.get();
        pixelConstants[12] = state.camera.get(); pixelConstants[13] = state.volumeConstants.get();
        context->PSSetConstantBuffers(0, 14, pixelConstants);
        std::array<ID3D11ShaderResourceView*, 128> reads{};
        for (size_t slot = 0; slot < reads.size(); ++slot) reads[slot] = state.pixelResources[slot].get();
        context->PSSetShaderResources(0, static_cast<UINT>(reads.size()), reads.data());
        std::array<ID3D11SamplerState*, 16> samplers{};
        for (size_t slot = 0; slot < samplers.size(); ++slot) samplers[slot] = state.pixelSamplers[slot].get();
        context->PSSetSamplers(0, static_cast<UINT>(samplers.size()), samplers.data());
        context->IASetInputLayout(nullptr); context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->RSSetState(runtime.rasterizer.get()); context->RSSetViewports(1, &state.viewport);
        context->VSSetShader(state.vertex.get(), nullptr, 0);
    }
}

void GPUParticles::OnSceneDepthPrepassBegin()
{
    using namespace GPUParticlesMesh::NativeSurface;
    if (!loaded || !settings.Enabled || !meshRuntime || !meshRuntime->committed || !meshRuntime->opaqueRequested ||
        meshRuntime->surfaceConstructionFailed || !globals::state || !globals::d3d::device || !globals::d3d::context)
        return;
    auto& runtime = *meshRuntime;
    if (runtime.resourceDevice.get() != globals::d3d::device || runtime.resourceContext.get() != globals::d3d::context)
        return;
    auto& latch = runtime.worldDepthCamera;
    latch.frame = globals::state->frameCount;
    latch.windowOpen = true;
    latch.latched = false;
    latch.source = nullptr;
    ID3D11Buffer* perFrame = globals::game::perFrame.address() ? *globals::game::perFrame : nullptr;
    const auto& cached = globals::game::frameBufferCached.data;
    if (perFrame && IsWorldDepthCameraCandidate(globals::d3d::context, cached))
        TryLatchWorldDepthCamera(runtime, globals::d3d::context, perFrame, cached, MeshSharedSurfaceBytes());
}

void GPUParticles::OnPerFrameUnmapped(ID3D11DeviceContext* context, uint32_t frame, ID3D11Buffer* buffer,
    const void* frameBufferData, size_t frameBufferSize) noexcept
{
    using namespace GPUParticlesMesh::NativeSurface;
    if (!loaded || !settings.Enabled || !meshRuntime || !meshRuntime->committed || !meshRuntime->opaqueRequested ||
        meshRuntime->surfaceConstructionFailed || !globals::state || !globals::d3d::device || !globals::d3d::context)
        return;
    auto& runtime = *meshRuntime;
    if (!runtime.worldDepthCamera.windowOpen || runtime.worldDepthCamera.frame != frame || globals::state->frameCount != frame)
        return;
    if (!context || context != globals::d3d::context || runtime.resourceDevice.get() != globals::d3d::device ||
        runtime.resourceContext.get() != context || !buffer || !globals::game::perFrame.address() || buffer != *globals::game::perFrame)
        return;
    if (!frameBufferData || frameBufferSize != sizeof(globals::FrameBuffer))
        return;
    const auto& fb = *static_cast<const globals::FrameBuffer*>(frameBufferData);
    if (!IsWorldDepthCameraCandidate(context, fb))
        return;
    TryLatchWorldDepthCamera(runtime, context, buffer, fb, MeshSharedSurfaceBytes());
}

void GPUParticles::OnSceneDepthPrepassEnded()
{
    using namespace GPUParticlesMesh;
    struct WindowClose
    {
        std::shared_ptr<GPUParticlesMeshMainRuntime> runtime;
        ~WindowClose() { if (runtime) runtime->worldDepthCamera.windowOpen = false; }
    } closeWindow{meshRuntime};
    auto* context = globals::d3d::context;
    auto* deferred = globals::deferred;
    if (!context || !globals::d3d::device || !deferred || !globals::game::renderer) return;
    if (!loaded || !settings.Enabled || !meshRuntime || !meshRuntime->committed || !meshRuntime->opaqueRequested || meshRuntime->surfaceConstructionFailed) {
        if (deferred->HasSurfaceCompositionOwnership()) {
            NativeSurface::Bindings restore(context);
            std::string error;
            if (!deferred->ReleaseSurfaceComposition(error))
                logger::warn("[GPU Particles] Native surface target release deferred: {}", error);
        }
        return;
    }
    auto& runtime = *meshRuntime;
    FrameState core;
    const uint32_t frame = globals::state->frameCount;
    if (!QueryFrameState(frame, true, core) ||
        runtime.resourceDevice.get() != globals::d3d::device || runtime.resourceContext.get() != context) return;
    UploadEmitterRenderData(ParticleLighting::Frame(frame));
    if (!emitterRenderDataBuffer) return;
    if (runtime.surface && runtime.surface->attempted && runtime.surface->attemptedFrame == frame) return;
    try {
        NativeSurface::Bindings restore(context);
        auto* renderer = globals::game::renderer;
        auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
        auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
        ID3D11Buffer* camera = globals::game::perFrame.address() ? *globals::game::perFrame : nullptr;
        ID3D11Buffer* shared = globals::state->sharedDataCB ? globals::state->sharedDataCB->CB() : nullptr;
        ID3D11Buffer* features = globals::state->featureDataCB ? globals::state->featureDataCB->CB() : nullptr;
        const auto cameraDescription = NativeSurface::SnapshotDescription(camera, sizeof(globals::FrameBuffer));
        const auto sharedDescription = NativeSurface::SnapshotDescription(shared, sizeof(::State::SharedDataCB));
        const auto featureDescription = NativeSurface::SnapshotDescription(features, 16);
        if (!runtime.surface) {
            std::vector<uint32_t> admitted;
            for (uint32_t index = 0; index < emitters.size(); ++index)
                if (emitters[index].renderMode == RenderMode::Mesh && emitters[index].blendMode == BlendMode::Opaque && emitters[index].quota && MeshReady(index))
                    admitted.push_back(index);
            const bool anyDynamicOpaquePreset = (dynamicSuperblocks > 0) && std::any_of(emitters.begin(), emitters.end(), [&](const auto& e) {
                const uint32_t idx = static_cast<uint32_t>(&e - emitters.data());
                return e.renderMode == RenderMode::Mesh && e.blendMode == BlendMode::Opaque && MeshReady(idx);
            });
            if (admitted.empty() && !anyDynamicOpaquePreset) return;
            const uint64_t candidateBytes = uint64_t(admitted.size()) * (sizeof(EmitterData) + sizeof(DrawPublication)) +
                2 * sizeof(NativeSurface::TechniqueConstants) + sizeof(NativeSurface::MaterialConstants) + sizeof(NativeSurface::GeometryConstants) +
                sizeof(::State::PermutationCB) + 16 + 3 * sizeof(NativeSurface::Publication) + sizeof(LightLimitFix::StrictLightDataCB) +
                cameraDescription.ByteWidth + sharedDescription.ByteWidth + featureDescription.ByteWidth + 4 * 4096ull;
            const uint64_t owned = runtime.ActualGpuBytes() + runtime.RetainedBytes() + ParticleShadowRuntime::MeshSnapshotBytes() + MeshSharedSurfaceBytes();
            if (owned > runtime.limits.gpuPeakBytes || candidateBytes > runtime.limits.gpuPeakBytes - owned)
                throw std::runtime_error("Native surface snapshot/packet peak budget exceeded");
            auto candidate = std::make_unique<NativeSurface::State>();
            candidate->featureKey = NativeSurface::FeatureKey();
            candidate->cameraSource = camera; candidate->sharedSource = shared; candidate->featureSource = features;
            candidate->camera = NativeSurface::SnapshotBuffer(cameraDescription, "GPUParticles::MeshSurfaceCamera");
            candidate->shared = NativeSurface::SnapshotBuffer(sharedDescription, "GPUParticles::MeshSurfaceShared");
            candidate->features = NativeSurface::SnapshotBuffer(featureDescription, "GPUParticles::MeshSurfaceFeatures");
            candidate->technique = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<NativeSurface::TechniqueConstants>(), "GPUParticles::MeshSurfaceTechnique");
            candidate->nativeTechniqueSnapshot = NativeSurface::SnapshotBuffer(
                NativeSurface::SnapshotDescription(candidate->technique->CB(), sizeof(NativeSurface::TechniqueConstants)), "GPUParticles::MeshSurfaceNativeTechnique");
            candidate->material = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<NativeSurface::MaterialConstants>(), "GPUParticles::MeshSurfaceMaterial");
            candidate->geometry = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<NativeSurface::GeometryConstants>(), "GPUParticles::MeshSurfaceGeometry");
            candidate->permutation = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<::State::PermutationCB>(), "GPUParticles::MeshSurfacePermutation");
            candidate->emission = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<Float4>(), "GPUParticles::MeshSurfaceEmission");
            candidate->source = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<NativeSurface::Publication>(), "GPUParticles::MeshSurfaceSource");
            candidate->neutralSource = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<NativeSurface::Publication>(), "GPUParticles::MeshSurfaceFallback");
            candidate->offSource = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<NativeSurface::Publication>(), "GPUParticles::MeshSurfaceOffSource");
            candidate->strictLights = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<LightLimitFix::StrictLightDataCB>(), "GPUParticles::MeshSurfaceStrictIdentity");
            for (const auto index : admitted) {
                NativeSurface::Packet packet; packet.emitterIndex = index;
                packet.emitter = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<EmitterData>(), "GPUParticles::MeshSurfaceEmitter");
                packet.geometryPublication = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<DrawPublication>(), "GPUParticles::MeshSurfaceDraw");
                candidate->packets.push_back(std::move(packet));
            }
            const std::vector<std::pair<const char*, const char*>> vertexDefines{{"GPUPARTICLES_MESH_SURFACE", "1"}, {"GPUPARTICLES_MESH_SURFACE_DIRECT", "1"}};
            candidate->vertex.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshDeferredVS.hlsl", vertexDefines, "vs_5_0")));
            const auto pixelDefines = NativeSurface::FeatureDefines(candidate->featureKey);
            candidate->pixel.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshDeferredPS.hlsl", pixelDefines, "ps_5_0")));
            candidate->depthPixel.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshDeferredDepthPS.hlsl", pixelDefines, "ps_5_0")));
            auto coverageDefines = pixelDefines; coverageDefines.push_back({"GPUPARTICLES_MESH_DEPTH_COVERAGE", "1"});
            candidate->coveragePixel.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshDeferredDepthPS.hlsl", coverageDefines, "ps_5_0")));
            if (!candidate->vertex || !candidate->pixel || !candidate->depthPixel || !candidate->coveragePixel)
                throw std::runtime_error("Native surface stages unavailable; no depth submitted");
            Util::SetResourceName(candidate->vertex.get(), "GPUParticles::MeshSurfaceVS");
            Util::SetResourceName(candidate->pixel.get(), "GPUParticles::MeshSurfacePS");
            Util::SetResourceName(candidate->depthPixel.get(), "GPUParticles::MeshSurfaceDepthPS");
            Util::SetResourceName(candidate->coveragePixel.get(), "GPUParticles::MeshSurfaceCoveragePS");
            if (candidate->AllocatedBytes() != candidateBytes) throw std::runtime_error("Native surface physical buffer ledger mismatch");
            runtime.surface = std::move(candidate);
        }
        auto& surface = *runtime.surface;
        surface.attempted = true; surface.attemptedFrame = frame;
        surface.prepared = surface.submittedDepth = surface.consumed = surface.hasOff = false;
        surface.offDepthPrepared = surface.earlyDepthPublished = surface.nativeShadowAuthorized = false;
        surface.receiverGeneration = {runtime.generation, meshMainGeneration, frameLifecycle.Generation(), surface.featureKey + 1};
        surface.pointCached = false; surface.centerPointResult = nullptr;
        if (surface.featureKey != NativeSurface::FeatureKey() || surface.cameraSource != camera ||
            surface.sharedSource != shared || surface.featureSource != features ||
            NativeSurface::SnapshotDescription(surface.camera.get(), 16).ByteWidth != cameraDescription.ByteWidth ||
            NativeSurface::SnapshotDescription(surface.shared.get(), 16).ByteWidth != sharedDescription.ByteWidth ||
            NativeSurface::SnapshotDescription(surface.features.get(), 16).ByteWidth != featureDescription.ByteWidth)
            throw std::runtime_error("Native surface producer identity changed; matched rebuild required");
        UINT viewportCount = 1;
        context->RSGetViewports(&viewportCount, &surface.viewport);
        if (viewportCount != 1 || !std::isfinite(surface.viewport.Width) || !std::isfinite(surface.viewport.Height) ||
            surface.viewport.Width <= 0 || surface.viewport.Height <= 0)
            throw std::runtime_error("Native surface z-prepass viewport unavailable");
        // First-person depth prepass shrinks D3D11_VIEWPORT.MaxDepth to 0.1f for 1P arms;
        // normalize to full [0, 1] world depth before storing or passing to Deferred.
        surface.viewport.MinDepth = 0.0f;
        surface.viewport.MaxDepth = 1.0f;
        NativeSurface::GeometryConstants geometry{};
        surface.fallbackTerms = NativeSurface::WorldGeometry(geometry);
        if (globals::features::exponentialHeightFog.loaded) surface.fallbackTerms |= NativeSurface::SunFog;
        surface.geometry->Update(geometry);
        NativeSurface::TechniqueConstants technique{};
        technique.pixelPositionOffset = {1, 1, 0, 0}; // t14 stays unauthorized until an actual matching producer is proved.
        surface.technique->Update(technique);
        surface.material->Update(NativeSurface::MaterialConstants{});
        ::State::PermutationCB permutation{};
        permutation.PixelShaderDescriptor = (1u << 9) | (1u << 13) | (1u << 14);
        permutation.ExtraShaderDescriptor = 1u;
        surface.permutation->Update(permutation);
        surface.emission->Update(Float4{1, 0, 0, 0});
        LightLimitFix::StrictLightDataCB strict{}; strict.RoomIndex = -1;
        surface.strictLights->Update(strict);
        const NativeSurface::Publication publication{updateTiming.frameIndex, frame, 1, surface.fallbackTerms};
        surface.source->Update(publication); surface.neutralSource->Update(publication); surface.offSource->Update(publication);
        for (auto& packet : surface.packets) {
            const auto index = packet.emitterIndex;
            if (!MeshReady(index) || index >= runtime.drawRows.size() || index >= emitters.size())
                throw std::runtime_error("Native surface emitter publication no longer matched");
            const auto& emitter = emitters[index];
            const uint64_t instances = uint64_t(emitter.quota) * runtime.drawRows[index].y;
            if (!instances || instances > runtime.limits.trianglesPerGroup || instances > Geometry::MaximumBufferElements || instances > UINT32_MAX)
                throw std::runtime_error("Native surface direct draw exceeds actual triangle/representation budget");
            packet.instances = static_cast<uint32_t>(instances); packet.slotBase = emitter.slotBase; packet.quota = emitter.quota; packet.sceneDepth = EmitterOccluded(emitter);
            surface.hasOff |= !packet.sceneDepth;
            packet.emitter->Update(BuildEmitterData(emitter, emitter.previousWorldPosition, index, emitter.slotBase, 0));
            const uint64_t mesh = runtime.generation, mainGeneration = meshMainGeneration;
            DrawPublication draw{};
            draw.publication = {uint32_t(mesh), uint32_t(mesh >> 32), updateTiming.frameIndex, uint32_t(mainGeneration)};
            draw.main = {uint32_t(mainGeneration), uint32_t(mainGeneration >> 32), updateTiming.frameIndex, 1};
            draw.expected = {uint32_t(mesh), uint32_t(mesh >> 32), uint32_t(mainGeneration), uint32_t(mainGeneration >> 32)};
            draw.control = {updateTiming.frameIndex, uint32_t(mainGeneration), packet.instances, 0};
            packet.geometryPublication->Update(draw);
        }
        surface.activeDynamicPackets = 0;
        for (const auto& p : dynamicRenderParticipants) {
            if (p.renderMode != static_cast<uint32_t>(RenderMode::Mesh) || !p.isOpaque || p.quota == 0 ||
                p.meshTriangles == 0 || p.sidecarSlabBase == GPUParticlesBatch::kSlabMetaNoSidecar ||
                p.presetEmitterIndex >= emitters.size() || !MeshReady(p.presetEmitterIndex) ||
                p.globalInstanceId >= runtime.drawRows.size())
                continue;
            const uint64_t instances = uint64_t(p.quota) * runtime.drawRows[p.presetEmitterIndex].y;
            if (!instances || instances > runtime.limits.trianglesPerGroup || instances > Geometry::MaximumBufferElements || instances > UINT32_MAX)
                continue;
            const uint32_t dynIdx = surface.activeDynamicPackets;
            const bool needPacketAlloc = dynIdx >= surface.dynamicPackets.size();
            if (needPacketAlloc) {
                const uint64_t growBytes = sizeof(EmitterData) + sizeof(DrawPublication);
                const uint64_t used = runtime.ActualGpuBytes() + runtime.RetainedBytes() + ParticleShadowRuntime::MeshSnapshotBytes() + MeshSharedSurfaceBytes();
                if (used > runtime.limits.gpuPeakBytes || growBytes > runtime.limits.gpuPeakBytes - used) {
                    static uint32_t lastDynOpaqueWarnFrame = UINT32_MAX;
                    if (lastDynOpaqueWarnFrame == UINT32_MAX || frame - lastDynOpaqueWarnFrame >= 300u) {
                        lastDynOpaqueWarnFrame = frame;
                        logger::warn("[GPU Particles] Dynamic Opaque Mesh {} skipped by MeshGpuPeakBytes budget", p.globalInstanceId);
                    }
                    break;
                }
                NativeSurface::Packet dynPacket;
                dynPacket.emitter = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<EmitterData>(), "GPUParticles::DynamicMeshSurfaceEmitter");
                dynPacket.geometryPublication = std::make_unique<ConstantBuffer>(NativeSurface::ConstantsDescription<DrawPublication>(), "GPUParticles::DynamicMeshSurfaceDraw");
                surface.dynamicPackets.push_back(std::move(dynPacket));
            }

            auto& packet = surface.dynamicPackets[dynIdx];
            packet.emitterIndex = p.globalInstanceId;
            packet.instances = static_cast<uint32_t>(instances);
            packet.slotBase = p.slotBase;
            packet.quota = p.quota;
            packet.sceneDepth = p.occlude;
            surface.hasOff |= !packet.sceneDepth;

            const auto& presetEmitter = emitters[p.presetEmitterIndex];
            EmitterData emitterData = BuildEmitterData(presetEmitter, presetEmitter.previousWorldPosition, p.globalInstanceId, p.slotBase, 0);
            emitterData.maxParticles = p.quota;
            packet.emitter->Update(emitterData);

            const uint64_t mesh = runtime.generation, mainGeneration = meshMainGeneration;
            DrawPublication draw{};
            draw.publication = {uint32_t(mesh), uint32_t(mesh >> 32), updateTiming.frameIndex, uint32_t(mainGeneration)};
            draw.main = {uint32_t(mainGeneration), uint32_t(mainGeneration >> 32), updateTiming.frameIndex, 1};
            draw.expected = {uint32_t(mesh), uint32_t(mesh >> 32), uint32_t(mainGeneration), uint32_t(mainGeneration >> 32)};
            draw.control = {updateTiming.frameIndex, uint32_t(mainGeneration), packet.instances, 0};
            packet.geometryPublication->Update(draw);
            ++surface.activeDynamicPackets;
        }
        for (auto& view : surface.pixelResources) view = nullptr;
        surface.pixelResources[110] = runtime.surfaces->srv;
        static_assert(Atlas::TextureKinds == 7);
        std::array<ID3D11ShaderResourceView*, Atlas::TextureKinds> materialViews{};
        std::array<uint32_t, Atlas::TextureKinds> materialSlices{};
        for (size_t texture = 0; texture < Atlas::TextureKinds; ++texture) {
            materialViews[texture] = runtime.atlas.arrays[texture].view.Get();
            materialSlices[texture] = runtime.atlas.arrays[texture].slices;
        }
        std::string error;
        if (!NativeSurface::MaterialTextureBindingsReady(runtime.atlas.surfaces, materialSlices, materialViews, error))
            throw std::runtime_error(error);
        for (size_t texture = 0; texture < materialViews.size(); ++texture)
            surface.pixelResources[111 + texture].copy_from(materialViews[texture]);
        for (auto& sampler : surface.pixelSamplers) sampler.copy_from(linearClampSampler.get());
        surface.pixelSamplers[4].copy_from(runtime.sampler.get());
        if (!linearClampSampler || !runtime.sampler || !runtime.rasterizer) throw std::runtime_error("Native surface draw state unavailable");
        auto& terrain = globals::features::terrainBlending;
        const bool terrainActive = terrain.loaded && terrain.settings.Enabled;
        const uint64_t terrainShaderCharge = (terrainActive || terrain.finalSceneDepthPublicationShader ? 4096ull : 0) +
            ((terrainActive && surface.hasOff) || terrain.meshOffPrepassDepthShader ? 4096ull : 0);
        const uint64_t otherForTarget = runtime.ActualGpuBytes() + runtime.RetainedBytes() + ParticleShadowRuntime::MeshSnapshotBytes() + terrainShaderCharge;
        if (otherForTarget >= runtime.limits.gpuPeakBytes ||
            !deferred->PrepareSurfaceComposition(runtime.limits.gpuPeakBytes - otherForTarget, surface.viewport, error))
            throw std::runtime_error(error.empty() ? "Native surface shared-target peak budget" : error);
        if (terrainActive && (!terrain.GetDepthBlendShader() || (surface.hasOff && !terrain.GetMeshOffPrepassDepthShader())))
            throw std::runtime_error("Native receiver terrain-depth stages unavailable before geometry");
        const uint64_t depthOwned = runtime.surfaceDepth.OwnedBytes();
        const uint64_t otherForDepth = runtime.ActualGpuBytes() - depthOwned + runtime.RetainedBytes() +
            ParticleShadowRuntime::MeshSnapshotBytes() + MeshSharedSurfaceBytes() +
            ((terrain.loaded && terrain.settings.Enabled && !terrain.finalSceneDepthPublicationShader) ? 4096ull : 0);
        const auto comparison = std::clamp(settings.DepthFuncMode, 0, 1) == 0 ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_GREATER_EQUAL;
        if (otherForDepth >= runtime.limits.gpuPeakBytes || !runtime.surfaceDepth.Prepare(globals::d3d::device, context,
            depth.views[0], main.RTV, comparison, surface.hasOff, runtime.limits.gpuPeakBytes - otherForDepth, error))
            throw std::runtime_error(error.empty() ? "Native surface depth peak budget" : error);
        Util::SceneDepthPublication depthPublication;
        if (!Util::PrepareCurrentSceneDepthPublication(depthPublication)) throw std::runtime_error("Native surface final depth publication preflight failed");
        const std::array<RE::RENDER_TARGET, 8> targets{RE::RENDER_TARGETS::kMAIN, RE::RENDER_TARGETS::kMOTION_VECTOR,
            NORMALROUGHNESS, ALBEDO, SPECULAR, REFLECTANCE, MASKS, MASKS2};
        for (size_t target = 0; target < targets.size(); ++target) {
            auto* view = renderer->GetRuntimeData().renderTargets[targets[target]].RTV;
            if (!view) throw std::runtime_error("Native surface GBuffer target missing");
            surface.targets[target].copy_from(view);
        }
        surface.mainDepth.copy_from(depth.views[0]);
        static_assert(sizeof(globals::FrameBuffer) == sizeof(surface.receiverCamera));
        const auto& latch = runtime.worldDepthCamera;
        const bool useLatch = latch.latched && latch.frame == frame && latch.source == camera && latch.buffer;
        if (useLatch) {
            surface.receiverCamera = latch.receiverCamera;
            context->CopyResource(surface.camera.get(), latch.buffer.get());
        } else {
            const auto* playerCamera = RE::PlayerCamera::GetSingleton();
            if (playerCamera && playerCamera->IsInFirstPerson()) {
                static uint32_t lastUnlatchedWarnFrame = UINT32_MAX;
                if (lastUnlatchedWarnFrame == UINT32_MAX || frame - lastUnlatchedWarnFrame >= 300u) {
                    lastUnlatchedWarnFrame = frame;
                    logger::warn("[GPU Particles] Native Opaque 1P frame {} missing latched world camera; falling back to live b12", frame);
                }
            }
            std::memcpy(surface.receiverCamera.data(), &globals::game::frameBufferCached.data, sizeof(surface.receiverCamera));
            context->CopyResource(surface.camera.get(), camera);
        }
        context->CopyResource(surface.shared.get(), shared);
        context->CopyResource(surface.features.get(), features);
        surface.frame = frame; surface.prepared = true;
        // All resource construction, shader compilation and required CPU uploads have
        // succeeded. No bridge Execute, Map or simulation occurs in this draw window.
        context->OMSetRenderTargets(0, nullptr, surface.mainDepth.get());
        context->OMSetDepthStencilState(runtime.surfaceDepth.OnWriteState(), 0);
        context->OMSetBlendState(nullptr, nullptr, UINT(-1));
        for (const auto& packet : surface.packets) {
            if (!packet.sceneDepth) continue;
            NativeSurface::BindGeometry(runtime, surface, packet, particleBuffer->srv.get(), emitterRenderDataBuffer->srv.get(), surface.neutralSource->CB(), InstancePoseSRV());
            context->PSSetShader(surface.depthPixel.get(), nullptr, 0);
            context->DrawInstanced(3, packet.instances, 0, 0);
            surface.submittedDepth = true;
        }
        for (uint32_t i = 0; i < surface.activeDynamicPackets; ++i) {
            const auto& packet = surface.dynamicPackets[i];
            if (!packet.sceneDepth) continue;
            NativeSurface::BindGeometry(runtime, surface, packet, particleBuffer->srv.get(), emitterRenderDataBuffer->srv.get(), surface.neutralSource->CB(), InstancePoseSRV());
            context->PSSetShader(surface.depthPixel.get(), nullptr, 0);
            context->DrawInstanced(3, packet.instances, 0, 0);
            surface.submittedDepth = true;
        }
        if (surface.hasOff) {
            // Freeze Off coverage before the EXISTING native shadowmask producer too.
            // Its later colour still ignores scene depth; the same off depth is merged
            // again after native geometry rather than replaying any shadow renderer.
            if (runtime.surfaceDepth.ClearOff(error)) {
                auto* coverage = runtime.surfaceDepth.OffCoverageTarget();
                context->OMSetRenderTargets(1, &coverage, runtime.surfaceDepth.OffDepthView());
                context->OMSetDepthStencilState(runtime.surfaceDepth.OffWriteState(), 0);
                context->OMSetBlendState(nullptr, nullptr, UINT(-1));
                for (const auto& packet : surface.packets) {
                    if (packet.sceneDepth) continue;
                    NativeSurface::BindGeometry(runtime, surface, packet, particleBuffer->srv.get(), emitterRenderDataBuffer->srv.get(), surface.neutralSource->CB(), InstancePoseSRV());
                    context->PSSetShader(surface.coveragePixel.get(), nullptr, 0);
                    context->DrawInstanced(3, packet.instances, 0, 0);
                }
                for (uint32_t i = 0; i < surface.activeDynamicPackets; ++i) {
                    const auto& packet = surface.dynamicPackets[i];
                    if (packet.sceneDepth) continue;
                    NativeSurface::BindGeometry(runtime, surface, packet, particleBuffer->srv.get(), emitterRenderDataBuffer->srv.get(), surface.neutralSource->CB(), InstancePoseSRV());
                    context->PSSetShader(surface.coveragePixel.get(), nullptr, 0);
                    context->DrawInstanced(3, packet.instances, 0, 0);
                }
                surface.offDepthPrepared = runtime.surfaceDepth.MergeOffToMain(surface.viewport, error);
                surface.submittedDepth |= surface.offDepthPrepared;
            }
            if (!surface.offDepthPrepared)
                logger::warn("[GPU Particles] Opaque Off receiver depth unavailable: {}; prepared On retained", error);
        }
        if (surface.submittedDepth && !terrainActive) {
            ID3D11UnorderedAccessView* empty[8]{};
            context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 8, empty, nullptr);
            surface.earlyDepthPublished = bool(Util::PublishCurrentSceneDepthPublication(depthPublication));
            if (!surface.earlyDepthPublished)
                throw std::runtime_error("Native surface early depth copy failed after submission");
        }
        // TB publishes its native terrain min immediately afterwards, overriding ONLY
        // the explicit frozen Off coverage. Do not erase terrain outside that coverage.
        runtime.opaqueFailureLogged = false;
    } catch (const std::exception& error) {
        if (!runtime.surface || !runtime.surface->submittedDepth) runtime.surfaceConstructionFailed = true;
        if (runtime.surface && !runtime.surface->submittedDepth) runtime.surface->prepared = false;
        if (!runtime.opaqueFailureLogged)
            logger::warn("[GPU Particles] Native Opaque preflight unavailable: {}; transparent Mesh retained", error.what());
        runtime.opaqueFailureLogged = true;
    } catch (...) {
        if (!runtime.surface || !runtime.surface->submittedDepth) runtime.surfaceConstructionFailed = true;
        if (runtime.surface && !runtime.surface->submittedDepth) runtime.surface->prepared = false;
    }
}

bool GPUParticles::QueryMeshOffPrepassDepth(uint32_t frame, ID3D11ShaderResourceView*& depth, ID3D11ShaderResourceView*& coverage) const noexcept
{
    depth = coverage = nullptr;
    if (!meshRuntime || !meshRuntime->committed || !meshRuntime->surface || !globals::state || !globals::game::renderer ||
        meshRuntime->mainGeneration != meshMainGeneration || globals::state->frameCount != frame) return false;
    const auto& surface = *meshRuntime->surface;
    if (!surface.prepared || surface.consumed || surface.frame != frame || !surface.offDepthPrepared ||
        !meshRuntime->surfaceDepth.Ready() || meshRuntime->resourceDevice.get() != globals::d3d::device ||
        meshRuntime->resourceContext.get() != globals::d3d::context ||
        surface.mainDepth.get() != globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0]) return false;
    depth = meshRuntime->surfaceDepth.OffDepthSource();
    coverage = meshRuntime->surfaceDepth.OffCoverageSource();
    return depth && coverage;
}

void GPUParticles::PrepareMeshSceneShadowReceiver()
{
    if (!globals::deferred) return;
    auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
    receiver.EndFrame();
    if (!meshRuntime || !meshRuntime->committed || !meshRuntime->surface || !globals::state || !globals::game::renderer ||
        meshRuntime->mainGeneration != meshMainGeneration) return;
    auto& surface = *meshRuntime->surface;
    const uint32_t frame = globals::state->frameCount;
    if (!surface.prepared || surface.consumed || surface.frame != frame || !surface.submittedDepth ||
        meshRuntime->resourceDevice.get() != globals::d3d::device || meshRuntime->resourceContext.get() != globals::d3d::context) return;
    auto& terrain = globals::features::terrainBlending;
    const bool terrainActive = terrain.loaded && terrain.settings.Enabled;
    auto& main = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
    if (main.views[0] != surface.mainDepth.get()) return;
    auto* originalMain = terrainActive ? terrain.depthSRVBackup : main.depthSRV;
    if (!originalMain) return;
    DeferredSurfaceShadowReceiver::FrameInputs inputs;
    inputs.device = globals::d3d::device; inputs.context = globals::d3d::context;
    inputs.rawFrame = frame; inputs.receiverViewport = surface.viewport;
    inputs.generation = {surface.receiverGeneration[0], surface.receiverGeneration[1], surface.receiverGeneration[2], surface.receiverGeneration[3]};
    inputs.frameBuffer = globals::game::perFrame.address() ? *globals::game::perFrame : nullptr;
    inputs.sharedData = globals::state->sharedDataCB ? globals::state->sharedDataCB->CB() : nullptr;
    inputs.featureData = globals::state->featureDataCB ? globals::state->featureDataCB->CB() : nullptr;
    inputs.camera = surface.receiverCamera;
    inputs.techniqueSnapshot = surface.nativeTechniqueSnapshot.get();
    inputs.onDepths[inputs.onDepthCount++] = originalMain;
    if (terrainActive && terrain.HasPrepassDepthPublication(frame, originalMain, surface.offDepthPrepared)) {
        inputs.onDepths[inputs.onDepthCount++] = terrain.blendedDepthTexture->srv.get();
        inputs.onDepths[inputs.onDepthCount++] = terrain.blendedDepthTexture16->srv.get();
    } else if (!terrainActive && surface.earlyDepthPublished) {
        auto& post = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];
        if (post.depthSRV && post.depthSRV != originalMain) inputs.onDepths[inputs.onDepthCount++] = post.depthSRV;
    }
    receiver.BeginFrame(inputs);
}

bool GPUParticles::HasDeferredMeshOffDepth(uint32_t frame) const
{
    return meshRuntime && meshRuntime->committed && meshRuntime->surface && meshRuntime->mainGeneration == meshMainGeneration &&
        meshRuntime->surface->prepared && !meshRuntime->surface->consumed && meshRuntime->surface->frame == frame &&
        meshRuntime->surface->offDepthPrepared && globals::state && globals::state->frameCount == frame;
}

bool GPUParticles::TryReuseMeshPointInputs(ParticleLighting::Frame& frame, ID3D11ShaderResourceView*& result) const
{
    result = nullptr;
    if (!meshRuntime || !meshRuntime->committed || !meshRuntime->surface || !globals::state ||
        meshRuntime->mainGeneration != meshMainGeneration) return false;
    const auto& surface = *meshRuntime->surface;
    const auto& snapshot = globals::features::lightLimitFix.particleSnapshot;
    if (!surface.pointCached || !surface.prepared || surface.frame != frame.frame || frame.frame != globals::state->frameCount ||
        !snapshot.publication.Ready(frame.frame, LightLimitFix::MAX_LIGHTS) || snapshot.generation != surface.pointGeneration ||
        snapshot.shadowEpoch != ParticleShadowRuntime::Epoch() || meshRuntime->pointShadowFailureFrame == frame.frame ||
        !meshRuntime->point.uploaded || meshRuntime->point.frame != frame.frame ||
        !pointLighting.frozen.ready || pointLighting.frozen.frame != frame.frame ||
        pointLighting.frozen.snapshotGeneration != surface.pointGeneration) return false;
    frame.point = surface.pointVerdict; frame.localShadow = surface.localShadowVerdict;
    return true;
}

void GPUParticles::DrawDeferredMeshSurfaces()
{
    using namespace GPUParticlesMesh;
    auto retained = meshRuntime;
    if (!retained || !retained->surface || !retained->committed || !globals::state || !globals::d3d::context || !globals::deferred) return;
    auto& runtime = *retained;
    auto& surface = *runtime.surface;
    const uint32_t frame = globals::state->frameCount;
    if (!surface.prepared || surface.consumed || surface.frame != frame || runtime.mainGeneration != meshMainGeneration ||
        runtime.resourceDevice.get() != globals::d3d::device || runtime.resourceContext.get() != globals::d3d::context)
        return;
    surface.consumed = true;
    auto* context = globals::d3d::context;
    // Query BEFORE the binding guard clears native t14/s14. Only the exact
    // captured Lighting technique snapshot may accompany this mask.
    DeferredSurfaceShadowReceiver::Result nativeShadow;
    const DeferredSurfaceShadowReceiver::Generation receiverGeneration{surface.receiverGeneration[0], surface.receiverGeneration[1],
        surface.receiverGeneration[2], surface.receiverGeneration[3]};
    surface.nativeShadowAuthorized = globals::deferred->GetSurfaceShadowReceiver().Query(context, frame, receiverGeneration, nativeShadow) &&
        nativeShadow.directionalSun && nativeShadow.mask && nativeShadow.sampler14 &&
        nativeShadow.techniqueSnapshot.Get() == surface.nativeTechniqueSnapshot.get();
    if (surface.nativeShadowAuthorized) surface.nativeShadowWarning = false;
    else if ((surface.fallbackTerms & NativeSurface::Sun) && globals::state->HasDirectionalShadows() && !surface.nativeShadowWarning) {
        logger::warn("[GPU Particles] Native sun shadow receipt unavailable: {}; native VSM/neutral fallback retained",
            globals::deferred->GetSurfaceShadowReceiver().FailureReason());
        surface.nativeShadowWarning = true;
    }
    GPUParticlesTransmittance::ConsumerBindings volumeRestore(context, transmittanceConsumer,
        [](void* owner) { static_cast<GPUParticles*>(owner)->BindTransmittanceForScene(); }, this);
    NativeSurface::Bindings restore(context);
    struct BorrowedInputs
    {
        NativeSurface::State& state;
        ~BorrowedInputs()
        {
            state.ReleaseBorrowedInputs();
            if (state.hasOff && globals::features::exponentialHeightFog.loaded)
                globals::features::exponentialHeightFog.CommitPendingSceneDepthHistory();
        }
    } borrowed{surface};
    const auto report = [&](const char* reason) {
        if (!surface.optionalFailureLogged) logger::warn("[GPU Particles] Native Opaque surface: {}", reason);
        surface.optionalFailureLogged = true;
    };
    const std::array<RE::RENDER_TARGET, 8> targetIDs{RE::RENDER_TARGETS::kMAIN, RE::RENDER_TARGETS::kMOTION_VECTOR,
        NORMALROUGHNESS, ALBEDO, SPECULAR, REFLECTANCE, MASKS, MASKS2};
    auto* renderer = globals::game::renderer;
    if (!renderer || !globals::deferred->deferredPass || !globals::deferred->RequiresSurfaceCompositionConsumer() ||
        !runtime.surfaceDepth.Ready() || !particleBuffer || !emitterRenderDataBuffer) {
        report("required main surface identity lost after preflight");
        return;
    }
    for (size_t target = 0; target < targetIDs.size(); ++target) {
        if (renderer->GetRuntimeData().renderTargets[targetIDs[target]].RTV != surface.targets[target].get()) {
            report("GBuffer rebuilt between depth and material; old target is not published");
            return;
        }
    }
    if (renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0] != surface.mainDepth.get()) {
        report("main depth rebuilt between native phases");
        return;
    }
    std::string nativeAOError;
    if (!globals::deferred->InitialiseSurfaceCompositionAO(nativeAOError)) report(nativeAOError.c_str());
    ID3D11Buffer* completePublication = surface.neutralSource->CB();
    ID3D11Buffer* withoutScreenPublication = surface.neutralSource->CB();
    bool screenAvailable = false;
    // Optional terms may fail independently. The already uploaded fallback is a
    // real PBR response (world sun/ambient + emission), never an Unlit/material fallback.
    try {
        // StartDeferred publishes world-domain b5/b6 AFTER the z-prepass. In particular,
        // EarlyPrepasses deliberately zeroes Skylighting's world data. Reuse that real
        // publication here instead of calling UpdateSharedData twice (its probe scroll
        // bookkeeping is stateful). Geometry/camera/material stay frozen; the shared
        // frame identity used by depth is unchanged. These copies need no Map/allocation.
        auto* shared = globals::state->sharedDataCB ? globals::state->sharedDataCB->CB() : nullptr;
        auto* features = globals::state->featureDataCB ? globals::state->featureDataCB->CB() : nullptr;
        if (shared != surface.sharedSource || features != surface.featureSource ||
            NativeSurface::SnapshotDescription(shared, sizeof(::State::SharedDataCB)).ByteWidth !=
                NativeSurface::SnapshotDescription(surface.shared.get(), 16).ByteWidth ||
            NativeSurface::SnapshotDescription(features, 16).ByteWidth != NativeSurface::SnapshotDescription(surface.features.get(), 16).ByteWidth)
            throw std::runtime_error("Native world-domain shared publication changed after preflight");
        context->CopyResource(surface.shared.get(), shared);
        context->CopyResource(surface.features.get(), features);
        uint32_t terms = surface.fallbackTerms;
        if (surface.nativeShadowAuthorized) {
            surface.pixelResources[14].copy_from(nativeShadow.mask.Get());
            surface.pixelSamplers[14].copy_from(nativeShadow.sampler14.Get());
            terms |= NativeSurface::ShadowMask;
        }
        auto& shadows = globals::features::volumetricShadows;
        Deferred::ShadowMatrixSnapshot matrices;
        if (shadows.loaded && shadows.shadowCopySRV && shadows.shadowMapFrame == frame &&
            globals::deferred->QueryShadowMatrices(frame, matrices) && globals::deferred->directionalShadowLights &&
            globals::deferred->directionalShadowLights->srv) {
            surface.pixelResources[18].copy_from(shadows.shadowCopySRV);
            surface.pixelResources[98] = globals::deferred->directionalShadowLights->srv;
            terms |= NativeSurface::VarianceShadow;
        }
        const auto ibl = globals::features::ibl.GetParticleDiffuseResources();
        if (ibl[0] && ibl[1]) {
            surface.pixelResources[76].copy_from(ibl[0]); surface.pixelResources[77].copy_from(ibl[1]);
            terms |= NativeSurface::DiffuseIBL;
        }
        auto& sky = globals::features::skylighting;
        if (sky.loaded && sky.texProbeArray && sky.texProbeArray->srv) {
            surface.pixelResources[50] = sky.texProbeArray->srv; terms |= NativeSurface::Skylight;
        }
        auto& terrain = globals::features::terrainShadows;
        auto& cloud = globals::features::cloudShadows;
        const bool terrainReady = !terrain.loaded || !terrain.settings.EnableTerrainShadow ||
            (terrain.IsHeightMapReady() && !terrain.needPrecompute && terrain.texShadowHeight && terrain.texShadowHeight->srv);
        const bool cloudReady = !cloud.loaded || (cloud.texCubemapCloudOccCopy && cloud.texCubemapCloudOccCopy->srv);
        if (terrainReady && cloudReady) {
            if (terrain.loaded && terrain.texShadowHeight) surface.pixelResources[60] = terrain.texShadowHeight->srv;
            if (cloud.loaded && cloud.texCubemapCloudOccCopy) surface.pixelResources[25] = cloud.texCubemapCloudOccCopy->srv;
            terms |= NativeSurface::WorldShadow;
        }
        ParticleLighting::Frame lighting(frame);
        PrepareFrozenPointInputs(lighting, MeshWantsPointLighting(), true);
        const auto& point = runtime.point;
        if (point.uploaded && point.frame == frame && point.constants && point.sampler &&
            point.resources[0] && point.resources[1] && point.resources[2] && point.resources[3] && point.resources[4] &&
            point.resources[6] && point.resources[7]) {
            surface.pointConstants.copy_from(point.constants.Get());
            for (size_t slot = 0; slot < 3; ++slot) surface.pixelResources[35 + slot].copy_from(point.resources[slot].Get());
            surface.pixelResources[118].copy_from(point.resources[3].Get());
            surface.pixelResources[119].copy_from(point.resources[4].Get());
            surface.pixelResources[120].copy_from(point.resources[5].Get());
            surface.pixelResources[121].copy_from(point.resources[6].Get());
            surface.pixelResources[122].copy_from(point.resources[7].Get());
            surface.pixelResources[123].copy_from(point.resources[8].Get());
            surface.pixelSamplers[3].copy_from(point.sampler.Get());
            terms |= NativeSurface::Point | NativeSurface::Clustered;
            surface.pointCached = lighting.point.available;
            surface.pointGeneration = globals::features::lightLimitFix.particleSnapshot.generation;
            surface.pointVerdict = lighting.point; surface.localShadowVerdict = lighting.localShadow;
            surface.centerPointResult = nullptr;
        }
        BindTransmittanceForScene();
        context->PSGetConstantBuffers(13, 1, surface.volumeConstants.put());
        context->PSGetShaderResources(126, 1, surface.pixelResources[126].put());
        if (QueryTransmittance(frame) && surface.volumeConstants && surface.pixelResources[126]) terms |= NativeSurface::Volume;
        auto& screen = globals::features::screenSpaceShadows;
        const bool screenPrepared = screen.loaded && screen.screenSpaceShadowsTexture && screen.screenSpaceShadowsTexture->srv;
        screenAvailable = surface.submittedDepth && screen.HasSceneDepthPublication(frame, Util::GetCurrentSceneDepthSRV(false));
        if (screenPrepared) surface.pixelResources[45] = screen.screenSpaceShadowsTexture->srv;
        surface.offSource->Update(NativeSurface::Publication{updateTiming.frameIndex, frame, 1, terms});
        withoutScreenPublication = surface.offSource->CB();
        completePublication = withoutScreenPublication;
        surface.source->Update(NativeSurface::Publication{updateTiming.frameIndex, frame, 1,
            terms | (screenPrepared ? NativeSurface::ScreenShadow : 0u)});
        completePublication = surface.source->CB();
    } catch (const std::exception& error) { report(error.what()); }
    catch (...) { report("optional lighting preparation failed; pre-uploaded native fallback retained"); }
    Util::SceneDepthPublication depthPublication;
    const bool depthReady = bool(Util::PrepareCurrentSceneDepthPublication(depthPublication));
    if (!depthReady) report("final scene-depth publication identity lost");
    bool offDepthSubmitted = false;
    if (surface.hasOff && surface.offDepthPrepared) {
        // Restore the SAME frozen Off receiver after native scene/terrain draws.
        // No second coverage draw or mutation may diverge from its shadow receipt.
        std::string error;
        offDepthSubmitted = runtime.surfaceDepth.MergeOffToMain(surface.viewport, error);
        if (!offDepthSubmitted) report(error.c_str());
    }
    ID3D11UnorderedAccessView* emptyOutputs[8]{};
    context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 8, emptyOutputs, nullptr);
    if (depthReady && !Util::PublishCurrentSceneDepthPublication(depthPublication)) report("final main-depth publication failed");
    if (offDepthSubmitted) {
        // Off joins main only after native geometry. Refresh the actual existing depth
        // consumers, not a private shadow/fog approximation. Their failures cannot
        // cancel frozen material submission or leave a depth-only surface behind.
        screenAvailable = false;
        try {
            auto& screen = globals::features::screenSpaceShadows;
            if (screen.loaded) {
                const uint64_t before = screen.sceneDepthGeneration;
                screen.Prepass();
                screenAvailable = screen.sceneDepthGeneration > before &&
                    screen.HasSceneDepthPublication(frame, Util::GetCurrentSceneDepthSRV(false));
                if (screenAvailable) surface.pixelResources[45] = screen.screenSpaceShadowsTexture->srv;
            }
            if (globals::features::exponentialHeightFog.loaded) globals::features::exponentialHeightFog.RefreshForFinalSceneDepth();
        } catch (const std::exception& error) { report(error.what()); }
        catch (...) { report("Off scene-depth consumer refresh failed"); }
    }
    if (surface.hasOff && globals::features::exponentialHeightFog.loaded)
        globals::features::exponentialHeightFog.CommitPendingSceneDepthHistory();
    std::array<ID3D11RenderTargetView*, 8> targets{};
    for (size_t target = 0; target < targets.size(); ++target) targets[target] = surface.targets[target].get();
    context->OMSetBlendState(nullptr, nullptr, UINT(-1));
    for (const bool sceneDepth : {true, false}) {
        // Early Off already owned main depth; a later publication/refresh failure
        // cannot retract its frozen colour and expose a depth-only surface.
        if (!sceneDepth && !surface.offDepthPrepared) continue;
        context->OMSetRenderTargets(8, targets.data(), sceneDepth ? surface.mainDepth.get() : runtime.surfaceDepth.OffDepthView());
        context->OMSetDepthStencilState(runtime.surfaceDepth.ColorEqualState(), 0);
        for (const auto& packet : surface.packets) {
            if (packet.sceneDepth != sceneDepth) continue;
            NativeSurface::BindGeometry(runtime, surface, packet, particleBuffer->srv.get(), emitterRenderDataBuffer->srv.get(),
                screenAvailable ? completePublication : withoutScreenPublication, InstancePoseSRV());
            context->PSSetShader(surface.pixel.get(), nullptr, 0);
            context->DrawInstanced(3, packet.instances, 0, 0);
        }
        for (uint32_t i = 0; i < surface.activeDynamicPackets; ++i) {
            const auto& packet = surface.dynamicPackets[i];
            if (packet.sceneDepth != sceneDepth) continue;
            NativeSurface::BindGeometry(runtime, surface, packet, particleBuffer->srv.get(), emitterRenderDataBuffer->srv.get(),
                screenAvailable ? completePublication : withoutScreenPublication, InstancePoseSRV());
            context->PSSetShader(surface.pixel.get(), nullptr, 0);
            context->DrawInstanced(3, packet.instances, 0, 0);
        }
    }
    context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 8, emptyOutputs, nullptr);
    // Capture ONLY after all surface draws. A failed capture merely invalidates next
    // frame's object motion and must never retract already written colour/depth.
    const Motion::Identity identity{meshMainGeneration, runtime.generation, frame, updateTiming.frameIndex};
    if (runtime.motion && runtime.motion->Ready(identity)) {
        std::vector<GPUParticlesMesh::Motion::CaptureChunk> chunks;
        auto appendPacketChunks = [&](const NativeSurface::Packet& packet) {
            if ((!packet.sceneDepth && !surface.offDepthPrepared) || packet.quota == 0)
                return;
            for (uint32_t offset = 0; offset < packet.quota; offset += 64u)
                chunks.push_back({packet.slotBase + offset, packet.emitterIndex});
        };
        for (const auto& packet : surface.packets) appendPacketChunks(packet);
        for (uint32_t i = 0; i < surface.activeDynamicPackets; ++i) appendPacketChunks(surface.dynamicPackets[i]);
        if (!runtime.motion->CaptureBatched(context, chunks, identity, emitterRenderDataBuffer ? emitterRenderDataBuffer->srv.get() : nullptr, InstancePoseSRV()))
            report(runtime.motion->LastError().c_str());
    }
}
