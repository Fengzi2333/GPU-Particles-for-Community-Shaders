#define GPUPARTICLES_NO_SPRITE_PS_ENTRY
#include "GPUParticles/RenderPS.hlsl"
#undef GPUPARTICLES_NO_SPRITE_PS_ENTRY
#include "GPUParticles/MeshRender.hlsli"
#include "GPUParticles/MeshSurfaceLighting.hlsli"
#ifdef GPUPARTICLES_MESH_OPAQUE
#include "GPUParticles/MeshOpaqueFog.hlsli"
#endif
#include "GPUParticles/MeshSurfaceInputs.hlsli"
PSInput MeshLegacyPixelInput(MeshRenderOutput value)
{
    PSInput result=(PSInput)0;
    result.positionCS=value.positionCS; result.uv=value.uv; result.color=value.color;
    result.screenUV=value.screenUV; result.positionWS=value.positionWS; result.cameraWS=value.cameraWS;
    result.viewPos=value.viewPos; result.emitterIndex=value.emitterIndex; result.particleCenterWS=value.particleCenterWS;
    result.pointLighting=value.pointLighting;
    result.surfaceNormalWS=value.surfaceNormalWS;
#ifdef GPUPARTICLES_RIBBON_RENDER
    result.ribbonTile=value.ribbonTile;
#endif
    return result;
}
float4 GPUParticles_ShadeMesh(MeshRenderOutput input, bool rasterFront)
{
    // Derivatives precede the mixed-geometry branch, preserving material LOD.
    float2 dx=ddx(input.uv), dy=ddy(input.uv);
#ifdef GPUPARTICLES_MESH_OPAQUE
    // Opaque is an explicit Mesh-only pass, never a legacy mixed-geometry fallback.
    if (input.meshFlags.x==0) discard;
#else
    if (input.meshFlags.x==0) return GPUParticles_ShadeSprite(MeshLegacyPixelInput(input));
    if (((GPUParticles_ProxyInfo.w >> 8u) & 7u) != 0u) discard;
#endif
    if (!MeshDrawCurrent(GPUParticles_FrameIndex)) discard;
    uint count,stride; MeshSurfaces.GetDimensions(count,stride);
    if (input.materialIndex>=count) discard;
    MeshSurfaceGpu surface=MeshSurfaces[input.materialIndex];
    bool authoredFront=rasterFront!=(input.meshFlags.y!=0);
    if (!authoredFront && (surface.channelsAndFlags.w&2)==0) discard;
    float2 uv=input.uv*surface.normalParameters.zw;
    dx*=surface.normalParameters.zw; dy*=surface.normalParameters.zw;
    // BaseColor has no implicit coverage ownership; opacity is its own semantic.
    float4 base=MeshReadBase(surface,uv,dx,dy);
    float4 vertex=(surface.channelsAndFlags.w&4)!=0 ? input.vertexColor : 1;
    float4 tint=input.color*vertex;
#ifdef GPUPARTICLES_MESH_OPAQUE
    // Opacity metadata is not sampled or interpreted as mask/cutout coverage.
#else
    // Explicit opacity maps default to R; vanilla NIF diffuse coverage owns A.
    // The source channel survives normalization in flags bits 3..4, not a new layout field.
    uint opacityChannel=(surface.channelsAndFlags.w>>3)&3;
    float opacity=saturate(base.a*tint.a*MeshSample(MeshOpacityTextures,surface.textures0.y,uv,dx,dy,1)[opacityChannel]);
#endif
    // Shared GPUParticles material constants are LINEAR (ParseColorConstant).
    // Color arrays are sRGB-decoding SRVs; vertex/lifetime RGB are linear multipliers.
    float3 linearBase=base.rgb*max(tint.rgb,0);
    float3 baseWorking=ENABLE_LL ? linearBase : Color::LinearToSrgb(linearBase);
    // Independent emission is output-linear, never BRDF irradiance or base tint.
    // CPU folds its separately configured strength into surface.emission.rgb once.
    float3 emission=MeshReadEmission(surface,uv,dx,dy);
    float3 color;
    const bool isolateBounce =
#ifdef GPUPARTICLES_MESH_OPAQUE
        false;
#else
        (GPUParticles_Flags & GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE) != 0u;
#endif
    if ((surface.channelsAndFlags.w&1)!=0) {
        color=isolateBounce ? 0.0f.xxx : SurfaceMetallicRoughness::EvaluateUnlit(linearBase,emission);
    } else {
        float3 normal=MeshReadNormal(surface,input.normalWS,input.tangentWS,uv,dx,dy,authoredFront);
        float3 view=input.cameraWS-input.positionWS;
        if (dot(view,view)<1e-12) view=normal; else view=normalize(view);
        float3 parameters=MeshReadParameters(surface,uv,dx,dy);
        SurfaceMetallicRoughness::Material material=SurfaceMetallicRoughness::CreateMaterial(baseWorking,
            parameters.x,parameters.y,parameters.z,surface.parameters.www);
        emitterRenderData.GetDimensions(count,stride); if (input.emitterIndex>=count) discard;
        // Lighting producers publish CS render frames, independent of particle simulation ticks.
        float3 meshBounce = 0;
#ifndef GPUPARTICLES_MESH_OPAQUE
        meshBounce = input.pointLighting;
#endif
        if (isolateBounce) {
            SurfaceMetallicRoughness::Lobes weights = SurfaceMetallicRoughness::GetIndirectLobeWeights(material, normal, view);
            SurfaceMetallicRoughness::Lobes bounceOnly = SurfaceMetallicRoughness::EvaluateIndirect(weights, meshBounce, 0.0f.xxx);
            color = Color::IrradianceToLinear(bounceOnly.diffuse) * Color::PBRLightingScale;
        } else {
            EmitterRenderData render = emitterRenderData[input.emitterIndex];
            uint3 receiverIdentity = uint3(input.emitterIndex, input.meshFlags.z,
                GPUParticles_PackReceiverWord(render.lightParams.z));
            color=MeshEvaluateSurface(material,normal,view,input.positionWS,input.cameraWS,
                render.lightParams.y,SharedData::FrameCountAlwaysActive,receiverIdentity,meshBounce)+emission;
        }
    }
#ifdef GPUPARTICLES_MESH_OPAQUE
    // RGB tint and real PBR/Unlit/emission survive; continuous coverage does not.
    return float4(MeshOpaqueApplyFog(color,input.viewPos,input.positionWS-input.cameraWS,input.cameraWS),1);
#else
    emitterRenderData.GetDimensions(count,stride); if (input.emitterIndex>=count) discard;
    EmitterRenderData render=emitterRenderData[input.emitterIndex];
    float particleDepth=SharedData::GetScreenDepth(input.positionCS.z),fade=1;
    if (render.softParams.x>0) {
        float depth=(GPUParticles_Flags&GPUPARTICLES_FLAG_SOFT_UV_POSITION_CS)!=0 ?
            SharedData::GetScreenDepth(SharedData::DepthTexture.Load(int3(int2(input.positionCS.xy),0)).x) : SharedData::GetScreenDepth(input.screenUV);
        fade*=saturate((depth-particleDepth)/render.softParams.x);
    }
    if (render.softParams.y>0) fade*=saturate(particleDepth/render.softParams.y);
    if (SharedData::exponentialHeightFogSettings.enabled)
        fade*=GPUParticles_SceneFogTransmittance(input.positionWS-input.cameraWS,input.cameraWS);
    return float4(color*opacity,opacity)*fade;
#endif
}

#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1 && !defined(GPUPARTICLES_CLIP_PROBE) && !defined(GPUPARTICLES_MESH_OPAQUE)
#include "GPUParticles/ParticleMotion.hlsli"

GPUParticles_MotionTargets main(MeshRenderOutput input, bool rasterFront : SV_IsFrontFace)
{
    // Both real mesh fragments and the sorted sprite/ribbon fallback use the VS velocity.
    float4 color = GPUParticles_ShadeMesh(input, rasterFront);
    return GPUParticles_ApplyMotion(color, input.positionWS, input.cameraWS,
        GPUParticles_MotionDisplacement(input.motionVelocityWS, GPUParticles_DeltaTimeAndTime.x),
        (GPUParticles_Flags & GPUParticles_MotionDrawFlag) != 0u);
}
#else
float4 main(MeshRenderOutput input, bool rasterFront : SV_IsFrontFace) : SV_TARGET
{
    return GPUParticles_ShadeMesh(input, rasterFront);
}
#endif
