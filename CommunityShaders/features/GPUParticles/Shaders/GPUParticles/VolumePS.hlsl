#include "Common/SharedData.hlsli"
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/VolumeCommon.hlsli"
#include "GPUParticles/VolumeIntegration.hlsli"
// Ray marching has no screen-space derivatives; fixed source-index LOD 0.
#define GPUPARTICLES_MATERIAL_SAMPLE(tex, coordinates) tex.SampleLevel(GPUParticles_MaterialSampler, coordinates, 0)
#include "GPUParticles/MaterialInputs.hlsli"
#include "GPUParticles/VolumeDensity.hlsli"
SamplerState SampColorSampler : register(s0);
#define LinearSampler GPUParticles_MaterialSampler
#include "GPUParticles/ParticleLighting.hlsli"
#undef LinearSampler
#include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
StructuredBuffer<ParticleData> volumeParticles : register(t0);
StructuredBuffer<EmitterRenderData> emitterRenderData : register(t1);
StructuredBuffer<GPUParticlesVolumeMetadata> volumeMetadata : register(t2);
Texture3D<float> volumeDensity : register(t3);
Texture2DArray<float4> volumePreparedTextures : register(t16);
Texture2D<float> volumeDepth : register(t17);
StructuredBuffer<float4> volumePointLighting : register(t4);
// The exact affine intersection is evaluated in asset index-normalized space.
// Directions MUST NOT be normalized after the affine transform: t is world distance.
bool VolumeInterval(ParticleData p, EmitterRenderData r, GPUParticlesVolumeMetadata m,
 float3 ray, float nearT, float depthT, out float entry, out float exit, out float lengthReference)
{
 if (!GPUParticles_PhysicalVolumeInterval(p,r,m,volumeEye.xyz,ray,entry,exit,lengthReference)) return false;
 if (m.slots.w!=0 && (volumeControl.y==0 || depthT<0)) return false;
 entry=max(entry,nearT);
 if (m.slots.w!=0) exit=min(exit,depthT);
 return exit>entry;
}
float3 VolumeUnproject(float2 ndc,float z)
{
 float4 p=mul(float4(ndc,z,1),volumeInverseClip);
 return p.xyz/p.w + volumeEye.xyz;
}
float4 main(float4 position : SV_POSITION) : SV_TARGET
{
 if (volumeControl.x==0) return 0;
 float2 ndc=(position.xy-volumeViewport.xy)/volumeViewport.zw*float2(2,-2)+float2(-1,1);
 float4 endpoint0=mul(float4(ndc,0,1),volumeInverseClip),endpoint1=mul(float4(ndc,1,1),volumeInverseClip);
 float distance0=endpoint0.w!=0?length(endpoint0.xyz/endpoint0.w):3.402823466e38f;
 float distance1=endpoint1.w!=0?length(endpoint1.xyz/endpoint1.w):3.402823466e38f;
 bool reverseDepth=distance0>distance1;
 float4 farPoint=reverseDepth?endpoint0:endpoint1,nearPoint=reverseDepth?endpoint1:endpoint0;
 float3 ray=normalize(farPoint.w!=0?farPoint.xyz/farPoint.w:farPoint.xyz);
 if (!GPUParticles_VolumeFinite(ray) || nearPoint.w==0) return 0;
 float nearT=max(0,dot(nearPoint.xyz/nearPoint.w,ray));
 float depthT=3.402823466e38f;
 if(volumeControl.y!=0) {
  uint width,height;volumeDepth.GetDimensions(width,height);
  int2 pixel=int2(position.xy);
  if(any(pixel<0)||pixel.x>=int(width)||pixel.y>=int(height)) depthT=-1;
  else {
   float z=(volumeDepth.Load(int3(pixel,0))-volumeDepthRange.x)/(volumeDepthRange.y-volumeDepthRange.x);
   // Projection-derived far depth supports ordinary and reversed/infinite Z.
   // Bad depth disables only occluded media, never DepthTest=Off media.
   if(!GPUParticles_VolumeFinite(z)||z<0||z>1) depthT=-1;
   else if(z!=(reverseDepth?0:1)) depthT=max(0,dot(VolumeUnproject(ndc,z)-volumeEye.xyz,ray));
  }
 }
 GPUParticlesVolumeIntegral integral=(GPUParticlesVolumeIntegral)0;
 float cursor=nearT;
 // Reference-quality event sweep, no instance cap or iteration truncation. Every
 // entry/exit splits a segment, including a thin medium between global steps.
 [loop] while(true) {
  float boundary=3.402823466e38f,step=3.402823466e38f;
  bool active=false;
  [loop] for(uint e=0;e<volumeControl.x;++e) {
   GPUParticlesVolumeMetadata m=volumeMetadata[e];EmitterRenderData r=emitterRenderData[m.slots.z];
   [loop] for(uint s=0;s<m.slots.y;++s) {
    ParticleData p=volumeParticles[m.slots.x+s];float entry,exit,L;
    if(!VolumeInterval(p,r,m,ray,nearT,depthT,entry,exit,L)||exit<=cursor) continue;
    if(entry>cursor) boundary=min(boundary,entry);
    else {
     active=true;boundary=min(boundary,exit);
     // Full source affine determines voxel velocity, not the longest world
     // AABB edge. Keep this direction unnormalized so the step stays world t.
     float3 voxelVelocity=abs(mul(float4(ray/L,0),m.normalizedWorldToUVW).xyz)*m.dimensions.xyz;
     float maximumVoxelVelocity=max(voxelVelocity.x,max(voxelVelocity.y,voxelVelocity.z));
     if(maximumVoxelVelocity>0) step=min(step,.5f/maximumVoxelVelocity);
    }
   }
  }
  if(boundary==3.402823466e38f) break;
  if(!active) {cursor=boundary;continue;}
  float end=min(boundary,cursor+step);
  // Only sub-ULP intervals use their boundary directly; never loop without progress.
  if(end<=cursor) end=boundary;
  float midpoint=cursor+(end-cursor)*.5f;
  float sigma=0;float3 source=0;
  [loop] for(uint mediumIndex=0;mediumIndex<volumeControl.x;++mediumIndex) {
   GPUParticlesVolumeMetadata m=volumeMetadata[mediumIndex];EmitterRenderData r=emitterRenderData[m.slots.z];
   [loop] for(uint particleIndex=0;particleIndex<m.slots.y;++particleIndex) {
    uint slot=m.slots.x+particleIndex;ParticleData p=volumeParticles[slot];float entry,exit,L;
    if(!VolumeInterval(p,r,m,ray,nearT,depthT,entry,exit,L)||midpoint<entry||midpoint>=exit) continue;
    float3 world=volumeEye.xyz+ray*midpoint;
    float3 uvw=GPUParticles_VolumeUVW(world,p,L,m);
    float density=volumeDensity.SampleLevel(GPUParticles_MaterialSampler,GPUParticles_VolumeAtlasUVW(uvw,m),0);
    float4 tint=GPUParticles_SampleCurve4(r.colorKeys,p.life/p.maxLife);tint.rgb*=p.color;
    float4 prepared=0;
    if(r.slotParams.x!=0xFFFFFFFFu) prepared=volumePreparedTextures.SampleLevel(GPUParticles_MaterialSampler,float3(uvw.xy*r.uvScale.xy,r.slotParams.x),0);
    GPUParticlesMaterialInputs material=GPUParticles_SampleMaterial(r.materialBaseOpacity,r.materialEmission,r.materialParams.x,r.materialTextureIndices,uvw.xy,tint,volumeControl.z!=0,uint(r.materialParams.y),prepared);
    float physicalSigma=GPUParticles_PhysicalVolumeSigma(density,material,tint.a,L);
    float displayWeight=saturate(material.opacity);
    if(SharedData::exponentialHeightFogSettings.enabled) displayWeight*=1-ExponentialHeightFog::GetExponentialHeightFogNoVolumetric(world-volumeEye.xyz,volumeEye.xyz,1.0f.xxx).w;
    float3 lighting=1.0f.xxx;
    if(r.lightParams.x>0) lighting=GPUParticles_LightingFactor(GPUParticles_GatherLightingTerms(p.position,volumeEye.xyz,position.xy,r.lightParams.y),volumePointLighting[slot].rgb);
    // Reuse material composition, but keep emission's density source independent
    // of tau. Tau=0 can emit; EmissionStrength=0 cannot. Opacity=0 is neutral.
    GPUParticlesMaterialInputs scatter=material;scatter.emission=0;scatter.opacity=1;
    float3 color=GPUParticles_ComposeMaterialInputs(scatter,lighting,r.lightParams.x,1).rgb;
    float displayedSigma=physicalSigma*displayWeight;
    sigma+=displayedSigma;
    source+=displayedSigma*color + max(0,density)/L*saturate(tint.a)*displayWeight*material.emission;
   }
  }
  GPUParticles_IntegrateVolumeSegment(integral,sigma,source,end-cursor);
  cursor=end;
 }
 return float4(integral.radiance,1-GPUParticles_VolumeTransmittance(integral));
}
