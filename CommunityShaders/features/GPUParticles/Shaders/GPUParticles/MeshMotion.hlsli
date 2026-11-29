#ifndef GPUPARTICLES_MESH_MOTION_INCLUDED
#define GPUPARTICLES_MESH_MOTION_INCLUDED

#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/MeshState.hlsli"

// GPUParticlesMesh::Motion::History, 64 bytes. No main-pool/padding aliases.
struct MeshMotionHistory
{
    float4 positionAndSize; // absolute world xyz, evaluated size curve * particle.size
    float4 orientation;     // complete final unit quaternion, including 3D spin
    float4 axisScale;       // authored, possibly mirrored xyz; w is zero
    uint4 identity;         // raw CS render frame, simulation frame, original emitter, valid
};

// GPUParticlesMesh::Motion::Mapping, 32 bytes, indexed by ORIGINAL emitter index.
// A transparent/non-Mesh row is zero and never owns history storage.
struct MeshMotionMapping
{
    uint4 range;       // dense history base, quota, main slot base, original emitter
    uint4 publication; // Mesh state base, full Mesh generation low/high, admission (1)
};

bool MeshMotionIndex(uint mainSlot, uint emitterIndex, uint historyCount, MeshMotionMapping mapping, out uint index)
{
    index = 0;
    if (mapping.publication.w != 1 || !any(mapping.publication.yz != 0) || mapping.range.w != emitterIndex ||
        mapping.range.y == 0 || mainSlot < mapping.range.z || mainSlot - mapping.range.z >= mapping.range.y ||
        mapping.range.x > historyCount || mapping.range.y > historyCount - mapping.range.x) return false;
    index = mapping.range.x + (mainSlot - mapping.range.z);
    return true;
}

bool MeshMotionMappingValid(MeshMotionMapping mapping, uint emitterIndex, MeshEmitterGpu config, uint4 expectedPublication)
{
    return mapping.publication.w == 1 && mapping.range.w == emitterIndex &&
        all(mapping.publication.yz == expectedPublication.xy) && MeshPublicationValid(config, expectedPublication) &&
        config.states.w == emitterIndex && config.states.x == mapping.publication.x &&
        config.states.y == mapping.range.y && config.states.z == mapping.range.z;
}

// Unsigned subtraction deliberately handles UINT_MAX -> 0. A missed render frame
// is NOT repaired with an emitter's previous origin or by guessing from lifetime.
bool MeshMotionPreviousValid(MeshMotionHistory previous, uint emitterIndex, uint currentCSFrame, uint simulationFrame)
{
    float4 unit;
    float3 scale = previous.axisScale.xyz * previous.positionAndSize.w;
    return previous.identity.w == 1 && previous.identity.z == emitterIndex &&
        previous.identity.x == currentCSFrame - 1u && simulationFrame - previous.identity.y < 0x80000000u &&
        all(isfinite(previous.positionAndSize)) && all(isfinite(previous.axisScale)) && previous.axisScale.w == 0 &&
        all(isfinite(scale)) && all(abs(scale) >= 1e-10) && MeshUnitQuaternion(previous.orientation, unit);
}

// Caller first validates CPU generations/device, MappingValid, Index and PreviousValid.
// This is the same local -> absolute-world transform as MeshRenderVS, not a camera-relative approximation.
float3 MeshMotionTransformPrevious(MeshMotionHistory previous, float3 localPosition)
{
    return previous.positionAndSize.xyz + GPUParticles_CrossRotate(previous.orientation,
        localPosition * (previous.axisScale.xyz * previous.positionAndSize.w));
}

#ifdef GPUPARTICLES_MESH_HISTORY
#ifndef GPUPARTICLES_MESH
#error Mesh history emission requires GPUPARTICLES_MESH
#endif
RWStructuredBuffer<MeshMotionHistory> GPUParticles_MeshHistory : register(u4);
cbuffer MeshMotionEmitCB : register(b4)
{
    uint4 MeshMotionEmitRange;       // history base, quota, main slot base, original emitter
    uint4 MeshMotionEmitPublication; // full Mesh generation low/high, simulation frame, ready (1)
};

// All lanes reject an incoherent publication BEFORE acquiring a freelist slot.
// Physical stride and exact resource/view identities are CPU admission preconditions;
// GetDimensions' HLSL stride is not evidence of a real D3D11 buffer descriptor.
bool MeshMotionCanEmit(EmitterData currentEmitter, uint simulationFrame, MeshEmitterGpu config, uint4 expectedPublication)
{
    uint count, stride;
    GPUParticles_MeshHistory.GetDimensions(count, stride);
    return MeshMotionEmitPublication.w == 1 && any(MeshMotionEmitPublication.xy != 0) &&
        all(MeshMotionEmitPublication.xyz == expectedPublication.xyz) &&
        MeshMotionEmitPublication.z == simulationFrame && MeshPublicationValid(config, expectedPublication) &&
        MeshMotionEmitRange.y == currentEmitter.maxParticles && MeshMotionEmitRange.z == currentEmitter.slotBase &&
        MeshMotionEmitRange.w == currentEmitter.emitterIndex && MeshMotionEmitRange.x <= count &&
        MeshMotionEmitRange.y > 0 && MeshMotionEmitRange.y <= count - MeshMotionEmitRange.x;
}

void MeshMotionInvalidateBirth(uint mainSlot)
{
    // Range/publication were checked before Consume; the caller checked this slot.
    uint index = MeshMotionEmitRange.x + (mainSlot - MeshMotionEmitRange.z);
    GPUParticles_MeshHistory[index].identity.w = 0;
}
#endif
#endif
