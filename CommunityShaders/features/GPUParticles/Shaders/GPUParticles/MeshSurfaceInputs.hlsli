#ifndef GPUPARTICLES_MESH_SURFACE_INPUTS_INCLUDED
#define GPUPARTICLES_MESH_SURFACE_INPUTS_INCLUDED

// MeshRender.hlsli owns this packet for the legacy geometry path. The native
// source does not include that file: its b4 belongs to CS Permutation, not Mesh.
#ifndef GPUPARTICLES_MESH_RENDER_INCLUDED
struct MeshSurfaceGpu
{
    float4 baseOpacity;
    float4 emission;
    float4 parameters;
    float4 normalParameters;
    uint4 textures0;
    uint4 textures1;
    uint4 channelsAndFlags;
};
#endif

#ifdef GPUPARTICLES_MESH_SURFACE
StructuredBuffer<MeshSurfaceGpu> MeshSurfaces : register(t110);
Texture2DArray<float4> MeshBaseTextures : register(t111);
Texture2DArray<float4> MeshOpacityTextures : register(t112);
Texture2DArray<float4> MeshEmissionTextures : register(t113);
Texture2DArray<float4> MeshNormalTextures : register(t114);
Texture2DArray<float4> MeshMetalTextures : register(t115);
Texture2DArray<float4> MeshRoughTextures : register(t116);
Texture2DArray<float4> MeshAOTextures : register(t117);
#else
StructuredBuffer<MeshSurfaceGpu> MeshSurfaces : register(t39);
Texture2DArray<float4> MeshBaseTextures : register(t40);
Texture2DArray<float4> MeshOpacityTextures : register(t41);
Texture2DArray<float4> MeshEmissionTextures : register(t42);
Texture2DArray<float4> MeshNormalTextures : register(t43);
Texture2DArray<float4> MeshMetalTextures : register(t44);
Texture2DArray<float4> MeshRoughTextures : register(t45);
Texture2DArray<float4> MeshAOTextures : register(t46);
#endif
// Base/Emission views decode sRGB; normal/scalar arrays use linear data views.
SamplerState MeshMaterialSampler : register(s4);
float4 MeshSample(Texture2DArray<float4> textureArray, uint slice, float2 uv, float2 dx, float2 dy, float4 neutral)
{
    if (slice==0xFFFFFFFFu) return neutral;
    uint w,h,n; textureArray.GetDimensions(w,h,n);
    if (slice>=n || w==0 || h==0) discard;
    return textureArray.SampleGrad(MeshMaterialSampler,float3(uv,slice),dx,dy);
}
float4 MeshReadBase(MeshSurfaceGpu surface, float2 uv, float2 dx, float2 dy)
{
    float4 base=surface.baseOpacity;
#ifdef GPUPARTICLES_MESH_SURFACE
    // Selection replaces author constants. Legacy packets already normalize
    // selected texture factors to one; keep their exact historical operations.
    if (surface.textures0.x!=0xFFFFFFFFu)
        base.rgb=MeshSample(MeshBaseTextures,surface.textures0.x,uv,dx,dy,1).rgb;
#else
    base.rgb*=MeshSample(MeshBaseTextures,surface.textures0.x,uv,dx,dy,1).rgb;
#endif
    return base;
}
float3 MeshReadEmission(MeshSurfaceGpu surface, float2 uv, float2 dx, float2 dy)
{
    // Independent emission strength is folded by the host, not a BaseColor tint.
    return surface.emission.rgb*MeshSample(MeshEmissionTextures,surface.textures0.z,uv,dx,dy,1).rgb;
}
float3 MeshReadNormal(MeshSurfaceGpu surface, float3 normalWS, float4 tangentWS,
    float2 uv, float2 dx, float2 dy, bool authoredFront)
{
    float3 normal=normalize(normalWS);
    float3 tangent=normalize(tangentWS.xyz-normal*dot(normal,tangentWS.xyz));
    if (surface.textures0.w!=0xFFFFFFFFu) {
        float3 encoded=MeshSample(MeshNormalTextures,surface.textures0.w,uv,dx,dy,float4(.5,.5,1,1)).xyz*2-1;
        if (surface.normalParameters.y!=0) encoded.z=sqrt(saturate(1-dot(encoded.xy,encoded.xy)));
        encoded.xy*=surface.normalParameters.x;
        if (dot(encoded,encoded)<1e-12) encoded=float3(0,0,1);
        normal=normalize(tangent*encoded.x+cross(normal,tangent)*tangentWS.w*encoded.y+normal*encoded.z);
    }
    if (!authoredFront) normal=-normal;
    return normal;
}
float3 MeshReadParameters(MeshSurfaceGpu surface, float2 uv, float2 dx, float2 dy)
{
    float4 metal=MeshSample(MeshMetalTextures,surface.textures1.x,uv,dx,dy,1);
    float4 rough=MeshSample(MeshRoughTextures,surface.textures1.y,uv,dx,dy,1);
    float4 ao=MeshSample(MeshAOTextures,surface.textures1.z,uv,dx,dy,1);
    if (any(surface.channelsAndFlags.xyz>3)) discard;
#ifdef GPUPARTICLES_MESH_SURFACE
    return float3(surface.textures1.x==0xFFFFFFFFu ? surface.parameters.x : metal[surface.channelsAndFlags.x],
        surface.textures1.y==0xFFFFFFFFu ? surface.parameters.y : rough[surface.channelsAndFlags.y],
        surface.textures1.z==0xFFFFFFFFu ? surface.parameters.z : ao[surface.channelsAndFlags.z]);
#else
    return float3(surface.parameters.x*metal[surface.channelsAndFlags.x],
        surface.parameters.y*rough[surface.channelsAndFlags.y],surface.parameters.z*ao[surface.channelsAndFlags.z]);
#endif
}
#endif
