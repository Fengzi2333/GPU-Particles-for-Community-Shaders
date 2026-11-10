#include "Common/GPUParticlesTransmittance.hlsli"
struct QueryCase { float4 receiver; uint4 options; };
StructuredBuffer<QueryCase> cases : register(t0);
RWStructuredBuffer<float2> results : register(u0);
float2 Evaluate(uint index)
{
 QueryCase q = cases[index];
 float4 source = GPUParticlesTransmittanceSourceDepth;
 if(q.options.z == 1) source.x = asfloat(0x7fc00000);
 if(q.options.z == 2) source.x = .5;
 uint4 configuration = GPUParticlesTransmittanceConfiguration;
 if(q.options.w == 1) configuration.x = 0;
 if(q.options.w == 2) configuration.x += 1;
 return float2(GPUParticlesTransmittanceQuery(GPUParticlesTransmittancePrefix, configuration, source, q.receiver.xyz, q.options.x),
               GPUParticlesTransmittanceAtWorldPosition(q.receiver.xyz));
}
#if defined(COMPUTESHADER)
[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID)
{
 uint count, stride; cases.GetDimensions(count, stride);
 if(id.x < count) results[id.x] = Evaluate(id.x);
}
#elif defined(VSHADER)
float4 main(uint id : SV_VertexID) : SV_Position { return float4(Evaluate(id), 0, 1); }
#elif defined(PSHADER)
float4 main(float4 position : SV_Position) : SV_Target { return float4(Evaluate(uint(position.x)), 0, 1); }
#endif
