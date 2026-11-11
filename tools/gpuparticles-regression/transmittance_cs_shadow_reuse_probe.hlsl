// Controlled engine inputs; every material result calls its complete production PS main.
#if defined(PROBE_API)
#include "Common/SharedData.hlsli"
SamplerState SurfaceSampler : register(s0);
#define LinearSampler SurfaceSampler
#include "Common/ShadowSampling.hlsli"
cbuffer ReuseProbeInputs : register(b3) { float3 ProbeAbsolutePosition; };
float4 probeMain(float4 screen : SV_Position) : SV_Target0
{
 float3 absolutePosition = ProbeAbsolutePosition;
#ifdef PROBE_PRECISION
 // At camera=1e9, float(absolutePosition-camera) rounds to -1e9 in every component.
 float3 relativePosition = -FrameBuffer::CameraPosAdjust.xyz;
#else
 float3 relativePosition = absolutePosition - FrameBuffer::CameraPosAdjust.xyz;
#endif
 float detailed;
 return float4(ShadowSampling::GetVolumeTransmittance(absolutePosition),
  ShadowSampling::GetWorldShadowWithVolume(relativePosition,FrameBuffer::CameraPosAdjust.xyz),
  ShadowSampling::GetLightingShadowWithVolume(relativePosition,absolutePosition,detailed),detailed);
}
#elif defined(PROBE_GPU)
#include "Common/SharedData.hlsli"
SamplerState SurfaceSampler : register(s0);
#define LinearSampler SurfaceSampler
#include "GPUParticles/ParticleLighting.hlsli"
#undef LinearSampler
cbuffer SurfaceProbeOptions : register(b3) { float ProbeLit; float ProbeStrength; };
float4 probeMain(float4 screen : SV_Position) : SV_Target0
{
 ParticleLightingTerms terms = GPUParticles_GatherLightingTerms(float3(10000.025,20000.025,29999), float3(10000,20000,30000),screen.xy,ProbeStrength);
 float4 result = GPUParticles_ApplyLighting(float4(.8,.8,.8,1),GPUParticles_LightingFactor(terms,float3(.1,.1,.1)),ProbeLit,.2);
 result.a = terms.shadow;
 return result;
}
#else
#define main ProductionMain
#if defined(PROBE_TREE)
#include "DistantTree.hlsl"
#elif defined(PROBE_LIGHTING)
#include "Lighting.hlsl"
#elif defined(PROBE_GRASS)
#include "RunGrass.hlsl"
#elif defined(PROBE_EFFECT)
#include "Effect.hlsl"
#elif defined(PROBE_PARTICLE)
#include "Particle.hlsl"
#elif defined(PROBE_WATER)
#include "Water.hlsl"
#endif
#undef main
float4 probeMain(float4 screen : SV_Position) : SV_Target0
{
 PS_INPUT input = (PS_INPUT)0;
#if defined(PROBE_TREE)
 input.Position = screen;
 input.WorldPosition = float4(screen.xy * 0.01, -1, 1);
 input.PreviousWorldPosition = input.WorldPosition;
 input.TexCoord = 0.5;
 return ProductionMain(input).Diffuse;
#elif defined(PROBE_LIGHTING)
 input.Position = screen;
 input.WorldPosition = float4(screen.xy * 0.01, -1, 1);
 input.PreviousWorldPosition = input.WorldPosition;
 input.TexCoord0 = 0.5;
 input.TBN0 = float3(1,0,0); input.TBN1 = float3(0,1,0); input.TBN2 = float3(0,0,1);
 input.Color = 1; input.FogParam = 0;
 return ProductionMain(input, true).Diffuse;
#elif defined(PROBE_GRASS)
 input.HPosition = screen;
 input.WorldPosition = float3(screen.xy * 0.01, -1);
 input.PreviousWorldPosition = input.WorldPosition;
 input.TexCoord = screen.xy * 0.1;
 input.Color = 1;
#ifdef GRASS_LIGHTING
 input.VertexNormal = float4(0,0,1,1);
 return ProductionMain(input, true).Diffuse;
#else
 input.DirLightAngle = 1;
#ifndef GRASS_OPTIMIZATIONS
 input.ViewSpacePosition = input.WorldPosition;
#endif
 return ProductionMain(input).Diffuse;
#endif
#elif defined(PROBE_PARTICLE)
 input.Position = screen; input.Color = 1; input.TexCoord0 = 0.5;
 return ProductionMain(input, true).Color;
#elif defined(PROBE_EFFECT)
#ifdef PROBE_EFFECT_FILTER
 float variance=0;
#ifdef PROBE_SPATIAL
 return float4(GetLightingShadow(SharedData::DirLightColor.xyz + ShadowSampling::GetAmbientLighting(),float3(512,0,0),screen.xy,.5,variance).x,0,0,Random::InterleavedGradientNoise(screen.xy,SharedData::FrameCount));
#else
 return float4(GetLightingShadow(SharedData::DirLightColor.xyz + ShadowSampling::GetAmbientLighting(),float3(128,64,-1),screen.xy,.5,variance),1);
#endif
#else
 input.Position = screen; input.WorldPosition = float4(screen.xy*0.01,-1,1);
 input.TexCoord0 = 0.5; input.FogAlpha = 1;
#ifdef VC
 input.Color = 1;
#endif
#ifdef LIGHTING
 input.MSPosition = input.WorldPosition.xyz;
#endif
 return ProductionMain(input).Diffuse;
#endif
#elif defined(PROBE_WATER)
#ifdef PROBE_SPATIAL
 float surface;
 float path = ShadowSampling::Get3DFilteredShadow(float3(-64,0,0),float3(1,0,0),screen.xy,surface,true);
 return float4(path,surface,GetSunColor(float3(0,0,1),float3(0,0,-1),float3(-32,0,0)).x,Random::InterleavedGradientNoise(screen.xy,SharedData::FrameCount));
#elif defined(PROBE_WATER_SUN)
 return float4(GetSunColor(float3(0,0,1),float3(0,0,-1),float3(0,0,-1)),1);
#else
 input.HPosition = screen; input.WPosition = float4(screen.xy*0.01,-1,1);
 input.TexCoord1 = 0.5; input.TexCoord2 = 0.5;
#if NUM_SPECULAR_LIGHTS == 0
 input.MPosition = float4(0,0,-1,1);
#endif
 input.NormalsScale = 1;
 return ProductionMain(input).Lighting;
#endif
#endif
}
#endif
