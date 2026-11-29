#ifndef GPUPARTICLES_RIBBON
#define GPUPARTICLES_RIBBON
static const uint R_INVALID=0xFFFFFFFFu;
struct RibbonHistoryPoint {float3 position;float age;uint2 generation;uint2 sequence;float2 arc;float normalizedLength;float twist;uint previous;uint next;uint flags;uint emitterDense;};
struct RibbonChainSlot {uint2 generation;uint2 sequence;uint previous;uint next;uint connected;uint valid;float2 arc;uint componentStart;uint componentEnd;};
struct RibbonBirthReceipt {uint slot;uint valid;uint2 sequence;};
struct RibbonChainStream {uint head;uint tail;uint count;uint valid;uint2 generation;uint2 lastSequence;};
struct RibbonEndpoint {float3 position;float age;float3 tangent;float normalizedLength;float2 arc;float twist;uint valid;uint emitterDense;uint previous;uint next;uint connected;};
struct RibbonSegment {uint endpointA;uint endpointB;uint subdivisionIndex;uint subdivisionCount;};
struct RibbonEmitterData {
 uint4 mode;uint4 ranges;uint4 render;uint4 generation;
 float4 sampling;float4 geometry;float3 reference;uint uvMode;float4 orientation;
 float3 previousSource;uint sourceValid;float3 currentSource;float deltaTime;
 uint4 birth;uint4 publication;
};
#ifndef GPUPARTICLES_RIBBON_RENDER
cbuffer RibbonEmitterCB : register(b3) {RibbonEmitterData RibbonEmitter;};
#endif
uint2 RibbonAdd(uint2 a,uint b) {uint low=a.x+b;return uint2(low,a.y+(low<a.x?1u:0u));}
bool RibbonEqual(uint2 a,uint2 b) {return all(a==b);}
#ifndef GPUPARTICLES_RIBBON_RENDER
uint RibbonDense() {return (RibbonEmitter.publication.w>>2)&0x3FFFFu;}
bool RibbonConfigurationValid() {return (RibbonEmitter.publication.w&1u)!=0u&&(RibbonEmitter.publication.w&0xFFF00002u)==0u&&RibbonEmitter.mode.x<=1u;}
#endif
float2 RibbonArcAdd(float2 a,float b) {precise float sum=a.x+b;precise float virtualB=sum-a.x;precise float error=(a.x-(sum-virtualB))+(b-virtualB)+a.y;precise float high=sum+error;precise float low=error-(high-sum);return float2(high,low);}
float RibbonArcDifference(float2 a,float2 b) {return (a.x-b.x)+(a.y-b.y);}
float3 RibbonTangent(float3 before,float3 here,float3 after,bool hasBefore,bool hasAfter) {
 float3 a=here-before,b=after-here;
 float la=length(a),lb=length(b);
 float3 direction=hasBefore&&la>1e-6?a/la:0;
 if(hasAfter&&lb>1e-6)direction+=b/lb;
 float l=length(direction);return l>1e-6&&all(isfinite(direction))?direction/l:float3(0,0,1);
}
#endif
