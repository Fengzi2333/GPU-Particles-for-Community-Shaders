#ifndef GPUPARTICLES_MESH_RENDER_GEOMETRY_INCLUDED
#define GPUPARTICLES_MESH_RENDER_GEOMETRY_INCLUDED
#include "GPUParticles/CrossBillboard.hlsli"

// Shared asset stride and position/UV transform for display and light-space draws.
struct MeshVertex
{
    float3 position;
    float3 normal;
    float2 uv;
    float4 tangent;
    float4 color;
};
float3 MeshRenderVertexExtent(MeshVertex vertex, float3 scale, float4 orientation)
{
    return GPUParticles_CrossRotate(orientation, vertex.position * scale);
}
float2 MeshRenderVertexUV(MeshVertex vertex, float flipV)
{
    return float2(vertex.uv.x, flipV != 0 ? 1 - vertex.uv.y : vertex.uv.y);
}
#endif
