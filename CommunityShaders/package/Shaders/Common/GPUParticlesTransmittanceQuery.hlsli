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
 // Center-aligned bilinear optical depth; clamp taps only after receiver-domain validation.
 float2 texel = uvDepth.xy * configuration.xy - 0.5f;
 int2 base = int2(floor(texel));
 float2 blend = frac(texel);
 float4 weights = float4((1 - blend.x) * (1 - blend.y), blend.x * (1 - blend.y),
                         (1 - blend.x) * blend.y, blend.x * blend.y);
 float s = sourceDepth[cascade] == 0 ? uvDepth.z : 1 - uvDepth.z;
 float layerDepth = s * configuration.z;
 uint layer = min(uint(layerDepth), configuration.z - 1);
 float fraction = layerDepth - layer;
 uint slice = cascade * configuration.z + layer;
 float4 previous = 0, current = 0;
 // Validate every contributing tap before any saturation early-out. Zero-weight taps do not participate.
 [unroll] for(uint tap = 0; tap < 4; ++tap) {
  previous[tap] = current[tap] = 0;
  if(weights[tap] > 0) {
   int2 pixel = clamp(base + int2(tap & 1, tap >> 1), int2(0, 0), int2(configuration.xy) - 1);
   previous[tap] = layer == 0 ? 0 : prefix.Load(int4(pixel, slice - 1, 0));
   current[tap] = prefix.Load(int4(pixel, slice, 0));
   if(!isfinite(previous[tap]) || !isfinite(current[tap]) || previous[tap] < 0 || current[tap] < 0) return 1;
  }
 }
 const float limitScaled = 80.0f * GPUParticlesTransmittanceTauScale;
 float scaled = 0;
 [unroll] for(uint accumulationTap = 0; accumulationTap < 4; ++accumulationTap) {
  if(weights[accumulationTap] > 0) {
   // Keep the original per-layer reconstruction. Weight before capping, including huge finite tau.
   float contribution = weights[accumulationTap] * previous[accumulationTap];
   if(contribution >= limitScaled - scaled) return exp(-80.0f);
   scaled += contribution;
   contribution = (weights[accumulationTap] * fraction) * max(0, current[accumulationTap] - previous[accumulationTap]);
   if(contribution >= limitScaled - scaled) return exp(-80.0f);
   scaled += contribution;
  }
 }
 return saturate(exp(-scaled * 281474976710656.0f));
}
#endif
