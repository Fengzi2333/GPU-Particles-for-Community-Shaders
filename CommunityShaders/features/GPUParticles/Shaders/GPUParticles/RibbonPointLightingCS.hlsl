#define GPUPARTICLES_RIBBON_RENDER 1
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/Ribbon.hlsli"
#include "GPUParticles/PointLighting.hlsli"
StructuredBuffer<RibbonEndpoint> PointEndpoints : register(t0);
StructuredBuffer<EmitterRenderData> PointEmitterRenderData : register(t10);
StructuredBuffer<RibbonEmitterData> PointRibbonEmitters : register(t11);
struct RibbonEndpointPointResult { float3 irradiance; uint validEpoch; };
RWStructuredBuffer<RibbonEndpointPointResult> PointResults : register(u0);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint index = id.x + id.y * (1024u * 64u);
    uint count, stride, resultCount, renderCount, rbCount;
    PointEndpoints.GetDimensions(count, stride);
    PointResults.GetDimensions(resultCount, stride);
    PointEmitterRenderData.GetDimensions(renderCount, stride);
    PointRibbonEmitters.GetDimensions(rbCount, stride);
    if (index >= min(PointCounts.z, min(count, resultCount)))
        return;
    RibbonEndpoint endpoint = PointEndpoints[index];
    RibbonEndpointPointResult result;
    result.irradiance = 0;
    result.validEpoch = PointCounts.w;
    if (endpoint.valid == 1 && all(isfinite(endpoint.position)) && endpoint.emitterDense < rbCount) {
        RibbonEmitterData rb = PointRibbonEmitters[endpoint.emitterDense];
        uint emitterIndex = rb.render.w;
        if (emitterIndex < renderCount) {
            EmitterRenderData render = PointEmitterRenderData[emitterIndex];
            if (render.lightParams.x > 0.0f) {
                GPUParticles_LightReceiverIdentity receiver = (GPUParticles_LightReceiverIdentity)0;
                receiver.emitterIndex = emitterIndex;
                receiver.policy = GPUParticles_DecodeReceiveLights(render.lightParams.z);
                receiver.flags = 1u;
                if (rb.mode.x == 1u && index >= rb.render.x) {
                    receiver.particleSlot = rb.ranges.z + (index - rb.render.x);
                    receiver.flags |= 2u;
                }
                result.irradiance = GPUParticles_GatherPointLighting(endpoint.position, receiver);
            }
        }
    }
    PointResults[index] = result;
}
