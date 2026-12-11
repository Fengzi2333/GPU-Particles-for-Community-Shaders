#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/Ribbon.hlsli"
RWStructuredBuffer<RibbonChainSlot> RibbonSlots : register(u3);
RWStructuredBuffer<RibbonChainStream> RibbonStreams : register(u4);
#ifdef GPUPARTICLES_RIBBON_RESET
RWStructuredBuffer<ParticleData> RibbonParticles : register(u0);
RWStructuredBuffer<uint> RibbonFreeList : register(u1);
RWStructuredBuffer<uint> RibbonFreeCounts : register(u2);
[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID) {
 uint quota=RibbonEmitter.ranges.w;
 [loop]for(uint i=0;i<quota;++i){uint slot=RibbonEmitter.ranges.z+i;RibbonParticles[slot]=(ParticleData)0;RibbonFreeList[slot]=i;RibbonSlots[RibbonEmitter.ranges.x+i]=(RibbonChainSlot)0;}
 RibbonFreeCounts[RibbonEmitter.render.w]=quota;
 RibbonChainStream stream=(RibbonChainStream)0;stream.head=R_INVALID;stream.tail=R_INVALID;stream.valid=1;stream.generation=RibbonEmitter.generation.xy;RibbonStreams[0]=stream;
}
#else
StructuredBuffer<ParticleData> RibbonParticles : register(t0);
StructuredBuffer<RibbonBirthReceipt> RibbonReceipts : register(t1);
RWStructuredBuffer<uint> RibbonCounters : register(u5);
bool RibbonAlive(uint local) {ParticleData p=RibbonParticles[RibbonEmitter.ranges.z+local];return p.maxLife>0&&p.life<p.maxLife&&isfinite(p.life)&&isfinite(p.maxLife)&&all(isfinite(p.position));}
void RibbonFail(inout RibbonChainStream stream) {stream.valid=0;InterlockedAdd(RibbonCounters[5],1);RibbonStreams[0]=stream;}
[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID) {
 RibbonChainStream stream=RibbonStreams[0];uint quota=RibbonEmitter.ranges.w,base=RibbonEmitter.ranges.x;
 if(stream.valid==0)return;
 if(!RibbonConfigurationValid()||!RibbonEqual(stream.generation,RibbonEmitter.generation.xy)||quota==0||quota>65536||stream.count>quota||RibbonEmitter.birth.z>quota){RibbonFail(stream);return;}
 uint current=stream.head,previous=R_INVALID,visited=0,liveCount=0;
 // Remove dead points from traversal, but never promote traversal adjacency to a draw edge.
 [loop]while(current!=R_INVALID){
  if(current>=quota||visited++>=quota){RibbonFail(stream);return;}
  RibbonChainSlot node=RibbonSlots[base+current];uint next=node.next;
  if(node.valid!=1||!RibbonEqual(node.generation,stream.generation)||node.previous!=previous||(next!=R_INVALID&&next>=quota)){RibbonFail(stream);return;}
  if(!RibbonAlive(current)){
   if(previous!=R_INVALID)RibbonSlots[base+previous].next=next;else stream.head=next;
   if(next!=R_INVALID){RibbonSlots[base+next].previous=previous;RibbonSlots[base+next].connected=0;}else stream.tail=previous;
   RibbonSlots[base+current].valid=0;--stream.count;InterlockedAdd(RibbonCounters[1],1);
  }else {previous=current;++liveCount;}
  current=next;
 }
 if(stream.count!=liveCount||(stream.count==0)!=(stream.head==R_INVALID)||previous!=stream.tail){RibbonFail(stream);return;}
 [loop]for(uint birth=0;birth<RibbonEmitter.birth.z;++birth){
  RibbonBirthReceipt receipt=RibbonReceipts[base+birth];uint2 sequence=RibbonAdd(RibbonEmitter.birth.xy,birth);
  if(!RibbonEqual(receipt.sequence,sequence)||receipt.valid>1){RibbonFail(stream);return;}
  if(receipt.valid==0){InterlockedAdd(RibbonCounters[0],1);continue;}
  if(receipt.slot<RibbonEmitter.ranges.z||receipt.slot-RibbonEmitter.ranges.z>=quota){RibbonFail(stream);return;}
  uint local=receipt.slot-RibbonEmitter.ranges.z;
  if(RibbonSlots[base+local].valid!=0){RibbonFail(stream);return;}
  if(!RibbonAlive(local))continue;
  RibbonChainSlot node=(RibbonChainSlot)0;node.generation=RibbonEmitter.generation.xy;node.sequence=sequence;node.previous=stream.tail;node.next=R_INVALID;node.valid=1;
  if(stream.tail!=R_INVALID){
   RibbonChainSlot tail=RibbonSlots[base+stream.tail];
   node.connected=RibbonEqual(tail.generation,node.generation)&&RibbonEqual(RibbonAdd(tail.sequence,1),sequence)?1u:0u;
   node.arc=tail.arc;RibbonSlots[base+stream.tail].next=local;
  }else stream.head=local;
  RibbonSlots[base+local]=node;stream.tail=local;++stream.count;
 }
 stream.generation=RibbonEmitter.generation.xy;
 stream.lastSequence=RibbonEmitter.birth.z?RibbonAdd(RibbonEmitter.birth.xy,RibbonEmitter.birth.z-1):stream.lastSequence;
 // First traversal recomputes actual deformed world arc and permanently severs excessive edges.
 current=stream.head;previous=R_INVALID;uint componentStart=R_INVALID;visited=0;
 [loop]while(current!=R_INVALID){
  if(current>=quota||visited++>=quota){RibbonFail(stream);return;}
  RibbonChainSlot node=RibbonSlots[base+current];
  if(node.connected&&previous!=R_INVALID){
   RibbonChainSlot before=RibbonSlots[base+previous];
   if(!RibbonEqual(before.generation,node.generation)||!RibbonEqual(RibbonAdd(before.sequence,1),node.sequence)){RibbonFail(stream);return;}
   float3 delta=RibbonParticles[RibbonEmitter.ranges.z+current].position-RibbonParticles[RibbonEmitter.ranges.z+previous].position;float distance=length(delta);
   bool reverse=false;
   if(before.connected&&before.previous<quota&&distance>1e-6){
    float3 incoming=RibbonParticles[RibbonEmitter.ranges.z+previous].position-RibbonParticles[RibbonEmitter.ranges.z+before.previous].position;float incomingLength=length(incoming);
    reverse=incomingLength>1e-6&&dot(incoming/incomingLength,delta/distance)<=-0.999;
   }
   if(!isfinite(distance)||distance>RibbonEmitter.sampling.w){node.connected=0;InterlockedAdd(RibbonCounters[3],1);}
   else if(reverse)node.connected=0;
   else node.arc=RibbonArcAdd(before.arc,distance);
  }else node.connected=0;
  if(!node.connected)componentStart=current;
  node.componentStart=componentStart;RibbonSlots[base+current]=node;previous=current;current=node.next;
 }
 // Reverse traversal identifies each continuous component end without quadratic scans.
 current=stream.tail;uint componentEnd=R_INVALID;uint next=R_INVALID;visited=0;
 [loop]while(current!=R_INVALID){
  if(current>=quota||visited++>=quota){RibbonFail(stream);return;}
  RibbonChainSlot node=RibbonSlots[base+current];
  if(next==R_INVALID||RibbonSlots[base+next].connected==0)componentEnd=current;
  node.componentEnd=componentEnd;RibbonSlots[base+current]=node;next=current;current=node.previous;
 }
 RibbonStreams[0]=stream;
}
#endif
