#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/SortCommon.hlsli"
#include "GPUParticles/MeshTriangleCommon.hlsli"
StructuredBuffer<uint> SortedReferences : register(t0);
StructuredBuffer<ParticleData> Particles : register(t1);
StructuredBuffer<uint4> GeometryDescriptors : register(t2);
RWStructuredBuffer<uint> Counts : register(u0);
[numthreads(256,1,1)]
void main(uint3 thread : SV_DispatchThreadID)
{
 uint i=baseIndex+thread.x;
 uint n,s; Counts.GetDimensions(n,s);
 if(i>=entryCount) return;
 if(i>=n) {BridgeFault(4);return;}
 Counts[i]=0;
 if(!BridgeCurrent()) {BridgeFault(1);return;}
 SortedReferences.GetDimensions(n,s);
 if(entryCount>n) {BridgeFault(4);return;}
 uint reference=SortedReferences[i];
 if(reference==0xFFFFFFFFu) return;
 if((reference&0x80000000u)!=0) {
  // CPU-approved current Ribbon publication; VS rechecks endpoint connectivity.
  if((reference&0x7FFFFFFFu)<ribbonCount) Counts[i]=2;
  return;
 }
 Particles.GetDimensions(n,s);
 if(particleCount>n) {BridgeFault(4);return;}
 const bool isCrossPrimitive = GPUParticles_IsCrossPrimitive(reference);
 const uint particleSlot = isCrossPrimitive ? GPUParticles_UnpackCrossSlot(reference) : reference;
 if(particleSlot>=particleCount) return;
 ParticleData p=Particles[particleSlot];
 // Only reclaim a definitely dead/uninitialized slot here. Billboard retains
 // its life>=maxLife terminal frame; Cross/Ribbon/Mesh VS own the stricter
 // geometry checks. Counting an ultimately empty triangle is conservative.
 if(!isfinite(p.maxLife) || p.maxLife<=0) return;
 GeometryDescriptors.GetDimensions(n,s);
 if(descriptorCount>n) {BridgeFault(4);return;}
 if(p.emitterIndex>=descriptorCount) {BridgeFault(8);return;}
 uint4 d=GeometryDescriptors[p.emitterIndex];
 if(d.w!=1) {BridgeFault(8);return;}
 uint count=0;
 if(d.x==0) count=2;
 else if(d.x==2 && d.z>0 && d.z<=0x7FFFFFFFu) count=isCrossPrimitive ? 2u : d.z*2;
 else if(d.x==4 && d.y>0) count=d.y;
 else {BridgeFault(8);return;}
 Counts[i]=count;
}
