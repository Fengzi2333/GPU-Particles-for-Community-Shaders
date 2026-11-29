#include "GPUParticles/MeshTriangleCommon.hlsli"
StructuredBuffer<uint> Total : register(t3);
RWByteAddressBuffer DrawArguments : register(u4);
[numthreads(1,1,1)]
void main(uint3 thread : SV_DispatchThreadID)
{
 // Invoke phase 0 once before ANY bridge work, even for invalid/unready/empty
 // groups. Invoke phase 1 once after Expand. Unbind UAV before indirect draw.
 DrawArguments.Store4(0,uint4(3,0,0,0));
 if(phase==0) {
  BridgeStatus.Store4(0,uint4(BridgeConstantsValid()?0:1,epoch,0,1));
  return;
 }
 if(phase!=1 || !BridgeCurrent()) {BridgeFault(1);return;}
 uint n,s;Total.GetDimensions(n,s);
 if(n<1) {BridgeFault(4);return;}
 uint total=entryCount==0?0:Total[0];
 if(total>outputCapacity || total>triangleLimit) BridgeFault(16);
 if(BridgeStatus.Load(0)!=0) return;
 DrawArguments.Store4(0,uint4(3,total,0,0));
}
