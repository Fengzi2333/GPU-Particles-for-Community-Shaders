#include "GPUParticles/PointLighting.hlsli"
StructuredBuffer<float4> Queries : register(t7);
RWStructuredBuffer<float4> Result : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    Result[id.x] = GPUParticles_PointShadow(0, Queries[id.x].xyz);
}
