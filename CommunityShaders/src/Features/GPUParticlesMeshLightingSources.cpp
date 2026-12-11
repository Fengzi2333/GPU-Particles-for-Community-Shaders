#include "PCH.h"
#include "GPUParticlesMeshLightingSources.h"
#include "DynamicCubemaps.h"
#include "LightLimitFix.h"
#include <stdexcept>

namespace GPUParticlesMesh
{
    MeshPixelInputs CaptureMeshPixelInputs(ID3D11DeviceContext* context, ParticleLighting::Frame& frame,
        const FrozenPointInputs& point)
    {
        MeshPixelInputs inputs;
        inputs.publication.frame = frame.frame;
        if (!context) return inputs;
        inputs.common = ParticleLighting::CapturePixelInputs(context, frame);
        const bool shared = std::all_of(inputs.common.constants.begin(), inputs.common.constants.end(),
            [](const auto& buffer) { return buffer != nullptr; });
        if (shared) inputs.publication.flags |= 1;
        if (inputs.common.resources[4] && inputs.common.resources[5]) inputs.publication.flags |= 2;
        if (inputs.common.resources[3]) inputs.publication.flags |= 4;
        const auto specular = globals::features::dynamicCubemaps.GetParticleSpecularResources();
        inputs.publication.environmentGeneration = specular.generation;
        if (shared && specular.complete) {
            inputs.specular[0] = specular.views[0].get();
            inputs.specular[1] = specular.views[1].get();
            inputs.publication.flags |= 8;
        }
        const auto& snapshot = globals::features::lightLimitFix.particleSnapshot;
        if (shared && point.uploaded && point.frame == frame.frame && globals::features::lightLimitFix.loaded &&
            snapshot.publication.Ready(frame.frame, LightLimitFix::MAX_LIGHTS) && point.constants && point.sampler &&
            point.resources[0] && point.resources[1] && point.resources[2] && point.resources[4] &&
            point.resources[6] && point.resources[7]) {
            inputs.point = point;
            inputs.publication.flags |= 16;
        }
        return inputs;
    }

    MeshPixelBindings::MeshPixelBindings(ID3D11DeviceContext* context, const MeshPixelInputs& inputs, ID3D11SamplerState* neutralPointSampler) :
        context_(context), common_(context, inputs.common)
    {
        // A failed constructor restores common_ by RAII before any point slot is touched.
        if (!inputs.point.sampler && !neutralPointSampler)
            throw std::invalid_argument("Mesh point sampler unavailable");
        context_->PSGetConstantBuffers(7, 1, saved_.point.constants.GetAddressOf());
        context_->PSGetSamplers(3, 1, saved_.point.sampler.GetAddressOf());
        for (UINT index = 0; index < 9; ++index)
            context_->PSGetShaderResources(60 + index, 1, saved_.point.resources[index].GetAddressOf());
        for (UINT index = 0; index < 2; ++index)
            context_->PSGetShaderResources(30 + index, 1, saved_.specular[index].GetAddressOf());
        Bind(inputs, neutralPointSampler);
    }
    MeshPixelBindings::~MeshPixelBindings() { Bind(saved_); }
    void MeshPixelBindings::Bind(const MeshPixelInputs& inputs, ID3D11SamplerState* neutralPointSampler) noexcept
    {
        auto* constants = inputs.point.constants.Get();
        context_->PSSetConstantBuffers(7, 1, &constants);
        auto* sampler = inputs.point.sampler ? inputs.point.sampler.Get() : neutralPointSampler;
        context_->PSSetSamplers(3, 1, &sampler);
        for (UINT index = 0; index < 9; ++index) {
            auto* view = inputs.point.resources[index].Get();
            context_->PSSetShaderResources(60 + index, 1, &view);
        }
        for (UINT index = 0; index < 2; ++index) {
            auto* view = inputs.specular[index].Get();
            context_->PSSetShaderResources(30 + index, 1, &view);
        }
    }
}
