#pragma once
#include "GPUParticlesMeshLoader.h"
#include "GPUParticlesMeshResources.h"
#include "GPUParticlesMeshAtlas.h"
#include "GPUParticlesMeshSimulation.h"
#include "GPUParticlesMeshMotion.h"
#include "GPUParticlesMeshSurface.h"
#include "GPUParticlesMeshSurfaceDepth.h"
#include "GPUParticlesMeshGeometryRuntime.h"
#include "GPUParticlesMeshLightingSources.h"
#include "GPUParticlesMeshIntegrationMaterial.h"
#include "GPUParticlesMeshIntegrationPoint.h"
#include "GPUParticlesMeshIntegrationSort.h"
#include <map>
#include <set>

/** @brief Render-thread-owned Mesh transaction; loader owns only copied requests. */
struct GPUParticlesMeshMainRuntime
{
    using UInt4 = GPUParticlesMesh::UInt4;
    GPUParticlesMesh::MeshLoader loader;
    GPUParticlesMesh::Limits limits;
    std::shared_ptr<GPUParticlesMesh::Resources::Provider> resources;
    uint64_t generation = 0, mainGeneration = 0, residentBytes = 0, sortResidentBytes = 0, mainAdditionalBytes = 0;
    std::array<winrt::com_ptr<ID3D11Buffer>,4> matchedMain;
    uint32_t pending = 0, frame = 0, bridgeEpoch = 0;
    bool committed = false, failed = false, groupAdmission = true;
    std::vector<std::shared_ptr<const GPUParticlesMesh::Asset::Data>> loaded;
    std::vector<std::shared_ptr<const GPUParticlesMesh::Asset::Data>> emissionLoaded;
    std::vector<bool> admitted;
    std::vector<UInt4> drawRows;
    std::vector<GPUParticlesMesh::EmitterGpu> frameMetadata;
    std::vector<GPUParticlesMesh::Geometry::Descriptor> descriptors;
    std::unique_ptr<GPUParticlesMesh::StateRuntime> states;
    std::unique_ptr<GPUParticlesMesh::Motion::Runtime> motion;
    std::unique_ptr<GPUParticlesMesh::NativeSurface::State> surface;
    struct WorldDepthCameraLatch
    {
        winrt::com_ptr<ID3D11Buffer> buffer;
        ID3D11Buffer* source = nullptr;
        uint32_t frame = UINT32_MAX;
        bool windowOpen = false;
        bool latched = false;
        std::array<float, 180> receiverCamera{};
        void EndFrame() noexcept { windowOpen = false; latched = false; frame = UINT32_MAX; }
    } worldDepthCamera;
    GPUParticlesMesh::NativeSurface::DepthResources surfaceDepth;
    GPUParticlesMesh::Geometry::Runtime geometry;
    GPUParticlesMesh::Atlas::Prepared atlas;
    std::shared_ptr<GPUParticlesMesh::Atlas::ColdCache> coldAtlasCache;
    std::vector<GPUParticlesMesh::Atlas::Prepared> constructionAtlases;
    winrt::com_ptr<ID3D11Query> constructionComplete;
    uint64_t constructionBytes = 0;
    std::map<uint32_t, std::unique_ptr<Buffer>> additiveLists;
    std::unique_ptr<Buffer> vertices, triangles, surfaces, draws, descriptorBuffer, additiveEntries;
    std::unique_ptr<ConstantBuffer> publication, lighting, legacyCross, legacyRibbon;
    std::map<uint32_t, winrt::com_ptr<ID3D11VertexShader>> vertexShaders;
    std::map<uint32_t, winrt::com_ptr<ID3D11PixelShader>> pixelShaders;
    bool opaqueRequested = false, opaqueFailureLogged = false;
    bool surfaceConstructionFailed = false;
    winrt::com_ptr<ID3D11Device> resourceDevice;
    winrt::com_ptr<ID3D11DeviceContext> resourceContext;
    winrt::com_ptr<ID3D11RasterizerState> rasterizer;
    winrt::com_ptr<ID3D11SamplerState> sampler;
    GPUParticlesMesh::FrozenPointInputs point;
    std::shared_ptr<GPUParticlesMesh::Integration::PointLedger> pointLedger;
    std::vector<bool> pointEmitterPBR;
    bool pointBudgetWarning = false, pointShadowBudgetWarning = false;
    uint32_t pointShadowFailureFrame=UINT32_MAX;
    struct SortPacket {uint32_t base=0,entries=0;std::unique_ptr<ConstantBuffer> emitter,output;};
    std::vector<SortPacket> sortPackets;
    bool sortPacketsReady=false;
    void (*beforeSortUpload)(uint32_t emitterIndex)=nullptr; // Optional failure checkpoint; never substitutes the real CB upload.
    uint32_t sortPacketsFrame=UINT32_MAX,sortPacketsAttempt=UINT32_MAX,groupsAttempt=UINT32_MAX;
    uint64_t sortOverlapBytes=0;
    winrt::com_ptr<ID3D11Query> sortRetirement;
    bool sortRetirementSubmitted=false;
    uint32_t bridgeEntries = 0, bridgeTriangles = 0;
    struct Retired { std::shared_ptr<GPUParticlesMeshMainRuntime> runtime; winrt::com_ptr<ID3D11Query> completion; };
    std::vector<Retired> retired;
    uint64_t ActualGpuBytes() const {
        const auto usage = loader.Usage();
        uint64_t bytes = (pointLedger ? pointLedger->Bytes() : 0) + mainAdditionalBytes + geometry.ResidentBytes() + sortResidentBytes + sortOverlapBytes + constructionBytes + usage.retainedBufferBytes + usage.stagingPeakBytes + (states ? states->AllocatedBytes() : 0) + (motion ? motion->AllocatedBytes() + 8192ull : 0);
        for (const auto* buffer : {vertices.get(),triangles.get(),surfaces.get(),draws.get(),descriptorBuffer.get(),additiveEntries.get()}) if(buffer){D3D11_BUFFER_DESC d{};buffer->resource->GetDesc(&d);bytes+=d.ByteWidth;}
        for (const auto& [index,buffer] : additiveLists) {D3D11_BUFFER_DESC d{};buffer->resource->GetDesc(&d);bytes+=d.ByteWidth;}
        for (const auto& texture : atlas.arrays) bytes += texture.bytes;
        for(const auto& packet:sortPackets)for(const auto* cb:{packet.emitter.get(),packet.output.get()})if(cb){D3D11_BUFFER_DESC desc{};cb->CB()->GetDesc(&desc);bytes+=desc.ByteWidth;}
        for (const auto* cb : {publication.get(),lighting.get(),legacyCross.get(),legacyRibbon.get()}) if(cb){D3D11_BUFFER_DESC d{};cb->CB()->GetDesc(&d);bytes+=d.ByteWidth;}
        bytes += surfaceDepth.OwnedBytes();
        if (worldDepthCamera.buffer) { D3D11_BUFFER_DESC d{}; worldDepthCamera.buffer->GetDesc(&d); bytes += d.ByteWidth; }
        if (surface) bytes += surface->AllocatedBytes();
        return bytes;
    }
    uint64_t RetainedCPUBytes(std::set<const GPUParticlesMesh::Integration::PointLedger*>& seen) const {
        uint64_t bytes=0;
        for(const auto& old:retired) {
            bytes+=old.runtime->loader.Usage().cpuBytes+old.runtime->AtlasCPUBytes()+old.runtime->loaded.capacity()*sizeof(std::shared_ptr<const GPUParticlesMesh::Asset::Data>)+old.runtime->admitted.capacity()/8+old.runtime->drawRows.capacity()*16+old.runtime->descriptors.capacity()*16+old.runtime->frameMetadata.capacity()*sizeof(GPUParticlesMesh::EmitterGpu)+old.runtime->sortPackets.capacity()*sizeof(SortPacket)+1024ull*old.runtime->drawRows.size();
            auto* ledger=old.runtime->pointLedger.get();if(ledger&&seen.insert(ledger).second)bytes+=ledger->CPUBytes();
            bytes+=old.runtime->RetainedCPUBytes(seen);
        }
        return bytes;
    }
    uint64_t RetainedCPUBytes() const {
        std::set<const GPUParticlesMesh::Integration::PointLedger*> seen;if(pointLedger)seen.insert(pointLedger.get());
        return RetainedCPUBytes(seen);
    }
    uint64_t RetainedBytes(std::set<const GPUParticlesMesh::Integration::PointLedger*>& seen,
        std::set<const GPUParticlesMesh::Atlas::ColdCache*>& seenAtlases) const {
        uint64_t bytes = 0;
        for (const auto& old : retired) {
            auto* ledger=old.runtime->pointLedger.get();
            bytes+=old.runtime->ActualGpuBytes();
            if(ledger && !seen.insert(ledger).second)bytes-=ledger->Bytes();
            auto* cache=old.runtime->coldAtlasCache.get();
            if(cache && old.runtime->atlas.gpuBytes>=cache->textureBytes && !seenAtlases.insert(cache).second)bytes-=std::min(bytes,cache->textureBytes);
            bytes+=old.runtime->RetainedBytes(seen,seenAtlases);
        }
        return bytes;
    }
    uint64_t RetainedBytes() const {
        std::set<const GPUParticlesMesh::Integration::PointLedger*> seen;
        std::set<const GPUParticlesMesh::Atlas::ColdCache*> seenAtlases;
        if(pointLedger)seen.insert(pointLedger.get());
        if(coldAtlasCache)seenAtlases.insert(coldAtlasCache.get());
        return RetainedBytes(seen,seenAtlases);
    }
    void PollRetired() {
        surfaceDepth.Poll();
        if(pointLedger)pointLedger->Poll();
        for (auto& old : retired) {
            old.runtime->PollRetired();
            auto* device=old.runtime->resourceDevice.get();auto* context=old.runtime->resourceContext.get();
            if (!device || !context || FAILED(device->GetDeviceRemovedReason()) || old.completion) continue;
            D3D11_QUERY_DESC description{D3D11_QUERY_EVENT, 0};
            DX::ThrowIfFailed(device->CreateQuery(&description, old.completion.put()));
            Util::SetResourceName(old.completion.get(), "GPUParticles::MeshRetirement");
            context->End(old.completion.get());
        }
        std::erase_if(retired, [&](auto& old) {
            if(!old.runtime->retired.empty())return false;
            auto* device=old.runtime->resourceDevice.get();auto* context=old.runtime->resourceContext.get();
            if(!device || !context || FAILED(device->GetDeviceRemovedReason()))return true;
            BOOL completed = FALSE; return old.completion && context->GetData(old.completion.get(), &completed, sizeof(completed), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && completed;
        });
    }

    /** @brief Counts host material-vector capacities and all independently owned path allocations. */
    static uint64_t InputBytes(const std::vector<GPUParticlesMesh::Atlas::SurfaceInput>& inputs) {
        uint64_t bytes = inputs.capacity() * sizeof(GPUParticlesMesh::Atlas::SurfaceInput) + 64;
        for (const auto& input : inputs) for (const auto& texture : input.textures) bytes += texture.path.capacity() + 65;
        return bytes;
    }
    uint64_t AtlasCPUBytes() const {
        uint64_t bytes = atlas.surfaces.capacity() * sizeof(GPUParticlesMesh::SurfaceGpu) + sizeof(atlas) + 64;
        for (const auto& old : constructionAtlases) bytes += old.surfaces.capacity() * sizeof(GPUParticlesMesh::SurfaceGpu) + sizeof(old) + 64;
        return bytes;
    }
    /** @brief Mesh private CB accounting uses exact legal 16B-aligned ByteWidth, not wrapper 64B rounding. */
    template<class T> static D3D11_BUFFER_DESC ExactConstants() {
        static_assert(sizeof(T)%16==0);auto desc=ConstantBufferDesc<T>();desc.ByteWidth=sizeof(T);return desc;
    }
    /** @brief Immutable structured input; checks wide byte counts before any narrowing. */
    template<class T> static std::unique_ptr<Buffer> Input(std::span<const T> input, const char* name)
    {
        if (input.empty() || input.size() > (1u << 27) || input.size_bytes() > UINT32_MAX)
            throw std::overflow_error("Mesh input buffer representation");
        D3D11_BUFFER_DESC description{};
        description.ByteWidth = static_cast<UINT>(input.size_bytes());
        description.StructureByteStride = sizeof(T);
        description.Usage = D3D11_USAGE_IMMUTABLE;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = input.data();
        auto buffer = std::make_unique<Buffer>(description, &initial, name);
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view.Buffer.NumElements = static_cast<UINT>(input.size());
        buffer->CreateSRV(view);
        return buffer;
    }
    /** @brief Dynamic structured input for unified static+dynamic per-instance descriptors. */
    template<class T> static std::unique_ptr<Buffer> DynamicInput(std::span<const T> input, const char* name)
    {
        if (input.empty() || input.size() > (1u << 27) || input.size_bytes() > UINT32_MAX)
            throw std::overflow_error("Mesh dynamic input buffer representation");
        D3D11_BUFFER_DESC description{};
        description.ByteWidth = static_cast<UINT>(input.size_bytes());
        description.StructureByteStride = sizeof(T);
        description.Usage = D3D11_USAGE_DYNAMIC;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = input.data();
        auto buffer = std::make_unique<Buffer>(description, &initial, name);
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view.Buffer.NumElements = static_cast<UINT>(input.size());
        buffer->CreateSRV(view);
        return buffer;
    }
    /** @brief Surface constants use linear factors; texture replacement is not multiplication by source constants. */
    static GPUParticlesMesh::Atlas::SurfaceInput Surface(const GPUParticlesMesh::Asset::MaterialSource& source,
        const GPUParticlesMesh::Surface& authored)
    {
        using namespace GPUParticlesMesh;
        Atlas::SurfaceInput result;
        result.constants = Integration::SurfaceConstants(source,authored);
        auto& c = result.constants;
        const Asset::TextureSource* textures[]{ &source.baseColorTexture, &source.opacityTexture, &source.emissionTexture,
            &source.normalTexture, &source.metallicTexture, &source.roughnessTexture, &source.ambientOcclusionTexture };
        for (size_t index = 0; index < 7; ++index)
            result.textures[index] = { textures[index]->path, textures[index]->colorSpace, index == 3 && authored.normalEncoding == NormalEncoding::BC5 };
        for (size_t index = 0; index < 4; ++index)
            if (!authored.textures[index].empty()) result.textures[index + 3].path = authored.textures[index];
        if (!result.textures[0].path.empty()) c.baseOpacity.x = c.baseOpacity.y = c.baseOpacity.z = 1;
        if (!result.textures[1].path.empty()) c.baseOpacity.w = 1;
        // Explicit emission strength has already been folded by the host; its texture factor is intentional.
        if (!result.textures[4].path.empty()) c.parameters.x = 1;
        if (!result.textures[5].path.empty()) c.parameters.y = 1;
        if (!result.textures[6].path.empty()) c.parameters.z = 1;
        return result;
    }
};
