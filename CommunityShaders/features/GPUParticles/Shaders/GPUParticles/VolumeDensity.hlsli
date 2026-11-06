#ifndef GPUPARTICLES_VOLUME_DENSITY
#define GPUPARTICLES_VOLUME_DENSITY
// Include after GPUParticles.hlsli and MaterialInputs.hlsli; callers own sampling overrides.
#include "GPUParticles/VolumeCommon.hlsli"
#include "GPUParticles/VolumeIntegration.hlsli"

// ray is a unit WORLD direction. Never normalize after the affine transform:
// intersection parameters remain world distance even with shear/nonuniform scale.
bool GPUParticles_PhysicalVolumeInterval(ParticleData p, EmitterRenderData r,
 GPUParticlesVolumeMetadata m, float3 originWS, float3 ray,
 out float entry, out float exit, out float lengthReference)
{
 entry=exit=lengthReference=0;
 if(p.maxLife<=0 || p.life>=p.maxLife || p.life<0) return false;
 lengthReference=GPUParticles_SampleCurve4(r.sizeKeys,p.life/p.maxLife).x*p.size;
 if(!(lengthReference>0) || !GPUParticles_VolumeFinite(lengthReference)) return false;
 float3 origin=mul(float4((originWS-p.position)/lengthReference,1),m.normalizedWorldToUVW).xyz;
 float3 direction=mul(float4(ray/lengthReference,0),m.normalizedWorldToUVW).xyz;
 return GPUParticles_VolumeRayBox(origin,direction,0.0f.xxx,1.0f.xxx,entry,exit);
}
float3 GPUParticles_VolumeUVW(float3 world, ParticleData p, float lengthReference, GPUParticlesVolumeMetadata m)
{
 return mul(float4((world-p.position)/lengthReference,1),m.normalizedWorldToUVW).xyz;
}
float3 GPUParticles_VolumeAtlasUVW(float3 uvw, GPUParticlesVolumeMetadata m)
{
 // Clamp inside this asset's voxel centers; filtering cannot import adjacent assets.
 float3 sampleUVW=clamp(uvw,.5f/m.dimensions.xyz,1-.5f/m.dimensions.xyz);
 return m.atlasOffset.xyz+sampleUVW*m.atlasScale.xyz;
}
float GPUParticles_PhysicalVolumeSigma(float density, GPUParticlesMaterialInputs material, float tintAlpha, float lengthReference)
{
 // Physical extinction has no display opacity, fog, near fade, camera depth or lighting.
 return max(0,density)*max(0,GPUParticles_LiveOpticalDepth(material,tintAlpha))/lengthReference;
}
#endif
