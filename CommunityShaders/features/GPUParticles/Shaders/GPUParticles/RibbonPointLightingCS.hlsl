#define GPUPARTICLES_RIBBON_RENDER 1
#include "GPUParticles/Ribbon.hlsli"
#include "GPUParticles/PointLighting.hlsli"
StructuredBuffer<RibbonEndpoint> PointEndpoints : register(t0);
struct RibbonEndpointPointResult { float3 irradiance; uint validEpoch; };
RWStructuredBuffer<RibbonEndpointPointResult> PointResults : register(u0);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
 uint index=id.x+id.y*(1024u*64u);
 uint count,stride,resultCount;PointEndpoints.GetDimensions(count,stride);PointResults.GetDimensions(resultCount,stride);
 if(index>=min(PointCounts.z,min(count,resultCount)))return;
 RibbonEndpoint endpoint=PointEndpoints[index];
 RibbonEndpointPointResult result;result.irradiance=0;result.validEpoch=PointCounts.w;
 if(endpoint.valid==1 && all(isfinite(endpoint.position)))result.irradiance=GPUParticles_GatherPointLighting(endpoint.position);
 PointResults[index]=result;
}
