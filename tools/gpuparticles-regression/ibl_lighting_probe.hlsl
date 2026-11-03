// Production ambient resolver and material application, exercised on WARP.
SamplerState LinearSampler : register(s1);
#include "GPUParticles/ParticleLighting.hlsli"
cbuffer Probe : register(b0) { float4 controls; };
RWStructuredBuffer<float4> results : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    ParticleLightingTerms terms = (ParticleLightingTerms)0;
    terms.ambient = float3(0.2, 0.3, 0.4);
    terms.probeVisibility = controls.x;
    const float3 lighting = GPUParticles_LightingFactor(terms, controls.y > 0);
    results[0] = float4(lighting, 1);
    results[1] = GPUParticles_ApplyLighting(float4(0.12, 0.2, 0.3, 0.4), lighting, controls.z, controls.w);
    // Discover the actual FeatureData offset instead of guessing the CPU layout.
    results[2] = float4(asfloat(SharedData::iblSettings.EnableIBL), SharedData::iblSettings.DALCAmount, SharedData::iblSettings.EnvIBLScale, SharedData::iblSettings.SkyIBLScale);
}
