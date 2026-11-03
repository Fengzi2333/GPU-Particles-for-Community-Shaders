#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/PointLighting.hlsli"
StructuredBuffer<ParticleData> PointParticles : register(t0);
RWStructuredBuffer<float4> PointResults : register(u0);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    // PointDispatch() uses at most 1024 groups per row. At the legal maximum,
    // 1024 x 64 groups cover all 4194304 slots without exceeding either API limit.
    uint slot = id.x + id.y * (1024u * 64u);
    uint particleCount,stride,resultCount;
    PointParticles.GetDimensions(particleCount,stride);
    PointResults.GetDimensions(resultCount,stride);
    if(slot >= min(PointCounts.z,min(particleCount,resultCount))) return;
    ParticleData particle = PointParticles[slot];
    float3 light = 0;
    if(particle.maxLife > 0 && particle.life < particle.maxLife && particle.size > 0)
        light = GPUParticles_GatherPointLighting(particle.position);
    PointResults[slot] = float4(light,0);
}
