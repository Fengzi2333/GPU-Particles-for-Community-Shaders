#pragma once

#include "GPUParticlesMeshGpu.h"
#include "../Buffer.h"
#include "ParticleLightingFrame.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace GPUParticlesMesh::NativeSurface
{
    /** @brief Allows untextured constants, but validates every texture slice the native source can sample before depth submission. */
    inline bool MaterialTextureBindingsReady(std::span<const SurfaceGpu> surfaces,
        const std::array<uint32_t, 7>& sliceCounts,
        const std::array<ID3D11ShaderResourceView*, 7>& views, std::string& error)
    {
        error.clear();
        if (surfaces.empty()) {
            error = "Native surface material table unavailable";
            return false;
        }
        constexpr std::array<const char*, 7> names{"base", "opacity", "emission", "normal", "metallic", "roughness", "occlusion"};
        for (const auto& surface : surfaces) {
            // MeshReadSurface never samples continuous opacity for explicit Opaque.
            // All other UINT32_MAX selectors take the shader's existing constant/neutral path.
            const std::array<uint32_t, 7> slices{surface.textures0.x, UINT32_MAX, surface.textures0.z,
                surface.textures0.w, surface.textures1.x, surface.textures1.y, surface.textures1.z};
            for (size_t kind = 0; kind < slices.size(); ++kind) {
                if (slices[kind] == UINT32_MAX) continue;
                if (!views[kind] || slices[kind] >= sliceCounts[kind]) {
                    error = std::string("Native surface ") + names[kind] + " texture array unavailable or slice out of range";
                    return false;
                }
            }
        }
        return true;
    }

    /** @brief Explicit source permissions; mirrors MeshSurfaceTerms, never material mode or inferred RGB. */
    enum Term : uint32_t
    {
        Sun = 1, Ambient = 2, Point = 4, ShadowMask = 8, ScreenShadow = 16,
        VarianceShadow = 32, WorldShadow = 64, Skylight = 128, DiffuseIBL = 256,
        Volume = 512, Clustered = 1024, SunFog = 2048
    };
    /** @brief PS b9 / VS b9; raw render frame and simulation tick remain distinct. */
    struct Publication
    {
        uint32_t simulationFrame = 0, renderFrame = 0, ready = 0, terms = 0;
    };
    static_assert(sizeof(Publication) == 16 && offsetof(Publication, renderFrame) == 4 && offsetof(Publication, terms) == 12);

    /** @brief Complete native Lighting PS b0; no field is inherited from a preceding object. */
    struct TechniqueConstants
    {
        Float4 fogColor;
        Float4 colourOutputClamp;
        Float4 pixelPositionOffset;
    };
    static_assert(sizeof(TechniqueConstants) == 48 && offsetof(TechniqueConstants, pixelPositionOffset) == 32);
    /** @brief Native non-landscape PBR b1 span; source materials are supplied through t110, not PBR JSON hooks. */
    struct MaterialConstants
    {
        Float4 landscapeTextureParameters;
        Float4 tint{1, 1, 1, 1};
        Float4 environmentMap;
        Float4 parallaxOcclusion;
        Float4 specular;
        Float4 sparkle;
        Float4 multiLayerParallax;
        Float4 lightingEffect;
        Float4 imageBasedLighting;
        std::array<Float4, 5> unusedLandscape;
        Float4 characterLight;
        UInt4 pbrFlagsAndParameters;
        Float4 subsurface;
        Float4 materialObjectScale{1, 1, 1, 0};
    };
    static_assert(sizeof(MaterialConstants) == 288);
    static_assert(offsetof(MaterialConstants, characterLight) == 224 && offsetof(MaterialConstants, pbrFlagsAndParameters) == 240);
    static_assert(offsetof(MaterialConstants, subsurface) == 256 && offsetof(MaterialConstants, materialObjectScale) == 272);
    /** @brief Native b2 span; surface source has its own stable world data and explicit neutral object-light identity. */
    struct GeometryConstants
    {
        Float4 directionalLightDirection;
        Float4 directionalLightColor;
        Float4 shadowLightMaskSelect;
        Float4 material{1, 1, 1, 0};
        Float4 alphaReferenceAndEmission;
        Float4 unused;
        Float4 projectedUV;
        Float4 screenSpaceReflection;
        Float4 worldMapOverlay;
        Float4 projectedUV2;
        Float4 projectedUV3;
        std::array<Float4, 3> directionalAmbient;
        Float4 ambientSpecularTint;
        std::array<Float4, 7> pointLightPosition;
        std::array<Float4, 7> pointLightColor;
        Float4 lightAndShadowCount;
    };
    static_assert(sizeof(GeometryConstants) == 480);
    static_assert(offsetof(GeometryConstants, material) == 48 && offsetof(GeometryConstants, directionalAmbient) == 176);
    static_assert(offsetof(GeometryConstants, pointLightPosition) == 240 && offsetof(GeometryConstants, pointLightColor) == 352);
    static_assert(offsetof(GeometryConstants, lightAndShadowCount) == 464);

    /** @brief Frozen, original-emitter submission. All uploads precede the first main-depth write. */
    struct Packet
    {
        uint32_t emitterIndex = 0, instances = 0;
        bool sceneDepth = true;
        std::unique_ptr<ConstantBuffer> emitter, geometryPublication;
        winrt::com_ptr<ID3D11ShaderResourceView> entries;
    };
    /** @brief Native input snapshots and immutable draw packets, owned by one matched Mesh generation. */
    struct State
    {
        std::vector<Packet> packets;
        std::vector<Packet> dynamicPackets;
        std::vector<std::unique_ptr<StructuredBuffer>> dynamicEntryBuffers;
        std::vector<uint32_t> dynamicEntryCapacities;
        uint32_t activeDynamicPackets = 0;
        std::unique_ptr<ConstantBuffer> technique, material, geometry, permutation, emission;
        std::unique_ptr<ConstantBuffer> source, neutralSource, offSource, strictLights;
        winrt::com_ptr<ID3D11Buffer> camera, shared, features, nativeTechniqueSnapshot;
        std::array<uint64_t, 4> receiverGeneration{};
        std::array<float, 180> receiverCamera{}; // Exact canonical 720B CPU mirror, frozen with receiver depth.
        ID3D11Buffer* cameraSource = nullptr;
        ID3D11Buffer* sharedSource = nullptr;
        ID3D11Buffer* featureSource = nullptr; // Address tokens only; each live source is revalidated before a GPU copy.
        winrt::com_ptr<ID3D11VertexShader> vertex;
        winrt::com_ptr<ID3D11PixelShader> pixel, depthPixel, coveragePixel;
        winrt::com_ptr<ID3D11ShaderResourceView> materials;
        std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 128> pixelResources;
        std::array<winrt::com_ptr<ID3D11SamplerState>, 16> pixelSamplers;
        std::array<winrt::com_ptr<ID3D11RenderTargetView>, 8> targets;
        winrt::com_ptr<ID3D11DepthStencilView> mainDepth;
        winrt::com_ptr<ID3D11Buffer> volumeConstants, pointConstants;
        uint64_t featureKey = 0, pointGeneration = 0;
        ParticleLighting::TermState pointVerdict, localShadowVerdict;
        ID3D11ShaderResourceView* centerPointResult = nullptr; // Address identity only; the live point owner supplies the returned view.
        bool pointCached = false, optionalFailureLogged = false, nativeShadowWarning = false;
        uint32_t attemptedFrame = 0, frame = 0, fallbackTerms = 0;
        bool attempted = false, prepared = false, submittedDepth = false, consumed = false;
        bool hasOff = false, offDepthPrepared = false, earlyDepthPublished = false, nativeShadowAuthorized = false;
        D3D11_VIEWPORT viewport{};
        /** @brief Do not extend engine/L4/point producer allocation lifetimes beyond this draw window. */
        void ReleaseBorrowedInputs() noexcept
        {
            for (size_t slot = 0; slot < pixelResources.size(); ++slot)
                if (slot < 110 || slot > 117) pixelResources[slot] = nullptr;
            for (auto& sampler : pixelSamplers) sampler = nullptr;
            for (auto& target : targets) target = nullptr;
            mainDepth = nullptr; volumeConstants = nullptr; pointConstants = nullptr;
        }
        /** @brief Present cancels only CPU publication/borrowed refs, never recreates buffers or recompiles. */
        void EndFrame() noexcept
        {
            ReleaseBorrowedInputs(); prepared = false; pointCached = false; centerPointResult = nullptr;
            nativeShadowAuthorized = offDepthPrepared = earlyDepthPublished = false;
            activeDynamicPackets = 0;
        }
        /** @brief Complete new CB ByteWidths and nominal stage objects; external shared targets are charged once by the parent. */
        uint64_t AllocatedBytes() const noexcept
        {
            uint64_t bytes = 0;
            for (const auto* constants : {technique.get(), material.get(), geometry.get(), permutation.get(), emission.get(),
                source.get(), neutralSource.get(), offSource.get(), strictLights.get()}) {
                if (!constants) continue;
                D3D11_BUFFER_DESC desc{}; constants->CB()->GetDesc(&desc); bytes += desc.ByteWidth;
            }
            for (const auto& packet : packets) for (const auto* constants : {packet.emitter.get(), packet.geometryPublication.get()}) {
                if (!constants) continue;
                D3D11_BUFFER_DESC desc{}; constants->CB()->GetDesc(&desc); bytes += desc.ByteWidth;
            }
            for (const auto& packet : dynamicPackets) for (const auto* constants : {packet.emitter.get(), packet.geometryPublication.get()}) {
                if (!constants) continue;
                D3D11_BUFFER_DESC desc{}; constants->CB()->GetDesc(&desc); bytes += desc.ByteWidth;
            }
            for (const uint32_t cap : dynamicEntryCapacities) {
                bytes += uint64_t(cap) * sizeof(uint32_t);
            }
            for (auto* buffer : {camera.get(), shared.get(), features.get(), nativeTechniqueSnapshot.get()}) {
                if (!buffer) continue;
                D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc); bytes += desc.ByteWidth;
            }
            bytes += (vertex ? 4096ull : 0) + (pixel ? 4096ull : 0) + (depthPixel ? 4096ull : 0) + (coveragePixel ? 4096ull : 0);
            return bytes;
        }
    };

    /** @brief Exact-width native source CB; ConstantBufferDesc otherwise rounds small blocks to 64 bytes. */
    template<class T> D3D11_BUFFER_DESC ConstantsDescription()
    {
        static_assert(sizeof(T) % 16 == 0);
        auto description = ConstantBufferDesc<T>();
        description.ByteWidth = static_cast<UINT>(sizeof(T));
        return description;
    }
}
