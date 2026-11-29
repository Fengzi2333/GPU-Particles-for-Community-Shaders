#ifndef GPUPARTICLES_PARTICLE_MOTION_INCLUDED
#define GPUPARTICLES_PARTICLE_MOTION_INCLUDED

#include "Common/MotionBlur.hlsli"

// b1's draw flags. The render thread sets this only while the native motion RTV
// can be written with independent blending. Does not describe simulation state.
static const uint GPUParticles_MotionDrawFlag = 1u << 28u;

struct GPUParticles_MotionTargets
{
    float4 color : SV_Target0;
    float4 motion : SV_Target1;
};

// The centre's backward displacement uses this frame's world-space velocity.
// Keeping the current geometric offset in both poses preserves camera motion
// without guessing previous billboard facing, spin, or the previous sort index.
float3 GPUParticles_MotionDisplacement(float3 velocityWS, float dt)
{
    return all(isfinite(velocityWS)) && isfinite(dt) && dt > 0 ? velocityWS * dt : 0;
}

// Prepare CS's two camera-relative input positions, not a particle-specific
// screen projection or a different velocity encoding. Alpha is solely the
// blend weight for the native motion target; its ZW channels are never written.
GPUParticles_MotionTargets GPUParticles_ApplyMotion(
    float4 color, float3 positionWS, float3 eyeWS, float3 displacementWS, bool enabled)
{
    GPUParticles_MotionTargets result;
    result.color = color;
    result.motion = 0;
    [branch] if (!enabled || !isfinite(color.a) || color.a <= 0)
        return result;

    float4 current = float4(positionWS - eyeWS, 1);
    float4 previous = float4((positionWS - FrameBuffer::CameraPreviousPosAdjust.xyz) - displacementWS, 1);
    float currentW = dot(FrameBuffer::CameraViewProjUnjittered[3], current);
    float previousW = dot(FrameBuffer::CameraPreviousViewProjUnjittered[3], previous);
    if (any((asuint(current) & 0x7F800000u) == 0x7F800000u) ||
        any((asuint(previous) & 0x7F800000u) == 0x7F800000u) ||
        (asuint(currentW) & 0x7F800000u) == 0x7F800000u ||
        (asuint(previousW) & 0x7F800000u) == 0x7F800000u ||
        !(currentW > 1.0e-5) || !(previousW > 1.0e-5))
        return result;

    float2 motion = MotionBlur::GetSSMotionVector(current, previous);
    // No finite on-screen correspondence at projections separated by more
    // than the viewport. Preserve the underlying native motion in that case.
    if (all(isfinite(motion)) && all(abs(motion) < 1))
        result.motion = float4(motion, 0, saturate(color.a));
    return result;
}

#endif
