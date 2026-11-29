#ifndef GPUPARTICLES_MESH_UPDATE_INCLUDED
#define GPUPARTICLES_MESH_UPDATE_INCLUDED
#include "GPUParticles/MeshState.hlsli"

RWStructuredBuffer<MeshState> GPUParticles_MeshStates : register(u3);
cbuffer MeshEmitterCB : register(b2) { MeshEmitterGpu GPUParticles_MeshEmitter; };
cbuffer MeshUpdatePublicationCB : register(b3) { uint4 GPUParticles_MeshExpectedPublication; };

// The caller owns current main-generation64/Mesh-generation64 CPU publication pairing.
// This additionally rejects a stale per-emitter/upload block before consuming a free slot.
bool GPUParticles_MeshCanUpdate(EmitterData currentEmitter, uint frameIndex, uint mainParticleCount, uint freelistCount, uint counterCount)
{
    uint count, stride;
    GPUParticles_MeshStates.GetDimensions(count, stride);
    MeshEmitterGpu config = GPUParticles_MeshEmitter;
    // HLSL stride is a declaration property on this backend, not proof of the bound
    // D3D buffer descriptor. StateRuntime validates physical stride/identity before dispatch.
    return MeshPublicationValid(config, GPUParticles_MeshExpectedPublication) &&
        currentEmitter.emitterIndex < counterCount && currentEmitter.slotBase <= mainParticleCount &&
        currentEmitter.maxParticles <= mainParticleCount - currentEmitter.slotBase &&
        currentEmitter.slotBase <= freelistCount && currentEmitter.maxParticles <= freelistCount - currentEmitter.slotBase &&
        GPUParticles_MeshExpectedPublication.z == frameIndex && config.mode.x <= 2 && config.mode.y <= 1 && config.mode.z <= 1 &&
        config.states.y == currentEmitter.maxParticles && config.states.z == currentEmitter.slotBase &&
        config.states.w == currentEmitter.emitterIndex && config.states.x <= count && config.states.y <= count - config.states.x;
}

bool GPUParticles_MeshUpdateIndex(uint slot, out uint index)
{
    uint count, stride;
    GPUParticles_MeshStates.GetDimensions(count, stride);
    return MeshStateIndex(slot, count, GPUParticles_MeshEmitter, index);
}
#endif
