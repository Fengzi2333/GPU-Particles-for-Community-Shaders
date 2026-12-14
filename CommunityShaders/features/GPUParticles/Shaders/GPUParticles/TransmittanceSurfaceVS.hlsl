// Compile exactly one adapter; no camera/display resources in the surface pass.
#if (defined(GPUPARTICLES_CROSS_BILLBOARD) && defined(GPUPARTICLES_RIBBON_RENDER)) || \
    (defined(GPUPARTICLES_L4_MESH) && (defined(GPUPARTICLES_CROSS_BILLBOARD) || defined(GPUPARTICLES_RIBBON_RENDER))) || \
    defined(GPUPARTICLES_SORTED_LIST) || defined(GPUPARTICLES_VISIBLE_LIST)
#error TransmittanceSurfaceVS expects one direct geometry adapter
#endif
#ifdef GPUPARTICLES_L4_MESH
// The shared Mesh adapter owns t0; do not also declare RenderVS's particle buffer.
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/TransmittanceSurface.hlsli"
#include "GPUParticles/MeshShadowGeometry.hlsli"
cbuffer EmitterCB : register(b0) { EmitterData emitter; };
#else
#define GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
#include "GPUParticles/RenderVS.hlsl"

bool GPUParticles_SurfaceLoadParticle(uint base, uint quota, uint local, out ParticleData particle)
{
    particle = (ParticleData)0;
    uint count, stride;
    particles.GetDimensions(count, stride);
    if (base > count || quota > count - base || local >= quota)
        return false;
    particle = particles[base + local];
    return particle.emitterIndex == surfaceDraw.x && isfinite(particle.life) && isfinite(particle.maxLife) &&
        particle.life >= 0 && particle.maxLife > 0 && particle.life < particle.maxLife &&
        all(isfinite(particle.position)) && isfinite(particle.size);
}
#endif

#ifdef GPUPARTICLES_RIBBON_RENDER
#include "GPUParticles/RibbonRender.hlsli"
#endif

void GPUParticles_BuildSurface(uint vertexID, uint instanceID, out GPUParticles_SurfaceVertex result)
{
    result = (GPUParticles_SurfaceVertex)0;
    float directionLengthSquared = dot(surfaceLightTravel.xyz, surfaceLightTravel.xyz);
    if (surfaceDraw.x != emitter.emitterIndex || instanceID >= surfaceDraw.z || surfaceDraw.w != 0 ||
        (surfaceDraw.y & ~GPUParticles_SurfaceWrapU) != 0 ||
        !isfinite(directionLengthSquared) || abs(directionLengthSquared - 1.0f) > 1e-3f)
        return;

#if defined(GPUPARTICLES_L4_MESH)
    float3 center, extent;
    float2 uv;
    float age;
    if (MeshShadowVertex(emitter, surfaceMeshPublication, surfaceDraw.z, vertexID, instanceID, center, extent, uv, age))
        GPUParticles_SetSurfaceVertex(center + extent, uv, GPUParticles_SampleCurve4(emitter.colorKeys, age).a, result);
#elif defined(GPUPARTICLES_RIBBON_RENDER)
    if (vertexID >= 4 || RibbonDraw.x != surfaceDraw.z || RibbonDraw.y != 1 || (RibbonPublication.w & 1u) == 0)
        return;
    uint count, stride, dense = RibbonPublication.w >> 2;
    RibbonEmitters.GetDimensions(count, stride);
    if (dense >= count)
        return;
    uint segmentBase = RibbonEmitters[dense].render.y;
    if (instanceID > 0xFFFFFFFFu - segmentBase)
        return;
    RibbonRenderPrepared(vertexID, segmentBase + instanceID, 0, result);
#else
    if (vertexID >= 4)
        return;
    uint local = instanceID;
#ifdef GPUPARTICLES_CROSS_BILLBOARD
    uint planes = GPUParticles_DrawGeometry.x;
    if (planes == 0 || GPUParticles_DrawGeometry.w != 0 || GPUParticles_DrawGeometry.y != emitter.maxParticles)
        return;
    if (surfaceDraw.z / planes != emitter.maxParticles || surfaceDraw.z % planes != 0)
        return;
    uint plane = instanceID % planes;
    local = instanceID / planes;
#else
    if (surfaceDraw.z != emitter.maxParticles)
        return;
#endif
    ParticleData particle;
    if (!GPUParticles_SurfaceLoadParticle(emitter.slotBase, emitter.maxParticles, local, particle))
        return;
    float age = particle.life / max(particle.maxLife, 1e-5);
    float size = GPUParticles_SampleCurve4(emitter.sizeKeys, age).x * particle.size;
    float coverage = GPUParticles_SampleCurve4(emitter.colorKeys, age).a;
    float2 corner = GPUParticles_QuadCorner(vertexID);
    if (!isfinite(size) || size == 0)
        return;
#ifdef GPUPARTICLES_CROSS_BILLBOARD
    uint count, stride;
    GPUParticles_CrossEmitters.GetDimensions(count, stride);
    if (surfaceDraw.x >= count)
        return;
    GPUParticles_CrossEmitterData geometry = GPUParticles_CrossEmitters[surfaceDraw.x];
    if (geometry.modeParams.x == 0xFFFFFFFFu || geometry.modeParams.z != planes ||
        geometry.identityParams.x != surfaceDraw.x || geometry.stateParams.w != GPUParticles_DrawGeometry.z ||
        geometry.stateParams.z != emitter.slotBase || geometry.stateParams.y != emitter.maxParticles ||
        !all(isfinite(geometry.axisScale.xyz)) || !all(isfinite(geometry.layoutAngles.xy)))
        return;
    GPUParticles_CrossStates.GetDimensions(count, stride);
    if (geometry.stateParams.x > count || emitter.maxParticles > count - geometry.stateParams.x)
        return;
    GPUParticles_CrossState state = GPUParticles_CrossStates[geometry.stateParams.x + local];
    if (state.valid != 1 || !all(isfinite(state.baseOrientation)) || !isfinite(state.angleRadians))
        return;
    float3 offset = GPUParticles_CrossVertexOffset(geometry, state, plane, size, corner);
    GPUParticles_InstancePose pose;
    float3 worldPos = particle.position;
    if (GPUParticles_LoadLocalPose(surfaceDraw.x, GPUParticles_InstancePoses, pose)) {
        worldPos = GPUParticles_TransformPointToWorld(particle.position, pose);
        offset = GPUParticles_TransformVectorToWorld(offset, pose);
    }
#else
    // Camera-facing display quads become parallel sun-facing quads. The basis
    // is deterministic in world space and shared by both cascades.
    const float3 travel = surfaceLightTravel.xyz;
    float3 upReference = abs(travel.z) < .999f ? float3(0, 0, 1) : float3(0, 1, 0);
    float3 right = normalize(cross(upReference, travel));
    float3 up = cross(travel, right);
    float2 extent = GPUParticles_QuadExtent(corner, size);
    float3 offset = right * extent.x + up * extent.y;
    GPUParticles_InstancePose pose;
    float3 worldPos = particle.position;
    if (GPUParticles_LoadLocalPose(surfaceDraw.x, GPUParticles_InstancePoses, pose))
        worldPos = GPUParticles_TransformPointToWorld(particle.position, pose);
#endif
    GPUParticles_SetSurfaceVertex(worldPos + offset, corner * .5f + .5f, coverage, result);
#endif
}

GPUParticles_SurfaceVertex main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
    GPUParticles_SurfaceVertex result;
    GPUParticles_BuildSurface(vertexID, instanceID, result);
    return result;
}
