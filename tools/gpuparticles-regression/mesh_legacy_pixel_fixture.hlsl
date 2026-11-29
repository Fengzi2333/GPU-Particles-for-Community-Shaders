#include "GPUParticles/MeshRender.hlsli"
cbuffer Fixture : register(b0) { float4 tint, viewPosition, worldPosition, pointValue, fixtureUV; };
MeshRenderOutput main(uint id : SV_VertexID)
{
    MeshRenderOutput value=(MeshRenderOutput)0;
    float2 points[3]={float2(-1,-1),float2(-1,3),float2(3,-1)};
    value.positionCS=float4(points[id],.5,1);
    value.uv=fixtureUV.xy; value.screenUV=.5;
    value.positionWS=worldPosition.xyz; value.particleCenterWS=worldPosition.xyz;
    value.cameraWS=float3(0,0,10); value.viewPos=viewPosition.xyz;
    value.color=tint; value.pointLighting=pointValue.xyz;
#ifdef GPUPARTICLES_RIBBON_RENDER
    value.ribbonTile=(uint)fixtureUV.z;
#endif
    // Exercises the actual Mesh PS legacy branch; no fake replacement PS.
    value.meshFlags=0;
    return value;
}
