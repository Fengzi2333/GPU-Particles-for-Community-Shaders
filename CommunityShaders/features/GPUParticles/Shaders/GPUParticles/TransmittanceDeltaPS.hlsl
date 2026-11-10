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
#ifdef GPUPARTICLES_TRANSMITTANCE_REPLAY
// Paired replay, NOT an instruction trace of the ordinary DXBC. No UAV side effects.
cbuffer ReplayParameters : register(b4) { uint4 replaySelector; uint4 replayStamp; };
struct ReplayRecord { uint reason,iterations,positiveSamples; float maximumDensity,opticalDepth,alpha; };
#define REPLAY_RETURN(code,value) { trace.reason=code; return value; }
#define REPLAY_OBSERVE(statement) statement
float ReplayBody(float4 position,uint2 identity,uint slice,inout ReplayRecord trace)
#else
#define REPLAY_RETURN(code,value) return value
#define REPLAY_OBSERVE(statement)
float main(float4 position:SV_POSITION,nointerpolation float4 encodedIdentity:TEXCOORD0,uint slice:SV_RenderTargetArrayIndex):SV_TARGET
#endif
{
 #ifndef GPUPARTICLES_TRANSMITTANCE_REPLAY
 uint2 identity=uint2(encodedIdentity.xy);
 #endif
 uint layers=transmittanceConfiguration.z,cascade=slice/layers,layer=slice%layers;
 float2 uv=position.xy/transmittanceConfiguration.xy;
 float source=transmittanceSourceDepth[cascade];
 float3 origin=mul(transmittanceInverse[cascade],float4(uv,source,1)).xyz;
 float3 endpoint=mul(transmittanceInverse[cascade],float4(uv,1-source,1)).xyz;
 float rayLength=length(endpoint-origin);
 if(!GPUParticles_VolumeFinite(rayLength)||rayLength<=0)REPLAY_RETURN(1,0);
 float3 ray=(endpoint-origin)/rayLength;
 ParticleData p=particles[identity.x];GPUParticlesVolumeMetadata m=metadata[identity.y];EmitterRenderData r=materials[m.slots.z];
 float entry,exit,L;
 if(!GPUParticles_PhysicalVolumeInterval(p,r,m,origin,ray,entry,exit,L))REPLAY_RETURN(2,0);
 entry=max(entry,rayLength*(float(layer)/layers));exit=min(exit,rayLength*(float(layer+1)/layers));
 if(!GPUParticles_VolumeFinite(entry)||!GPUParticles_VolumeFinite(exit)||exit<=entry)REPLAY_RETURN(3,0);
 float3 voxelVelocity=abs(mul(float4(ray/L,0),m.normalizedWorldToUVW).xyz)*m.dimensions.xyz;
 float maximumVelocity=max(voxelVelocity.x,max(voxelVelocity.y,voxelVelocity.z));
 if(!GPUParticles_VolumeFinite(maximumVelocity)||maximumVelocity<=0)REPLAY_RETURN(4,0);
 float step=.5f/maximumVelocity;
 float4 tint=GPUParticles_SampleCurve4(r.colorKeys,p.life/p.maxLife);
 REPLAY_OBSERVE(trace.alpha=tint.a;)
 if(!GPUParticles_VolumeFinite(tint.a))REPLAY_RETURN(5,0);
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
  #ifdef GPUPARTICLES_TRANSMITTANCE_REPLAY
  ++trace.iterations; trace.opticalDepth=opticalDepth;
  if(GPUParticles_VolumeFinite(density)&&density>0) { trace.maximumDensity=max(trace.maximumDensity,density); ++trace.positiveSamples; }
  if(!GPUParticles_VolumeFinite(ratio)||ratio<0)REPLAY_RETURN(6,0);
  if(!GPUParticles_VolumeFinite(density)||density<0||density>65504)REPLAY_RETURN(7,0);
  if(!GPUParticles_VolumeFinite(opticalDepth)||opticalDepth<0)REPLAY_RETURN(8,0);
#else
  if(!GPUParticles_VolumeFinite(ratio)||ratio<0||!GPUParticles_VolumeFinite(density)||density<0||density>65504||!GPUParticles_VolumeFinite(opticalDepth)||opticalDepth<0)return 0;
#endif
  // Preserve the required scale-first ordering under normal runtime /O3 flags.
  precise float scaledOpticalDepth=opticalDepth*GPUParticles_TauScale;
  precise float delta=(scaledOpticalDepth*saturate(tint.a))*density*ratio;
  if(!GPUParticles_VolumeFinite(delta)||delta<0)REPLAY_RETURN(9,0);
  total+=delta;cursor=end;
 }
 #ifdef GPUPARTICLES_TRANSMITTANCE_REPLAY
 if(!GPUParticles_VolumeFinite(total))REPLAY_RETURN(10,0);
 trace.reason=total>0?11:trace.iterations==0?12:trace.positiveSamples==0?13:14;
 return total;
#else
 return GPUParticles_VolumeFinite(total)?total:0;
#endif
}

#ifdef GPUPARTICLES_TRANSMITTANCE_REPLAY
float main(float4 position:SV_POSITION,nointerpolation float4 encodedIdentity:TEXCOORD0,uint slice:SV_RenderTargetArrayIndex):SV_TARGET
{
 uint2 identity=uint2(encodedIdentity.xy);
 // Full layered geometry sentinel: deliberately NO single-pixel ROI.
 if(replaySelector.x==0)return 1;
 GPUParticlesVolumeMetadata m=metadata[identity.y];
 if(replaySelector.x==2)return float(identity.x+1); // zero reserved for uncovered background
 if(replaySelector.x==3)return float(identity.y+1);
 if(replaySelector.x==4)return float(m.slots.z+1);
 ReplayRecord trace=(ReplayRecord)0;trace.opticalDepth=materials[m.slots.z].materialParams.x;
 float result=ReplayBody(position,identity,slice,trace);
 if(replaySelector.x==1)return float(trace.reason);
 if(replaySelector.x==5)return trace.opticalDepth;
 if(replaySelector.x==6)return trace.maximumDensity;
 if(replaySelector.x==7)return trace.alpha;
 if(replaySelector.x==8)return float(trace.iterations);
 if(replaySelector.x==9)return float(trace.positiveSamples);
 return result;
}
#endif
