#ifndef GPUPARTICLES_MESH_OPAQUE_FOG_INCLUDED
#define GPUPARTICLES_MESH_OPAQUE_FOG_INCLUDED

// Mesh-owned b9, color-only. x = CS render frame (including uint wrap), y = valid 1.
// Native FogParam / FogNearColor / FogFarColor are published from the CPU, not
// read from a previous engine material's constant-buffer bindings.
cbuffer MeshOpaqueFogCB : register(b9)
{
    float4 MeshOpaqueFogParameters;
    float4 MeshOpaqueFogNearColor;
    float4 MeshOpaqueFogFarColor;
    uint4 MeshOpaqueFogPublication;
};

float3 MeshOpaqueApplyFog(float3 linearColor, float3 viewPosition, float3 cameraRelativePosition, float3 cameraPosition)
{
    if (MeshOpaqueFogPublication.y!=1 || MeshOpaqueFogPublication.x!=SharedData::FrameCountAlwaysActive ||
        !(FrameBuffer::FrameParams.y && FrameBuffer::FrameParams.z)) return linearColor;

    // Lighting.hlsl's native fog and color-space contract; no new fog integral.
    float fogParameter=min(MeshOpaqueFogParameters.w,
        exp2(MeshOpaqueFogParameters.z*log2(saturate(length(viewPosition)*MeshOpaqueFogParameters.y-MeshOpaqueFogParameters.x))));
    float3 fogColor=Color::Fog(lerp(MeshOpaqueFogNearColor.rgb,MeshOpaqueFogFarColor.rgb,fogParameter));
    float fogFactor=Color::FogAlpha(fogParameter);
#ifdef IBL
    // Only use the existing IBL resources when their Mesh lighting window owns them.
    if (MeshLightingPublication.y==SharedData::FrameCountAlwaysActive && (MeshLightingPublication.x&2)!=0 && SharedData::iblSettings.EnableIBL)
        fogColor=ImageBasedLighting::GetFogIBLColor(fogColor);
#endif
    float3 color=Color::IrradianceToGamma(linearColor);
#if defined(EXP_HEIGHT_FOG)
    if (SharedData::exponentialHeightFogSettings.enabled) {
        // Current CS EHF uses projected clip.w, not t17. It needs no depth
        // prepass or private-depth SRV; never sample the unauthorized t19 volume.
        float4 exponentialFog=ExponentialHeightFog::GetExponentialHeightFogNoVolumetric(cameraRelativePosition,cameraPosition,fogColor);
        if (!ExponentialHeightFog::ShouldDisableVanillaFog()) color=lerp(color,fogColor,fogFactor);
        // Preserve CS opaque caller semantics, including the API's weighted RGB.
        color=lerp(color,exponentialFog.rgb,exponentialFog.w);
    } else
#endif
    {
        color=lerp(color,fogColor,fogFactor);
    }
    return Color::IrradianceToLinear(color);
}
#endif
