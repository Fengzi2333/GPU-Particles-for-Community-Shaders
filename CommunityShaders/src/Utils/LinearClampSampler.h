#pragma once
#include <d3d11.h>

namespace Util
{
	/**
	 * @brief The description of the linear clamp sampler the particle pass binds.
	 * @details One sampler serves BOTH the sprite array and the variance shadow map
	 * (GPUParticles::linearClampSampler, bound at s1 and aliased to LinearSampler in
	 * RenderPS.hlsl). The shadow map keeps its two cascades in two mip levels - mip 0
	 * holds cascade 1 and mip 1 holds cascade 0 - and the production reads them with
	 * SampleLevel(LinearSampler, uv, 1u - cascadeIndex), so the state has to be able
	 * to address every mip.
	 *
	 * The description lives here and not in the feature so that the offline
	 * regression probe can build the very same state: what the probe measures is
	 * then the production's own sampler, not a copy of it
	 * (tools/gpuparticles-regression/shadow_sampler_probe.cpp).
	 *
	 * The LOD RANGE is the whole point of this description. A sampler whose
	 * MaxLOD is zero - which is what a zero initialised description leaves
	 * behind - clamps EVERY mip request to mip 0, and the shadow map's cascade 0
	 * lives in mip 1. The cascade 0 reading therefore took the cascade 1
	 * moments, and the shadow at a point changed with the camera. The range
	 * below is the full legal one, so a mip request is answered with the mip it
	 * asks for.
	 *
	 * @return The description, ready for ID3D11Device::CreateSamplerState.
	 */
	inline D3D11_SAMPLER_DESC MakeLinearClampSamplerDesc()
	{
		D3D11_SAMPLER_DESC desc{};
		desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.MipLODBias = 0.0f;
		desc.MaxAnisotropy = 1;
		desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
		desc.MinLOD = 0.0f;
		desc.MaxLOD = D3D11_FLOAT32_MAX;
		return desc;
	}
}
