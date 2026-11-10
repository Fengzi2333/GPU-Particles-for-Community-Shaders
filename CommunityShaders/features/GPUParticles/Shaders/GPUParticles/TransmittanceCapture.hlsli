#ifdef GPUPARTICLES_TRANSMITTANCE_CAPTURE_REPLAY
#include "GPUParticles/TransmittanceReplay.hlsli"
#else
// Temporary manual L4 capture variant. No production shader includes this branch.
// Integer classification preserves every representable nonzero (including subnormals).
#ifdef GPUPARTICLES_TRANSMITTANCE_CAPTURE_DENSITY
Texture3D<float> captureField : register(t0);
#else
Texture2DArray<float> captureField : register(t0);
#endif
RWStructuredBuffer<uint4> captureResult : register(u0);
cbuffer CaptureParameters : register(b4)
{
 uint4 captureShape; // width, height, slices, result record base
 uint4 captureStamp; // request token, reserved
};
#ifdef GPUPARTICLES_TRANSMITTANCE_CAPTURE_PIXEL
[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID)
{
 captureResult[captureShape.w]=uint4(asuint(captureField.Load(int4(0,0,0,0))),captureStamp.x,0x50495843u,0);
}
#else
groupshared uint nonzeroCount[64], maximumBits[64], nanCount[64], infinityCount[64], negativeCount[64], visitedCount[64];
[numthreads(64,1,1)]
void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
 uint nz=0,maximum=0,nan=0,infinity=0,negative=0,visited=0;
 uint slice=group.x;
 if(slice>=captureShape.z)return;
 [loop] for(uint pixel=thread;pixel<captureShape.x*captureShape.y;pixel+=64) {
  uint bits=asuint(captureField.Load(int4(pixel%captureShape.x,pixel/captureShape.x,slice,0)));
  uint magnitude=bits&0x7fffffffu;
  ++visited;
  if(magnitude>0x7f800000u)++nan;
  else if(magnitude==0x7f800000u)++infinity;
  else {
   // Monotonic integer key for ALL finite floats, including negative-only fields.
   maximum=max(maximum,(bits&0x80000000u)!=0 ? ~bits : (bits^0x80000000u));
   if(magnitude!=0) {
    ++nz;
    if((bits&0x80000000u)!=0)++negative;
   }
  }
 }
 nonzeroCount[thread]=nz;maximumBits[thread]=maximum;nanCount[thread]=nan;
 infinityCount[thread]=infinity;negativeCount[thread]=negative;visitedCount[thread]=visited;
 GroupMemoryBarrierWithGroupSync();
 [unroll]for(uint step=32;step>0;step>>=1) {
  if(thread<step) {
   nonzeroCount[thread]+=nonzeroCount[thread+step];maximumBits[thread]=max(maximumBits[thread],maximumBits[thread+step]);
   nanCount[thread]+=nanCount[thread+step];infinityCount[thread]+=infinityCount[thread+step];
   negativeCount[thread]+=negativeCount[thread+step];visitedCount[thread]+=visitedCount[thread+step];
  }
  GroupMemoryBarrierWithGroupSync();
 }
 if(thread==0) {
  uint at=(captureShape.w+slice)*2;
  uint key=maximumBits[0];
  // key==0 means no finite values; the report prints maximum=n/a in that case.
  maximumBits[0]=key==0 ? 0 : ((key&0x80000000u)!=0 ? (key^0x80000000u) : ~key);
  captureResult[at]=uint4(nonzeroCount[0],maximumBits[0],nanCount[0],infinityCount[0]);
#ifdef GPUPARTICLES_TRANSMITTANCE_CAPTURE_DENSITY
  captureResult[at+1]=uint4(negativeCount[0],visitedCount[0],captureStamp.x,0x44454e43u);
#else
  captureResult[at+1]=uint4(negativeCount[0],visitedCount[0],captureStamp.x,0x4c344341u);
#endif
 }
}
#endif
#endif
