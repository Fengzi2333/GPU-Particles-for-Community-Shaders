// Small per-slice reduction of replay output. Not an optical integrator.
Texture2DArray<float> replayField : register(t0);
RWStructuredBuffer<uint4> replayResult : register(u0);
cbuffer ReplayReduction : register(b4) { uint4 replayShape; uint4 replayStamp; };
groupshared uint replayHistogram[16];
groupshared uint replayValues[64*6];
[numthreads(64,1,1)] void main(uint3 group:SV_GroupID,uint thread:SV_GroupIndex)
{
 uint slice=group.x;if(slice>=replayShape.z)return;
 if(thread<16)replayHistogram[thread]=0;
 GroupMemoryBarrierWithGroupSync();
 uint nz=0,maximum=0,nan=0,infinity=0,negative=0,visited=0;
 [loop]for(uint pixel=thread;pixel<replayShape.x*replayShape.y;pixel+=64){
  float value=replayField.Load(int4(pixel%replayShape.x,pixel/replayShape.x,slice,0));
  uint bits=asuint(value),magnitude=bits&0x7fffffffu;++visited;
  if(magnitude>0x7f800000u)++nan;
  else if(magnitude==0x7f800000u)++infinity;
  else { maximum=max(maximum,(bits&0x80000000u)?~bits:(bits^0x80000000u));if(magnitude!=0){++nz;if(bits&0x80000000u)++negative;} }
  if(replayStamp.y==1 && magnitude!=0){
   uint reason=15;
   if(isfinite(value)&&value>=1&&value<=14&&floor(value)==value)reason=uint(value);
   InterlockedAdd(replayHistogram[reason],1);
  }
 }
 replayValues[thread]=nz;replayValues[64+thread]=maximum;replayValues[128+thread]=nan;
 replayValues[192+thread]=infinity;replayValues[256+thread]=negative;replayValues[320+thread]=visited;
 GroupMemoryBarrierWithGroupSync();
 [unroll]for(uint step=32;step>0;step>>=1){if(thread<step){
  replayValues[thread]+=replayValues[thread+step];replayValues[64+thread]=max(replayValues[64+thread],replayValues[64+thread+step]);
  replayValues[128+thread]+=replayValues[128+thread+step];replayValues[192+thread]+=replayValues[192+thread+step];
  replayValues[256+thread]+=replayValues[256+thread+step];replayValues[320+thread]+=replayValues[320+thread+step];
 }GroupMemoryBarrierWithGroupSync();}
 uint at=(replayShape.w+slice)*8;
 if(thread==0){uint key=replayValues[64];uint maximumBits=key==0?0:((key&0x80000000u)?(key^0x80000000u):~key);
  replayResult[at]=uint4(replayValues[0],maximumBits,replayValues[128],replayValues[192]);
  replayResult[at+1]=uint4(replayValues[256],replayValues[320],replayStamp.x,0x44524550u);
 }
 if(thread<4)replayResult[at+2+thread]=uint4(replayHistogram[thread*4],replayHistogram[thread*4+1],replayHistogram[thread*4+2],replayHistogram[thread*4+3]);
}
