// Execute the real sorted vertex entry as a function; optimizer strips only unused projection outputs.
#define GPUPARTICLES_SORTED_LIST
#define main ParticleVertexMain
#include "GPUParticles/RenderVS.hlsl"
#undef main
RWStructuredBuffer<float4> Result : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    VSOutput a = ParticleVertexMain(0,0);
    VSOutput b = ParticleVertexMain(0,1);
    Result[0] = float4(a.pointLighting,a.emitterIndex);
    Result[1] = float4(b.pointLighting,b.emitterIndex);
}
