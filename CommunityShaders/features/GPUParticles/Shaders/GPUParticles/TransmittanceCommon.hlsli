#ifndef GPUPARTICLES_TRANSMITTANCE
#define GPUPARTICLES_TRANSMITTANCE
#include "GPUParticles/VolumeIntegration.hlsli"
cbuffer TransmittanceFrame : register(b3)
{
 column_major float4x4 transmittanceProjection[2];
 column_major float4x4 transmittanceInverse[2];
 uint4 transmittanceConfiguration; // width,height,layers,range count
 uint4 transmittanceBatch; // start,count,texture color,total slots
 float4 transmittanceSourceDepth;
};
#include "Common/GPUParticlesTransmittanceQuery.hlsli"
static const float GPUParticles_TauScale=GPUParticlesTransmittanceTauScale;
// Called only with a strictly fresh field. Shared B/C scale/fraction/cap arithmetic.
float GPUParticles_QueryTransmittance(Texture2DArray<float> prefix, float3 uvDepth, uint cascade)
{
 return GPUParticlesTransmittanceQuery(prefix, transmittanceConfiguration, transmittanceSourceDepth, uvDepth, cascade);
}
#endif
