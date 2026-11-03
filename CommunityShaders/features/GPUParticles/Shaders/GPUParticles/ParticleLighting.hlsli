#ifndef __GPUPARTICLES_PARTICLELIGHTING_HLSLI__
#define __GPUPARTICLES_PARTICLELIGHTING_HLSLI__

#include "GPUParticles/ParticleLightingComposition.hlsli"
#include "GPUParticles/ParticleAmbientLighting.hlsli"
#include "GPUParticles/ParticleDirectionalLighting.hlsli"

// Preserve the public PS/probe entry point; each evaluator owns its scene inputs.
ParticleLightingTerms GPUParticles_GatherLightingTerms(
	float3 a_particleCenterWS,
	float3 a_cameraWS,
	float2 a_pixelCoord,
	float a_shadowStrength)
{
	ParticleLightingTerms terms;
	GPUParticles_EvaluateAmbientLighting(a_particleCenterWS, a_cameraWS, terms.ambient, terms.probeVisibility);
	terms.directional = GPUParticles_EvaluateDirectionalLighting();
	terms.shadowStrength = saturate(a_shadowStrength);
	terms.shadow = GPUParticles_EvaluateDirectionalShadow(a_particleCenterWS, terms.shadowStrength);
	terms.indirect = GPUParticles_EvaluateIndirectLighting(a_pixelCoord);
	return terms;
}

#endif  // __GPUPARTICLES_PARTICLELIGHTING_HLSLI__
