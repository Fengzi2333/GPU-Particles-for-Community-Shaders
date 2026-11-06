#ifndef __GPUPARTICLES_PARTICLEDIRECTIONALLIGHTING_HLSLI__
#define __GPUPARTICLES_PARTICLEDIRECTIONALLIGHTING_HLSLI__

#include "Common/Color.hlsli"
#include "Common/ShadowSampling.hlsli"

// Match opaque diffuse normalization; ENABLE_LL is a runtime switch.
float GPUParticles_DirectionalLightScale()
{
	return Color::VanillaNormalization();
}

// Evaluate the directional color without a billboard-dependent N dot L.
float3 GPUParticles_EvaluateDirectionalLighting()
{
	return ShadowSampling::GetDirectionalLighting() * GPUParticles_DirectionalLightScale();
}

// Sample at the particle center using the existing shadow camera-relative space.
float GPUParticles_EvaluateDirectionalShadow(float3 a_particleCenterWS, float a_shadowStrength)
{
	float shadow = 1.0f;
	if (a_shadowStrength > 0.0f) {
		float detailedShadow = 1.0f;
		const float3 positionRelative = a_particleCenterWS - FrameBuffer::CameraPosAdjust.xyz;
		shadow = ShadowSampling::GetLightingShadow(positionRelative, detailedShadow);
		shadow *= GPUParticlesTransmittanceAtWorldPosition(a_particleCenterWS);
	}
	return shadow;
}

#endif  // __GPUPARTICLES_PARTICLEDIRECTIONALLIGHTING_HLSLI__
