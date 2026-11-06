// Controlled entry adapter: every consumer algorithm remains in the production source.
#define main productionMain
#if defined(PROBE_APPLY)
#include "Effects11/ApplyVolumetricRaysPS.hlsl"
#undef main
float4 probeMain(float4 pixel : SV_Position) : SV_Target0
{
 VS_OUTPUT_POST v; v.pos=pixel; v.txcoord0=float2(.5,.5);
 return productionMain(v);
}
#elif defined(PROBE_RAYMARCH)
#include "Effects11/RaymarchVolumetricRaysPS.hlsl"
#undef main
float4 probeMain(float4 pixel : SV_Position) : SV_Target0
{
 VS_OUTPUT_POST v; v.pos=pixel; v.txcoord0=float2(.5,.5);
 PS_OUTPUT result=productionMain(v);
 return float4(result.Scattering,0,0,result.Depth);
}
#elif defined(PROBE_PUBLICATION)
SamplerState SampColorSampler : register(s0);
#include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#undef main
float4 probeMain(float4 pixel : SV_Position) : SV_Target0
{
 return ExponentialHeightFog::SampleVolumetricFog(float4(.5,.5,.5,1));
}
#elif defined(PROBE_ANALYTIC) || defined(PROBE_MATH)
SamplerState SampColorSampler : register(s0);
#include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#undef main
#if defined(PROBE_MATH)
cbuffer ProbeCases : register(b2) { uint ProbeCase; };
float4 probeMain(float4 pixel : SV_Position) : SV_Target0
{
 if (ProbeCase >= 7) {
  const float falloffs[6]={.009,.011,-.009,-.011,.4,-.4};
  float f=falloffs[ProbeCase-7];
  return float4(ExponentialHeightFog::AnalyticalSolarTransmission(FrameBuffer::CameraPosAdjust.xyz,float3(0,0,1),10,80,.01,f),
   ExponentialHeightFog::AnalyticalSegmentTransmission(.01,80,f,1),ExponentialHeightFog::AnalyticalSegmentTransmission(.01,80,f,.5),1);
 }
 float density=ProbeCase==4?asfloat(0x7fc00000):(ProbeCase==6?1e-30:.01);
 float falloff=ProbeCase==1?1000:(ProbeCase==2?-1000:(ProbeCase==5?asfloat(0x7f800000):0));
 float length=ProbeCase==3?0:100;
 return float4(ExponentialHeightFog::AnalyticalSolarTransmission(FrameBuffer::CameraPosAdjust.xyz,float3(0,0,1),0,length,density,falloff),
  ExponentialHeightFog::AnalyticalSegmentTransmission(.01,100,falloff,1),0,1);
}
#else
float4 probeMain(float4 pixel : SV_Position) : SV_Target0
{
 return ExponentialHeightFog::GetExponentialHeightFogNoVolumetric(float3(0,0,100), FrameBuffer::CameraPosAdjust.xyz, float3(.2,.3,.4));
}
#endif
#elif defined(PROBE_FROXEL)
#include "ExponentialHeightFog/VolumetricFogLightScatteringCS.hlsl"
#undef main
RWStructuredBuffer<float4> ProbeOutput : register(u1);
[numthreads(1,1,1)] void probeMain(uint3 id:SV_DispatchThreadID)
{
 ProbeOutput[0]=ComputeLightScattering(uint3(0,0,0), .5.xxx);
}
#endif
