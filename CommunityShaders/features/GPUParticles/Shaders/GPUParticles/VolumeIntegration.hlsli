#ifndef GPUPARTICLES_VOLUME_INTEGRATION
#define GPUPARTICLES_VOLUME_INTEGRATION
// Bit classification remains valid under fxc's normal (non-/Gis) runtime flags.
bool GPUParticles_VolumeFinite(float value) { return (asuint(value) & 0x7F800000u) != 0x7F800000u; }
bool GPUParticles_VolumeFinite(float3 value) { return all((asuint(value) & 0x7F800000u) != 0x7F800000u); }
// World ray direction is not renormalized after any affine transform: t stays
// in the caller's world-distance parameterization. Preserve tiny nonzero axes.
bool GPUParticles_VolumeRayBox(float3 origin, float3 direction, float3 lower, float3 upper, out float entry, out float exit)
{
    entry = 0;
    exit = 0;
    if (!GPUParticles_VolumeFinite(origin) || !GPUParticles_VolumeFinite(direction) || !GPUParticles_VolumeFinite(lower) || !GPUParticles_VolumeFinite(upper) ||
        any(lower > upper) || all(direction == 0.0f.xxx)) return false;
    entry = -3.402823466e38f;
    exit = 3.402823466e38f;
    [unroll] for (uint axis = 0; axis < 3; ++axis) {
        if (direction[axis] == 0.0f) {
            if (origin[axis] < lower[axis] || origin[axis] > upper[axis]) return false;
        } else {
            float first = (lower[axis] - origin[axis]) / direction[axis];
            float last = (upper[axis] - origin[axis]) / direction[axis];
            entry = max(entry, min(first, last));
            exit = min(exit, max(first, last));
            if (exit < entry) return false;
        }
    }
    return exit >= entry;
}
struct GPUParticlesVolumeIntegral
{
    float3 radiance;
    float opticalDepth;
    float3 radianceCompensation;
    float depthCompensation;
};
float GPUParticles_VolumeTransmittance(GPUParticlesVolumeIntegral integral)
{
    return exp(-integral.opticalDepth);
}
// Integral of exp(-sigma*x), with a stable zero-extinction limit. Keep optical
// depth, not a product of nearly-one floats; compensated sums also retain small
// contributions over long rays. Source is radiance per world distance, not albedo.
// Invalid coefficients are rejected without changing the accumulator.
void GPUParticles_IntegrateVolumeSegment(inout GPUParticlesVolumeIntegral integral,
    float extinction, float3 sourceCoefficient, float distance)
{
    if (!GPUParticles_VolumeFinite(extinction) || !GPUParticles_VolumeFinite(sourceCoefficient) || !GPUParticles_VolumeFinite(distance) ||
        extinction < 0 || any(sourceCoefficient < 0.0f.xxx) || distance <= 0) return;
    float opticalDepth = extinction * distance;
    if (!GPUParticles_VolumeFinite(opticalDepth)) return;
    float weight;
    if (opticalDepth < 0.01f) {
        weight = distance * (1.0f - opticalDepth * 0.5f + opticalDepth * opticalDepth / 6.0f - opticalDepth * opticalDepth * opticalDepth / 24.0f);
    } else {
        weight = (1.0f - exp(-opticalDepth)) / extinction;
    }
    // precise prevents fxc algebraic reassociation from removing compensation.
    precise float3 delta = GPUParticles_VolumeTransmittance(integral) * sourceCoefficient * weight - integral.radianceCompensation;
    precise float3 sum = integral.radiance + delta;
    integral.radianceCompensation = (sum - integral.radiance) - delta;
    integral.radiance = sum;
    precise float depthDelta = opticalDepth - integral.depthCompensation;
    precise float depthSum = integral.opticalDepth + depthDelta;
    integral.depthCompensation = (depthSum - integral.opticalDepth) - depthDelta;
    integral.opticalDepth = depthSum;
}
#endif
