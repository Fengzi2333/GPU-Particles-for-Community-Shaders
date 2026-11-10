#ifdef GPUPARTICLES_TRANSMITTANCE_CALIBRATION
StructuredBuffer<uint4> calibrationOriginal : register(t0);
cbuffer CalibrationParameters : register(b4) { uint4 calibrationMode; uint4 calibrationStamp; };
float4 main(float4 position : SV_POSITION) : SV_TARGET
{
 // Enforce the measurement ROI in PS too; never rely on viewport/guard-band clipping alone.
 if(any(position.xy<0.0f)||any(position.xy>=1.0f))discard;
 float value=calibrationMode.x==0 ? 0.0f : calibrationMode.x==1 ? 1.0f : calibrationMode.x==2 ? 3.552713678800500929355621337890625e-15f : asfloat(calibrationOriginal[0].x);
 return float4(value.xxx,1);
}
#else
#include "GPUParticles/TransmittanceCommon.hlsli"
Texture2DArray<float> diagnosticPrefix : register(t0);
cbuffer TransmittanceDiagnostic : register(b4)
{
 float4 diagnosticViewport; // actual engine x,y,width,height
 uint4 diagnosticSelection; // mode,cascade,layer,reserved
 float4 diagnosticReceiver; // normalized light travel, NOT raw shadow Z
};
float4 main(float4 position : SV_POSITION) : SV_TARGET
{
 float2 uv = (position.xy - diagnosticViewport.xy) / diagnosticViewport.zw;
 uint cascade = diagnosticSelection.y;
 if (any(uv < 0) || any(uv > 1) || cascade >= 2 || diagnosticSelection.z >= transmittanceConfiguration.z) discard;
 float value;
 if (diagnosticSelection.x == 3) {
  float travel = diagnosticReceiver.x;
  float rawZ = transmittanceSourceDepth[cascade] == 0 ? travel : 1 - travel;
  value = GPUParticles_QueryTransmittance(diagnosticPrefix, float3(uv, rawZ), cascade);
 } else {
  uint2 pixel = min(uint2(uv * transmittanceConfiguration.xy), transmittanceConfiguration.xy - 1);
  uint layer = diagnosticSelection.z;
  uint slice = cascade * transmittanceConfiguration.z + layer;
  float current = diagnosticPrefix.Load(int4(pixel, slice, 0));
  float previous = layer == 0 ? 0 : diagnosticPrefix.Load(int4(pixel, slice - 1, 0));
  float scaled = diagnosticSelection.x == 1 ? max(0, current - previous) : current;
  // Grayscale tau/(1+tau). Decode bounded scaled values first; never overflow tau.
  const float unit = 281474976710656.0f;
  float tau = min(max(0, scaled), 80 * GPUParticles_TauScale) * unit;
  value = tau / (1 + tau);
 }
 return float4(value.xxx, 1);
}
#endif
