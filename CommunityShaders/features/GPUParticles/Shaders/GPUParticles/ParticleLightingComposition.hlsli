#ifndef __GPUPARTICLES_PARTICLELIGHTINGCOMPOSITION_HLSLI__
#define __GPUPARTICLES_PARTICLELIGHTINGCOMPOSITION_HLSLI__

// Background SSGI is not particle-local; keep its contribution disabled.
static const float GPUParticles_SsgiIndirectWeight = 0.0f;

struct ParticleLightingTerms
{
	float3 ambient;
	float3 directional;
	float shadow;
	float shadowStrength;
	float3 indirect;
	// Remaining SH visibility, or 1 after IBL applies mode-specific occlusion.
	float probeVisibility;
};

// Shared by production composition and shadow diagnostics.
float GPUParticles_ShadowFactor(ParticleLightingTerms a_terms)
{
	return lerp(1.0f, a_terms.shadow, saturate(a_terms.shadowStrength));
}

// Directional shadow never attenuates ambient or indirect illumination.
float3 GPUParticles_LightingFactor(ParticleLightingTerms a_terms)
{
	const float3 directional = a_terms.directional * GPUParticles_ShadowFactor(a_terms);
	return a_terms.ambient * a_terms.probeVisibility
		+ directional
		+ a_terms.indirect * GPUParticles_SsgiIndirectWeight;
}

// Per-global-slot compute illumination is additive before material response.
float3 GPUParticles_LightingFactor(ParticleLightingTerms a_terms, float3 a_pointLighting)
{
	return GPUParticles_LightingFactor(a_terms) + a_pointLighting;
}

// Apply Lit/Emissive to RGB only, preserving coverage and premultiplication.
float4 GPUParticles_ApplyLighting(float4 a_material, float3 a_lighting, float a_litAmount, float a_emissive)
{
	const float3 factor = lerp(float3(1.0f, 1.0f, 1.0f), a_lighting, saturate(a_litAmount));
	a_material.rgb *= (factor + a_emissive);
	return a_material;
}

#endif  // __GPUPARTICLES_PARTICLELIGHTINGCOMPOSITION_HLSLI__
