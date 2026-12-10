#include "Common/SharedData.hlsli"
#include "GPUParticles/PointLighting.hlsli"

cbuffer BakeProxyCB : register(b1)
{
    row_major float4x4 InvPointViewProj;
    uint4 VoxelDims;        // x=activeW, y=activeH, z=activeD, w=flags (bit0=temporalValid; for LocalAtlas: x=slotCount)
    row_major float4x4 PrevView;
    row_major float4x4 PrevProjection;
    float4 PrevCamera;
    float4 PrevDepth;       // x=near, y=far, z=thirdPerson, w=temporalWeight
    float4 PrevUvScale;     // xyz=prevActive/alloc, w=0
    float4 PrevHalfTexel;   // xyz=0.5/alloc, w=0
};

RWTexture3D<float3> OutProxyIrradiance : register(u0);
RWTexture3D<float4> OutProxyDirection  : register(u1);

#if defined(GPUPARTICLES_PROXY_BAKE_SCENE)
Texture3D<float3> PrevSceneProxyIrradiance : register(t10);
Texture3D<float4> PrevSceneProxyDirection  : register(t11);
#elif defined(GPUPARTICLES_PROXY_BAKE_LOCAL_ATLAS)
struct LocalAtlasSlotInput
{
    float4 fallbackCenterRadius;
    uint4 config; // x=emitterIndex, y=receivePolicy, z=receiveChannelMask, w=flags
};
StructuredBuffer<LocalAtlasSlotInput> LocalAtlasSlots : register(t10);
StructuredBuffer<uint> LocalAtlasBoundsU32 : register(t11);
RWStructuredBuffer<GPUParticles_LocalAtlasResolvedBounds> OutLocalAtlasBounds : register(u2);

float GPUParticles_OrderedUintToFloat(uint o)
{
    uint mask = ((o & 0x80000000u) != 0u) ? 0x80000000u : 0xFFFFFFFFu;
    return asfloat(o ^ mask);
}

bool GPUParticles_ProxyPointCluster(float3 world, out uint index)
{
    index = 0u;
    if (any(PointCluster.xyz == 0u) || !all(isfinite(world)) || !all(isfinite(PointDepth.xy)) || PointDepth.x <= 0.0f || PointDepth.y <= PointDepth.x)
        return false;
    float3 view = mul(PointView, float4(world - PointCamera.xyz, 1.0f)).xyz;
    float4 clip = mul(PointProjection, float4(view, 1.0f));
    if (!all(isfinite(clip)) || clip.w <= 1e-6f || view.z <= PointDepth.x || view.z >= PointDepth.y)
        return false;
    float2 uv = clip.xy / clip.w * float2(0.5f, -0.5f) + 0.5f;
    if (any(uv <= 0.0f) || any(uv >= 1.0f))
        return false;
    if (PointDepth.z == 0.0f)
        uv = 0.5f;
    return LightLimitFix::TryGetLogarithmicClusterIndex(uv, view.z, PointDepth.x, PointDepth.y, PointCluster.xyz, index);
}
#endif

float3 GPUParticles_EvaluateProxyLight(
    LightLimitFix::Light light,
    uint shadowIndex,
    bool isParticleLight,
    float3 world,
    uint4 rooms,
    float voxelSize,
    out float3 outToLight,
    out float outDist)
{
    outToLight = 0.0f.xxx;
    outDist = 0.0f;

    if ((light.lightFlags & LightLimitFix::LightFlags::Disabled) ||
        !isfinite(light.radius) || light.radius <= 0.0f ||
        !isfinite(light.fade) || light.fade <= 0.0f ||
        !all(isfinite(light.color)))
        return 0.0f.xxx;

    if (!isParticleLight &&
        (light.lightFlags & LightLimitFix::LightFlags::PortalStrict) &&
        any(rooms != 0u) &&
        !any((rooms & light.roomFlags) != 0u))
        return 0.0f.xxx;

    float3 toLight = PointCamera.xyz + light.positionWS.xyz - world;
    float distance = length(toLight);

    // Nyquist minimum radius clamping for small particle lights on coarse proxy grids.
    float effectiveRadius = light.radius;
    float radiusScale = 1.0f;
    if (isParticleLight) {
        float minRadius = 1.25f * voxelSize;
        if (effectiveRadius < minRadius) {
            radiusScale = (effectiveRadius / minRadius);
            radiusScale *= radiusScale;
            effectiveRadius = minRadius;
            light.radius = effectiveRadius;
        }
    }

    if (!isfinite(distance) || distance >= effectiveRadius)
        return 0.0f.xxx;

    outToLight = toLight;
    outDist = distance;

    float attenuation;
#if defined(INVERSE_SQUARE_LIGHTING) || defined(ISL)
    light.invRadius = rcp(effectiveRadius);
    light.sizeBias = max(isfinite(light.sizeBias) ? light.sizeBias : 0.0f, 1e-4f);
    if (!isfinite(light.fadeZone) || light.fadeZone < 0.0f)
        return 0.0f.xxx;
    attenuation = InverseSquareLighting::GetAttenuation(distance, light);
#else
    attenuation = saturate(1.0f - (distance * distance) / (effectiveRadius * effectiveRadius));
#endif

    float shadow = isParticleLight ? 1.0f : GPUParticles_PointShadow(shadowIndex, world);
    float3 color = Color::PointLight(light.color, (light.lightFlags & LightLimitFix::LightFlags::Linear) != 0u);
    float3 result = color * attenuation * light.fade * radiusScale * Color::VanillaNormalization() * shadow;
    return all(isfinite(result)) ? max(result, 0.0f.xxx) : 0.0f.xxx;
}

#if defined(GPUPARTICLES_PROXY_BAKE_LOCAL_ATLAS)
[numthreads(8, 8, 8)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint slotIndex = id.z >> 4u;
    uint3 localCoord = uint3(id.x & 15u, id.y & 15u, id.z & 15u);
    if (any(id.xy >= 16u) || slotIndex >= VoxelDims.x || slotIndex >= 64u)
        return;

    uint slotCount = 0u, slotStride = 0u;
    LocalAtlasSlots.GetDimensions(slotCount, slotStride);
    if (slotIndex >= slotCount)
        return;

    LocalAtlasSlotInput slotCfg = LocalAtlasSlots[slotIndex];
    uint boundsU32Count = 0u, boundsU32Stride = 0u;
    LocalAtlasBoundsU32.GetDimensions(boundsU32Count, boundsU32Stride);

    float3 bMin = slotCfg.fallbackCenterRadius.xyz - max(slotCfg.fallbackCenterRadius.w, 16.0f);
    float3 bMax = slotCfg.fallbackCenterRadius.xyz + max(slotCfg.fallbackCenterRadius.w, 16.0f);
    uint baseIdx = slotIndex * 6u;
    if (baseIdx + 5u < boundsU32Count) {
        uint rawMinX = LocalAtlasBoundsU32[baseIdx + 0u];
        if (rawMinX != 0xFFFFFFFFu) {
            float3 dynMin = float3(
                GPUParticles_OrderedUintToFloat(rawMinX),
                GPUParticles_OrderedUintToFloat(LocalAtlasBoundsU32[baseIdx + 1u]),
                GPUParticles_OrderedUintToFloat(LocalAtlasBoundsU32[baseIdx + 2u]));
            float3 dynMax = float3(
                GPUParticles_OrderedUintToFloat(~LocalAtlasBoundsU32[baseIdx + 3u]),
                GPUParticles_OrderedUintToFloat(~LocalAtlasBoundsU32[baseIdx + 4u]),
                GPUParticles_OrderedUintToFloat(~LocalAtlasBoundsU32[baseIdx + 5u]));
            if (all(isfinite(dynMin)) && all(isfinite(dynMax)) && all(dynMax >= dynMin)) {
                float3 pad = max((dynMax - dynMin) * 0.05f, 8.0f.xxx);
                bMin = dynMin - pad;
                bMax = dynMax + pad;
            }
        }
    }

    float3 extent = max(bMax - bMin, 1e-3f.xxx);
    float voxelSize = max(max(extent.x, extent.y), extent.z) / 15.0f;
    if (all(localCoord == 0u)) {
        uint outBoundsCount = 0u, outBoundsStride = 0u;
        OutLocalAtlasBounds.GetDimensions(outBoundsCount, outBoundsStride);
        if (slotIndex < outBoundsCount) {
            GPUParticles_LocalAtlasResolvedBounds resolved;
            resolved.aabbMin = float4(bMin, 1.0f);
            resolved.aabbMax = float4(bMax, voxelSize);
            OutLocalAtlasBounds[slotIndex] = resolved;
        }
    }

    float3 world = lerp(bMin, bMax, float3(localCoord) / 15.0f);
    uint3 brickOrigin = uint3(slotIndex & 3u, (slotIndex >> 2u) & 3u, slotIndex >> 4u) * 16u;
    uint3 writeCoord = brickOrigin + localCoord;

    if (!all(isfinite(world))) {
        OutProxyIrradiance[writeCoord] = 0.0f.xxx;
        OutProxyDirection[writeCoord] = float4(0.0f, 0.0f, 1.0f, 0.0f);
        return;
    }

    uint lightCount = 0u, lightStride = 0u;
    PointLights.GetDimensions(lightCount, lightStride);
    uint gpuTotal = GPUParticles_EffectiveClusteredLights(PointCluster.w, PointParticleLights.x, PointLightTotalCount);

    float3 accumIrradiance = 0.0f.xxx;
    float3 weightedDir = 0.0f.xxx;

    uint emitterIndex = slotCfg.config.x;
    uint receivePolicy = slotCfg.config.y;
    uint receiveMask = slotCfg.config.z;

    if ((receiveMask & GPUPARTICLES_LIGHT_CHANNEL_ENGINE) != 0u) {
        uint4 rooms = GPUParticles_PointRooms(world);
        uint extraBufCount = 0u, extraStride = 0u;
        PointExtraLights.GetDimensions(extraBufCount, extraStride);
        uint gridCount = 0u, stride = 0u, listCount = 0u;
        PointGrid.GetDimensions(gridCount, stride);
        PointList.GetDimensions(listCount, stride);

        bool clustered = false;
        LightLimitFix::LightGrid grid = (LightLimitFix::LightGrid)0;
        uint cluster = 0u;
        if (GPUParticles_ProxyPointCluster(world, cluster) && cluster < gridCount) {
            grid = PointGrid[cluster];
            clustered = grid.lightCount < MAX_CLUSTER_LIGHTS && grid.offset <= listCount && grid.lightCount <= listCount - grid.offset;
        }

        uint engineClusterCap = min(PointCluster.w, min(gpuTotal, lightCount));
        uint primaryCount = clustered ? grid.lightCount : min(engineClusterCap, 1024u);
        [loop] for (uint i = 0u; i < primaryCount; ++i) {
            uint index = clustered ? PointList[grid.offset + i] : i;
            if (index >= engineClusterCap || index >= 1024u) continue;
            float3 toLight = 0.0f.xxx;
            float dist = 0.0f;
            float3 contrib = GPUParticles_EvaluateProxyLight(PointLights[index], index, false, world, rooms, voxelSize, toLight, dist);
            if (any(contrib > 1e-6f)) {
                accumIrradiance += contrib;
                float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
                if (dist > 1e-4f) weightedDir += (toLight / dist) * lum;
            }
        }

        uint extraLimit = min(PointParticleLights.w, extraBufCount);
        [loop] for (uint extraIdx = 0u; extraIdx < extraLimit; ++extraIdx) {
            float3 toLight = 0.0f.xxx;
            float dist = 0.0f;
            float3 contrib = GPUParticles_EvaluateProxyLight(PointExtraLights[extraIdx], PointCluster.w + extraIdx, false, world, rooms, voxelSize, toLight, dist);
            if (any(contrib > 1e-6f)) {
                accumIrradiance += contrib;
                float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
                if (dist > 1e-4f) weightedDir += (toLight / dist) * lum;
            }
        }
    }

    if (receivePolicy != GPUPARTICLES_RECEIVE_LIGHTS_OFF && (receiveMask & ~GPUPARTICLES_LIGHT_CHANNEL_ENGINE) != 0u) {
        uint ownerBufCount = 0u, ownerStride = 0u;
        PointLightOwners.GetDimensions(ownerBufCount, ownerStride);
        uint ownerCap = min(ownerBufCount, PointParticleLights.y);
        uint segCEnd = min(gpuTotal, lightCount);
        uint4 unusedRooms = 0u.xxxx;
        GPUParticles_LightReceiverIdentity receiver;
        receiver.emitterIndex = emitterIndex;
        receiver.particleSlot = 0u;
        receiver.policy = receivePolicy;
        receiver.flags = 1u | 4u;
        receiver.receiveChannelMask = receiveMask;
        [loop] for (uint index = PointCluster.w; index < segCEnd; ++index) {
            if (!GPUParticles_AcceptSceneLight(index, receiver, ownerCap, PointLightOwners)) continue;
            float3 toLight = 0.0f.xxx;
            float dist = 0.0f;
            float3 contrib = GPUParticles_EvaluateProxyLight(PointLights[index], 0xFFFFFFFFu, true, world, unusedRooms, voxelSize, toLight, dist);
            if (any(contrib > 1e-6f)) {
                accumIrradiance += contrib;
                float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
                if (dist > 1e-4f) weightedDir += (toLight / dist) * lum;
            }
        }
    }

    accumIrradiance = min(max(accumIrradiance, 0.0f.xxx), 65000.0f.xxx);
    float totalLum = dot(accumIrradiance, float3(0.2126f, 0.7152f, 0.0722f));
    float dirLen = length(weightedDir);
    float3 netDir = (dirLen > 1e-5f) ? (weightedDir / dirLen) : float3(0.0f, 0.0f, 1.0f);
    float concentration = (totalLum > 1e-6f) ? saturate(dirLen / totalLum) : 0.0f;

    OutProxyIrradiance[writeCoord] = accumIrradiance;
    OutProxyDirection[writeCoord] = float4(netDir, concentration);
}
#else
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= VoxelDims.xyz) || any(VoxelDims.xyz == 0u))
        return;

    float nearZ = PointDepth.x;
    float farZ = PointDepth.y;
    if (!all(isfinite(PointDepth.xy)) || nearZ <= 0.0f || farZ <= nearZ) {
        OutProxyIrradiance[id] = 0.0f.xxx;
        OutProxyDirection[id] = float4(0.0f, 0.0f, 1.0f, 0.0f);
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) / float2(VoxelDims.xy);
    float2 ndc = uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
    float ratio = max(farZ / nearZ, 1e-6f);
    float zNorm = (float(id.z) + 0.5f) / float(VoxelDims.z);
    float viewZ = nearZ * pow(ratio, zNorm);

    // Ray reconstruction using inverse view-projection at finite reverse/forward Z planes.
    float4 clipA = mul(InvPointViewProj, float4(ndc, 0.5f, 1.0f));
    float4 clipB = mul(InvPointViewProj, float4(ndc, 1.0f, 1.0f));
    float3 posA = (abs(clipA.w) > 1e-6f) ? (clipA.xyz / clipA.w) : 0.0f.xxx;
    float3 posB = (abs(clipB.w) > 1e-6f) ? (clipB.xyz / clipB.w) : posA;
    float vzA = mul(PointView, float4(posA, 1.0f)).z;
    float vzB = mul(PointView, float4(posB, 1.0f)).z;
    float denom = vzB - vzA;
    float t = (abs(denom) > 1e-6f) ? ((viewZ - vzA) / denom) : 0.0f;
    float3 worldRel = lerp(posA, posB, t);
    float3 world = worldRel + PointCamera.xyz;

    if (!all(isfinite(world))) {
        OutProxyIrradiance[id] = 0.0f.xxx;
        OutProxyDirection[id] = float4(0.0f, 0.0f, 1.0f, 0.0f);
        return;
    }

    float z0 = nearZ * pow(ratio, float(id.z) / float(VoxelDims.z));
    float z1 = nearZ * pow(ratio, float(id.z + 1u) / float(VoxelDims.z));
    float dz = abs(z1 - z0);
    float dx = (2.0f * viewZ) / (max(abs(PointProjection._m00), 1e-4f) * float(VoxelDims.x));
    float dy = (2.0f * viewZ) / (max(abs(PointProjection._m11), 1e-4f) * float(VoxelDims.y));
    float voxelSize = max(max(dx, dy), dz);

    uint lightCount = 0u, lightStride = 0u;
    PointLights.GetDimensions(lightCount, lightStride);
    uint gpuTotal = GPUParticles_EffectiveClusteredLights(PointCluster.w, PointParticleLights.x, PointLightTotalCount);

    float3 accumIrradiance = 0.0f.xxx;
    float3 weightedDir = 0.0f.xxx;

#if defined(GPUPARTICLES_PROXY_BAKE_SCENE)
    uint4 rooms = GPUParticles_PointRooms(world);
    uint extraBufCount = 0u, extraStride = 0u;
    PointExtraLights.GetDimensions(extraBufCount, extraStride);
    uint gridCount = 0u, stride = 0u, listCount = 0u;
    PointGrid.GetDimensions(gridCount, stride);
    PointList.GetDimensions(listCount, stride);

    bool clustered = false;
    LightLimitFix::LightGrid grid = (LightLimitFix::LightGrid)0;
    if (all(PointCluster.xyz > 0u)) {
        // Explicit first-person center collapse matches LLF TryGetLogarithmicClusterIndex.
        uint2 cxy = (PointDepth.z == 0.0f) ? uint2(0.5f * float2(PointCluster.xy)) : min(id.xy >> 1u, PointCluster.xy - 1u);
        uint cz = min(id.z >> 1u, PointCluster.z - 1u);
        uint cluster = cxy.x + cxy.y * PointCluster.x + cz * PointCluster.x * PointCluster.y;
        if (cluster < gridCount) {
            grid = PointGrid[cluster];
            clustered = grid.lightCount < MAX_CLUSTER_LIGHTS && grid.offset <= listCount && grid.lightCount <= listCount - grid.offset;
        }
    }

    uint engineClusterCap = min(PointCluster.w, min(gpuTotal, lightCount));
    uint primaryCount = clustered ? grid.lightCount : min(engineClusterCap, 1024u);
    [loop] for (uint i = 0u; i < primaryCount; ++i) {
        uint index = clustered ? PointList[grid.offset + i] : i;
        if (index >= engineClusterCap || index >= 1024u) continue;
        float3 toLight = 0.0f.xxx;
        float dist = 0.0f;
        float3 contrib = GPUParticles_EvaluateProxyLight(PointLights[index], index, false, world, rooms, voxelSize, toLight, dist);
        if (any(contrib > 1e-6f)) {
            accumIrradiance += contrib;
            float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
            if (dist > 1e-4f) weightedDir += (toLight / dist) * lum;
        }
    }

    uint extraLimit = min(PointParticleLights.w, extraBufCount);
    [loop] for (uint extraIdx = 0u; extraIdx < extraLimit; ++extraIdx) {
        float3 toLight = 0.0f.xxx;
        float dist = 0.0f;
        float3 contrib = GPUParticles_EvaluateProxyLight(PointExtraLights[extraIdx], PointCluster.w + extraIdx, false, world, rooms, voxelSize, toLight, dist);
        if (any(contrib > 1e-6f)) {
            accumIrradiance += contrib;
            float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
            if (dist > 1e-4f) weightedDir += (toLight / dist) * lum;
        }
    }
#elif defined(GPUPARTICLES_PROXY_BAKE_PARTICLE)
    uint ownerBufCount = 0u, ownerStride = 0u;
    PointLightOwners.GetDimensions(ownerBufCount, ownerStride);
    uint segCEnd = min(gpuTotal, lightCount);
    uint4 unusedRooms = 0u.xxxx;
    [loop] for (uint index = PointCluster.w; index < segCEnd; ++index) {
        if (index >= ownerBufCount || index >= PointParticleLights.y) continue;
        GPUParticles_SceneLightOwner owner = PointLightOwners[index];
        if ((owner.channelMask & GPUPARTICLES_LIGHT_CHANNEL_DEFAULT_PARTICLE) == 0u) continue;
        float3 toLight = 0.0f.xxx;
        float dist = 0.0f;
        float3 contrib = GPUParticles_EvaluateProxyLight(PointLights[index], 0xFFFFFFFFu, true, world, unusedRooms, voxelSize, toLight, dist);
        if (any(contrib > 1e-6f)) {
            accumIrradiance += contrib;
            float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
            if (dist > 1e-4f) weightedDir += (toLight / dist) * lum;
        }
    }
#endif

    accumIrradiance = min(max(accumIrradiance, 0.0f.xxx), 65000.0f.xxx);
    float totalLum = dot(accumIrradiance, float3(0.2126f, 0.7152f, 0.0722f));
    float dirLen = length(weightedDir);
    float3 netDir = (dirLen > 1e-5f) ? (weightedDir / dirLen) : float3(0.0f, 0.0f, 1.0f);
    float concentration = (totalLum > 1e-6f) ? saturate(dirLen / totalLum) : 0.0f;

#if defined(GPUPARTICLES_PROXY_BAKE_SCENE)
    bool usedTemporal = false;
    float dbgAlpha = 0.0f;
    float dbgRelDiff = 0.0f;
    if ((VoxelDims.w & 1u) != 0u && PrevDepth.w > 1e-4f &&
        all(isfinite(PrevDepth.xy)) && PrevDepth.x > 0.0f && PrevDepth.y > PrevDepth.x &&
        all(isfinite(PrevUvScale.xyz)) && all(PrevUvScale.xyz > 0.0f)) {
        float3 prevView = mul(PrevView, float4(world - PrevCamera.xyz, 1.0f)).xyz;
        if (all(isfinite(prevView)) && prevView.z > PrevDepth.x && prevView.z < PrevDepth.y) {
            float4 prevClip = mul(PrevProjection, float4(prevView, 1.0f));
            if (all(isfinite(prevClip)) && prevClip.w > 1e-6f) {
                float2 prevUv = prevClip.xy / prevClip.w * float2(0.5f, -0.5f) + 0.5f;
                if (all(prevUv >= 0.0f) && all(prevUv <= 1.0f)) {
                    float prevZNorm = log(prevView.z / PrevDepth.x) / log(PrevDepth.y / PrevDepth.x);
                    float3 prevMinUvw = PrevHalfTexel.xyz;
                    float3 prevMaxUvw = max(PrevUvScale.xyz - prevMinUvw, prevMinUvw);
                    float3 prevUvw = clamp(float3(prevUv, prevZNorm) * PrevUvScale.xyz, prevMinUvw, prevMaxUvw);

                    float3 histIrr = PrevSceneProxyIrradiance.SampleLevel(PointSampler, prevUvw, 0).rgb;
                    float4 histDir = PrevSceneProxyDirection.SampleLevel(PointSampler, prevUvw, 0);
                    if (all(isfinite(histIrr)) && all(isfinite(histDir))) {
                        histIrr = min(max(histIrr, 0.0f.xxx), 65000.0f.xxx);
                        float histLum = dot(histIrr, float3(0.2126f, 0.7152f, 0.0722f));
                        float relDiff = abs(totalLum - histLum) / max(max(totalLum, histLum), 0.05f);
                        float alpha = PrevDepth.w * saturate(1.0f - max(relDiff - 0.35f, 0.0f) * 1.25f);
                        usedTemporal = alpha > 1e-4f;
                        dbgAlpha = alpha;
                        dbgRelDiff = relDiff;
                        if (usedTemporal) {
                            accumIrradiance = lerp(accumIrradiance, histIrr, alpha);
                            float3 blendedDir = lerp(netDir * concentration, histDir.xyz * saturate(histDir.w), alpha);
                            float blendedLen = length(blendedDir);
                            netDir = (blendedLen > 1e-5f) ? (blendedDir / blendedLen) : float3(0.0f, 0.0f, 1.0f);
                            concentration = saturate(blendedLen);
                        }
                    }
                }
            }
        }
    }
    if ((VoxelDims.w & 2u) != 0u) {
        accumIrradiance = usedTemporal ? float3(dbgAlpha, saturate(dbgRelDiff), 0.0f) : float3(0.0f, 0.0f, 1.0f);
        netDir = float3(0.0f, 0.0f, 1.0f);
        concentration = 0.0f;
    }
#endif

    OutProxyIrradiance[id] = accumIrradiance;
    OutProxyDirection[id] = float4(netDir, concentration);
}
#endif
