// The production sampler's mip range.
//
// WHAT IS UNDER TEST
//
// The particle pass binds ONE sampler for the sprite array AND for the
// variance shadow map: GPUParticles::linearClampSampler, bound at s1 and
// aliased to LinearSampler in RenderPS.hlsl. The shadow map keeps its two
// cascades in two mip levels - mip 0 holds cascade 1 and mip 1 holds cascade 0
// (VolumetricShadows.cpp) - and the production reads them with
// SampleLevel(LinearSampler, uv, 1u - cascadeIndex).
//
// A sampler whose MaxLOD is zero clamps EVERY mip request to mip 0, so the
// cascade 0 reading took the cascade 1 moments: the two cascades' readings
// were swapped wherever cascade 0 was the one that mattered.
//
// The description is built in ONE place - Util::MakeLinearClampSamplerDesc -
// and the HOST includes that very header, so what the probe measures is the
// production's own sampler state and not a copy of it.
//
// The PRODUCTION include chain and the PRODUCTION sampling call are used as
// they are: Common/ShadowSampling.hlsli pulls in VolumetricShadows.hlsli, and
// the probe calls VolumetricShadows::SampleVSMCascade2D - the function the
// production's own 2D path calls.
//
// The shadow map's two mips hold maximally different moments - (0, 0), which
// the Chebyshev bound reads as fully occluded, and (1, 1), which it reads as
// fully lit - so the answer says WHICH MIP was read without the host having
// to repeat the bound's arithmetic.

#include "Common/SharedData.hlsli"

// The production sampler. The shared shadow sampling header reads the shadow
// map with a sampler called LinearSampler, and HLSL resolves a resource at
// its declaration, so the sampler has to exist before the header is included.
SamplerState LinearSampler : register(s0);

// The VOLUMETRIC_SHADOWS define is what the game compiles the particle pixel
// shader with when the volumetric shadows feature is loaded, and the shadow
// helper only exists behind it.
#define VOLUMETRIC_SHADOWS
#include "Common/ShadowSampling.hlsli"

// The light space position the cascades are sampled at. x and y are the map's
// UV and z is its depth.
cbuffer ProbeCB : register(b0)
{
	float4 LightSpacePosition;
};

struct VSOutput
{
	float4 position : SV_POSITION;
};

// An oversized triangle: the three corners (-1, -1), (3, -1) and (-1, 3)
// cover the whole [-1, 1] square, so the single pixel the probe renders is
// covered no matter where the pixel centre falls.
VSOutput mainVS(uint vertexID : SV_VertexID)
{
	VSOutput output;
	const float2 corner = float2(
		(vertexID == 2u) ? 3.0f : -1.0f,
		(vertexID == 1u) ? 3.0f : -1.0f);
	output.position = float4(corner, 0.0f, 1.0f);
	return output;
}

float4 mainPS(VSOutput input) : SV_TARGET0
{
	// The production's own single cascade sampling call, once per cascade.
	const float cascade0 = VolumetricShadows::SampleVSMCascade2D(0u, LightSpacePosition.xyz);
	const float cascade1 = VolumetricShadows::SampleVSMCascade2D(1u, LightSpacePosition.xyz);
	return float4(cascade0, cascade1, 0.0f, 0.0f);
}
