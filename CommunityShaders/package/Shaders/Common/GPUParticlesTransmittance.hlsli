#ifndef GPUPARTICLES_TRANSMITTANCE_CONSUMER_INCLUDED
#define GPUPARTICLES_TRANSMITTANCE_CONSUMER_INCLUDED
#include "Common/GPUParticlesTransmittanceQuery.hlsli"
Texture2DArray<float> GPUParticlesTransmittancePrefix : register(t126);
cbuffer GPUParticlesTransmittanceConsumerFrame : register(b13)
{
 column_major float4x4 GPUParticlesTransmittanceProjection[2];
 column_major float4x4 GPUParticlesTransmittanceInverse[2];
 uint4 GPUParticlesTransmittanceConfiguration;
 uint4 GPUParticlesTransmittanceBatch;
 float4 GPUParticlesTransmittanceSourceDepth;
 uint4 GPUParticlesTransmittanceControl; // x: strictly authorized=1; yzw: reserved zero.
};
// No FrameBuffer dependency: callers must supply absolute world space (relative + matching cameraAdjust).
bool GPUParticlesTransmittanceIsEnabled()
{
 return GPUParticlesTransmittanceControl.x == 1 && GPUParticlesTransmittanceConfigurationValid(GPUParticlesTransmittanceConfiguration);
}
bool GPUParticlesTransmittanceProject(float3 positionAbsoluteWS, uint cascade, out float3 uvDepth)
{
 float4 clip = mul(GPUParticlesTransmittanceProjection[cascade], float4(positionAbsoluteWS, 1));
 uvDepth = 0;
 float source = GPUParticlesTransmittanceSourceDepth[cascade];
 if(!isfinite(source) || (source != 0 && source != 1) || !all(isfinite(clip)) || abs(clip.w) < 1e-6) return false;
 uvDepth = clip.xyz / clip.w;
 return all(isfinite(uvDepth)) && all(uvDepth >= 0) && all(uvDepth <= 1);
}
// Fixed 4 XY texels / 1 depth bin: finite coverage fades toward neutral, including isolated cascades.
float GPUParticlesTransmittanceEdgeWeight(float3 uvDepth)
{
 float3 edge = min(uvDepth, 1 - uvDepth) * float3(GPUParticlesTransmittanceConfiguration.xy / 4.0f, GPUParticlesTransmittanceConfiguration.z);
 return smoothstep(0, 1, min(edge.x, min(edge.y, edge.z)));
}
float GPUParticlesTransmittanceAtWorldPosition(float3 positionAbsoluteWS)
{
 if(!GPUParticlesTransmittanceIsEnabled() || !all(isfinite(positionAbsoluteWS))) return 1;
 float3 nearUV, farUV;
 bool nearValid = GPUParticlesTransmittanceProject(positionAbsoluteWS, 0, nearUV);
 bool farValid = GPUParticlesTransmittanceProject(positionAbsoluteWS, 1, farUV);
 if(!nearValid && !farValid) return 1;
 float farT = farValid ? GPUParticlesTransmittanceQuery(GPUParticlesTransmittancePrefix, GPUParticlesTransmittanceConfiguration, GPUParticlesTransmittanceSourceDepth, farUV, 1) : 1;
 float farWeight = farValid ? GPUParticlesTransmittanceEdgeWeight(farUV) : 0;
 // lerp(1, tinyT, 1) can cancel tinyT to zero; preserve full-weight endpoints explicitly.
 float farFade = farWeight >= 1 ? farT : lerp(1, farT, farWeight);
 if(!nearValid) return farFade;
 float nearT = GPUParticlesTransmittanceQuery(GPUParticlesTransmittancePrefix, GPUParticlesTransmittanceConfiguration, GPUParticlesTransmittanceSourceDepth, nearUV, 0);
 float nearWeight = GPUParticlesTransmittanceEdgeWeight(nearUV);
 if(nearWeight >= 1) return nearT;
 // Across cascades interpolate T, never optical depth; full-weight interiors retain the original T.
 return lerp(farFade, nearT, nearWeight);
}
#endif
