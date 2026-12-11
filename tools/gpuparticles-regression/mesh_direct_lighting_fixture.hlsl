#include "GPUParticles/MeshRender.hlsli"
cbuffer Fixture : register(b0) { float4 world,normal,tangent,tint,vertexColor,camera,center; };
MeshRenderOutput main(uint id : SV_VertexID)
{
    MeshRenderOutput value=(MeshRenderOutput)0;
    float2 points[3]={float2(-1,-1),float2(-1,3),float2(3,-1)};
    value.positionCS=float4(points[id],.5,1); value.uv=.5; value.screenUV=.5;
    value.positionWS=world.xyz; value.cameraWS=camera.xyz; value.particleCenterWS=center.xyz;
    value.normalWS=normal.xyz; value.tangentWS=tangent; value.color=tint; value.vertexColor=vertexColor;
    value.meshFlags=uint3(1,(uint)world.w,0u);
    return value;
}
