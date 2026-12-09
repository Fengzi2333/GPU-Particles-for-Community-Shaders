#include "Common/SharedData.hlsli"
#include "GPUParticles/PointLighting.hlsli"

cbuffer BakeProxyCB : register(b1)
{
    row_major float4x4 InvPointViewProj;
    uint4 VoxelDims; // x = activeW, y = activeH, z = activeD, w = reserved
};

RWTexture3D<float3> OutProxyIrradiance : register(u0);
RWTexture3D<float4> OutProxyDirection  : register(u1);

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

    OutProxyIrradiance[id] = accumIrradiance;
    OutProxyDirection[id] = float4(netDir, concentration);
}
