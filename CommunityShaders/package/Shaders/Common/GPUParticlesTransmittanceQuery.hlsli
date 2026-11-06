#ifndef GPUPARTICLES_TRANSMITTANCE_QUERY_INCLUDED
#define GPUPARTICLES_TRANSMITTANCE_QUERY_INCLUDED
static const float GPUParticlesTransmittanceTauScale = 1.0f / 281474976710656.0f;
bool GPUParticlesTransmittanceConfigurationValid(uint4 configuration)
{
 return all(configuration.xyz > 0) && all(configuration.xy <= 16384) && configuration.z <= 1024 &&
        float(configuration.x) * configuration.y * configuration.z <= 2097152.0f;
}
// Pure shared B/C reconstruction: no resource declarations or dependency on feature installation.
float GPUParticlesTransmittanceQuery(Texture2DArray<float> prefix, uint4 configuration, float4 sourceDepth, float3 uvDepth, uint cascade)
{
 if(cascade >= 2 || !GPUParticlesTransmittanceConfigurationValid(configuration) || !all(isfinite(uvDepth)) ||
    any(uvDepth < 0) || any(uvDepth > 1) || !isfinite(sourceDepth[cascade]) ||
    (sourceDepth[cascade] != 0 && sourceDepth[cascade] != 1)) return 1;
 uint width, height, slices;
 prefix.GetDimensions(width, height, slices);
 if(width != configuration.x || height != configuration.y || slices != configuration.z * 2) return 1;
 uint2 pixel = min(uint2(uvDepth.xy * configuration.xy), configuration.xy - 1);
 float s = sourceDepth[cascade] == 0 ? uvDepth.z : 1 - uvDepth.z;
 float layerDepth = s * configuration.z;
 uint layer = min(uint(layerDepth), configuration.z - 1);
 float fraction = layerDepth - layer;
 uint slice = cascade * configuration.z + layer;
 float previous = layer == 0 ? 0 : prefix.Load(int4(pixel, slice - 1, 0));
 float current = prefix.Load(int4(pixel, slice, 0));
 if(!isfinite(previous) || !isfinite(current) || previous < 0 || current < 0) return 1;
 const float limitScaled = 80.0f * GPUParticlesTransmittanceTauScale;
 if(previous >= limitScaled) return exp(-80.0f);
 float scaled = previous + fraction * max(0, current - previous);
 if(scaled >= limitScaled) return exp(-80.0f);
 return saturate(exp(-scaled * 281474976710656.0f));
}
#endif
