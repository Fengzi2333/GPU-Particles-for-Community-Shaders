// Actual production gather; only the compute register mapping differs from PS.
SamplerState LinearSampler : register(s1);
#include "GPUParticles/ParticleLighting.hlsli"
RWStructuredBuffer<float4> Result : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    ParticleLightingTerms a = GPUParticles_GatherLightingTerms(float3(0,0,0), float3(0,0,1), float2(0,0), 0);
    ParticleLightingTerms b = GPUParticles_GatherLightingTerms(float3(0,0,0), float3(400,20,90), float2(33,77), 0);
    float3 factor = GPUParticles_LightingFactor(a);
    Result[0] = float4(factor, a.probeVisibility);
    Result[1] = float4(GPUParticles_LightingFactor(b), 0);
    Result[2] = GPUParticles_ApplyLighting(float4(.2,.3,.4,.6), factor, 0, 0);
    Result[3] = GPUParticles_ApplyLighting(float4(.2,.3,.4,.6), factor, 1, .5);
    // Mixed-term oracle: shadow affects only directional, point light stays additive.
    a.directional = float3(.8,.6,.4);
    a.shadow = .25;
    a.shadowStrength = .5;
    Result[5] = GPUParticles_ApplyLighting(float4(.2,.3,.4,.6),
        GPUParticles_LightingFactor(a, float3(.1,.2,.3)), .4, .2);
    // Keep settings visible to reflection even on the pre-IBL baseline.
    Result[4] = float4(SharedData::iblSettings.EnvIBLScale, SharedData::iblSettings.SkyIBLScale, SharedData::iblSettings.DALCAmount, SharedData::iblSettings.EnableIBL);
}
