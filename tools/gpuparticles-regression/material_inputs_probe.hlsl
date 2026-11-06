#define GPUPARTICLES_MATERIAL_SAMPLE(tex, coordinates) tex.SampleLevel(GPUParticles_MaterialSampler, coordinates, 0)
#include "GPUParticles/MaterialInputs.hlsli"
cbuffer Parameters : register(b0)
{
	float4 baseOpacity;
	float4 emissionStrength;
	float4 depthSources;
	uint4 indices;
	float4 lightingLife;
	float4 controls;  // lit, display fade, global texture color, unused
	float4 emitterColor;
	float4 prepared;
};
RWStructuredBuffer<float4> result : register(u0);
[numthreads(1, 1, 1)] void main() {
	GPUParticlesMaterialInputs m = GPUParticles_SampleMaterial(baseOpacity, emissionStrength, depthSources.x, indices, float2(.5, .5), emitterColor, controls.z != 0, (uint)depthSources.y, prepared);
	result[0] = GPUParticles_ComposeMaterialInputs(m, lightingLife.xyz, controls.x, lightingLife.w);
	result[1] = float4(m.baseColor, m.opacity);
	result[2] = float4(m.emission, m.opticalDepth);
	result[3] = result[0] * controls.y;
	result[4] = float4(GPUParticles_LiveOpticalDepth(m, lightingLife.w), 0, 0, 0);
}
