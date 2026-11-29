#ifndef GPUPARTICLES_MESH_SURFACE_SOURCE_INCLUDED
#define GPUPARTICLES_MESH_SURFACE_SOURCE_INCLUDED
#include "GPUParticles/MeshSurfaceInputs.hlsli"

// Same four uint4 / 64B identities as MeshDrawPublicationCB, PS-only at b7.
cbuffer MeshSurfaceDrawPublicationCB : register(b7)
{
    uint4 MeshSurfaceDrawPublication;
    uint4 MeshSurfaceDrawMain;
    uint4 MeshSurfaceDrawExpected;
    uint4 MeshSurfaceDrawControl;
};
// x simulation tick; y raw CS frame; z core ready exactly 1; w term mask below.
// The host must explicitly bind current native b0/b1/b2/b4/b5/b6/b12, never
// inherit another object's material, sun, room, strict lights or permutation.
cbuffer MeshSurfaceSourcePublicationCB : register(b9)
{
    uint4 MeshSurfaceSourcePublication;
};
namespace MeshSurfaceTerms
{
    static const uint Sun = 1;
    static const uint Ambient = 2;
    static const uint Point = 4;       // b2 seven-light contract, or frozen LLF table with Clustered
    static const uint ShadowMask = 8;  // t14 proved against this receiver depth
    static const uint ScreenShadow = 16; // t45 proved against this receiver depth
    static const uint VarianceShadow = 32; // native t18/t98
    static const uint WorldShadow = 64; // all compiled terrain/cloud sources
    static const uint Skylight = 128;  // t50 and matching b6 probe window
    static const uint DiffuseIBL = 256;       // t76/77, matching producer authorization
    static const uint Volume = 512;    // independent b13/t126 public L4 field
    static const uint Clustered = 1024; // frozen receiver b10/t35..37/t118..120; invalid grid uses full table
    static const uint SunFog = 2048;   // matching native EHF settings
};
bool MeshSurfaceDrawCurrent()
{
    uint frame=MeshSurfaceSourcePublication.x;
    return MeshSurfaceDrawMain.w==1 && any(MeshSurfaceDrawPublication.xy!=0) && any(MeshSurfaceDrawMain.xy!=0) &&
        all(MeshSurfaceDrawPublication.xy==MeshSurfaceDrawExpected.xy) && all(MeshSurfaceDrawMain.xy==MeshSurfaceDrawExpected.zw) &&
        MeshSurfaceDrawPublication.z==frame && MeshSurfaceDrawMain.z==frame && MeshSurfaceDrawControl.x==frame &&
        MeshSurfaceDrawPublication.w==MeshSurfaceDrawControl.y && MeshSurfaceDrawControl.w==0;
}
bool MeshSurfaceLightingCurrent()
{
    return MeshSurfaceSourcePublication.z==1 && MeshSurfaceSourcePublication.y==SharedData::FrameCountAlwaysActive &&
        (MeshSurfaceSourcePublication.w&~4095u)==0;
}
bool MeshSurfaceTermReady(uint term)
{
    return MeshSurfaceLightingCurrent() && (MeshSurfaceSourcePublication.w&term)==term;
}
struct MeshSurfaceInput
{
    float3 linearBase;
    float3 emission;
    float3 normal;
    float3 parameters;
    float dielectricF0;
    bool unlit;
};
bool MeshSurfaceFiniteInput(float4 value)
{
    // FXC may assume float interpolants are finite when lowering isfinite().
    // Preserve an explicit integer bit-domain guard for the shared coverage path.
    return all((asuint(value)&0x7f800000u)!=0x7f800000u);
}
MeshSurfaceInput MeshReadSurface(PS_INPUT input, bool rasterFront)
{
    // Derivatives are evaluated before any divergent material/face branch.
    float2 dx=ddx(input.TexCoord0),dy=ddy(input.TexCoord0);
    if (input.MeshFlags.x!=1 || input.MeshFlags.y>1 || !MeshSurfaceDrawCurrent()) discard;
    uint count,stride; MeshSurfaces.GetDimensions(count,stride);
    if (stride!=112 || input.MeshMaterialIndex>=count) discard;
    MeshSurfaceGpu surface=MeshSurfaces[input.MeshMaterialIndex];
    if (!all(isfinite(surface.baseOpacity)) || !all(isfinite(surface.emission)) ||
        !all(isfinite(surface.parameters)) || !all(isfinite(surface.normalParameters)) ||
        !MeshSurfaceFiniteInput(float4(input.TexCoord0,0,0)) || !MeshSurfaceFiniteInput(float4(input.MeshLinearTint,0)) || !MeshSurfaceFiniteInput(input.Color) ||
        !MeshSurfaceFiniteInput(input.WorldPosition) || !MeshSurfaceFiniteInput(input.PreviousWorldPosition) ||
        !MeshSurfaceFiniteInput(float4(input.TBN0,0)) || !MeshSurfaceFiniteInput(float4(input.TBN1,0)) || !MeshSurfaceFiniteInput(float4(input.TBN2,0)) ||
        any(surface.channelsAndFlags.xyz>3) || (surface.channelsAndFlags.w&~31u)!=0 ||
        surface.normalParameters.x<0 || surface.normalParameters.x>16 ||
        (surface.normalParameters.y!=0 && surface.normalParameters.y!=1)) discard;
    bool authoredFront=rasterFront!=(input.MeshFlags.y!=0);
    if (!authoredFront && (surface.channelsAndFlags.w&2)==0) discard;
    float2 uv=input.TexCoord0*surface.normalParameters.zw;
    dx*=surface.normalParameters.zw; dy*=surface.normalParameters.zw;
    if (!all(isfinite(uv)) || !all(isfinite(dx)) || !all(isfinite(dy))) discard;
    float4 base=MeshReadBase(surface,uv,dx,dy);
    MeshSurfaceInput result;
    // COLOR2 owns particle/lifecycle RGB only; COLOR0 is asset linear RGBA.
    // Select authored vertex RGB here once, without native sRGB/AO decoding.
    float3 vertexTint=(surface.channelsAndFlags.w&4)!=0 ? input.Color.rgb : 1;
    result.linearBase=base.rgb*max(input.MeshLinearTint*vertexTint,0);
    result.emission=MeshReadEmission(surface,uv,dx,dy);
    float3 geometricNormal=float3(input.TBN0.z,input.TBN1.z,input.TBN2.z);
    float3 tangent=float3(input.TBN0.x,input.TBN1.x,input.TBN2.x);
    float3 bitangent=float3(input.TBN0.y,input.TBN1.y,input.TBN2.y);
    float handedness=dot(cross(geometricNormal,tangent),bitangent)<0 ? -1 : 1;
    result.normal=MeshReadNormal(surface,geometricNormal,float4(tangent,handedness),uv,dx,dy,authoredFront);
    result.parameters=MeshReadParameters(surface,uv,dx,dy);
    result.dielectricF0=surface.parameters.w;
    result.unlit=(surface.channelsAndFlags.w&1)!=0;
    if (!all(isfinite(result.linearBase)) || !all(isfinite(result.emission)) || !all(isfinite(result.normal)) ||
        !all(isfinite(result.parameters)) || !isfinite(result.dielectricF0)) discard;
    return result;
}
MaterialProperties MeshCreateSurfaceMaterial(MeshSurfaceInput surface, float noise)
{
    MaterialProperties material=(MaterialProperties)0;
    material.Roughness=clamp(surface.parameters.y,PBR::Constants::MinRoughness,PBR::Constants::MaxRoughness);
    material.Metallic=saturate(surface.parameters.x);
    material.AO=saturate(surface.parameters.z);
    material.F0=lerp(saturate(surface.dielectricF0).xxx,surface.linearBase,material.Metallic);
    material.BaseColor=Color::Diffuse(surface.linearBase)*(1-material.Metallic);
    material.Noise=noise;
    return material;
}
#endif
