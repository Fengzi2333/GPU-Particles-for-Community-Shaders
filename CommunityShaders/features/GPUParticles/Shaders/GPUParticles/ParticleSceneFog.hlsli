#ifndef GPUPARTICLES_PARTICLE_SCENE_FOG_HLSLI
#define GPUPARTICLES_PARTICLE_SCENE_FOG_HLSLI

#if defined(EXP_HEIGHT_FOG)
#if defined(GPUPARTICLES_SCENE_VOLUMETRIC_FOG) && !defined(GPUPARTICLES_MESH_OPAQUE)
// Leave Mesh's cubemap lighting on its existing sampler. The fog lookup alone
// uses the particle pass's explicitly bound linear-clamp sampler (s1).
#if defined(DYNAMIC_CUBEMAPS)
#include "DynamicCubemaps/DynamicCubemaps.hlsli"
#endif
#define SampColorSampler GPUParticles_MaterialSampler
#include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#undef SampColorSampler
#else
#include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#endif
#endif

// Only for enabled EHF. A null t19 lets CS use the full analytical ray.
// The scene below this pass already contains fog scattering; use opacity
// only, as a fade on both the premultiplied radiance and display coverage.
float GPUParticles_SceneFogTransmittance(float3 positionRelative, float3 eye)
{
#if defined(EXP_HEIGHT_FOG)
#if defined(GPUPARTICLES_SCENE_VOLUMETRIC_FOG) && !defined(GPUPARTICLES_MESH_OPAQUE)
	return 1.0f - ExponentialHeightFog::GetExponentialHeightFog(positionRelative, eye, 1.0f.xxx).w;
#else
	return 1.0f - ExponentialHeightFog::GetExponentialHeightFogNoVolumetric(positionRelative, eye, 1.0f.xxx).w;
#endif
#else
	return 1.0f;
#endif
}

#endif
