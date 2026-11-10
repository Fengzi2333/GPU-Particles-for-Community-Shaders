#ifdef GPUPARTICLES_TRANSMITTANCE_CAPTURE
#include "GPUParticles/TransmittanceCapture.hlsli"
#else
#include "GPUParticles/TransmittanceCommon.hlsli"
Texture2DArray<float> batchDelta:register(t0);
RWTexture2DArray<float> globalPrefix:register(u0);
[numthreads(8,8,1)]void main(uint3 id:SV_DispatchThreadID)
{
 if(any(id.xy>=transmittanceConfiguration.xy)||id.z>=2)return;
 float batchPrefix=0;
 [loop]for(uint k=0;k<transmittanceConfiguration.z;++k){
  uint3 coord=uint3(id.xy,id.z*transmittanceConfiguration.z+k);
  batchPrefix+=batchDelta.Load(int4(coord,0));
  globalPrefix[coord]=globalPrefix[coord]+batchPrefix;
 }
}
#endif
