#include "Common/GPUParticlesTransmittance.hlsli"
StructuredBuffer<float4> positions : register(t0);
RWStructuredBuffer<float4> results : register(u0);
float4 vertexMain(float3 position : POSITION) : SV_Position
{
 return float4(position, GPUParticlesTransmittanceAtWorldPosition(position));
}
float4 pixelMain(float4 position : SV_Position) : SV_Target
{
 return GPUParticlesTransmittanceAtWorldPosition(position.xyz).xxxx;
}
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
 float transmittance = GPUParticlesTransmittanceAtWorldPosition(positions[id.x].xyz);
 results[id.x] = float4(transmittance, GPUParticlesTransmittanceIsEnabled() ? 1 : 0, 2 * transmittance + 3, 0);
}
