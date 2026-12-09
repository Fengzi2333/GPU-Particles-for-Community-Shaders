#pragma once
#include "ParticleLightingSources.h"
#include <cstdint>

namespace GPUParticlesMesh
{
    /** @brief CPU mirror of MeshRender.hlsli b4; complete identities, never hash-only. */
    struct alignas(16) DrawPublication
    {
        std::array<uint32_t, 4> publication{};
        std::array<uint32_t, 4> main{};
        std::array<uint32_t, 4> expected{};
        std::array<uint32_t, 4> control{};
    };
    static_assert(sizeof(DrawPublication) == 64);
    /** @brief CPU mirror of MeshSurfaceLighting.hlsli b8. Upload before binding this draw. */
    // D3D11 uploads 16 bytes from any CPU address; no over-alignment is required.
    // Keep draw-scoped aggregate members naturally aligned without hidden padding.
    struct LightingPublication
    {
        uint32_t flags = 0, frame = 0, environmentGeneration = 0, reserved = 0;
    };
    static_assert(sizeof(LightingPublication) == 16);

    /** @brief Strong refs to the exact point upload used by UpdatePointLighting this frame. */
    struct FrozenPointInputs
    {
        Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
        // lights, list, grid, shadows, rooms, shadow texture, extraLights, totalCount, owners.
        std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 9> resources;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
        uint32_t frame = 0;
        bool uploaded = false;
    };
    /** @brief Draw-scoped refs; includes null views so no previous pass is accidentally consumed. */
    struct MeshPixelInputs
    {
        ParticleLighting::PixelInputs common;
        FrozenPointInputs point;
        std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> specular;
        LightingPublication publication;
    };
    /** @brief Capture actual producers at pixel consumption; never reads arbitrary t30/t31 state. */
    MeshPixelInputs CaptureMeshPixelInputs(ID3D11DeviceContext* context, ParticleLighting::Frame& frame,
        const FrozenPointInputs& point);

    /** @brief Bind/restore Mesh-owned point/cubemap slots. Parent binds b8 from publication explicitly. */
    class MeshPixelBindings
    {
    public:
        /** @brief Borrow the existing neutral sampler only when point authorization supplied none. */
        MeshPixelBindings(ID3D11DeviceContext* context, const MeshPixelInputs& inputs, ID3D11SamplerState* neutralPointSampler);
        ~MeshPixelBindings();
        MeshPixelBindings(const MeshPixelBindings&) = delete;
        MeshPixelBindings& operator=(const MeshPixelBindings&) = delete;
    private:
        void Bind(const MeshPixelInputs& inputs, ID3D11SamplerState* neutralPointSampler = nullptr) noexcept;
        ID3D11DeviceContext* context_;
        ParticleLighting::PixelBindings common_;
        MeshPixelInputs saved_;
    };
}
