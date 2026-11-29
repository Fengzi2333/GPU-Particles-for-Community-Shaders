#include "GPUParticles/MeshTriangleCommon.hlsli"
StructuredBuffer<uint> ParentPrefix : register(t3);
RWStructuredBuffer<uint> Prefix : register(u0);
[numthreads(256,1,1)]
void main(uint3 thread : SV_DispatchThreadID)
{
 uint i=baseIndex+thread.x;if(i>=scanCount)return;
 uint a,b,s;ParentPrefix.GetDimensions(a,s);Prefix.GetDimensions(b,s);
 if(!BridgeCurrent() || scanCount>134217728u || scanCount>b || (scanCount+255)/256>a) {BridgeFault(4);return;}
 Prefix[i]=BridgeAdd(Prefix[i],ParentPrefix[i/256]);
}
