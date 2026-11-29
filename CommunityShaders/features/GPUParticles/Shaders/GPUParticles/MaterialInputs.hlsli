#ifndef GPUPARTICLES_MATERIAL_INPUTS
#define GPUPARTICLES_MATERIAL_INPUTS
Texture2DArray<float4> materialBaseColorTextures : register(t20);
Texture2DArray<float4> materialOpacityTextures : register(t21);
Texture2DArray<float4> materialOpticalDepthTextures : register(t22);
Texture2DArray<float4> materialEmissionTextures : register(t23);
#ifndef GPUPARTICLES_MATERIAL_SAMPLER
#	define GPUPARTICLES_MATERIAL_SAMPLER
SamplerState GPUParticles_MaterialSampler : register(s1);
#endif
#ifndef GPUPARTICLES_MATERIAL_SAMPLE
#	define GPUPARTICLES_MATERIAL_SAMPLE(tex, coordinates) tex.Sample(GPUParticles_MaterialSampler, coordinates)
#endif
static const uint MATERIAL_EMITTER_CURVE = 1u;
static const uint MATERIAL_EMISSION_CONSTANT = 2u;
static const uint MATERIAL_EMISSION_TEXTURE = 4u;
static const uint MATERIAL_PREPARED_BASE = 8u;
static const uint MATERIAL_PREPARED_OPACITY = 16u;
static const uint MATERIAL_RADIAL_OPACITY = 32u;
struct GPUParticlesMaterialInputs
{
	float3 baseColor;
	float opacity;
	float3 emission;
	float opticalDepth;
};
// No threshold: reapplying the SAME old alpha preserves even very faint prepared edges.
float3 GPUParticles_DecodePreparedColor(float4 prepared) { return prepared.a > 0 ? prepared.rgb / prepared.a : 0.0f.xxx; }
float3 GPUParticles_FiniteProduct(float3 a, float3 b)
{
	const float maximum = 3.402823466e38f;
	return min(max(a, 0.0f.xxx), maximum.xxx / max(b, 1.0f.xxx)) * max(b, 0.0f.xxx);
}
GPUParticlesMaterialInputs GPUParticles_SampleMaterial(float4 baseOpacity, float4 emissionStrength, float opticalDepth, uint4 indices, float2 uv, float4 emitterColor, bool textureColor, uint sources, float4 prepared
#ifdef GPUPARTICLES_RIBBON_RENDER
, bool ribbonTile, float2 uvDx, float2 uvDy
#endif
)
{
	GPUParticlesMaterialInputs m;
	m.baseColor = (sources & MATERIAL_EMITTER_CURVE) != 0 ? emitterColor.rgb : baseOpacity.rgb;
	if (textureColor) {
		if (indices.x != 0xFFFFFFFFu)
			m.baseColor = GPUPARTICLES_MATERIAL_SAMPLE(materialBaseColorTextures, float3(uv, indices.x)).rgb;
		else if ((sources & MATERIAL_PREPARED_BASE) != 0)
			m.baseColor = GPUParticles_DecodePreparedColor(prepared);
	}
	m.opacity = baseOpacity.a;
	if (indices.y != 0xFFFFFFFFu)
		m.opacity = GPUPARTICLES_MATERIAL_SAMPLE(materialOpacityTextures, float3(uv, indices.y)).r;
	else if ((sources & MATERIAL_PREPARED_OPACITY) != 0)
		m.opacity = prepared.a;
	else if ((sources & MATERIAL_RADIAL_OPACITY) != 0) {
#ifdef GPUPARTICLES_RIBBON_RENDER
		const float2 p = float2(ribbonTile ? frac(uv.x) : uv.x, uv.y) * 2 - 1;
#else
		const float2 p = uv * 2 - 1;
#endif
		const float f = saturate(1 - dot(p, p));
		m.opacity = f * f;
	}
	m.opticalDepth = opticalDepth;
	if (indices.z != 0xFFFFFFFFu)
		m.opticalDepth = GPUPARTICLES_MATERIAL_SAMPLE(materialOpticalDepthTextures, float3(uv, indices.z)).r;
	float3 emissionColor = (sources & MATERIAL_EMISSION_CONSTANT) != 0 ? emissionStrength.rgb : m.baseColor;
	if ((sources & MATERIAL_EMISSION_TEXTURE) != 0 && indices.w != 0xFFFFFFFFu)
		emissionColor = GPUPARTICLES_MATERIAL_SAMPLE(materialEmissionTextures, float3(uv, indices.w)).rgb;
	m.emission = GPUParticles_FiniteProduct(emissionColor, emissionStrength.aaa);
	return m;
}
float4 GPUParticles_ComposeMaterialInputs(GPUParticlesMaterialInputs m, float3 sceneLighting, float lit, float lifeAlpha)
{
	const float coverage = saturate(m.opacity) * saturate(lifeAlpha);
	const float maximum = 3.402823466e38f;
	const float3 scattered = GPUParticles_FiniteProduct(m.baseColor, lerp(1.0f.xxx, clamp(sceneLighting, 0.0f.xxx, maximum.xxx), saturate(lit)));
	return float4((min(scattered, maximum.xxx - m.emission) + m.emission) * coverage, coverage);
}
// Data contract only; no scene-shadow production is implied.
float GPUParticles_LiveOpticalDepth(GPUParticlesMaterialInputs m, float lifeAlpha) { return m.opticalDepth * saturate(lifeAlpha); }
#endif
