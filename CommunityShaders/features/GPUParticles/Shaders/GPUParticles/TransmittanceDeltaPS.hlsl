#include "GPUParticles/GPUParticles.hlsli"
#define GPUPARTICLES_MATERIAL_SAMPLE(tex,coordinates) tex.SampleLevel(GPUParticles_MaterialSampler,coordinates,0)
#include "GPUParticles/MaterialInputs.hlsli"
#include "GPUParticles/VolumeDensity.hlsli"
#include "GPUParticles/TransmittanceCommon.hlsli"
StructuredBuffer<ParticleData> particles:register(t0);
StructuredBuffer<EmitterRenderData> materials:register(t1);
StructuredBuffer<GPUParticlesVolumeMetadata> metadata:register(t2);
Texture3D<float> densityAtlas:register(t3);
Texture2DArray<float4> preparedTextures:register(t16);
float main(float4 position:SV_POSITION,nointerpolation uint2 identity:TEXCOORD0,uint slice:SV_RenderTargetArrayIndex):SV_TARGET
{
 uint layers=transmittanceConfiguration.z,cascade=slice/layers,layer=slice%layers;
 float2 uv=position.xy/transmittanceConfiguration.xy;
 float source=transmittanceSourceDepth[cascade];
 float3 origin=mul(transmittanceInverse[cascade],float4(uv,source,1)).xyz;
 float3 endpoint=mul(transmittanceInverse[cascade],float4(uv,1-source,1)).xyz;
 float rayLength=length(endpoint-origin);
 if(!GPUParticles_VolumeFinite(rayLength)||rayLength<=0)return 0;
 float3 ray=(endpoint-origin)/rayLength;
 ParticleData p=particles[identity.x];GPUParticlesVolumeMetadata m=metadata[identity.y];EmitterRenderData r=materials[m.slots.z];
 float entry,exit,L;
 if(!GPUParticles_PhysicalVolumeInterval(p,r,m,origin,ray,entry,exit,L))return 0;
 entry=max(entry,rayLength*(float(layer)/layers));exit=min(exit,rayLength*(float(layer+1)/layers));
 if(!GPUParticles_VolumeFinite(entry)||!GPUParticles_VolumeFinite(exit)||exit<=entry)return 0;
 float3 voxelVelocity=abs(mul(float4(ray/L,0),m.normalizedWorldToUVW).xyz)*m.dimensions.xyz;
 float maximumVelocity=max(voxelVelocity.x,max(voxelVelocity.y,voxelVelocity.z));
 if(!GPUParticles_VolumeFinite(maximumVelocity)||maximumVelocity<=0)return 0;
 float step=.5f/maximumVelocity;
 float4 tint=GPUParticles_SampleCurve4(r.colorKeys,p.life/p.maxLife);
 if(!GPUParticles_VolumeFinite(tint.a))return 0;
 float cursor=entry,total=0;
 [loop]while(cursor<exit){
  float end=min(exit,cursor+step);if(end<=cursor)end=exit;
  float ratio=(end-cursor)/L;
  float3 world=origin+ray*(cursor+(end-cursor)*.5f);
  float3 uvw=GPUParticles_VolumeUVW(world,p,L,m);
  float density=densityAtlas.SampleLevel(GPUParticles_MaterialSampler,GPUParticles_VolumeAtlasUVW(uvw,m),0);
  // L4 needs only the physical optical-depth source; opacity/emission/prepared
  // display channels cannot affect extinction or introduce overflowing products.
  float opticalDepth=r.materialParams.x;
  if(r.materialTextureIndices.z!=0xFFFFFFFFu)opticalDepth=materialOpticalDepthTextures.SampleLevel(GPUParticles_MaterialSampler,float3(uvw.xy,r.materialTextureIndices.z),0).r;
  if(!GPUParticles_VolumeFinite(ratio)||ratio<0||!GPUParticles_VolumeFinite(density)||density<0||density>65504||!GPUParticles_VolumeFinite(opticalDepth)||opticalDepth<0)return 0;
  // Preserve the required scale-first ordering under normal runtime /O3 flags.
  precise float scaledOpticalDepth=opticalDepth*GPUParticles_TauScale;
  precise float delta=(scaledOpticalDepth*saturate(tint.a))*density*ratio;
  if(!GPUParticles_VolumeFinite(delta)||delta<0)return 0;
  total+=delta;cursor=end;
 }
 return GPUParticles_VolumeFinite(total)?total:0;
}
