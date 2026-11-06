#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/TransmittanceCommon.hlsli"
StructuredBuffer<ParticleData> particles : register(t0);
StructuredBuffer<EmitterRenderData> materials : register(t1);
StructuredBuffer<uint4> ranges : register(t4);
struct Vertex
{
 float4 position : SV_POSITION;
 float4 bounds : TEXCOORD1;
 nointerpolation uint4 identity : TEXCOORD0;
};
uint FindTransmittanceRange(uint v)
{
 uint low=0,high=transmittanceConfiguration.w;
 // At most 2^22 nonempty ranges exist; 23 lower-bound steps are exhaustive.
 [loop] for(uint search=0;search<23 && low<high;++search) {
  uint mid=low+(high-low)/2;
  if(v<ranges[mid].x) high=mid;
  else low=mid+1;
 }
 return low;
}
Vertex main(uint instance : SV_InstanceID)
{
 uint layers=transmittanceConfiguration.z;
 uint slice=instance%(layers*2),v=transmittanceBatch.x+instance/(layers*2);
 uint low=FindTransmittanceRange(v);
 Vertex o=(Vertex)0;
 o.position=float4(0,0,0,1);
 if(low<transmittanceConfiguration.w) {
  uint4 range=ranges[low];
  uint first=low==0?0:ranges[low-1].x;
  uint slot=range.y+v-first;
  if(slot<transmittanceBatch.w) {
   ParticleData p=particles[slot];
   EmitterRenderData r=materials[range.w];
   bool alive=GPUParticles_VolumeFinite(p.position) && GPUParticles_VolumeFinite(p.life) &&
    GPUParticles_VolumeFinite(p.maxLife) && p.life>=0 && p.maxLife>0 && p.life<p.maxLife && p.emitterIndex==range.w;
   if(alive) {
    float L=GPUParticles_SampleCurve4(r.sizeKeys,p.life/p.maxLife).x*p.size;
    if(GPUParticles_VolumeFinite(L) && L>0) {
     uint cascade=slice/layers;
     float2 lower=1.0f.xx,upper=0.0f.xx;
     bool valid=true;
     // Normalized source WORLD AABB is contained by [-.5,.5]^3. This is only
     // coverage; PS intersects the original affine source box and true density.
     [unroll] for(uint corner=0;corner<8;++corner) {
      float3 offset=float3(corner&1,(corner>>1)&1,(corner>>2)&1)-.5f;
      float4 light=mul(transmittanceProjection[cascade],float4(p.position+offset*L,1));
      valid=valid && GPUParticles_VolumeFinite(light.xyz) && GPUParticles_VolumeFinite(light.w);
      lower=min(lower,light.xy);
      upper=max(upper,light.xy);
     }
     lower=max(lower,0);
     upper=min(upper,1);
     if(valid && all(upper>lower)) {
      o.bounds=float4(lower,upper);
      o.identity=uint4(slot,range.z,slice,1);
     }
    }
   }
  }
 }
 return o;
}
