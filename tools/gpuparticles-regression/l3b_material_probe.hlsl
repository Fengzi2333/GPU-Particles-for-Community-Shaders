SamplerState LinearSampler : register(s1);
#include "GPUParticles/ParticleLighting.hlsli"
RWStructuredBuffer<float4> Result : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    ParticleLightingTerms t = (ParticleLightingTerms)0;
    float3 factor = GPUParticles_LightingFactor(t, float3(2,3,4));
    Result[0] = GPUParticles_ApplyLighting(float4(.2,.3,.4,.6), factor, 1, .5);
    Result[1] = GPUParticles_ApplyLighting(float4(.2,.3,.4,.6), factor, 0, 0);
}
