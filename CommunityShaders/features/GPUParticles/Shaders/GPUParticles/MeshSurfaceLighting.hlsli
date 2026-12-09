#ifndef GPUPARTICLES_MESH_SURFACE_LIGHTING
#define GPUPARTICLES_MESH_SURFACE_LIGHTING
#include "Common/SurfaceMetallicRoughness.hlsli"
#define GPUPARTICLES_POINT_SURFACE
#define GPUPARTICLES_POINT_CONTEXT , SurfaceMetallicRoughness::Material material, float3 normalWS, float3 viewWS
#define GPUPARTICLES_POINT_ARGUMENTS , material, normalWS, viewWS
#include "GPUParticles/PointLighting.hlsli"
#undef GPUPARTICLES_POINT_CONTEXT
#undef GPUPARTICLES_POINT_ARGUMENTS
#include "DynamicCubemaps/DynamicCubemaps.hlsli"

// b8 is Mesh-owned only: no LIGHTING/TRUE_PBR engine material permutation.
// x bits: shared data valid=1, diffuse IBL=2, probe=4, specular=8, point=16.
// y: always-active CS render frame (not a simulation tick or temporal-gated frame).
// z/w: DynamicCubemaps source generation / reserved.
cbuffer MeshLightingPublicationCB : register(b8) { uint4 MeshLightingPublication; };

float3 MeshEvaluateSurface(SurfaceMetallicRoughness::Material material, float3 N, float3 V,
    float3 absolute, float3 camera, float shadowStrength, uint renderFrame, uint3 receiverIdentity, float3 extraBounce = 0)
{
    if (MeshLightingPublication.y!=renderFrame || (MeshLightingPublication.x&1)==0) return 0;
    float3 diffuseAmbient=Color::Ambient(max(0,SharedData::GetAmbient(N)));
    float visibility=1;
#if defined(SKYLIGHTING)
    sh2 probe=Skylighting::UNIT_SH;
    if ((MeshLightingPublication.x&4)!=0) {
        probe=Skylighting::Sample(absolute-camera,N);
        visibility=Skylighting::EvaluateDiffuse(probe,N);
    }
#endif
#if defined(IBL)
    if ((MeshLightingPublication.x&2)!=0 && SharedData::iblSettings.EnableIBL) {
        diffuseAmbient=ImageBasedLighting::GetDiffuseIBLOccluded(diffuseAmbient,-N,visibility);
        visibility=1;
    }
#endif
    SurfaceMetallicRoughness::Lobes weights=SurfaceMetallicRoughness::GetIndirectLobeWeights(material,N,V);
    float3 specularAmbient=0;
    if ((MeshLightingPublication.x&8)!=0) {
#if defined(SKYLIGHTING)
        // With no probe, use the public no-probe contract's unobscured SH rather
        // than treating an absent texture's zero coefficients as complete occlusion.
        specularAmbient=DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(N,V,material.roughness,probe);
#else
        specularAmbient=DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(N,V,material.roughness);
#endif
    }
    SurfaceMetallicRoughness::Lobes indirect=SurfaceMetallicRoughness::EvaluateIndirect(weights,diffuseAmbient*visibility+extraBounce,specularAmbient);
    float3 direction=SharedData::DirLightDirection.xyz;
    SurfaceMetallicRoughness::Lobes sun=(SurfaceMetallicRoughness::Lobes)0;
    float volumeTransmittance=1;
    if (dot(direction,direction)>1e-12) {
        float nativeShadow=1;
        if (shadowStrength>0) {
            float detailedShadow=1;
            nativeShadow=ShadowSampling::GetLightingShadow(absolute-FrameBuffer::CameraPosAdjust.xyz,detailedShadow);
            volumeTransmittance=ShadowSampling::GetVolumeTransmittance(absolute);
        }
        sun=SurfaceMetallicRoughness::EvaluateDirect(material,N,V,normalize(direction),
            SurfaceMetallicRoughness::FromTraditionalLight(ShadowSampling::GetDirectionalLighting()),nativeShadow);
    }
    SurfaceMetallicRoughness::Lobes pointResult=(SurfaceMetallicRoughness::Lobes)0;
    if ((MeshLightingPublication.x&16)!=0) {
        GPUParticles_LightReceiverIdentity receiver = (GPUParticles_LightReceiverIdentity)0;
        receiver.emitterIndex = receiverIdentity.x;
        receiver.particleSlot = receiverIdentity.y;
        GPUParticles_DecodeReceiverWord(receiverIdentity.z, receiver.policy, receiver.receiveChannelMask);
        receiver.flags = 3u | 4u;
        pointResult = GPUParticles_GatherPointLighting(absolute, receiver, material, N, V);
    }
    // Preserve CS's native accumulated-diffuse conversion at T=1. With LL off
    // this conversion is nonlinear, so applying T before it would turn T=.5
    // into .5^1.6 and alter the apparent non-solar contribution. Attribute only
    // the converted solar increment to the medium; T=0 retains the exact
    // point/environment baseline, while T=1 retains the native combined result.
    float3 nativeDiffuse=Color::IrradianceToLinear(sun.diffuse+indirect.diffuse+pointResult.diffuse);
    float3 nonSolarDiffuse=Color::IrradianceToLinear(indirect.diffuse+pointResult.diffuse);
    float3 diffuse=lerp(nonSolarDiffuse,nativeDiffuse,volumeTransmittance);
    return (diffuse+sun.specular*volumeTransmittance+indirect.specular+pointResult.specular)*Color::PBRLightingScale;
}
#endif
