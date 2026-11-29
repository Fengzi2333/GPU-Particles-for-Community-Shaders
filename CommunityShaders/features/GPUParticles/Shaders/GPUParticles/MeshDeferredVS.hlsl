// Opaque Mesh geometry adapter for the actual Lighting PS input contract.
// No legacy vertex/fragment shader, camera upload, viewport or material shading is duplicated.
#ifndef GPUPARTICLES_MESH_SURFACE
#error MeshDeferredVS requires GPUPARTICLES_MESH_SURFACE
#endif
#if defined(GPUPARTICLES_SORTED_LIST) || defined(GPUPARTICLES_VISIBLE_LIST) || defined(GPUPARTICLES_CROSS_BILLBOARD) || defined(GPUPARTICLES_RIBBON_RENDER) || defined(GPUPARTICLES_MESH_HISTORY)
#error MeshDeferredVS accepts only the single-emitter Opaque, non-sorted geometry path
#endif
#if defined(LANDSCAPE) || defined(SKINNED) || defined(MODELSPACENORMALS) || defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(HAIR) || defined(EYE) || defined(TREE_ANIM) || defined(PROJECTED_UV) || defined(LODOBJECTS) || defined(LODOBJECTSHD) || defined(LODLANDSCAPE) || defined(LODLANDNOISE) || defined(WORLD_MAP)
#error Unsupported Mesh surface vertex permutation
#endif

#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/MeshMotion.hlsli"
#include "GPUParticles/MeshRender.hlsli" // VS b4 is the original 64B publication, not PS Permutation b4.
#include "Common/FrameBuffer.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/LightingVertexInterface.hlsli"

cbuffer EmitterCB : register(b0) { EmitterData emitter; };
// Identical to the PS source's 16B b9: simulation tick, raw CS frame, ready, term mask.
cbuffer MeshSurfaceSourcePublicationCB : register(b9) { uint4 MeshSurfaceSourcePublication; };
StructuredBuffer<ParticleData> MeshParticles : register(t0);
// Original non-sorted global slot list; entry i MUST equal emitter.slotBase+i.
StructuredBuffer<uint> MeshEntries : register(t1);
StructuredBuffer<EmitterRenderData> MeshRenderData : register(t2);
#ifndef GPUPARTICLES_MESH_SURFACE_DIRECT
StructuredBuffer<uint2> MeshTriangleReferences : register(t10);
#endif
StructuredBuffer<MeshVertex> MeshVertices : register(t11);
StructuredBuffer<uint4> MeshTriangles : register(t12);
StructuredBuffer<MeshEmitterGpu> MeshEmitters : register(t13);
StructuredBuffer<MeshState> MeshStates : register(t14);
StructuredBuffer<uint4> MeshDrawEmitters : register(t15);
StructuredBuffer<MeshMotionHistory> MeshPrevious : register(t16);
StructuredBuffer<MeshMotionMapping> MeshHistoryMapping : register(t17);
// Same surface buffer as PS t110. Needed only for an actual material range check, not shading.
StructuredBuffer<MeshSurfaceGpu> MeshSurfaces : register(t110);

bool MeshDeferredCurrent()
{
    return MeshSurfaceSourcePublication.z == 1 && (MeshSurfaceSourcePublication.w & ~4095u) == 0 &&
        MeshSurfaceSourcePublication.y == SharedData::FrameCountAlwaysActive &&
        MeshDrawCurrent(MeshSurfaceSourcePublication.x) && MeshDrawPublication.w == MeshDrawMain.x;
}

// Unit TBN under non-uniform, possibly negative scale, in the native transposed-row convention.
bool MeshDeferredFrame(MeshVertex vertex, float3 scale, float4 orientation, out float3 normal, out float3 tangent)
{
    normal = 0; tangent = 0;
    if (!all(isfinite(vertex.position)) || !all(isfinite(vertex.normal)) || !all(isfinite(vertex.tangent)) ||
        !all(isfinite(vertex.uv)) || !all(isfinite(vertex.color)) || abs(vertex.tangent.w) < 1e-10) return false;
    normal = GPUParticles_CrossRotate(orientation, vertex.normal / scale);
    tangent = GPUParticles_CrossRotate(orientation, vertex.tangent.xyz * scale);
    float normalLength = dot(normal, normal);
    if (!isfinite(normalLength) || normalLength < 1e-12) return false;
    normal *= rsqrt(normalLength);
    tangent -= normal * dot(normal, tangent);
    float tangentLength = dot(tangent, tangent);
    if (!isfinite(tangentLength) || tangentLength < 1e-12) return false;
    tangent *= rsqrt(tangentLength);
    return all(isfinite(normal)) && all(isfinite(tangent));
}

VS_OUTPUT main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
    VS_OUTPUT empty = (VS_OUTPUT)0;
    empty.Position = float4(0, 0, 2, 1); // clipped, MeshFlags.x=0: never a surviving fallback surface
    uint count = 0, stride = 0;
#ifdef GPUPARTICLES_MESH_SURFACE_DIRECT
    // The host submits {3, quota*faceCount, 0, 0} after wide-integer/budget
    // admission. No bridge/indirect execution or t10 resource is required.
    if (!MeshDeferredCurrent() || vertexID >= 3) return empty;
    MeshDrawEmitters.GetDimensions(count, stride);
    if (emitter.emitterIndex >= count) return empty;
    uint4 draw = MeshDrawEmitters[emitter.emitterIndex];
    if (draw.w != 1 || draw.y == 0 || emitter.maxParticles == 0) return empty;
    MeshTriangles.GetDimensions(count, stride);
    if (draw.x > count || draw.y > count - draw.x) return empty;
    // Check the nonzero, physically bounded face count BEFORE any division.
    // Match Geometry::MaximumBufferElements: this is a representation bound,
    // NOT the configurable MeshTrianglesPerGroup budget (admitted by the CPU).
    // Bounding the product before multiplication also prevents uint32 overflow.
    const uint maximumGeometryElements = 1u << 27;
    if (draw.y > maximumGeometryElements || emitter.maxParticles > maximumGeometryElements / draw.y) return empty;
    uint directCount = emitter.maxParticles * draw.y;
    if (MeshDrawControl.z != directCount || instanceID >= directCount) return empty;
    uint2 reference = uint2(instanceID / draw.y, instanceID % draw.y);
#else
    MeshTriangleReferences.GetDimensions(count, stride);
    if (!MeshDeferredCurrent() || vertexID >= 3 || instanceID >= min(count, MeshDrawControl.z)) return empty;
    uint2 reference = MeshTriangleReferences[instanceID];
#endif
    if (reference.x >= emitter.maxParticles || reference.x > 0xFFFFFFFFu - emitter.slotBase) return empty;
    MeshEntries.GetDimensions(count, stride);
    if (emitter.maxParticles == 0 || emitter.maxParticles > count) return empty;
    uint slot = emitter.slotBase + reference.x;
    if (MeshEntries[reference.x] != slot) return empty;
    MeshParticles.GetDimensions(count, stride);
    if (emitter.slotBase > count || emitter.maxParticles > count - emitter.slotBase) return empty;
    ParticleData particle = MeshParticles[slot];
    if (particle.emitterIndex != emitter.emitterIndex || particle.maxLife <= 0 || particle.life >= particle.maxLife ||
        !isfinite(particle.life) || !isfinite(particle.maxLife) || !all(isfinite(particle.position))) return empty;
#ifndef GPUPARTICLES_MESH_SURFACE_DIRECT
    MeshDrawEmitters.GetDimensions(count, stride);
    if (emitter.emitterIndex >= count) return empty;
    uint4 draw = MeshDrawEmitters[emitter.emitterIndex];
    if (draw.w != 1 || draw.y == 0 || reference.y >= draw.y) return empty;
#endif
    MeshEmitters.GetDimensions(count, stride);
    if (emitter.emitterIndex >= count) return empty;
    MeshEmitterGpu config = MeshEmitters[emitter.emitterIndex];
    if (config.states.w != emitter.emitterIndex || config.states.y != emitter.maxParticles ||
        config.states.z != emitter.slotBase || !MeshPublicationValid(config, MeshDrawPublication)) return empty;
    MeshStates.GetDimensions(count, stride); uint stateIndex;
    if (!MeshStateIndex(slot, count, config, stateIndex)) return empty;
    MeshState state = MeshStates[stateIndex]; float4 orientation;
    if (state.valid != 1 || !MeshUnitQuaternion(MeshFinalOrientation(state, config), orientation)) return empty;
    MeshTriangles.GetDimensions(count, stride);
    if (draw.x > count || draw.y > count - draw.x) return empty;
    uint4 face = MeshTriangles[draw.x + reference.y];
    MeshVertices.GetDimensions(count, stride);
    if (any(face.xyz >= count) || face.w > 0xFFFFFFFFu - draw.z) return empty;
    uint materialIndex = draw.z + face.w;
    MeshSurfaces.GetDimensions(count, stride);
    if (materialIndex >= count) return empty;
    MeshRenderData.GetDimensions(count, stride);
    if (emitter.emitterIndex >= count) return empty;
    EmitterRenderData render = MeshRenderData[emitter.emitterIndex];
    if (render.slotParams.y != emitter.emitterIndex || render.slotParams.z != emitter.slotBase || render.slotParams.w != emitter.maxParticles) return empty;
    float lifetime = saturate(particle.life / max(particle.maxLife, 1e-5));
    float size = GPUParticles_SampleCurve4(render.sizeKeys, lifetime).x * particle.size;
    float3 scale = config.axisScale.xyz * size;
    float3 linearTint = GPUParticles_SampleCurve4(render.colorKeys, lifetime).rgb * particle.color;
    if (!all(isfinite(scale)) || any(abs(scale) < 1e-10) || !all(isfinite(linearTint)) ||
        !isfinite(config.axisScale.w) || !all(isfinite(FrameBuffer::CameraPosAdjust.xyz)) ||
        !all(isfinite(FrameBuffer::CameraPreviousPosAdjust.xyz))) return empty;

    // Validate the complete face identically in every lane: a single malformed
    // corner must not leave a clipped, partially live triangle carrying valid flags.
    bool faceValid = true;
    [unroll] for (uint corner = 0; corner < 3; ++corner) {
        MeshVertex candidate = MeshVertices[face[corner]];
        float3 candidateNormal = 0, candidateTangent = 0;
        bool frameValid = MeshDeferredFrame(candidate, scale, orientation, candidateNormal, candidateTangent);
        float3 candidateExtent = GPUParticles_CrossRotate(orientation, candidate.position * scale);
        precise float3 candidateRelative = (particle.position - FrameBuffer::CameraPosAdjust.xyz) + candidateExtent;
        float4 candidateClip = mul(FrameBuffer::CameraViewProj, float4(candidateRelative, 1));
        faceValid = faceValid && frameValid && all(isfinite(candidateRelative)) && all(isfinite(candidateClip));
    }
    if (!faceValid) return empty;
    MeshVertex vertex = MeshVertices[face[vertexID]];
    float3 normal, tangent;
    if (!MeshDeferredFrame(vertex, scale, orientation, normal, tangent)) return empty;
    float3 extent = GPUParticles_CrossRotate(orientation, vertex.position * scale);
    precise float3 worldPosition = (particle.position - FrameBuffer::CameraPosAdjust.xyz) + extent;
    // On birth/slot reuse/missing history keep the CURRENT absolute pose, but use
    // the PREVIOUS camera origin. Camera-only motion must not become zero motion.
    precise float3 previousWorldPosition = (particle.position - FrameBuffer::CameraPreviousPosAdjust.xyz) + extent;
    MeshHistoryMapping.GetDimensions(count, stride);
    if (emitter.emitterIndex < count) {
        MeshMotionMapping mapping = MeshHistoryMapping[emitter.emitterIndex];
        MeshPrevious.GetDimensions(count, stride); uint historyIndex;
        if (MeshMotionMappingValid(mapping, emitter.emitterIndex, config, MeshDrawPublication) &&
            MeshMotionIndex(slot, emitter.emitterIndex, count, mapping, historyIndex)) {
            MeshMotionHistory previous = MeshPrevious[historyIndex];
            if (MeshMotionPreviousValid(previous, emitter.emitterIndex, MeshSurfaceSourcePublication.y, MeshSurfaceSourcePublication.x)) {
                // Translate the stored CENTER before using the shared transform;
                // adding a tiny extent to a huge absolute coordinate first loses it.
                previous.positionAndSize.xyz -= FrameBuffer::CameraPreviousPosAdjust.xyz;
                float3 historyPosition = MeshMotionTransformPrevious(previous, vertex.position);
                if (all(isfinite(historyPosition))) previousWorldPosition = historyPosition;
            }
        }
    }
    if (!all(isfinite(previousWorldPosition))) return empty;
    float determinant = sign(scale.x) * sign(scale.y) * sign(scale.z);
    float handedness = sign(vertex.tangent.w) * determinant * (config.axisScale.w != 0 ? -1 : 1);
    float3 bitangent = cross(normal, tangent) * handedness;
    VS_OUTPUT result = (VS_OUTPUT)0;
    result.Position = mul(FrameBuffer::CameraViewProj, float4(worldPosition, 1));
    result.WorldPosition = float4(worldPosition, 1);
    result.PreviousWorldPosition = float4(previousWorldPosition, 1);
    result.TexCoord0 = float2(vertex.uv.x, config.axisScale.w != 0 ? 1 - vertex.uv.y : vertex.uv.y);
    result.TBN0 = float3(tangent.x, bitangent.x, normal.x);
    result.TBN1 = float3(tangent.y, bitangent.y, normal.y);
    result.TBN2 = float3(tangent.z, bitangent.z, normal.z);
    result.Color = vertex.color; // native source selects linear vertex RGB separately, exactly once
    result.FogParam = 0; // deferred surface source; fog is consumed by the native depth/composite chain
    result.ModelPosition = vertex.position;
    result.MeshMaterialIndex = materialIndex;
    result.MeshFlags = uint2(1, determinant < 0 ? 1 : 0);
    result.MeshLinearTint = linearTint; // particle RGB * lifecycle RGB, NOT vertex RGB or lifetime alpha
    return result;
}
