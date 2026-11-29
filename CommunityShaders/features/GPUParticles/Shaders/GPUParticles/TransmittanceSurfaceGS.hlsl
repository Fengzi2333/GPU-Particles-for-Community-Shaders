#include "GPUParticles/TransmittanceCommon.hlsli"
#include "GPUParticles/TransmittanceSurface.hlsli"

// One invocation per cascade, at most one copy of the triangle per candidate
// layer. The PS alone decides which of those layers takes each covered sample.
[instance(2)]
[maxvertexcount(96)]
void main(triangle GPUParticles_SurfaceVertex input[3], uint cascade : SV_GSInstanceID,
          inout TriangleStream<GPUParticles_SurfacePixel> stream)
{
    uint layers = transmittanceConfiguration.z;
    if (!GPUParticlesTransmittanceConfigurationValid(transmittanceConfiguration) || layers > GPUParticles_SurfaceMaximumLayers)
        return;
    float source = transmittanceSourceDepth[cascade];
    if (source != 0 && source != 1)
        return;

    float3 positionClip[3];
    bool valid = true;
    [unroll] for (uint corner = 0; corner < 3; ++corner) {
        // Same affine, already texture-space ShadowProj that Volume uses (not XY NDC).
        float4 light = mul(transmittanceProjection[cascade], input[corner].positionWS);
        positionClip[corner] = float3(2 * light.x - 1, 1 - 2 * light.y, source == 0 ? light.z : 1 - light.z);
        valid = valid && input[corner].positionWS.w == 1 && all(isfinite(input[corner].positionWS.xyz)) &&
            all(isfinite(input[corner].uvCoverage)) && isfinite(light.w) && all(isfinite(positionClip[corner]));
    }
    if (!valid)
        return;

    float3 lower = min(positionClip[0], min(positionClip[1], positionClip[2]));
    float3 upper = max(positionClip[0], max(positionClip[1], positionClip[2]));
    if (any(upper.xy < -1) || upper.z < 0 || any(lower > 1))
        return;
    // Give the interval a small roundoff margin at bin boundaries. Do not clamp
    // the vertices: the rasterizer must clip the true projected triangle instead.
    const float depthMargin = 1.0f / 1048576.0f;
    uint first = GPUParticles_SurfaceBin(saturate(lower.z - depthMargin), layers);
    uint last = min(GPUParticles_SurfaceBin(saturate(upper.z + depthMargin), layers), layers - 1);
    [loop] for (uint layer = first; layer <= last; ++layer) {
        [unroll] for (uint corner = 0; corner < 3; ++corner) {
            GPUParticles_SurfacePixel output;
            output.position = float4(positionClip[corner], 1);
            output.uvCoverage = input[corner].uvCoverage;
            output.slice = cascade * layers + layer;
            stream.Append(output);
        }
        stream.RestartStrip();
    }
}
