#ifndef GPUPARTICLES_MESH_NATIVE_RECEIVER_INCLUDED
#define GPUPARTICLES_MESH_NATIVE_RECEIVER_INCLUDED
#include "Common/LocalLightReceiver.hlsli"
#include "GPUParticles/ParticleSceneLightContract.hlsli"

// Exact ParticlePointDetail::Parameters, 208B; same frozen table/list/grid,
// camera and raw CS frame as UpdatePointLighting. No new producer or clock.
cbuffer MeshNativePointInputs : register(b10)
{
    row_major float4x4 MeshNativePointView;
    row_major float4x4 MeshNativePointProjection;
    float4 MeshNativePointCamera;
    float4 MeshNativePointDepth;
    uint4 MeshNativePointCluster;
    uint4 MeshNativePointCounts;
    uint4 MeshNativePointParticleLights; // x: maxGpuClustered, y: ownerCapacity, z: defaultPolicy, w: extraCount
};
StructuredBuffer<ParticlePointShadow> MeshNativePointShadows : register(t118);
StructuredBuffer<ParticlePointRoom> MeshNativePointRooms : register(t119);
Texture2DArray<float> MeshNativePointShadowMap : register(t120);
StructuredBuffer<LightLimitFix::Light> MeshNativeExtraLights : register(t121);
StructuredBuffer<uint> MeshNativeLightTotalCount : register(t122);
StructuredBuffer<GPUParticles_SceneLightOwner> MeshNativeLightOwners : register(t123);
SamplerState MeshNativePointSampler : register(s3);

namespace MeshNativeReceiver
{
struct State
{
    uint count;
    uint primaryCount;
    uint gridCount;
    uint offset;
    uint gpuTotal;
    uint extraCount;
    bool clustered;
    uint4 rooms;
    GPUParticles_LightReceiverIdentity receiver;
};
// Adapt the frozen camera into the existing native cluster-index contract.
// If its grid constants do not match the current native mapping, traverse the
// full admitted table rather than guessing a different logarithmic partition.
bool Cluster(float3 absolute, uint gridCapacity, out uint index)
{
    index=0;
    if (any(MeshNativePointCluster.xyz==0)) return false;
    if (MeshNativePointCluster.x>gridCapacity || MeshNativePointCluster.y>gridCapacity/MeshNativePointCluster.x) return false;
    uint plane=MeshNativePointCluster.x*MeshNativePointCluster.y;
    if (MeshNativePointCluster.z>gridCapacity/plane) return false;
    if (!all(MeshNativePointCluster.xyz==SharedData::lightLimitFixSettings.ClusterSize.xyz) ||
        !all(isfinite(MeshNativePointDepth)) || MeshNativePointDepth.x<=0 || MeshNativePointDepth.y<=MeshNativePointDepth.x ||
        MeshNativePointDepth.x!=SharedData::CameraData.y || MeshNativePointDepth.y!=SharedData::CameraData.x ||
        MeshNativePointDepth.z!=(FrameBuffer::FrameParams.y!=0 ? 1.0 : 0.0)) return false;
    float3 view=mul(MeshNativePointView,float4(absolute-MeshNativePointCamera.xyz,1)).xyz;
    float4 clip=mul(MeshNativePointProjection,float4(view,1));
    if (!all(isfinite(view)) || !all(isfinite(clip)) || clip.w<=1e-6 ||
        view.z<=MeshNativePointDepth.x || view.z>=MeshNativePointDepth.y) return false;
    float2 uv=clip.xy/clip.w*float2(.5,-.5)+.5;
    if (any(uv<=0) || any(uv>=1)) return false;
    return LightLimitFix::GetClusterIndex(uv,view.z,index) && index<gridCapacity;
}
State Prepare(float3 absolute, uint3 receiverIdentity, bool authorized)
{
    State state=(State)0;
    state.receiver.particleSlot=receiverIdentity.x;
    state.receiver.emitterIndex=receiverIdentity.y;
    GPUParticles_DecodeReceiverWord(receiverIdentity.z, state.receiver.policy, state.receiver.receiveChannelMask);
    state.receiver.flags=3u | 4u;
    if (!authorized || MeshNativePointCounts.w!=SharedData::FrameCountAlwaysActive ||
        MeshNativePointCounts.w!=MeshSurfaceSourcePublication.y || MeshNativePointCluster.w>1024u ||
        !all(isfinite(absolute)) || !all(isfinite(MeshNativePointCamera))) return state;
    uint lightCount,lightStride; LightLimitFix::lights.GetDimensions(lightCount,lightStride);
    uint extraLightCount,extraLightStride; MeshNativeExtraLights.GetDimensions(extraLightCount,extraLightStride);
    uint roomCount,roomStride; MeshNativePointRooms.GetDimensions(roomCount,roomStride);
    uint gpuTotal=GPUParticles_EffectiveClusteredLights(MeshNativePointCluster.w,MeshNativePointParticleLights.x,MeshNativeLightTotalCount);
    uint extraCount=MeshNativePointParticleLights.w;
    if (lightStride!=80 || gpuTotal>lightCount ||
        (extraCount!=0 && (extraLightStride!=80 || extraCount>extraLightCount)) ||
        (MeshNativePointCounts.y!=0 && (roomStride!=96 || MeshNativePointCounts.y>roomCount))) return state;
    // Spatial receiver union, including every overlapping box. Unknown/no box
    // retains the existing provisional no-extra-rejection policy, not all bits.
    // This is NOT native per-object parent-chain RoomIndex equivalence.
    state.rooms=LocalLightReceiver::Rooms(absolute,MeshNativePointRooms,MeshNativePointCounts.y);
    uint gridCapacity,gridStride,listCapacity,listStride,cluster;
    LightLimitFix::lightGrid.GetDimensions(gridCapacity,gridStride);
    LightLimitFix::lightList.GetDimensions(listCapacity,listStride);
    bool clustered=gridStride==16 && listStride==4 && Cluster(absolute,gridCapacity,cluster);
    LightLimitFix::LightGrid grid=(LightLimitFix::LightGrid)0;
    if (clustered) {
        grid=LightLimitFix::lightGrid[cluster];
        clustered=grid.lightCount<MAX_CLUSTER_LIGHTS &&
            grid.offset<=listCapacity && grid.lightCount<=listCapacity-grid.offset;
    }
    if (clustered) {
        // Index validation only, not a second light/BRDF loop. Decide fallback
        // before accumulating any contribution, so a bad list cannot lose lamps.
        [loop] for (uint i=0;i<grid.lightCount;++i) {
            uint tableIndex=LightLimitFix::lightList[grid.offset+i];
            if (tableIndex>=1024u) { clustered=false; break; }
        }
    }
    state.clustered=clustered;
    state.gridCount=clustered ? grid.lightCount : 0;
    state.offset=clustered ? grid.offset : 0;
    state.gpuTotal=gpuTotal;
    state.extraCount=extraCount;
    state.primaryCount=clustered ? grid.lightCount : gpuTotal;
    state.count=state.primaryCount+extraCount;
    return state;
}
bool Load(State state, uint iteration, out uint tableIndex, out LightLimitFix::Light light, out uint shadowIndex)
{
    tableIndex=0; light=(LightLimitFix::Light)0; shadowIndex=0xFFFFFFFFu;
    if (iteration>=state.count) return false;
    bool isParticleLight=false;
    if (iteration<state.primaryCount) {
        tableIndex=state.clustered ? LightLimitFix::lightList[state.offset+iteration] : iteration;
        if (tableIndex>=state.gpuTotal || tableIndex>=1024u) return false;
        if (tableIndex>=MeshNativePointCluster.w) {
            if (!GPUParticles_AcceptSceneLight(tableIndex,state.receiver,MeshNativePointParticleLights.y,MeshNativeLightOwners)) return false;
            isParticleLight=true;
            shadowIndex=0xFFFFFFFFu;
        } else {
            if (!GPUParticles_AcceptEngineLight(state.receiver)) return false;
            shadowIndex=tableIndex;
        }
        light=LightLimitFix::lights[tableIndex];
    } else {
        if (!GPUParticles_AcceptEngineLight(state.receiver)) return false;
        uint extraIdx=iteration-state.primaryCount;
        if (extraIdx>=state.extraCount) return false;
        light=MeshNativeExtraLights[extraIdx];
        shadowIndex=MeshNativePointCluster.w+extraIdx;
        tableIndex=shadowIndex;
    }
    if ((light.lightFlags&LightLimitFix::LightFlags::Disabled)!=0 || !all(isfinite(light.color)) ||
        !all(isfinite(light.positionWS)) || !isfinite(light.radius) || light.radius<=0 ||
        !isfinite(light.fade) || light.fade<=0 || !isfinite(light.invRadius) || light.invRadius<0 ||
        !isfinite(light.sizeBias) || light.sizeBias<0 || !isfinite(light.fadeZone) || light.fadeZone<0) return false;
    if (!isParticleLight && (light.lightFlags&LightLimitFix::LightFlags::PortalStrict)!=0 && any(state.rooms!=0) && !any((state.rooms&light.roomFlags)!=0)) return false;
    // Frozen light positions are relative to PointCamera, not this draw's eye.
    light.positionWS.xyz+=MeshNativePointCamera.xyz-FrameBuffer::CameraPosAdjust.xyz;
    return all(isfinite(light.positionWS));
}
float Shadow(uint shadowIndex, float3 absolute)
{
    if (shadowIndex==0xFFFFFFFFu) return 1;
    uint count,stride; MeshNativePointShadows.GetDimensions(count,stride);
    if (stride!=96 || shadowIndex>=count) return 1;
    ParticlePointShadow shadow=MeshNativePointShadows[shadowIndex];
    if (!all(isfinite(shadow.parameters))) return 1;
    return LocalLightReceiver::Shadow(shadowIndex,absolute,MeshNativePointShadows,MeshNativePointShadowMap,
        MeshNativePointSampler,MeshNativePointCounts.w);
}
}
#endif
