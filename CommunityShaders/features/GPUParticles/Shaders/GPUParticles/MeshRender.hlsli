#ifndef GPUPARTICLES_MESH_RENDER_INCLUDED
#define GPUPARTICLES_MESH_RENDER_INCLUDED

// CPU: four consecutive uint4 (64B), bound to BOTH VS and PS b4.
// publication = Mesh resource low/high, simulation frame, main publication token.
// main = full main generation low/high, simulation frame, ready (exactly 1).
// expected = independently admitted Mesh low/high, main low/high (not token hashes).
// control = draw frame, main token, admitted reference capacity, reserved zero.
// Actual GPU count belongs only to bridge indirect args; no CPU count readback.
cbuffer MeshDrawPublicationCB : register(b4)
{
    uint4 MeshDrawPublication;
    uint4 MeshDrawMain;
    uint4 MeshDrawExpected;
    uint4 MeshDrawControl;
};
bool MeshDrawCurrent(uint frame)
{
    return MeshDrawMain.w == 1 && any(MeshDrawPublication.xy != 0) && any(MeshDrawMain.xy != 0) &&
        all(MeshDrawPublication.xy == MeshDrawExpected.xy) && all(MeshDrawMain.xy == MeshDrawExpected.zw) &&
        MeshDrawPublication.z == frame && MeshDrawMain.z == frame && MeshDrawControl.x == frame &&
        MeshDrawPublication.w == MeshDrawControl.y && MeshDrawControl.w == 0;
}
#include "GPUParticles/MeshRenderGeometry.hlsli"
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
struct MeshRenderOutput
{
    float4 positionCS : SV_POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float2 screenUV : TEXCOORD1;
    float3 positionWS : TEXCOORD2;
    float3 cameraWS : TEXCOORD3;
    float3 viewPos : TEXCOORD4;
    nointerpolation uint emitterIndex : TEXCOORD5;
    float3 particleCenterWS : TEXCOORD6;
#ifdef GPUPARTICLES_RIBBON_RENDER
    float3 pointLighting : TEXCOORD7;
    nointerpolation uint ribbonTile : TEXCOORD8;
#else
    nointerpolation float3 pointLighting : TEXCOORD7;
#endif
    float3 normalWS : TEXCOORD9;
    float4 tangentWS : TEXCOORD10;
    float4 vertexColor : TEXCOORD11;
    nointerpolation uint materialIndex : TEXCOORD12;
    // x: Mesh; y: negative determinant (front-face correction); z: global particle slot.
    nointerpolation uint3 meshFlags : TEXCOORD13;
    float4 surfaceNormalWS : TEXCOORD15;
    float3 motionVelocityWS : TEXCOORD14;
};
#endif
