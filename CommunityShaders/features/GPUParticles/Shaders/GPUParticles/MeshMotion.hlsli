#ifndef GPUPARTICLES_MESH_MOTION_INCLUDED
#define GPUPARTICLES_MESH_MOTION_INCLUDED

#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/MeshState.hlsli"

// GPUParticlesMesh::Motion::History, 64 bytes, 1:1 SoA indexed by MeshState's stateIndex.
struct MeshMotionHistory
{
    float4 positionAndSize; // absolute world xyz, evaluated size curve * particle.size
    float4 orientation;     // complete final unit quaternion, including 3D spin
    float4 axisScale;       // authored, possibly mirrored xyz; w is zero
    uint4 identity;         // raw CS render frame, simulation frame, emitterIndex (globalInstanceId), birthToken
};

// Unsigned subtraction deliberately handles UINT_MAX -> 0. A missed render frame
// is NOT repaired with an emitter's previous origin or by guessing from lifetime.
bool MeshMotionPreviousValid(MeshMotionHistory previous, uint emitterIndex, uint currentCSFrame, uint simulationFrame, uint currentBirthToken)
{
    float4 unit;
    float3 scale = previous.axisScale.xyz * previous.positionAndSize.w;
    return (currentBirthToken & 1u) != 0u && previous.identity.w == currentBirthToken &&
        previous.identity.z == emitterIndex && previous.identity.x == currentCSFrame - 1u &&
        simulationFrame - previous.identity.y < 0x80000000u &&
        all(isfinite(previous.positionAndSize)) && all(isfinite(previous.axisScale)) && previous.axisScale.w == 0 &&
        all(isfinite(scale)) && all(abs(scale) >= 1e-10) && MeshUnitQuaternion(previous.orientation, unit);
}

// Caller first validates CPU generations/device, stateIndex bounds and PreviousValid.
// This is the same local -> absolute-world transform as MeshRenderVS, not a camera-relative approximation.
float3 MeshMotionTransformPrevious(MeshMotionHistory previous, float3 localPosition)
{
    return previous.positionAndSize.xyz + GPUParticles_CrossRotate(previous.orientation,
        localPosition * (previous.axisScale.xyz * previous.positionAndSize.w));
}
#endif
