#ifndef GPUPARTICLES_MESH_SHADOW_GEOMETRY_INCLUDED
#define GPUPARTICLES_MESH_SHADOW_GEOMETRY_INCLUDED
#include "GPUParticles/MeshState.hlsli"
#include "GPUParticles/MeshRenderGeometry.hlsli"
#include "GPUParticles/InstancePose.hlsli"

// Shared, unsorted geometry for the native solid and L4 translucent submissions.
StructuredBuffer<ParticleData> MeshShadowParticles : register(t0);
StructuredBuffer<MeshVertex> MeshShadowVertices : register(t11);
StructuredBuffer<uint4> MeshShadowTriangles : register(t12);
StructuredBuffer<MeshEmitterGpu> MeshShadowEmitters : register(t13);
StructuredBuffer<MeshState> MeshShadowStates : register(t14);
StructuredBuffer<uint4> MeshShadowDraws : register(t15);
StructuredBuffer<GPUParticles_InstancePose> GPUParticles_InstancePoses : register(t19);

bool MeshShadowVertex(EmitterData source, uint4 publication, uint instances, uint vertexID, uint instanceID,
    out float3 center, out float3 extent, out float2 uv, out float age)
{
    center = extent = 0;
    uv = 0;
    age = 0;
    uint count, stride;
    MeshShadowDraws.GetDimensions(count, stride);
    if (vertexID >= 3 || instanceID >= instances || source.emitterIndex >= count)
        return false;
    uint4 draw = MeshShadowDraws[source.emitterIndex];
    MeshShadowTriangles.GetDimensions(count, stride);
    if (draw.w != 1 || draw.y == 0 || draw.x > count || draw.y > count - draw.x)
        return false;
    if (instances / draw.y != source.maxParticles || instances % draw.y != 0)
        return false;
    uint local = instanceID / draw.y;
    MeshShadowParticles.GetDimensions(count, stride);
    if (source.slotBase > count || source.maxParticles > count - source.slotBase || local >= source.maxParticles)
        return false;
    uint slot = source.slotBase + local;
    ParticleData particle = MeshShadowParticles[slot];
    if (particle.emitterIndex != source.emitterIndex || !isfinite(particle.life) || !isfinite(particle.maxLife) ||
        particle.life < 0 || particle.maxLife <= 0 || particle.life >= particle.maxLife ||
        !all(isfinite(particle.position)) || !isfinite(particle.size))
        return false;

    MeshShadowEmitters.GetDimensions(count, stride);
    if (source.emitterIndex >= count)
        return false;
    MeshEmitterGpu config = MeshShadowEmitters[source.emitterIndex];
    if (config.states.w != source.emitterIndex || config.states.y != source.maxParticles ||
        config.states.z != source.slotBase || !MeshPublicationValid(config, publication) || !all(isfinite(config.axisScale)))
        return false;
    MeshShadowStates.GetDimensions(count, stride);
    uint stateIndex;
    if (!MeshStateIndex(slot, count, config, stateIndex))
        return false;
    MeshState state = MeshShadowStates[stateIndex];
    float4 orientation;
    if ((state.valid & 1u) == 0u || !MeshUnitQuaternion(MeshFinalOrientation(state, config), orientation))
        return false;
    float3 worldCenter = particle.position;
    GPUParticles_InstancePose pose;
    if (GPUParticles_LoadLocalPose(source.emitterIndex, GPUParticles_InstancePoses, pose)) {
        worldCenter = GPUParticles_TransformPointToWorld(particle.position, pose);
        orientation = normalize(GPUParticles_PoseQuatMul(pose.curRot, orientation));
    }

    uint4 face = MeshShadowTriangles[draw.x + instanceID % draw.y];
    MeshShadowVertices.GetDimensions(count, stride);
    if (any(face.xyz >= count))
        return false;
    age = particle.life / max(particle.maxLife, 1e-5);
    float3 scale = config.axisScale.xyz * (GPUParticles_SampleCurve4(source.sizeKeys, age).x * particle.size);
    if (!all(isfinite(scale)) || any(abs(scale) < 1e-10))
        return false;
    // All lanes reject a malformed face, so clipping cannot turn it into a partial caster.
    bool valid = true;
    [unroll] for (uint corner = 0; corner < 3; ++corner) {
        MeshVertex vertex = MeshShadowVertices[face[corner]];
        float3 transformed = MeshRenderVertexExtent(vertex, scale, orientation);
        valid = valid && all(isfinite(transformed)) && all(isfinite(vertex.uv));
        if (corner == vertexID) {
            extent = transformed;
            uv = MeshRenderVertexUV(vertex, config.axisScale.w);
        }
    }
    center = worldCenter;
    return valid;
}
#endif
