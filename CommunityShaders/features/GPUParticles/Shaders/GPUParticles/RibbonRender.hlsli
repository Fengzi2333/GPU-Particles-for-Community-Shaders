#ifndef GPUPARTICLES_RIBBON_RENDER_INCLUDE
#define GPUPARTICLES_RIBBON_RENDER_INCLUDE
#include "GPUParticles/Ribbon.hlsli"
StructuredBuffer<RibbonEndpoint> RibbonEndpoints : register(t6);
StructuredBuffer<RibbonSegment> RibbonSegments : register(t7);
StructuredBuffer<RibbonEmitterData> RibbonEmitters : register(t8);
#ifndef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
struct RibbonPointResult { float3 irradiance; uint validEpoch; };
StructuredBuffer<RibbonPointResult> RibbonPointResults : register(t9);
#endif
cbuffer RibbonDrawCB : register(b3) { uint4 RibbonDraw; uint4 RibbonPublication; };
float3 RibbonRotate(float4 q, float3 v) { return v + 2 * cross(q.xyz, cross(q.xyz,v) + q.w*v); }
float3 RibbonUnit(float3 v, float3 fallback) { float l=length(v); return l>1e-6 && all(isfinite(v)) ? v/l : fallback; }
// GPU fmod(high, period) loses the remainder when high/period exceeds float mantissa precision.
// Reduce the exact float significand with uint arithmetic instead; period is a validated normal
// float in [0.001, 1000000]. The loop is bounded by the finite float exponent range (at most 137).
float RibbonArcModulo(float value,float period)
{
 float magnitude=abs(value);
 if(magnitude<period)return value;
 uint valueBits=asuint(magnitude),periodBits=asuint(period);
 uint shift=(valueBits>>23u)-(periodBits>>23u);
 uint significand=(valueBits&0x7FFFFFu)|0x800000u;
 uint divisor=(periodBits&0x7FFFFFu)|0x800000u;
 uint remainder;
 if(divisor==0x800000u){
  remainder=significand&0x7FFFFFu;
  if(shift>=23u)remainder=0u;else remainder=(remainder<<shift)&0x7FFFFFu;
 }else{
  remainder=significand%divisor;
  [loop] for(uint bit=0u;bit<shift;++bit){remainder<<=1u;if(remainder>=divisor)remainder-=divisor;}
 }
 float scale=asfloat(((periodBits>>23u)-23u)<<23u);
 float result=float(remainder)*scale;
 return value<0?-result:result;
}
float3 RibbonSide(RibbonEndpoint endpoint, RibbonEmitterData config, float3 tangent)
{
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
 // Only View facing changes its reference; World and Emitter retain their axes.
 float3 reference=config.mode.y==0 ? -surfaceLightTravel.xyz : config.reference;
#else
 float3 reference=config.mode.y==0 ? GPUParticles_CameraPosAdjust.xyz-endpoint.position : config.reference;
#endif
 if(config.mode.y==2) reference=RibbonRotate(config.orientation,reference);
 float3 side=config.mode.y==0 ? cross(tangent,reference) : reference-tangent*dot(reference,tangent);
 if(length(side)<1e-6 || !all(isfinite(side))) {
  float3 axis=abs(tangent.x)<=abs(tangent.y)&&abs(tangent.x)<=abs(tangent.z)?float3(1,0,0):(abs(tangent.y)<=abs(tangent.z)?float3(0,1,0):float3(0,0,1));
  side=axis-tangent*dot(axis,tangent);
 }
 side=RibbonUnit(side,float3(1,0,0));
 return side*cos(endpoint.twist)+cross(tangent,side)*sin(endpoint.twist);
}
bool RibbonEndpointValid(RibbonEndpoint endpoint, uint dense)
{
 return endpoint.valid==1 && endpoint.emitterDense==dense && all(isfinite(endpoint.position)) && all(isfinite(endpoint.tangent)) && isfinite(endpoint.age) && isfinite(endpoint.normalizedLength) && all(isfinite(endpoint.arc)) && isfinite(endpoint.twist);
}
void RibbonEdge(uint index, RibbonEndpoint endpoint, RibbonEmitterData config, EmitterRenderData material, out float3 offset, out float4 color
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
, out bool valid
#else
, out float3 outTangent, out float3 outSide
#endif
)
{
 float width=GPUParticles_SampleCurve4(material.sizeKeys,config.mode.z==0?endpoint.age:endpoint.normalizedLength).x;
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
 // Extinction uses each endpoint's lifecycle alpha, not the display ColorDriver.
 color=GPUParticles_SampleCurve4(material.colorKeys,endpoint.age);
 valid=true;
 // SourceHistory consumes no main-pool resource, even to compute joint width.
 [branch] if(config.mode.x==1) {
  ParticleData particle;
  valid=GPUParticles_SurfaceLoadParticle(config.ranges.z,config.ranges.y,index-config.render.x,particle);
  width*=valid?particle.size:0;
 }
#else
 color=GPUParticles_SampleCurve4(material.colorKeys,config.mode.w==0?endpoint.age:endpoint.normalizedLength);
 if(config.mode.x==1) {
  uint count,stride; particles.GetDimensions(count,stride);
  uint local=index-config.render.x;
  uint slot=config.ranges.z+local;
  if(local>=config.ranges.y || slot<config.ranges.z || slot>=count) { width=0; color=0; }
  else { ParticleData particle=particles[slot]; width*=particle.size; color.rgb*=particle.color; }
 }
#endif
 float3 tangent=RibbonUnit(endpoint.tangent,float3(0,0,1));
 float3 side=RibbonSide(endpoint,config,tangent);
 float multiplier=1;
 uint pointCount,stride; RibbonEndpoints.GetDimensions(pointCount,stride);
 if(endpoint.previous<pointCount && endpoint.connected==1) {
  RibbonEndpoint previous=RibbonEndpoints[endpoint.previous];
  if(RibbonEndpointValid(previous,endpoint.emitterDense) && previous.next==index) {
   float3 incoming=RibbonUnit(endpoint.position-previous.position,tangent);
   multiplier=min(1/max(abs(dot(side,RibbonSide(endpoint,config,incoming))),1e-4),config.geometry.y);
  }
 } else if(endpoint.next<pointCount) {
  RibbonEndpoint following=RibbonEndpoints[endpoint.next];
  if(RibbonEndpointValid(following,endpoint.emitterDense) && following.previous==index && following.connected==1) {
   float3 outgoing=RibbonUnit(following.position-endpoint.position,tangent);
   multiplier=min(1/max(abs(dot(side,RibbonSide(endpoint,config,outgoing))),1e-4),config.geometry.y);
  }
 }
 offset=side*(.5*width*multiplier);
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
 valid=valid && all(isfinite(offset)) && isfinite(color.a);
#else
 outTangent=tangent;
 outSide=side;
#endif
}
// An explicitly initialized out result avoids FXC's multi-return struct phi/undef diagnostic.
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
void RibbonRenderPrepared(uint vertexID,uint segmentIndex,uint plane,out GPUParticles_SurfaceVertex output)
{
 output=(GPUParticles_SurfaceVertex)0;
#else
void RibbonRenderPrepared(uint vertexID,uint segmentIndex,uint plane,out VSOutput output)
{
 output=(VSOutput)0; output.positionCS=float4(0,0,0,1);
#endif
 if(plane!=0 || (RibbonPublication.w&1u)==0) return;
 uint count,stride; RibbonSegments.GetDimensions(count,stride);
 if(segmentIndex>=count) return;
 RibbonSegment segment=RibbonSegments[segmentIndex];
 if(segment.subdivisionCount==0 || segment.subdivisionIndex>=segment.subdivisionCount) return;
 RibbonEndpoints.GetDimensions(count,stride);
 if(segment.endpointA>=count || segment.endpointB>=count) return;
 RibbonEndpoint a=RibbonEndpoints[segment.endpointA], b=RibbonEndpoints[segment.endpointB];
 RibbonEmitters.GetDimensions(count,stride);
 if(a.emitterDense>=count || !RibbonEndpointValid(a,a.emitterDense) || !RibbonEndpointValid(b,a.emitterDense) || a.next!=segment.endpointB || b.previous!=segment.endpointA || b.connected!=1) return;
 RibbonEmitterData config=RibbonEmitters[a.emitterDense];
 if((config.publication.w&1u)==0 || (config.publication.w&0xFFF00002u)!=0 || ((config.publication.w>>2)&0x3FFFFu)!=a.emitterDense || config.mode.x>1 || config.mode.y>2 || config.mode.z>1 || config.mode.w>1 || config.uvMode>1 || !all(config.generation.zw==RibbonDraw.zw) || !all(config.publication.xyz==RibbonPublication.xyz)) return;
 if(config.ranges.y==0 || config.ranges.y>65536u || config.render.z==0 || config.render.z>64u || !all(isfinite(config.geometry)) || config.geometry.y<1 || config.geometry.y>8 || config.geometry.z<0.001 || config.geometry.z>1000000 || !all(isfinite(config.reference)) || !all(isfinite(config.orientation)))return;
 uint capacity=config.ranges.y+(config.mode.x==0?1u:0u);
 if(segment.endpointA<config.render.x || segment.endpointB<config.render.x || segment.endpointA-config.render.x>=capacity || segment.endpointB-config.render.x>=capacity || segmentIndex<config.render.y || segmentIndex-config.render.y>=config.ranges.y*config.render.z || segment.subdivisionCount>config.render.z) return;
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
 if(a.emitterDense!=(RibbonPublication.w>>2) || config.render.w!=surfaceDraw.x || RibbonDraw.x!=config.ranges.y*config.render.z ||
    config.uvMode!=((surfaceDraw.y&GPUParticles_SurfaceWrapU)!=0 ? 1u : 0u)) return;
 if(config.mode.x==1 && (config.ranges.z!=emitter.slotBase || config.ranges.y!=config.ranges.w)) return;
#endif
#ifdef GPUPARTICLES_SORTED_LIST
 emitterRenderData.GetDimensions(count,stride);
 if(config.render.w>=count) return;
 EmitterRenderData material=emitterRenderData[config.render.w];
 if(material.slotParams.y!=config.render.w)return;
#else
 EmitterRenderData material=(EmitterRenderData)0;
 [unroll] for(uint key=0;key<4;++key) {material.sizeKeys[key]=emitter.sizeKeys[key];material.colorKeys[key]=emitter.colorKeys[key];}
#endif
 float3 offsetA,offsetB; float4 colorA,colorB;
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
 bool validA,validB;
 RibbonEdge(segment.endpointA,a,config,material,offsetA,colorA,validA);
 RibbonEdge(segment.endpointB,b,config,material,offsetB,colorB,validB);
 if(!validA || !validB) return;
#else
 float3 tangentA,tangentB,sideA,sideB;
 RibbonEdge(segment.endpointA,a,config,material,offsetA,colorA,tangentA,sideA);
 RibbonEdge(segment.endpointB,b,config,material,offsetB,colorB,tangentB,sideB);
 if(!all(isfinite(colorA)) || !all(isfinite(colorB)))return;
#endif
 float t=(segment.subdivisionIndex+((vertexID&2u)!=0?1.0:0.0))/segment.subdivisionCount;
 float side=(vertexID&1u)!=0?1.0:-1.0;
 float3 absolute=lerp(a.position,b.position,t)+lerp(offsetA,offsetB,t)*side;
#ifndef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
 float3 view=mul(GPUParticles_CameraView,float4(absolute-GPUParticles_CameraPosAdjust.xyz,1)).xyz;
 output.positionCS=mul(GPUParticles_CameraProj,float4(view,1));
 if(!all(isfinite(output.positionCS)) || !all(isfinite(absolute))) { output=(VSOutput)0;output.positionCS=float4(0,0,0,1);return; }
#endif
 float u=lerp(a.normalizedLength,b.normalizedLength,t);
 if(config.uvMode==1) {
  // Mod only the original edge start. Keep delta unwrapped, including across subsegments.
  precise float phaseHigh=RibbonArcModulo(a.arc.x,config.geometry.z);
  precise float phaseLow=RibbonArcModulo(a.arc.y,config.geometry.z);
  precise float phase=phaseHigh+phaseLow;
  if(phase<0)phase+=config.geometry.z;
  if(phase>=config.geometry.z)phase-=config.geometry.z;
  precise float delta=(b.arc.x-a.arc.x)+(b.arc.y-a.arc.y);
  u=(phase+delta*t)/config.geometry.z;
 }
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
 GPUParticles_SetSurfaceVertex(absolute,float2(u,side*.5+.5),lerp(colorA.a,colorB.a,t),output);
#else
 output.uv=float2(u,side*.5+.5);output.color=lerp(colorA,colorB,t);
 output.screenUV=output.positionCS.w!=0?output.positionCS.xy/output.positionCS.w*float2(.5,-.5)+.5:0;
 output.positionWS=absolute;output.cameraWS=GPUParticles_CameraPosAdjust.xyz;output.viewPos=view;
 output.emitterIndex=config.render.w;output.particleCenterWS=absolute;
 RibbonPointResults.GetDimensions(count,stride);
 float3 pointA=0,pointB=0;
 // Draw flag bit1 publishes this frame's endpoint point result epoch; zero is neutral.
 if((RibbonPublication.w&2u)!=0) {
  if(segment.endpointA<count) {RibbonPointResult resultA=RibbonPointResults[segment.endpointA];if(resultA.validEpoch==RibbonPublication.x)pointA=resultA.irradiance;}
  if(segment.endpointB<count) {RibbonPointResult resultB=RibbonPointResults[segment.endpointB];if(resultB.validEpoch==RibbonPublication.x)pointB=resultB.irradiance;}
 }
 float ribbonLit = 0.0f, ribbonLightCtrl = 0.0f;
 GPUParticles_LoadEmitterLightParams(config.render.w, ribbonLit, ribbonLightCtrl);
 uint ribbonEndpoint = ((vertexID & 2u) != 0u) ? segment.endpointB : segment.endpointA;
 uint ribbonSlot = (config.mode.x == 1) ? (config.ranges.z + (ribbonEndpoint - config.render.x)) : 0u;
 uint ribbonFlags = (config.mode.x == 1) ? 3u : 1u;
 const float3 bounceRgb = (((GPUParticles_VsProxyInfo.w >> 8u) & 7u) == 1u) ? 0.0f.xxx : lerp(pointA,pointB,t);
 output.pointLighting=bounceRgb + GPUParticles_EvaluateSegCVs(absolute, config.render.w, ribbonSlot, ribbonFlags, ribbonLightCtrl, ribbonLit);
 // SourceHistory points are fixed world-space history. ParticleChain uses
 // the live positions' source slots, not the sorted segment indices.
 if(config.mode.x==1 && (GPUParticles_Flags & (1u << 28u))!=0) {
  uint slotA=config.ranges.z+(segment.endpointA-config.render.x);
  uint slotB=config.ranges.z+(segment.endpointB-config.render.x);
  particles.GetDimensions(count,stride);
  if(slotA>=config.ranges.z && slotB>=config.ranges.z && slotA<count && slotB<count)
   output.motionVelocityWS=lerp(particles[slotA].velocity,particles[slotB].velocity,t);
 }
 output.ribbonTile=config.uvMode;
 float3 segTangent=RibbonUnit(lerp(tangentA,tangentB,t),float3(0,0,1));
 float3 segSide=RibbonUnit(lerp(sideA,sideB,t),float3(1,0,0));
 float3 planeN=RibbonUnit(cross(segTangent,segSide),float3(0,0,1));
 if(config.mode.y==0u) {
  float3 viewDir=GPUParticles_CameraPosAdjust.xyz-absolute;
  if(dot(planeN,viewDir)<0.0f) planeN=-planeN;
  float3 cylN=RibbonUnit(planeN+segSide*(side*0.7f),planeN);
  output.surfaceNormalWS=float4(cylN,1.0f);
 } else {
  output.surfaceNormalWS=float4(planeN,1.0f);
 }
#endif
}
#ifndef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
VSOutput RibbonRender(uint vertexID,uint segmentIndex,uint plane)
{
 VSOutput result=(VSOutput)0;
 RibbonRenderPrepared(vertexID,segmentIndex,plane,result);
 return result;
}
#endif
#endif
