// Dispatch fixture only: all transform and T reconstruction use production code.
#include "GPUParticles/TransmittanceCommon.hlsli"

struct Receiver
{
    float3 world;
    uint cascade;
};
Texture2DArray<float> prefix : register(t0);
StructuredBuffer<Receiver> receivers : register(t1);
RWStructuredBuffer<float> results : register(u0);

[numthreads(16, 1, 1)]
void main(uint3 thread : SV_DispatchThreadID)
{
    uint count, stride;
    receivers.GetDimensions(count, stride);
    if (thread.x >= count)
        return;
    Receiver sample = receivers[thread.x];
    float3 uvDepth = mul(transmittanceProjection[sample.cascade], float4(sample.world, 1)).xyz;
    results[thread.x] = GPUParticles_QueryTransmittance(prefix, uvDepth, sample.cascade);
}
