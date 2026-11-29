#include "GPUParticles/MeshMotion.hlsli"

StructuredBuffer<ParticleData> MeshMotionParticles : register(t0);
StructuredBuffer<MeshState> MeshMotionStates : register(t1);
StructuredBuffer<MeshEmitterGpu> MeshMotionEmitters : register(t2);
StructuredBuffer<EmitterRenderData> MeshMotionRenderData : register(t3);
RWStructuredBuffer<MeshMotionHistory> MeshMotionOutput : register(u0);

// GPUParticlesMesh::Motion::CaptureConstants, exactly 64 bytes at b0.
cbuffer MeshMotionCaptureCB : register(b0)
{
    MeshMotionMapping MeshMotionCaptureMapping;
    uint4 MeshMotionCapturePublication; // Mesh generation lo/hi, simulation frame, main generation token
    uint4 MeshMotionCaptureFrame;       // raw CS render frame, simulation frame, original emitter, ready
};

// Submitted ONCE per successfully drawn Opaque emitter, AFTER its whole surface group.
// Capturing a frozen simulation is legal; a new CS render frame is still required.
[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint local = dispatchThreadID.x;
    MeshMotionMapping mapping = MeshMotionCaptureMapping;
    uint emitterIndex = MeshMotionCaptureFrame.z;
    if (MeshMotionCaptureFrame.w != 1 || MeshMotionCaptureFrame.y != MeshMotionCapturePublication.z ||
        mapping.range.w != emitterIndex || local >= mapping.range.y || local > 0xFFFFFFFFu - mapping.range.z) return;
    uint historyCount, stride;
    MeshMotionOutput.GetDimensions(historyCount, stride);
    uint slot = mapping.range.z + local, historyIndex;
    if (!MeshMotionIndex(slot, emitterIndex, historyCount, mapping, historyIndex)) return;
    uint particleCount, stateCount, metadataCount, renderCount;
    MeshMotionParticles.GetDimensions(particleCount, stride);
    MeshMotionStates.GetDimensions(stateCount, stride);
    MeshMotionEmitters.GetDimensions(metadataCount, stride);
    MeshMotionRenderData.GetDimensions(renderCount, stride);
    if (slot >= particleCount || emitterIndex >= metadataCount || emitterIndex >= renderCount) return;
    MeshEmitterGpu config = MeshMotionEmitters[emitterIndex];
    if (!MeshMotionMappingValid(mapping, emitterIndex, config, MeshMotionCapturePublication)) return;
    uint stateIndex;
    if (!MeshStateIndex(slot, stateCount, config, stateIndex)) return;
    MeshMotionHistory result = (MeshMotionHistory)0;
    ParticleData particle = MeshMotionParticles[slot];
    MeshState state = MeshMotionStates[stateIndex];
    EmitterRenderData render = MeshMotionRenderData[emitterIndex];
    float4 orientation;
    // Invalid/dead slots are explicitly invalidated. A stale publication returns
    // without manufacturing a success stamp, so next-frame continuity rejects it.
    if (particle.emitterIndex == emitterIndex && particle.maxLife > 0 && particle.life < particle.maxLife &&
        isfinite(particle.life) && isfinite(particle.maxLife) && all(isfinite(particle.position)) &&
        state.valid == 1 && MeshUnitQuaternion(MeshFinalOrientation(state, config), orientation)) {
        float t = saturate(particle.life / max(particle.maxLife, 1e-5));
        float size = GPUParticles_SampleCurve4(render.sizeKeys, t).x * particle.size;
        float3 scale = config.axisScale.xyz * size;
        if (isfinite(size) && all(isfinite(scale)) && all(abs(scale) >= 1e-10)) {
            result.positionAndSize = float4(particle.position, size);
            result.orientation = orientation;
            result.axisScale = float4(config.axisScale.xyz, 0);
            result.identity = uint4(MeshMotionCaptureFrame.xy, emitterIndex, 1);
        }
    }
    MeshMotionOutput[historyIndex] = result;
}
