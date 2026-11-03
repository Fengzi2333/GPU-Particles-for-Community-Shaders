#ifndef GPUPARTICLES_POINT_LIGHTING
#define GPUPARTICLES_POINT_LIGHTING
#include "Common/Color.hlsli"
namespace LightLimitFix {
#include "LightLimitFix/Common.hlsli"
}
#if defined(INVERSE_SQUARE_LIGHTING)
#include "InverseSquareLighting/InverseSquareLighting.hlsli"
#endif

struct ParticlePointShadow
{
    column_major float4x4 transform;
    float4 parameters; // Historical world-matrix contract, NOT Utility's b2 matrices.
    uint4 metadata;
};
struct ParticlePointRoom
{
    float4 center;
    float4 extent;
    float4 axes[3];
    uint4 metadata;
};
cbuffer PointLightingCB : register(b0)
{
    row_major float4x4 PointView;
    row_major float4x4 PointProjection;
    float4 PointCamera;
    float4 PointDepth; // near, far, third person, unused
    uint4 PointCluster; // dimensions, clustered light count
    uint4 PointCounts; // light count, room shape count, pool capacity, epoch
};
StructuredBuffer<LightLimitFix::Light> PointLights : register(t1);
StructuredBuffer<uint> PointList : register(t2);
StructuredBuffer<LightLimitFix::LightGrid> PointGrid : register(t3);
StructuredBuffer<ParticlePointShadow> PointShadows : register(t4);
StructuredBuffer<ParticlePointRoom> PointRooms : register(t5);
Texture2DArray<float> PointShadowMap : register(t6);
SamplerState PointSampler : register(s0);

uint4 GPUParticles_PointRooms(float3 world)
{
    uint4 flags = 0;
    uint count, stride; PointRooms.GetDimensions(count, stride);
    [loop] for (uint i = 0; i < min(count, PointCounts.y); ++i) {
        ParticlePointRoom room = PointRooms[i];
        float3 delta = world - room.center.xyz;
        float3 local = float3(dot(delta,room.axes[0].xyz),dot(delta,room.axes[1].xyz),dot(delta,room.axes[2].xyz));
        if (room.metadata.x < 128 && all(abs(local) <= room.extent.xyz)) {
            uint bit = 1u << (room.metadata.x % 32);
            if(room.metadata.x < 32) flags.x |= bit;
            else if(room.metadata.x < 64) flags.y |= bit;
            else if(room.metadata.x < 96) flags.z |= bit;
            else flags.w |= bit;
        }
    }
    return flags;
}

// Returns false for unrepresented centres. Caller traverses the complete admitted
// light table, never rejects a visible billboard merely because its centre is offscreen.
bool GPUParticles_PointCluster(float3 world, out uint index)
{
    index = 0;
    if (any(PointCluster.xyz == 0) || !all(isfinite(world)) || !all(isfinite(PointDepth.xy)) || PointDepth.x <= 0 || PointDepth.y <= PointDepth.x) return false;
    float3 view = mul(FrameBuffer::CameraView, float4(world - PointCamera.xyz,1)).xyz;
    float4 clip = mul(FrameBuffer::CameraProj,float4(view,1));
    if (!all(isfinite(clip)) || clip.w <= 1e-6 || view.z <= PointDepth.x || view.z >= PointDepth.y) return false;
    float2 uv = clip.xy / clip.w * float2(.5,-.5) + .5;
    if (any(uv <= 0) || any(uv >= 1)) return false;
    if (FrameBuffer::FrameParams.y == 0) uv = .5; // Same explicit first-person rule as LLF.
    uint3 cell = uint3(uv * PointCluster.xy, log(view.z / PointDepth.x) * PointCluster.z / log(PointDepth.y / PointDepth.x));
    if (any(cell >= PointCluster.xyz)) return false;
    index = cell.x + PointCluster.x * (cell.y + PointCluster.y * cell.z);
    return true;
}

// History branch world-space projection: kept distinct from Utility's preprocessed
// matrices and falloff exponent. Missing coverage never removes ordinary point light.
float GPUParticles_PointShadow(uint index, float3 world)
{
    uint count,stride; PointShadows.GetDimensions(count,stride);
    if (index >= count) return 1;
    ParticlePointShadow shadow = PointShadows[index];
    uint width,height,slices; PointShadowMap.GetDimensions(width,height,slices);
    if (shadow.parameters.w == 0 || shadow.metadata.y != PointCounts.w || shadow.metadata.x >= slices || width < 2 || height < 4) return 1;
    float4 projected = mul(shadow.transform,float4(world,1));
    if (!all(isfinite(projected)) || abs(projected.w) < 1e-6 || shadow.parameters.y <= 0) return 1;
    float3 p = projected.xyz / projected.w;
    float2 uv = 0; float depth = 0; float falloff = 1;
    float2 minimum = .5 / float2(width,height), maximum = 1 - minimum;
    if (shadow.parameters.x == 0) {
        if (projected.w <= 0 || any(abs(p.xy) > 1) || p.z < 0 || p.z > 1) return 1;
        uv = p.xy * .5 + .5;
        depth = p.z - shadow.parameters.z;
        falloff = saturate(1 - dot(p.xy,p.xy));
    } else {
        bool lower = projected.z < 0;
        bool dual = shadow.parameters.x == 2;
        if (lower && !dual) return 1;
        float distance = length(p);
        if (!isfinite(distance) || distance <= 1e-6) return 1;
        // Algebraic equivalent to historical normalize(normalize(p)+pole), stable at the pole.
        float denominator = distance + abs(p.z);
        uv = p.xy / denominator * (lower ? -.5 : .5) + .5;
        if (dual) {
            uv.y = lower ? 1 - .5 * uv.y : .5 * uv.y;
            if ((height & 1u) != 0) return 1; // Packed halves require an integral row boundary.
            // UV limits alone do not confine Gather at an exact texel centre.
            // The explicit integer loads below enforce each tap's half ownership.
            if (lower) minimum.y = .5 + .5 / height;
            else maximum.y = .5 - .5 / height;
        }
        depth = saturate(distance / shadow.parameters.y) - shadow.parameters.z;
    }
    if (!all(isfinite(uv)) || !isfinite(depth)) return 1;
    float visibility = 0;
    static const float2 offsets[8] = {
        float2(.125,0),float2(-.276,.253),float2(.049,-.56),float2(.402,.524),
        float2(-.738,-.131),float2(.699,-.445),float2(-.234,.869),float2(-.447,-.861) };
    [unroll] for(uint tap=0;tap<8;++tap) {
        float2 sampleUV = clamp(uv + offsets[tap] * .002, minimum, maximum);
        float4 samples;
        if (shadow.parameters.x == 2) {
            // Reproduce the four comparison taps, but clamp EACH integer texel.
            // At y=(half-.5)/height Gather may include the next half even though
            // that neighbour's bilinear weight is zero: PCF weights all four equally.
            int2 base = int2(floor(sampleUV * float2(width,height) - .5));
            int firstRow = projected.z < 0 ? int(height / 2) : 0;
            int lastRow = projected.z < 0 ? int(height - 1) : int(height / 2 - 1);
            int left = clamp(base.x,0,int(width - 1));
            int right = clamp(base.x + 1,0,int(width - 1));
            int top = clamp(base.y,firstRow,lastRow);
            int bottom = clamp(base.y + 1,firstRow,lastRow);
            samples = float4(
                PointShadowMap.Load(int4(left,top,shadow.metadata.x,0)),
                PointShadowMap.Load(int4(right,top,shadow.metadata.x,0)),
                PointShadowMap.Load(int4(left,bottom,shadow.metadata.x,0)),
                PointShadowMap.Load(int4(right,bottom,shadow.metadata.x,0)));
        } else {
            samples = PointShadowMap.GatherRed(PointSampler,float3(sampleUV,shadow.metadata.x));
        }
        visibility += dot(float4(samples > depth),.25);
    }
    return visibility * .125 * falloff;
}

float3 GPUParticles_PointLight(uint index,float3 world,uint4 rooms)
{
    uint count,stride; PointLights.GetDimensions(count,stride);
    if(index >= min(count,PointCounts.x) || index >= 1024) return 0;
    LightLimitFix::Light light = PointLights[index];
    if ((light.lightFlags & LightLimitFix::LightFlags::Disabled) || !isfinite(light.radius) || light.radius <= 0 || !isfinite(light.fade) || light.fade <= 0 || !all(isfinite(light.color))) return 0;
    // Provisional unknown-room semantics: no known room bits => no extra rejection.
    if ((light.lightFlags & LightLimitFix::LightFlags::PortalStrict) && any(rooms != 0) && !any((rooms & light.roomFlags) != 0)) return 0;
    float distance = length(world - PointCamera.xyz - light.positionWS.xyz);
    if (!isfinite(distance) || distance >= light.radius) return 0;
    float attenuation;
#if defined(INVERSE_SQUARE_LIGHTING)
    // The upstream lerp computes BOTH sides; 0 * infinity at the centre is still NaN.
    light.invRadius = rcp(light.radius);
    light.sizeBias = max(isfinite(light.sizeBias) ? light.sizeBias : 0,1e-4);
    if (!isfinite(light.fadeZone) || light.fadeZone < 0) return 0;
    attenuation = InverseSquareLighting::GetAttenuation(distance,light);
#else
    attenuation = saturate(1 - distance * distance / (light.radius * light.radius));
#endif
    float3 result = Color::PointLight(light.color,(light.lightFlags & LightLimitFix::LightFlags::Linear) != 0) *
        attenuation * light.fade * Color::VanillaNormalization() * GPUParticles_PointShadow(index,world);
    return all(isfinite(result)) ? max(result,0) : 0;
}

float3 GPUParticles_GatherPointLighting(float3 world)
{
    if (!all(isfinite(world))) return 0;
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
    float3 result = 0;
    uint count = clustered ? grid.lightCount : min(PointCounts.x,1024);
    [loop] for(uint i=0;i<count;++i) {
        uint index = clustered ? PointList[grid.offset+i] : i;
        if (!clustered || index < PointCluster.w) result += GPUParticles_PointLight(index,world,rooms);
    }
    if(clustered) {
        [loop] for(uint extra=PointCluster.w;extra<min(PointCounts.x,1024);++extra)
            result += GPUParticles_PointLight(extra,world,rooms);
    }
    return all(isfinite(result)) ? result : 0;
}
#endif
