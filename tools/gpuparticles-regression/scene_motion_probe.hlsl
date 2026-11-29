#include "GPUParticles/ParticleMotion.hlsli"

cbuffer SceneMotionProbe : register(b0)
{
    float4 ProbeColor;
    float4 ProbePositionAndEnabled;
    float4 ProbeVelocityAndStep;
    float4 ProbeEye;
};

float4 Vertex(uint vertex : SV_VertexID) : SV_Position
{
    return float4(vertex == 2 ? 3 : -1, vertex == 1 ? -3 : 1, 0, 1);
}

GPUParticles_MotionTargets Pixel(float4 position : SV_Position)
{
    return GPUParticles_ApplyMotion(ProbeColor, ProbePositionAndEnabled.xyz, ProbeEye.xyz,
        GPUParticles_MotionDisplacement(ProbeVelocityAndStep.xyz, ProbeVelocityAndStep.w),
        ProbePositionAndEnabled.w != 0);
}

// Same fixture input, without the motion adapter or a second render target.
float4 ColorOnly() : SV_Target0
{
    return ProbeColor;
}
