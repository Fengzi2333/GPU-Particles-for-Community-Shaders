#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/TransmittanceCommon.hlsli"
#include "GPUParticles/TransmittanceSurface.hlsli"

StructuredBuffer<EmitterRenderData> surfaceMaterials : register(t1);
Texture2DArray<float4> surfaceOpticalDepth : register(t22);
SamplerState surfaceClamp : register(s1);
SamplerState surfaceWrapU : register(s2);

float main(GPUParticles_SurfacePixel input) : SV_TARGET
{
    uint layers = transmittanceConfiguration.z;
    float travelDepth = input.position.z;
    if ((surfaceDraw.y & ~GPUParticles_SurfaceWrapU) != 0 ||
        layers == 0 || layers > GPUParticles_SurfaceMaximumLayers || input.slice >= 2 * layers ||
        !isfinite(travelDepth) || travelDepth < 0 || travelDepth > 1) {
        discard;
        return 0;
    }
    // A bin equal to layers is beyond the field: it cannot match any target.
    [branch] if (GPUParticles_SurfaceBin(travelDepth, layers) != input.slice % layers) {
        discard;
        return 0;
    }

    uint materialCount, stride;
    surfaceMaterials.GetDimensions(materialCount, stride);
    if (surfaceDraw.x >= materialCount)
        return 0;
    EmitterRenderData material = surfaceMaterials[surfaceDraw.x];
    if (material.slotParams.y != surfaceDraw.x)
        return 0;
    float opticalDepth = material.materialParams.x;
    uint textureSlice = material.materialTextureIndices.z;
    if (textureSlice != 0xFFFFFFFFu) {
        uint width, height, slices;
        surfaceOpticalDepth.GetDimensions(width, height, slices);
        if (textureSlice < slices && width != 0 && height != 0) {
            float3 uv = float3(input.uvCoverage.xy, textureSlice);
            [branch] if ((surfaceDraw.y & GPUParticles_SurfaceWrapU) != 0)
                opticalDepth = surfaceOpticalDepth.SampleLevel(surfaceWrapU, uv, 0).r;
            else
                opticalDepth = surfaceOpticalDepth.SampleLevel(surfaceClamp, uv, 0).r;
        }
    }
    if (!isfinite(opticalDepth) || opticalDepth < 0 || !isfinite(input.uvCoverage.z))
        return 0;
    precise float scaledOpticalDepth = opticalDepth * GPUParticles_TauScale;
    // Only the existing lifecycle alpha gates physical tau; the prefix query
    // owns the final saturation, after interpolation and all accumulation.
    return scaledOpticalDepth * saturate(input.uvCoverage.z);
}
