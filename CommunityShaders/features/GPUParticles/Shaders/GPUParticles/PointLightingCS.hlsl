#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/PointLighting.hlsli"
StructuredBuffer<ParticleData> PointParticles : register(t0);
StructuredBuffer<EmitterRenderData> PointEmitterRenderData : register(t10);
RWStructuredBuffer<float4> PointResults : register(u0);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    // PointDispatch() uses at most 1024 groups per row. At the legal maximum,
    // 1024 x 64 groups cover all 4194304 slots without exceeding either API limit.
    uint slot = id.x + id.y * (1024u * 64u);
    uint particleCount,stride,resultCount,renderCount,renderStride;
    PointParticles.GetDimensions(particleCount,stride);
    PointResults.GetDimensions(resultCount,stride);
    PointEmitterRenderData.GetDimensions(renderCount,renderStride);
    if(slot >= min(PointCounts.z,min(particleCount,resultCount))) return;
    ParticleData particle = PointParticles[slot];
    float3 light = 0;
    if(particle.maxLife > 0 && particle.life < particle.maxLife && particle.size > 0 && particle.emitterIndex < renderCount) {
        EmitterRenderData render = PointEmitterRenderData[particle.emitterIndex];
        // Mesh evaluates local lights per pixel in MeshRenderPS; keep its center slot zeroed
        // so T5 fallback reads never double-count L3b when dynamic legacy emitters coexist.
        if (render.lightParams.w <= 0.5f && render.lightParams.x > 0.0f) {
            GPUParticles_LightReceiverIdentity receiver = (GPUParticles_LightReceiverIdentity)0;
            receiver.emitterIndex = particle.emitterIndex;
            receiver.particleSlot = slot;
            receiver.policy = GPUParticles_DecodeReceiveLights(render.lightParams.z);
            receiver.flags = 3u;
            light = GPUParticles_GatherPointLighting(particle.position, receiver);
        }
    }
    PointResults[slot] = float4(light,0);
}
