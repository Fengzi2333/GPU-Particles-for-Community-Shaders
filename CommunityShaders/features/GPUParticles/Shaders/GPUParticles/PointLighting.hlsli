#ifndef GPUPARTICLES_POINT_LIGHTING
#define GPUPARTICLES_POINT_LIGHTING
#include "Common/Color.hlsli"
namespace LightLimitFix {
#include "LightLimitFix/Common.hlsli"
}
#if defined(INVERSE_SQUARE_LIGHTING) || defined(ISL)
#include "InverseSquareLighting/InverseSquareLighting.hlsli"
#endif

#include "Common/LocalLightReceiver.hlsli"
#include "GPUParticles/ParticleSceneLightContract.hlsli"

// Surface and Volume opt-in change bindings/context only; the legacy compute path is unchanged.
#ifndef GPUPARTICLES_POINT_CONTEXT
#define GPUPARTICLES_POINT_CONTEXT
#define GPUPARTICLES_POINT_ARGUMENTS
#endif
#if defined(GPUPARTICLES_POINT_SURFACE) || defined(GPUPARTICLES_POINT_VOLUME)
#define GPUPARTICLES_POINT_CB b7
#define GPUPARTICLES_POINT_LIGHTS t60
#define GPUPARTICLES_POINT_LIST t61
#define GPUPARTICLES_POINT_GRID t62
#define GPUPARTICLES_POINT_SHADOWS t63
#define GPUPARTICLES_POINT_ROOMS t64
#define GPUPARTICLES_POINT_MAP t65
#define GPUPARTICLES_POINT_EXTRA_LIGHTS t66
#define GPUPARTICLES_POINT_TOTAL_COUNT t67
#define GPUPARTICLES_POINT_OWNERS t68
#define GPUPARTICLES_POINT_SAMPLER s3
#else
#define GPUPARTICLES_POINT_CB b0
#define GPUPARTICLES_POINT_LIGHTS t1
#define GPUPARTICLES_POINT_LIST t2
#define GPUPARTICLES_POINT_GRID t3
#define GPUPARTICLES_POINT_SHADOWS t4
#define GPUPARTICLES_POINT_ROOMS t5
#define GPUPARTICLES_POINT_MAP t6
#define GPUPARTICLES_POINT_EXTRA_LIGHTS t7
#define GPUPARTICLES_POINT_TOTAL_COUNT t8
#define GPUPARTICLES_POINT_OWNERS t9
#define GPUPARTICLES_POINT_SAMPLER s0
#endif

#ifdef GPUPARTICLES_POINT_SURFACE
#define GPUPARTICLES_POINT_RESULT SurfaceMetallicRoughness::Lobes
#define GPUPARTICLES_POINT_ZERO (SurfaceMetallicRoughness::Lobes)0
#define GPUPARTICLES_POINT_ADD(target, value) { SurfaceMetallicRoughness::Lobes sampleLobes = value; target.diffuse += sampleLobes.diffuse; target.specular += sampleLobes.specular; }
#else
#define GPUPARTICLES_POINT_RESULT float3
#define GPUPARTICLES_POINT_ZERO 0
#define GPUPARTICLES_POINT_ADD(target, value) target += value
#endif

cbuffer PointLightingCB : register(GPUPARTICLES_POINT_CB)
{
    row_major float4x4 PointView;
    row_major float4x4 PointProjection;
    float4 PointCamera;
    float4 PointDepth;           // near, far, third person, unused
    uint4 PointCluster;          // dimensions, cpuClusteredCount
    uint4 PointCounts;           // snapshot light count, room shape count, pool capacity, epoch
    uint4 PointParticleLights;   // maxGpuClustered, ownerCapacity, defaultPolicy, extraCount
};
StructuredBuffer<LightLimitFix::Light> PointLights : register(GPUPARTICLES_POINT_LIGHTS);
StructuredBuffer<uint> PointList : register(GPUPARTICLES_POINT_LIST);
StructuredBuffer<LightLimitFix::LightGrid> PointGrid : register(GPUPARTICLES_POINT_GRID);
StructuredBuffer<ParticlePointShadow> PointShadows : register(GPUPARTICLES_POINT_SHADOWS);
StructuredBuffer<ParticlePointRoom> PointRooms : register(GPUPARTICLES_POINT_ROOMS);
Texture2DArray<float> PointShadowMap : register(GPUPARTICLES_POINT_MAP);
StructuredBuffer<LightLimitFix::Light> PointExtraLights : register(GPUPARTICLES_POINT_EXTRA_LIGHTS);
StructuredBuffer<uint> PointLightTotalCount : register(GPUPARTICLES_POINT_TOTAL_COUNT);
StructuredBuffer<GPUParticles_SceneLightOwner> PointLightOwners : register(GPUPARTICLES_POINT_OWNERS);
#ifndef GPUPARTICLES_POINT_VOLUME
SamplerState PointSampler : register(GPUPARTICLES_POINT_SAMPLER);
#endif

uint4 GPUParticles_PointRooms(float3 world)
{
    return LocalLightReceiver::Rooms(world, PointRooms, PointCounts.y);
}

// Returns false for unrepresented centres. Caller traverses the complete admitted
// light table, never rejects a visible billboard merely because its centre is offscreen.
bool GPUParticles_PointCluster(float3 world, out uint index)
{
    index = 0;
    if (any(PointCluster.xyz == 0) || !all(isfinite(world)) || !all(isfinite(PointDepth.xy)) || PointDepth.x <= 0 || PointDepth.y <= PointDepth.x) return false;
#if defined(GPUPARTICLES_POINT_SURFACE) || defined(GPUPARTICLES_POINT_VOLUME)
    float3 view = mul(PointView, float4(world - PointCamera.xyz, 1)).xyz;
    float4 clip = mul(PointProjection, float4(view, 1));
#else
    float3 view = mul(FrameBuffer::CameraView, float4(world - PointCamera.xyz, 1)).xyz;
    float4 clip = mul(FrameBuffer::CameraProj, float4(view, 1));
#endif
    if (!all(isfinite(clip)) || clip.w <= 1e-6 || view.z <= PointDepth.x || view.z >= PointDepth.y) return false;
    float2 uv = clip.xy / clip.w * float2(.5, -.5) + .5;
    if (any(uv <= 0) || any(uv >= 1)) return false;
#if defined(GPUPARTICLES_POINT_SURFACE) || defined(GPUPARTICLES_POINT_VOLUME)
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
    if (index == 0xFFFFFFFFu) return 1.0f;
#ifdef GPUPARTICLES_POINT_VOLUME
    return LocalLightReceiver::Shadow(index, world, PointShadows, PointShadowMap, GPUParticles_MaterialSampler, PointCounts.w);
#else
    return LocalLightReceiver::Shadow(index, world, PointShadows, PointShadowMap, PointSampler, PointCounts.w);
#endif
}

GPUPARTICLES_POINT_RESULT GPUParticles_EvaluatePointLightEntry(
    LightLimitFix::Light light,
    uint shadowIndex,
    bool isParticleLight,
    float3 world,
    uint4 rooms
#ifdef GPUPARTICLES_POINT_VOLUME
    , out float3 outToLight, out float outDist
#endif
    GPUPARTICLES_POINT_CONTEXT)
{
#ifdef GPUPARTICLES_POINT_VOLUME
    outToLight = 0.0f.xxx;
    outDist = 0.0f;
#endif
    if ((light.lightFlags & LightLimitFix::LightFlags::Disabled) || !isfinite(light.radius) || light.radius <= 0 || !isfinite(light.fade) || light.fade <= 0 || !all(isfinite(light.color))) return GPUPARTICLES_POINT_ZERO;
    // Provisional unknown-room semantics: no known room bits => no extra rejection.
    if (!isParticleLight && (light.lightFlags & LightLimitFix::LightFlags::PortalStrict) && any(rooms != 0) && !any((rooms & light.roomFlags) != 0)) return GPUPARTICLES_POINT_ZERO;
    float3 toLight = PointCamera.xyz + light.positionWS.xyz - world;
    float distance = length(toLight);
    if (!isfinite(distance) || distance >= light.radius) return GPUPARTICLES_POINT_ZERO;
#ifdef GPUPARTICLES_POINT_VOLUME
    if (distance <= 1e-4f) return GPUPARTICLES_POINT_ZERO;
    outToLight = toLight;
    outDist = distance;
#endif
    float attenuation;
#if defined(INVERSE_SQUARE_LIGHTING) || defined(ISL)
    // The upstream lerp computes BOTH sides; 0 * infinity at the centre is still NaN.
    light.invRadius = rcp(light.radius);
    light.sizeBias = max(isfinite(light.sizeBias) ? light.sizeBias : 0, 1e-4);
    if (!isfinite(light.fadeZone) || light.fadeZone < 0) return GPUPARTICLES_POINT_ZERO;
    attenuation = InverseSquareLighting::GetAttenuation(distance, light);
#ifdef GPUPARTICLES_POINT_VOLUME
    if (attenuation < 1e-5f) return GPUPARTICLES_POINT_ZERO;
#endif
#else
    attenuation = saturate(1 - distance * distance / (light.radius * light.radius));
#endif
#ifdef GPUPARTICLES_POINT_SURFACE
    if (distance <= 1e-6) return GPUPARTICLES_POINT_ZERO; // Undefined L at the light centre has no surface lobe.
    SurfaceMetallicRoughness::Lobes lobes = SurfaceMetallicRoughness::EvaluateDirect(material, normalWS, viewWS,
        toLight / distance, SurfaceMetallicRoughness::FromTraditionalLight(
            Color::PointLight(light.color, (light.lightFlags & LightLimitFix::LightFlags::Linear) != 0)) * attenuation * light.fade,
        GPUParticles_PointShadow(shadowIndex, world));
    if (!all(isfinite(lobes.diffuse)) || !all(isfinite(lobes.specular))) return GPUPARTICLES_POINT_ZERO;
    return lobes;
#elif defined(GPUPARTICLES_POINT_VOLUME)
    // 0.25x volumetric 4*pi spherical scattering normalization relative to 1/pi surface BRDF.
    float3 result = Color::PointLight(light.color, (light.lightFlags & LightLimitFix::LightFlags::Linear) != 0) *
        attenuation * light.fade * Color::VanillaNormalization() * 0.25f * GPUParticles_PointShadow(shadowIndex, world);
    return all(isfinite(result)) ? max(result, 0) : 0;
#else
    float3 result = Color::PointLight(light.color, (light.lightFlags & LightLimitFix::LightFlags::Linear) != 0) *
        attenuation * light.fade * Color::VanillaNormalization() * GPUParticles_PointShadow(shadowIndex, world);
    return all(isfinite(result)) ? max(result, 0) : 0;
#endif
}

#ifdef GPUPARTICLES_POINT_VOLUME
float3 GPUParticles_GatherPointLighting(
    float3 world,
    GPUParticles_LightReceiverIdentity receiver,
    out float3 dominantPointDirWS,
    out bool hasPointDir)
{
    dominantPointDirWS = float3(0.0f, 0.0f, 1.0f);
    hasPointDir = false;
    if (!all(isfinite(world))) return 0.0f.xxx;

    uint gpuTotal = GPUParticles_EffectiveClusteredLights(PointCluster.w, PointParticleLights.x, PointLightTotalCount);
    uint extraCount = PointParticleLights.w;
    if (gpuTotal == 0u && extraCount == 0u) return 0.0f.xxx;

    uint lightCount = 0u, lightStride = 0u;
    PointLights.GetDimensions(lightCount, lightStride);
    uint extraBufCount = 0u, extraStride = 0u;
    PointExtraLights.GetDimensions(extraBufCount, extraStride);

    uint4 rooms = GPUParticles_PointRooms(world);
    uint cluster = 0u;
    uint gridCount = 0u, stride = 0u, listCount = 0u;
    PointGrid.GetDimensions(gridCount, stride);
    PointList.GetDimensions(listCount, stride);
    bool clustered = GPUParticles_PointCluster(world, cluster) && cluster < gridCount;
    LightLimitFix::LightGrid grid = (LightLimitFix::LightGrid)0;
    if (clustered) {
        grid = PointGrid[cluster];
        clustered = grid.lightCount < MAX_CLUSTER_LIGHTS && grid.offset <= listCount && grid.lightCount <= listCount - grid.offset;
    }

    float3 accum = 0.0f.xxx;
    float3 weightedDir = 0.0f.xxx;
    bool acceptEngine = GPUParticles_AcceptEngineLight(receiver);
    uint primaryCount = clustered ? grid.lightCount : gpuTotal;
    [loop] for (uint i = 0u; i < primaryCount; ++i) {
        uint index = clustered ? PointList[grid.offset + i] : i;
        if (index >= gpuTotal || index >= lightCount || index >= 1024u) continue;
        bool isParticleLight = index >= PointCluster.w;
        if (isParticleLight) {
            if (!GPUParticles_AcceptSceneLight(index, receiver, PointParticleLights.y, PointLightOwners)) continue;
        } else if (!acceptEngine) {
            continue;
        }
        uint shadowIndex = isParticleLight ? 0xFFFFFFFFu : index;
        float3 toLight = 0.0f.xxx;
        float dist = 0.0f;
        float3 contrib = GPUParticles_EvaluatePointLightEntry(PointLights[index], shadowIndex, isParticleLight, world, rooms, toLight, dist);
        if (any(contrib > 1e-6f)) {
            accum += contrib;
            float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
            weightedDir += (toLight / dist) * lum;
        }
    }

    uint extraLimit = acceptEngine ? min(extraCount, extraBufCount) : 0u;
    [loop] for (uint extraIdx = 0u; extraIdx < extraLimit; ++extraIdx) {
        uint shadowIndex = PointCluster.w + extraIdx;
        float3 toLight = 0.0f.xxx;
        float dist = 0.0f;
        float3 contrib = GPUParticles_EvaluatePointLightEntry(PointExtraLights[extraIdx], shadowIndex, false, world, rooms, toLight, dist);
        if (any(contrib > 1e-6f)) {
            accum += contrib;
            float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
            weightedDir += (toLight / dist) * lum;
        }
    }

    float dirLenSq = dot(weightedDir, weightedDir);
    if (dirLenSq > 1e-8f) {
        dominantPointDirWS = weightedDir * rsqrt(dirLenSq);
        hasPointDir = true;
    }
    return all(isfinite(accum)) ? accum : 0.0f.xxx;
}
#else
GPUPARTICLES_POINT_RESULT GPUParticles_GatherPointLighting(float3 world, GPUParticles_LightReceiverIdentity receiver GPUPARTICLES_POINT_CONTEXT)
{
    if (!all(isfinite(world))) return GPUPARTICLES_POINT_ZERO;

    uint gpuTotal = GPUParticles_EffectiveClusteredLights(PointCluster.w, PointParticleLights.x, PointLightTotalCount);
    uint extraCount = PointParticleLights.w;
    if (gpuTotal == 0u && extraCount == 0u) return GPUPARTICLES_POINT_ZERO;

    uint lightCount = 0u, lightStride = 0u;
    PointLights.GetDimensions(lightCount, lightStride);
    uint extraBufCount = 0u, extraStride = 0u;
    PointExtraLights.GetDimensions(extraBufCount, extraStride);

    uint4 rooms = GPUParticles_PointRooms(world);
    uint cluster = 0u;
    uint gridCount = 0u, stride = 0u, listCount = 0u;
    PointGrid.GetDimensions(gridCount, stride);
    PointList.GetDimensions(listCount, stride);
    bool clustered = GPUParticles_PointCluster(world, cluster) && cluster < gridCount;
    LightLimitFix::LightGrid grid = (LightLimitFix::LightGrid)0;
    if (clustered) {
        grid = PointGrid[cluster];
        clustered = grid.lightCount < MAX_CLUSTER_LIGHTS && grid.offset <= listCount && grid.lightCount <= listCount - grid.offset;
        // A full cluster can be truncated by upstream; use full table rather than drop contributions.
    }

    GPUPARTICLES_POINT_RESULT result = GPUPARTICLES_POINT_ZERO;
    bool acceptEngine = GPUParticles_AcceptEngineLight(receiver);
    uint primaryCount = clustered ? grid.lightCount : gpuTotal;
    [loop] for (uint i = 0u; i < primaryCount; ++i) {
        uint index = clustered ? PointList[grid.offset + i] : i;
        if (index >= gpuTotal || index >= lightCount || index >= 1024u) continue;
        bool isParticleLight = index >= PointCluster.w;
        if (isParticleLight) {
            if (!GPUParticles_AcceptSceneLight(index, receiver, PointParticleLights.y, PointLightOwners)) continue;
        } else if (!acceptEngine) {
            continue;
        }
        uint shadowIndex = isParticleLight ? 0xFFFFFFFFu : index;
        GPUPARTICLES_POINT_ADD(result, GPUParticles_EvaluatePointLightEntry(PointLights[index], shadowIndex, isParticleLight, world, rooms GPUPARTICLES_POINT_ARGUMENTS));
    }

    uint extraLimit = acceptEngine ? min(extraCount, extraBufCount) : 0u;
    [loop] for (uint extraIdx = 0u; extraIdx < extraLimit; ++extraIdx) {
        uint shadowIndex = PointCluster.w + extraIdx;
        GPUPARTICLES_POINT_ADD(result, GPUParticles_EvaluatePointLightEntry(PointExtraLights[extraIdx], shadowIndex, false, world, rooms GPUPARTICLES_POINT_ARGUMENTS));
    }

#ifdef GPUPARTICLES_POINT_SURFACE
    if (!all(isfinite(result.diffuse)) || !all(isfinite(result.specular))) return GPUPARTICLES_POINT_ZERO;
    return result;
#else
    return all(isfinite(result)) ? result : 0;
#endif
}
#endif
#endif
