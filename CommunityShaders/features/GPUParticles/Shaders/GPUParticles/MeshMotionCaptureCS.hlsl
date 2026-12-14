#include "GPUParticles/MeshMotion.hlsli"
#include "GPUParticles/BatchCommon.hlsli"
#include "GPUParticles/InstancePose.hlsli"

StructuredBuffer<ParticleData> MeshMotionParticles : register(t0);
StructuredBuffer<MeshState> MeshMotionStates : register(t1);
StructuredBuffer<MeshEmitterGpu> MeshMotionEmitters : register(t2);
StructuredBuffer<EmitterRenderData> MeshMotionRenderData : register(t3);
StructuredBuffer<ActiveSlabChunk> MeshMotionCaptureChunks : register(t4);
StructuredBuffer<GPUParticles_InstancePose> GPUParticles_InstancePoses : register(t5);
RWStructuredBuffer<MeshMotionHistory> MeshMotionOutput : register(u0);

// GPUParticlesMesh::Motion::CaptureConstants, exactly 32 bytes at b0.
cbuffer MeshMotionCaptureCB : register(b0)
{
    uint4 MeshMotionCapturePublication; // Mesh generation lo/hi, simulation frame, main generation token
    uint4 MeshMotionCaptureFrame;       // raw CS render frame, simulation frame, activeChunkCount, ready
};

// Submitted ONCE per frame after all Opaque surface draws (static + dynamic), capturing
// 1:1 into OpaqueMeshHistory[stateIndex]. Capturing a frozen simulation is legal; a new
// CS render frame is still required.
[numthreads(64, 1, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    uint chunkIndex = groupID.x;
    if (MeshMotionCaptureFrame.w != 1 || MeshMotionCaptureFrame.y != MeshMotionCapturePublication.z ||
        chunkIndex >= MeshMotionCaptureFrame.z)
        return;

    ActiveSlabChunk chunk = MeshMotionCaptureChunks[chunkIndex];
    uint slot = chunk.chunkBase + groupThreadID.x;
    uint emitterIndex = chunk.instanceSlot;

    uint particleCount, stateCount, metadataCount, renderCount, historyCount, stride;
    MeshMotionParticles.GetDimensions(particleCount, stride);
    MeshMotionStates.GetDimensions(stateCount, stride);
    MeshMotionEmitters.GetDimensions(metadataCount, stride);
    MeshMotionRenderData.GetDimensions(renderCount, stride);
    MeshMotionOutput.GetDimensions(historyCount, stride);
    if (slot >= particleCount || emitterIndex >= metadataCount || emitterIndex >= renderCount)
        return;

    MeshEmitterGpu config = MeshMotionEmitters[emitterIndex];
    if (config.states.w != emitterIndex || !MeshPublicationValid(config, MeshMotionCapturePublication))
        return;

    uint stateIndex;
    if (!MeshStateIndex(slot, stateCount, config, stateIndex) || stateIndex >= historyCount)
        return;

    MeshMotionHistory result = (MeshMotionHistory)0;
    ParticleData particle = MeshMotionParticles[slot];
    MeshState state = MeshMotionStates[stateIndex];
    EmitterRenderData render = MeshMotionRenderData[emitterIndex];
    float4 orientation;
    // Invalid/dead slots are explicitly invalidated. A stale publication returns
    // without manufacturing a success stamp, so next-frame continuity rejects it.
    if (particle.emitterIndex == emitterIndex && particle.maxLife > 0 && particle.life < particle.maxLife &&
        isfinite(particle.life) && isfinite(particle.maxLife) && all(isfinite(particle.position)) &&
        (state.valid & 1u) != 0u && MeshUnitQuaternion(MeshFinalOrientation(state, config), orientation)) {
        float t = saturate(particle.life / max(particle.maxLife, 1e-5));
        float size = GPUParticles_SampleCurve4(render.sizeKeys, t).x * particle.size;
        float3 scale = config.axisScale.xyz * size;
        if (isfinite(size) && all(isfinite(scale)) && all(abs(scale) >= 1e-10)) {
            float3 worldPos = particle.position;
            float4 worldOrientation = orientation;
            GPUParticles_InstancePose pose;
            if (GPUParticles_LoadLocalPose(emitterIndex, GPUParticles_InstancePoses, pose)) {
                worldPos = GPUParticles_TransformPointToWorld(worldPos, pose);
                worldOrientation = normalize(GPUParticles_PoseQuatMul(pose.curRot, worldOrientation));
            }
            result.positionAndSize = float4(worldPos, size);
            result.orientation = worldOrientation;
            result.axisScale = float4(config.axisScale.xyz, 0);
            result.identity = uint4(MeshMotionCaptureFrame.xy, emitterIndex, state.valid);
        }
    }
    MeshMotionOutput[stateIndex] = result;
}
