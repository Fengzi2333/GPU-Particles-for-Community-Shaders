#include "GPUParticles/MeshTriangleCommon.hlsli"
StructuredBuffer<uint> Prefix : register(t3);
StructuredBuffer<uint> Total : register(t4);
RWStructuredBuffer<uint2> TriangleReferences : register(u2);
[numthreads(256,1,1)]
void main(uint3 thread : SV_DispatchThreadID)
{
 uint triangleIndex=baseIndex+thread.x;
 if(!BridgeCurrent()) {BridgeFault(1);return;}
 uint n,s,t,o;Prefix.GetDimensions(n,s);Total.GetDimensions(t,s);TriangleReferences.GetDimensions(o,s);
 if(entryCount>n || t<1 || outputCapacity>o) {BridgeFault(4);return;}
 if(entryCount==0) return;
 uint total=Total[0];
 if(total>outputCapacity || total>triangleLimit) {BridgeFault(16);return;}
 if(BridgeStatus.Load(0)!=0 || triangleIndex>=total || entryCount==0) return;
 // upper_bound(prefix, triangle)-1 handles runs of zero-count/dead entries.
 uint low=0,high=entryCount;
 while(low<high) {
  uint mid=low+(high-low)/2;
  if(Prefix[mid]<=triangleIndex) low=mid+1; else high=mid;
 }
 if(low==0) {BridgeFault(32);return;}
 uint entry=low-1;
 TriangleReferences[triangleIndex]=uint2(entry,triangleIndex-Prefix[entry]);
}
