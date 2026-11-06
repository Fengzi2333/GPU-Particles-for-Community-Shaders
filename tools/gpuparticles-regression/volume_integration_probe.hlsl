#include "GPUParticles/VolumeIntegration.hlsli"
struct CaseData {
    float4 origin, direction, lower, upper, coefficients, source;
};
StructuredBuffer<CaseData> cases : register(t0);
RWStructuredBuffer<float4> results : register(u0);
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint count, stride;
    cases.GetDimensions(count, stride);
    if (id.x >= count) return;
    CaseData c = cases[id.x];
    if (c.coefficients.w == 0) {
        float entry, exit;
        bool hit = GPUParticles_VolumeRayBox(c.origin.xyz, c.direction.xyz, c.lower.xyz, c.upper.xyz, entry, exit);
        results[id.x] = float4(hit ? 1 : 0, hit ? entry : 0, hit ? exit : 0, 0);
    } else {
        GPUParticlesVolumeIntegral integral = (GPUParticlesVolumeIntegral)0;
        if (c.coefficients.w == 2)
            GPUParticles_IntegrateVolumeSegment(integral, 1, float3(0.2f, 0.4f, 0.6f), 1);
        uint steps = max(1u, (uint)c.coefficients.z);
        for (uint s = 0; s < steps; ++s)
            GPUParticles_IntegrateVolumeSegment(integral, c.coefficients.x, c.source.xyz, c.coefficients.y / steps);
        results[id.x] = float4(integral.radiance, GPUParticles_VolumeTransmittance(integral));
    }
}
