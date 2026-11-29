#ifndef LOCAL_LIGHT_RECEIVER_INCLUDED
#define LOCAL_LIGHT_RECEIVER_INCLUDED

// Existing frozen particle snapshot packets, unchanged 96B layouts. The helper
// owns only spatial receiver union and historical local-atlas filtering, not
// material evaluation, light traversal, native parent-chain identity or slots.
struct ParticlePointShadow
{
    column_major float4x4 transform;
    float4 parameters;
    uint4 metadata;
};
struct ParticlePointRoom
{
    float4 center;
    float4 extent;
    float4 axes[3];
    uint4 metadata;
};
namespace LocalLightReceiver
{
uint4 Rooms(float3 world, StructuredBuffer<ParticlePointRoom> rooms, uint shapeCount)
{
    uint4 flags = 0;
    uint count, stride; rooms.GetDimensions(count, stride);
    [loop] for (uint i = 0; i < min(count, shapeCount); ++i) {
        ParticlePointRoom room = rooms[i];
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
// World-space historical matrices, not Utility's preprocessed b2 projection.
// Missing metadata, atlas coverage or matching epoch is neutral visibility.
float Shadow(uint index, float3 world, StructuredBuffer<ParticlePointShadow> shadows,
    Texture2DArray<float> shadowMap, SamplerState shadowSampler, uint epoch)
{
    uint count,stride; shadows.GetDimensions(count,stride);
    if (index >= count) return 1;
    ParticlePointShadow shadow = shadows[index];
    uint width,height,slices; shadowMap.GetDimensions(width,height,slices);
    if (shadow.parameters.w == 0 || shadow.metadata.y != epoch || shadow.metadata.x >= slices || width < 2 || height < 4) return 1;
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
        float denominator = distance + abs(p.z);
        uv = p.xy / denominator * (lower ? -.5 : .5) + .5;
        if (dual) {
            uv.y = lower ? 1 - .5 * uv.y : .5 * uv.y;
            if ((height & 1u) != 0) return 1;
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
            int2 base = int2(floor(sampleUV * float2(width,height) - .5));
            int firstRow = projected.z < 0 ? int(height / 2) : 0;
            int lastRow = projected.z < 0 ? int(height - 1) : int(height / 2 - 1);
            int left = clamp(base.x,0,int(width - 1));
            int right = clamp(base.x + 1,0,int(width - 1));
            int top = clamp(base.y,firstRow,lastRow);
            int bottom = clamp(base.y + 1,firstRow,lastRow);
            samples = float4(
                shadowMap.Load(int4(left,top,shadow.metadata.x,0)),
                shadowMap.Load(int4(right,top,shadow.metadata.x,0)),
                shadowMap.Load(int4(left,bottom,shadow.metadata.x,0)),
                shadowMap.Load(int4(right,bottom,shadow.metadata.x,0)));
        } else {
            samples = shadowMap.GatherRed(shadowSampler,float3(sampleUV,shadow.metadata.x));
        }
        visibility += dot(float4(samples > depth),.25);
    }
    return visibility * .125 * falloff;
}
}
#endif
