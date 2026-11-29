#ifndef GPUPARTICLES_POINT_LIGHTING
#define GPUPARTICLES_POINT_LIGHTING
#include "Common/Color.hlsli"
namespace LightLimitFix {
#include "LightLimitFix/Common.hlsli"
}
#if defined(INVERSE_SQUARE_LIGHTING)
#include "InverseSquareLighting/InverseSquareLighting.hlsli"
#endif

#include "Common/LocalLightReceiver.hlsli"
// Surface opt-in changes bindings/context only; the legacy preprocessing path is unchanged.
#ifndef GPUPARTICLES_POINT_CONTEXT
#define GPUPARTICLES_POINT_CONTEXT
#define GPUPARTICLES_POINT_ARGUMENTS
#endif
#ifdef GPUPARTICLES_POINT_SURFACE
#define GPUPARTICLES_POINT_CB b7
#define GPUPARTICLES_POINT_LIGHTS t60
#define GPUPARTICLES_POINT_LIST t61
#define GPUPARTICLES_POINT_GRID t62
#define GPUPARTICLES_POINT_SHADOWS t63
#define GPUPARTICLES_POINT_ROOMS t64
#define GPUPARTICLES_POINT_MAP t65
#define GPUPARTICLES_POINT_SAMPLER s3
#define GPUPARTICLES_POINT_RESULT SurfaceMetallicRoughness::Lobes
#define GPUPARTICLES_POINT_ZERO (SurfaceMetallicRoughness::Lobes)0
#define GPUPARTICLES_POINT_ADD(target, value) { SurfaceMetallicRoughness::Lobes sampleLobes = value; target.diffuse += sampleLobes.diffuse; target.specular += sampleLobes.specular; }
#else
#define GPUPARTICLES_POINT_CB b0
#define GPUPARTICLES_POINT_LIGHTS t1
#define GPUPARTICLES_POINT_LIST t2
#define GPUPARTICLES_POINT_GRID t3
#define GPUPARTICLES_POINT_SHADOWS t4
#define GPUPARTICLES_POINT_ROOMS t5
#define GPUPARTICLES_POINT_MAP t6
#define GPUPARTICLES_POINT_SAMPLER s0
#define GPUPARTICLES_POINT_RESULT float3
#define GPUPARTICLES_POINT_ZERO 0
#define GPUPARTICLES_POINT_ADD(target, value) target += value
#endif
cbuffer PointLightingCB : register(GPUPARTICLES_POINT_CB)
{
    row_major float4x4 PointView;
    row_major float4x4 PointProjection;
    float4 PointCamera;
    float4 PointDepth; // near, far, third person, unused
    uint4 PointCluster; // dimensions, clustered light count
    uint4 PointCounts; // light count, room shape count, pool capacity, epoch
};
StructuredBuffer<LightLimitFix::Light> PointLights : register(GPUPARTICLES_POINT_LIGHTS);
StructuredBuffer<uint> PointList : register(GPUPARTICLES_POINT_LIST);
StructuredBuffer<LightLimitFix::LightGrid> PointGrid : register(GPUPARTICLES_POINT_GRID);
StructuredBuffer<ParticlePointShadow> PointShadows : register(GPUPARTICLES_POINT_SHADOWS);
StructuredBuffer<ParticlePointRoom> PointRooms : register(GPUPARTICLES_POINT_ROOMS);
Texture2DArray<float> PointShadowMap : register(GPUPARTICLES_POINT_MAP);
SamplerState PointSampler : register(GPUPARTICLES_POINT_SAMPLER);

uint4 GPUParticles_PointRooms(float3 world)
{
    return LocalLightReceiver::Rooms(world,PointRooms,PointCounts.y);
}

// Returns false for unrepresented centres. Caller traverses the complete admitted
// light table, never rejects a visible billboard merely because its centre is offscreen.
bool GPUParticles_PointCluster(float3 world, out uint index)
{
    index = 0;
    if (any(PointCluster.xyz == 0) || !all(isfinite(world)) || !all(isfinite(PointDepth.xy)) || PointDepth.x <= 0 || PointDepth.y <= PointDepth.x) return false;
#ifdef GPUPARTICLES_POINT_SURFACE
    float3 view = mul(PointView, float4(world - PointCamera.xyz,1)).xyz;
    float4 clip = mul(PointProjection,float4(view,1));
#else
    float3 view = mul(FrameBuffer::CameraView, float4(world - PointCamera.xyz,1)).xyz;
    float4 clip = mul(FrameBuffer::CameraProj,float4(view,1));
#endif
    if (!all(isfinite(clip)) || clip.w <= 1e-6 || view.z <= PointDepth.x || view.z >= PointDepth.y) return false;
    float2 uv = clip.xy / clip.w * float2(.5,-.5) + .5;
    if (any(uv <= 0) || any(uv >= 1)) return false;
#ifdef GPUPARTICLES_POINT_SURFACE
    if (PointDepth.z == 0) uv = .5;
#else
    if (FrameBuffer::FrameParams.y == 0) uv = .5; // Same explicit first-person rule as LLF.
#endif
    return LightLimitFix::TryGetLogarithmicClusterIndex(uv, view.z, PointDepth.x, PointDepth.y, PointCluster.xyz, index);
}

// History branch world-space projection: kept distinct from Utility's preprocessed
// matrices and falloff exponent. Missing coverage never removes ordinary point light.
float GPUParticles_PointShadow(uint index, float3 world)
{
    return LocalLightReceiver::Shadow(index,world,PointShadows,PointShadowMap,PointSampler,PointCounts.w);
}

GPUPARTICLES_POINT_RESULT GPUParticles_PointLight(uint index,float3 world,uint4 rooms GPUPARTICLES_POINT_CONTEXT)
{
    uint count,stride; PointLights.GetDimensions(count,stride);
    if(index >= min(count,PointCounts.x) || index >= 1024) return GPUPARTICLES_POINT_ZERO;
    LightLimitFix::Light light = PointLights[index];
    if ((light.lightFlags & LightLimitFix::LightFlags::Disabled) || !isfinite(light.radius) || light.radius <= 0 || !isfinite(light.fade) || light.fade <= 0 || !all(isfinite(light.color))) return GPUPARTICLES_POINT_ZERO;
    // Provisional unknown-room semantics: no known room bits => no extra rejection.
    if ((light.lightFlags & LightLimitFix::LightFlags::PortalStrict) && any(rooms != 0) && !any((rooms & light.roomFlags) != 0)) return GPUPARTICLES_POINT_ZERO;
    float distance = length(world - PointCamera.xyz - light.positionWS.xyz);
    if (!isfinite(distance) || distance >= light.radius) return GPUPARTICLES_POINT_ZERO;
    float attenuation;
#if defined(INVERSE_SQUARE_LIGHTING)
    // The upstream lerp computes BOTH sides; 0 * infinity at the centre is still NaN.
    light.invRadius = rcp(light.radius);
    light.sizeBias = max(isfinite(light.sizeBias) ? light.sizeBias : 0,1e-4);
    if (!isfinite(light.fadeZone) || light.fadeZone < 0) return GPUPARTICLES_POINT_ZERO;
    attenuation = InverseSquareLighting::GetAttenuation(distance,light);
#else
    attenuation = saturate(1 - distance * distance / (light.radius * light.radius));
#endif
#ifdef GPUPARTICLES_POINT_SURFACE
    float3 delta = PointCamera.xyz + light.positionWS.xyz - world;
    if (distance <= 1e-6) return GPUPARTICLES_POINT_ZERO; // Undefined L at the light centre has no surface lobe.
    SurfaceMetallicRoughness::Lobes lobes = SurfaceMetallicRoughness::EvaluateDirect(material, normalWS, viewWS,
        delta / distance, SurfaceMetallicRoughness::FromTraditionalLight(
            Color::PointLight(light.color,(light.lightFlags & LightLimitFix::LightFlags::Linear) != 0)) * attenuation * light.fade,
        GPUParticles_PointShadow(index,world));
    if (!all(isfinite(lobes.diffuse)) || !all(isfinite(lobes.specular))) return GPUPARTICLES_POINT_ZERO;
    return lobes;
#else
    float3 result = Color::PointLight(light.color,(light.lightFlags & LightLimitFix::LightFlags::Linear) != 0) *
        attenuation * light.fade * Color::VanillaNormalization() * GPUParticles_PointShadow(index,world);
    return all(isfinite(result)) ? max(result,0) : 0;
#endif
}

GPUPARTICLES_POINT_RESULT GPUParticles_GatherPointLighting(float3 world GPUPARTICLES_POINT_CONTEXT)
{
    if (!all(isfinite(world))) return GPUPARTICLES_POINT_ZERO;
    uint4 rooms = GPUParticles_PointRooms(world);
    uint cluster; uint gridCount,stride,listCount;
    PointGrid.GetDimensions(gridCount,stride); PointList.GetDimensions(listCount,stride);
    bool clustered = GPUParticles_PointCluster(world,cluster) && cluster < gridCount;
    LightLimitFix::LightGrid grid = (LightLimitFix::LightGrid)0;
    if(clustered) {
        grid = PointGrid[cluster];
        clustered = grid.lightCount < MAX_CLUSTER_LIGHTS && grid.offset <= listCount && grid.lightCount <= listCount - grid.offset;
        // A full cluster can be truncated by upstream; use full table rather than drop contributions.
    }
    GPUPARTICLES_POINT_RESULT result = GPUPARTICLES_POINT_ZERO;
    uint count = clustered ? grid.lightCount : min(PointCounts.x,1024);
    [loop] for(uint i=0;i<count;++i) {
        uint index = clustered ? PointList[grid.offset+i] : i;
        if (!clustered || index < PointCluster.w) GPUPARTICLES_POINT_ADD(result, GPUParticles_PointLight(index,world,rooms GPUPARTICLES_POINT_ARGUMENTS));
    }
    if(clustered) {
        [loop] for(uint extra=PointCluster.w;extra<min(PointCounts.x,1024);++extra)
            GPUPARTICLES_POINT_ADD(result, GPUParticles_PointLight(extra,world,rooms GPUPARTICLES_POINT_ARGUMENTS));
    }
#ifdef GPUPARTICLES_POINT_SURFACE
    if (!all(isfinite(result.diffuse)) || !all(isfinite(result.specular))) return GPUPARTICLES_POINT_ZERO;
    return result;
#else
    return all(isfinite(result)) ? result : 0;
#endif
}
#endif
