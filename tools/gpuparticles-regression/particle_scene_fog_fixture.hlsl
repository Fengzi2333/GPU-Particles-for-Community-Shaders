#ifdef GPUPARTICLES_FIXTURE_SPRITE
// Extracted verbatim from the production RenderVS by the runner. A Mesh output
// adds extra interpolators, so TEXCOORD14 would land in a different register.
#include "sprite_output.hlsli"
#define FixtureOutput VSOutput
#else
#include "GPUParticles/MeshRender.hlsli"
#define FixtureOutput MeshRenderOutput
#endif

cbuffer FragmentFixture : register(b0)
{
    float4 world;
    float4 eye;
    uint4 fixtureFlags;
    float4 velocity;
};

FixtureOutput main(uint vertex : SV_VertexID)
{
    FixtureOutput result = (FixtureOutput)0;
    result.positionCS = float4(vertex == 1 ? 3.0 : -1.0, vertex == 2 ? 3.0 : -1.0, 0.91, 1);
    result.positionWS = world.xyz;
    result.cameraWS = eye.xyz;
    // Deliberately unrelated to the projection and depth of the real fragment.
    result.particleCenterWS = eye.xyz + float3(0, 0, 10);
    result.screenUV = float2(0.1, 0.8);
    result.color = 1;
    result.uv = 0.5;
#ifndef GPUPARTICLES_FIXTURE_SPRITE
    result.vertexColor = 1;
    result.normalWS = float3(0, 0, 1);
    result.tangentWS = float4(1, 0, 0, 1);
    result.meshFlags.x = fixtureFlags.x;
#endif
    result.motionVelocityWS = velocity.xyz;
#ifdef GPUPARTICLES_RIBBON_RENDER
    result.ribbonTile = 1;
#endif
    return result;
}
