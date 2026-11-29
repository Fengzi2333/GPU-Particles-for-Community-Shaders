#include "GPUParticles/MeshTriangleCommon.hlsli"
StructuredBuffer<uint> ScanInput : register(t3);
RWStructuredBuffer<uint> Prefix : register(u0);
RWStructuredBuffer<uint> BlockSums : register(u1);
groupshared uint values[256];
// Inclusive Hillis-Steele locally, exported as exclusive prefix. Recursively scan
// BlockSums, then Add parent offsets downwards; O(N log256), no serial whole-N loop.
[numthreads(256,1,1)]
void main(uint3 group : SV_GroupID,uint lane : SV_GroupIndex)
{
 uint block=baseIndex/256+group.x, i=block*256+lane;
 uint a,s,b,c; ScanInput.GetDimensions(a,s);Prefix.GetDimensions(b,s);BlockSums.GetDimensions(c,s);
 bool valid=BridgeCurrent() && scanCount>0 && scanCount<=134217728u && scanCount<=a && scanCount<=b && (scanCount+255)/256<=c && baseIndex%256==0;
 if(!valid && lane==0)BridgeFault(4);
 uint value=0;
 if(valid && i<scanCount) value=ScanInput[i];
 values[lane]=value;GroupMemoryBarrierWithGroupSync();
 [unroll] for(uint offset=1;offset<256;offset*=2) {
  uint addend=lane>=offset?values[lane-offset]:0;
  GroupMemoryBarrierWithGroupSync();
  values[lane]=BridgeAdd(values[lane],addend);
  GroupMemoryBarrierWithGroupSync();
 }
 if(valid && i<scanCount) Prefix[i]=lane==0?0:values[lane-1];
 if(valid && lane==255 && block<(scanCount+255)/256) BlockSums[block]=values[255];
}
