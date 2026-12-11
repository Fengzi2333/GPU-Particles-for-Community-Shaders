#include "GPUParticles/Ribbon.hlsli"
#include "GPUParticles/SortCommon.hlsli"
StructuredBuffer<RibbonEndpoint> RibbonEndpoints : register(t0);
StructuredBuffer<RibbonSegment> RibbonSegments : register(t1);
RWStructuredBuffer<uint> sortSlots : register(u0);
RWStructuredBuffer<uint> sortKeys : register(u1);
cbuffer PerFrameCB : register(b1) { float2 deltaTimeAndTime; uint frameIndex; uint flags; float4 camera; };
cbuffer RibbonSortOutputCB : register(b4) { uint sortOutputBase; uint segmentBase; uint entryCount; uint emitterDense; };
[numthreads(256,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
 uint local=id.x+id.y*(1024u*256u);
 if(local>=entryCount)return;
 uint count,stride,keyCount;sortSlots.GetDimensions(count,stride);sortKeys.GetDimensions(keyCount,stride);
 uint limit=min(min(count,keyCount),GPUPARTICLES_MAX_SORT_PRIMITIVES);
 uint output=sortOutputBase+local;
 if(output<sortOutputBase || output>=limit)return;
 sortSlots[output]=R_INVALID;sortKeys[output]=32767u;
 uint segmentIndex=segmentBase+local;RibbonSegments.GetDimensions(count,stride);
 if(RibbonEmitter.ranges.y==0 || RibbonEmitter.ranges.y>65536u || RibbonEmitter.render.z==0 || RibbonEmitter.render.z>64u)return;
 if(segmentIndex<segmentBase || segmentIndex>=count || segmentIndex>=0x7FFFFFFFu || !RibbonConfigurationValid() || RibbonDense()!=emitterDense || segmentBase!=RibbonEmitter.render.y || entryCount!=RibbonEmitter.ranges.y*RibbonEmitter.render.z)return;
 RibbonSegment segment=RibbonSegments[segmentIndex];RibbonEndpoints.GetDimensions(count,stride);
 if(segment.subdivisionCount==0 || segment.subdivisionIndex>=segment.subdivisionCount || segment.subdivisionCount>RibbonEmitter.render.z || segment.endpointA>=count || segment.endpointB>=count)return;
 RibbonEndpoint a=RibbonEndpoints[segment.endpointA],b=RibbonEndpoints[segment.endpointB];
 uint capacity=RibbonEmitter.ranges.y+(RibbonEmitter.mode.x==0?1u:0u);
 if(segment.endpointA<RibbonEmitter.render.x || segment.endpointB<RibbonEmitter.render.x || segment.endpointA-RibbonEmitter.render.x>=capacity || segment.endpointB-RibbonEmitter.render.x>=capacity || a.valid!=1 || b.valid!=1 || a.emitterDense!=emitterDense || b.emitterDense!=emitterDense || a.next!=segment.endpointB || b.previous!=segment.endpointA || b.connected!=1 || !all(isfinite(a.position)) || !all(isfinite(b.position)))return;
 float t=(segment.subdivisionIndex+.5)/segment.subdivisionCount;
 sortSlots[output]=0x80000000u|segmentIndex;
 sortKeys[output]=GPUParticles_SortBin(lerp(a.position,b.position,t),camera.xyz);
}
