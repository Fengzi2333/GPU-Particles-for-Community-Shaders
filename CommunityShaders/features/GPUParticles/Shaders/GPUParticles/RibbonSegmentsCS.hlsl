#include "GPUParticles/Ribbon.hlsli"
StructuredBuffer<RibbonEndpoint> RibbonEndpoints : register(t0);
RWStructuredBuffer<RibbonSegment> RibbonSegments : register(u0);
RWStructuredBuffer<uint> RibbonCounters : register(u1);
[numthreads(256,1,1)] void main(uint3 id:SV_DispatchThreadID) {
 uint entry=id.x+id.y*262144u;uint subdivisions=RibbonEmitter.render.z;uint count=RibbonEmitter.ranges.y*subdivisions;if(entry>=count)return;
 uint local=entry/subdivisions,subdivision=entry%subdivisions;RibbonSegment segment=(RibbonSegment)0;segment.endpointA=segment.endpointB=R_INVALID;
 RibbonEndpoint a=RibbonEndpoints[RibbonEmitter.render.x+local];
 if(RibbonConfigurationValid()&&a.valid==1&&a.next!=R_INVALID){
  uint endpointCount=RibbonEmitter.ranges.y+(RibbonEmitter.mode.x==0?1u:0u);
  if(a.next>=RibbonEmitter.render.x&&a.next-RibbonEmitter.render.x<endpointCount){
   RibbonEndpoint b=RibbonEndpoints[a.next];float distance=length(b.position-a.position);
   if(b.valid==1&&b.connected==1&&b.previous==RibbonEmitter.render.x+local&&isfinite(distance)&&distance>1e-6){
    float needed=ceil(distance/RibbonEmitter.geometry.x);
    if(needed<=float(subdivisions)&&subdivision<uint(needed)){segment.endpointA=RibbonEmitter.render.x+local;segment.endpointB=a.next;segment.subdivisionIndex=subdivision;segment.subdivisionCount=uint(needed);}
    else if(needed>float(subdivisions)&&subdivision==0)InterlockedAdd(RibbonCounters[4],1);
   }
  }
 }
 RibbonSegments[RibbonEmitter.render.y+entry]=segment;
}
