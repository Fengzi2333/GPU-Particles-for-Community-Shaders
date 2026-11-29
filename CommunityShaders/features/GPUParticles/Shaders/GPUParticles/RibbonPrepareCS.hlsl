#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/Ribbon.hlsli"
StructuredBuffer<ParticleData> RibbonParticles : register(t0);
StructuredBuffer<RibbonHistoryPoint> RibbonHistory : register(t1);
StructuredBuffer<RibbonChainSlot> RibbonSlots : register(t2);
StructuredBuffer<RibbonChainStream> RibbonStreams : register(t3);
RWStructuredBuffer<RibbonEndpoint> RibbonEndpoints : register(u0);
float3 RibbonPosition(uint local) {return RibbonEmitter.mode.x==0?RibbonHistory[RibbonEmitter.ranges.x+local].position:RibbonParticles[RibbonEmitter.ranges.z+local].position;}
[numthreads(256,1,1)] void main(uint3 id:SV_DispatchThreadID) {
 uint local=id.x+id.y*262144u;bool history=RibbonEmitter.mode.x==0;uint count=RibbonEmitter.ranges.y+(history?1u:0u);if(local>=count)return;
 RibbonEndpoint endpoint=(RibbonEndpoint)0;endpoint.previous=endpoint.next=R_INVALID;endpoint.emitterDense=RibbonDense();
 if(!RibbonConfigurationValid()||(!history&&(RibbonStreams[0].valid!=1||!RibbonEqual(RibbonStreams[0].generation,RibbonEmitter.generation.xy)))){RibbonEndpoints[RibbonEmitter.render.x+local]=endpoint;return;}
 uint previous=R_INVALID,next=R_INVALID;
 if(history){
  RibbonHistoryPoint input=RibbonHistory[RibbonEmitter.ranges.x+local];
  endpoint.valid=(input.flags&1u)&&isfinite(input.age)&&input.age<RibbonEmitter.sampling.z?1u:0u;endpoint.position=input.position;endpoint.age=saturate(input.age/RibbonEmitter.sampling.z);endpoint.arc=input.arc;endpoint.normalizedLength=input.normalizedLength;endpoint.twist=input.twist;previous=input.previous;next=input.next;endpoint.connected=(input.flags>>1)&1u;
  if(previous!=R_INVALID){if(previous>=count)endpoint.valid=0;else{RibbonHistoryPoint p=RibbonHistory[RibbonEmitter.ranges.x+previous];if((p.flags&1u)==0||!RibbonEqual(p.generation,input.generation))endpoint.valid=0;}}
 }else{
  RibbonChainSlot input=RibbonSlots[RibbonEmitter.ranges.x+local];ParticleData particle=RibbonParticles[RibbonEmitter.ranges.z+local];
  endpoint.valid=input.valid==1&&RibbonEqual(input.generation,RibbonEmitter.generation.xy)&&isfinite(particle.life)&&isfinite(particle.maxLife)&&particle.maxLife>0&&particle.life<particle.maxLife?1u:0u;endpoint.position=particle.position;endpoint.age=saturate(particle.life/max(particle.maxLife,1e-6));endpoint.arc=input.arc;endpoint.twist=RibbonEmitter.geometry.w;previous=input.connected?input.previous:R_INVALID;next=input.next;endpoint.connected=input.connected;
  if(next!=R_INVALID&&(next>=count||RibbonSlots[RibbonEmitter.ranges.x+next].connected==0))next=R_INVALID;
  if(input.componentStart<count&&input.componentEnd<count){float2 start=RibbonSlots[RibbonEmitter.ranges.x+input.componentStart].arc;float total=RibbonArcDifference(RibbonSlots[RibbonEmitter.ranges.x+input.componentEnd].arc,start);endpoint.normalizedLength=total>1e-6?saturate(RibbonArcDifference(input.arc,start)/total):0;}
  else if(endpoint.valid)endpoint.valid=0;
  if(previous!=R_INVALID){if(previous>=count)endpoint.valid=0;else{RibbonChainSlot p=RibbonSlots[RibbonEmitter.ranges.x+previous];if(p.valid!=1||!RibbonEqual(p.generation,input.generation)||!RibbonEqual(RibbonAdd(p.sequence,1),input.sequence))endpoint.valid=0;}}
 }
 if(!all(isfinite(endpoint.position))||!all(isfinite(endpoint.arc)))endpoint.valid=0;
 bool hasPrevious=previous<count,hasNext=next<count;
 endpoint.tangent=RibbonTangent(hasPrevious?RibbonPosition(previous):endpoint.position,endpoint.position,hasNext?RibbonPosition(next):endpoint.position,hasPrevious,hasNext);
 endpoint.previous=hasPrevious?RibbonEmitter.render.x+previous:R_INVALID;endpoint.next=hasNext?RibbonEmitter.render.x+next:R_INVALID;
 if(!hasPrevious)endpoint.connected=0;
 RibbonEndpoints[RibbonEmitter.render.x+local]=endpoint;
}
