#ifndef GPUPARTICLES_MESH_TRIANGLE_COMMON
#define GPUPARTICLES_MESH_TRIANGLE_COMMON
// Standalone b0; caller must bind every input and clear/publish via Args phase 0
// before Count. No implicit engine state. Status u3: fault bits, epoch, reserved,
// initialized marker. Final Args phase 1 runs AFTER Expand and checks all faults.
cbuffer MeshTriangleConstants : register(b0)
{
 uint entryCount, particleCount, descriptorCount, ribbonCount;
 uint outputCapacity, triangleLimit, epoch, expectedEpoch;
 uint ready, scanCount, baseIndex, phase;
 uint4 reserved;
};
RWByteAddressBuffer BridgeStatus : register(u3);
void BridgeFault(uint bit) { uint ignored=0; BridgeStatus.InterlockedOr(0,bit,ignored); }
bool BridgeConstantsValid()
{
 // SM5 D3D11 structured-buffer element ceiling; never a main-pool quota.
 return ready==1 && epoch!=0 && epoch==expectedEpoch && entryCount<=134217728u &&
  particleCount<=134217728u && descriptorCount<=134217728u && ribbonCount<=134217728u &&
  outputCapacity>0 && outputCapacity<=134217728u && triangleLimit>0 &&
  outputCapacity<=triangleLimit && baseIndex<=134217728u && all(reserved==0);
}
bool BridgeCurrent()
{
 return BridgeConstantsValid() && BridgeStatus.Load(4)==epoch && BridgeStatus.Load(12)==1;
}
uint BridgeAdd(uint a,uint b)
{
 uint result=a+b;
 if(a>0xFFFFFFFFu-b) { BridgeFault(2); result=0xFFFFFFFFu; }
 return result;
}
#endif
