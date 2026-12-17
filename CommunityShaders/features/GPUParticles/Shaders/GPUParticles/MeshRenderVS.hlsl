// Compile the same Cross/Ribbon defines as the legacy group, never force them on.
#define main LegacyVertexMain
#include "GPUParticles/RenderVS.hlsl"
#undef main
#include "GPUParticles/MeshState.hlsli"
#include "GPUParticles/MeshRender.hlsli"
StructuredBuffer<uint2> MeshTriangleReferences : register(t10);
StructuredBuffer<MeshVertex> MeshVertices : register(t11);
StructuredBuffer<uint4> MeshTriangles : register(t12);
StructuredBuffer<MeshEmitterGpu> MeshEmitters : register(t13);
StructuredBuffer<MeshState> MeshStates : register(t14);
// first global meshFace, meshFace count, global material base, Mesh marker (1).
// Non-Mesh emitters have all zero. Invalid Mesh emitters MUST NOT enter the bridge.
StructuredBuffer<uint4> MeshDrawEmitters : register(t15);

MeshRenderOutput MeshCopyLegacy(VSOutput value)
{
    MeshRenderOutput result = (MeshRenderOutput)0;
    result.positionCS=value.positionCS; result.uv=value.uv; result.color=value.color;
    result.screenUV=value.screenUV; result.positionWS=value.positionWS; result.cameraWS=value.cameraWS;
    result.viewPos=value.viewPos; result.emitterIndex=value.emitterIndex; result.particleCenterWS=value.particleCenterWS;
    result.pointLighting=value.pointLighting; result.motionVelocityWS=value.motionVelocityWS;
    result.surfaceNormalWS=value.surfaceNormalWS;
#ifdef GPUPARTICLES_RIBBON_RENDER
    result.ribbonTile=value.ribbonTile;
#endif
    return result;
}
MeshRenderOutput main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
    MeshRenderOutput empty=(MeshRenderOutput)0; empty.positionCS=float4(0,0,0,1);
    uint count,stride;
    MeshTriangleReferences.GetDimensions(count,stride);
    if (!MeshDrawCurrent(GPUParticles_FrameIndex) || vertexID>=3 || instanceID>=min(count,MeshDrawControl.z)) return empty;
    uint2 reference=MeshTriangleReferences[instanceID];
    static const uint corners[6]={0,1,2,2,1,3};
    uint plane=reference.y/2, corner=corners[(reference.y%2)*3+vertexID];
#if defined(GPUPARTICLES_RIBBON_RENDER) && !defined(GPUPARTICLES_SORTED_LIST)
    // Legacy per-emitter Ribbon does not own a main-pool particle slot.
    MeshDrawEmitters.GetDimensions(count,stride);
    if (emitter.emitterIndex>=count) return empty;
    if (MeshDrawEmitters[emitter.emitterIndex].w==0) {
        if (reference.y>=2 || RibbonDraw.y==0 || reference.x>0xFFFFFFFFu/RibbonDraw.y) return empty;
        return MeshCopyLegacy(LegacyVertexMain(corner,reference.x*RibbonDraw.y));
    }
#endif
    uint slot=0;
#ifdef GPUPARTICLES_SORTED_LIST
    GPUParticles_ParticleList.GetDimensions(count,stride);
    if (reference.x>=count) return empty;
    slot=GPUParticles_ParticleList[reference.x];
#else
    if (reference.x>0xFFFFFFFFu-emitter.slotBase) return empty;
    slot=emitter.slotBase+reference.x;
#endif
    if (slot==0xFFFFFFFFu) return empty;
#ifdef GPUPARTICLES_RIBBON_RENDER
    if ((slot&0x80000000u)!=0) {
        if (reference.y>=2) return empty;
        return MeshCopyLegacy(LegacyVertexMain(corner,reference.x*RibbonDraw.y));
    }
#endif
    bool isCrossPrimitive = GPUParticles_IsCrossPrimitive(slot);
    if (isCrossPrimitive) slot = GPUParticles_UnpackCrossSlot(slot);
    particles.GetDimensions(count,stride);
    if (slot>=count) return empty;
    ParticleData particle=particles[slot];
    MeshDrawEmitters.GetDimensions(count,stride);
    if (particle.emitterIndex>=count) return empty;
    uint4 draw=MeshDrawEmitters[particle.emitterIndex];
    if (draw.w==0) {
        uint legacyInstance=reference.x;
#ifdef GPUPARTICLES_CROSS_BILLBOARD
        if (isCrossPrimitive) {
            if (plane!=0) return empty;
        } else {
            if (GPUParticles_DrawGeometry.x==0 || reference.x>0xFFFFFFFFu/GPUParticles_DrawGeometry.x) return empty;
            legacyInstance=reference.x*GPUParticles_DrawGeometry.x+plane;
        }
#elif defined(GPUPARTICLES_RIBBON_RENDER)
        if (RibbonDraw.y==0 || reference.x>0xFFFFFFFFu/RibbonDraw.y) return empty;
        legacyInstance=reference.x*RibbonDraw.y+plane;
#else
        if (plane!=0) return empty;
#endif
        return MeshCopyLegacy(LegacyVertexMain(corner,legacyInstance));
    }
    if (draw.w!=1 || reference.y>=draw.y || draw.x>0xFFFFFFFFu-reference.y || particle.maxLife<=0 || particle.life>=particle.maxLife) return empty;
    MeshEmitters.GetDimensions(count,stride);
    if (particle.emitterIndex>=count) return empty;
    MeshEmitterGpu config=MeshEmitters[particle.emitterIndex];
    if (config.states.w!=particle.emitterIndex || !MeshPublicationValid(config,MeshDrawPublication)) return empty;
    MeshStates.GetDimensions(count,stride); uint stateIndex;
    if (!MeshStateIndex(slot,count,config,stateIndex)) return empty;
    MeshState state=MeshStates[stateIndex]; float4 orientation;
    if ((state.valid&1u)==0u || !MeshUnitQuaternion(MeshFinalOrientation(state,config),orientation)) return empty;
    float3 particleCenterWS = particle.position;
    float3 motionVelocityWS = particle.velocity;
    GPUParticles_InstancePose meshPose;
    if (GPUParticles_LoadLocalPose(particle.emitterIndex, GPUParticles_InstancePoses, meshPose)) {
        particleCenterWS = GPUParticles_TransformPointToWorld(particle.position, meshPose);
        orientation = normalize(GPUParticles_PoseQuatMul(meshPose.curRot, orientation));
        motionVelocityWS = GPUParticles_LocalMotionVelocityWS(particle.position, particle.velocity, meshPose, GPUParticles_DeltaTimeAndTime.x);
    } else {
        motionVelocityWS += GPUParticles_WorldFollowMotionVelocityWS(particle.life, particle.maxLife, particle.emitterIndex, GPUParticles_InstancePoses);
    }
    MeshTriangles.GetDimensions(count,stride);
    uint meshFaceIndex=draw.x+reference.y;
    if (meshFaceIndex>=count) return empty;
    uint4 meshFace=MeshTriangles[meshFaceIndex];
    MeshVertices.GetDimensions(count,stride);
    if (any(meshFace.xyz>=count) || meshFace.w>0xFFFFFFFFu-draw.z) return empty;
    MeshVertex vertex=MeshVertices[meshFace[vertexID]];
    emitterRenderData.GetDimensions(count,stride);
    if (particle.emitterIndex>=count) return empty;
    EmitterRenderData render=emitterRenderData[particle.emitterIndex];
    float t=saturate(particle.life/max(particle.maxLife,1e-5));
    float size=GPUParticles_SampleCurve4(render.sizeKeys,t).x*particle.size;
    float3 scale=config.axisScale.xyz*size;
    if (!all(isfinite(scale)) || any(abs(scale)<1e-10) || !all(isfinite(vertex.position)) || !all(isfinite(vertex.normal)) || !all(isfinite(vertex.tangent))) return empty;
    float3 normal=GPUParticles_CrossRotate(orientation,vertex.normal/scale);
    float3 tangent=GPUParticles_CrossRotate(orientation,vertex.tangent.xyz*scale);
    if (dot(normal,normal)<1e-12) return empty;
    normal=normalize(normal); tangent-=normal*dot(normal,tangent);
    if (dot(tangent,tangent)<1e-12) return empty;
    tangent=normalize(tangent);
    float determinant=sign(scale.x)*sign(scale.y)*sign(scale.z);
    MeshRenderOutput result=(MeshRenderOutput)0;
    result.positionWS=particleCenterWS+MeshRenderVertexExtent(vertex,scale,orientation);
    result.cameraWS=GPUParticles_CameraPosAdjust.xyz;
    result.viewPos=mul(GPUParticles_CameraView,float4(result.positionWS-result.cameraWS,1)).xyz;
    result.positionCS=mul(GPUParticles_CameraProj,float4(result.viewPos,1));
    if (!all(isfinite(result.positionCS)) || !all(isfinite(result.positionWS))) return empty;
    result.screenUV=result.positionCS.w!=0 ? result.positionCS.xy/result.positionCS.w*float2(.5,-.5)+.5 : 0;
    result.uv=MeshRenderVertexUV(vertex,config.axisScale.w);
    result.color=GPUParticles_SampleCurve4(render.colorKeys,t); result.color.rgb*=particle.color;
    result.vertexColor=vertex.color; result.normalWS=normal;
    // V flipping reverses the tangent-space bitangent, as does mirrored geometry.
    result.tangentWS=float4(tangent,vertex.tangent.w*determinant*(config.axisScale.w!=0 ? -1 : 1));
    result.materialIndex=draw.z+meshFace.w; result.emitterIndex=particle.emitterIndex;
    result.particleCenterWS=particleCenterWS; result.meshFlags=uint3(1,determinant<0 ? 1 : 0,slot);
    result.motionVelocityWS=motionVelocityWS;
#ifndef GPUPARTICLES_MESH_OPAQUE
    uint pointCount, pointStride;
    GPUParticles_PointResults.GetDimensions(pointCount, pointStride);
    result.pointLighting = slot < pointCount ? GPUParticles_PointResults[slot].rgb : 0;
#endif
    return result;
}
