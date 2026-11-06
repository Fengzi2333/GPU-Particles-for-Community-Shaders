#include "Common/SharedData.hlsli"
#include "Common/Random.hlsli"
#define LinearSampler defaultSampler
SamplerState defaultSampler : register(s0);
#include "Common/ShadowSampling.hlsli"

#if defined(IBL)
#	define IBL_DEFERRED
#	include "IBL/IBL.hlsli"
#endif

Texture2D<float> BlurredShadowTexture : register(t0);
Texture2D<float> RaymarchDepthTexture : register(t1);

// Half-res target dimensions; same layout the blur passes use.
cbuffer VLData : register(b1)
{
	int2 ScreenSize;
	int2 ScreenSizeMin1;
}

struct VS_OUTPUT_POST
{
	float4 pos : SV_POSITION;
	float2 txcoord0 : TEXCOORD0;
};

// Joint bilateral upsample of the half-res scattering: four bilinear taps weighted by
// depth similarity, so depth discontinuities snap to the nearest-depth tap.
float UpsampleScattering(float2 fullResPixel, float fullResDepth)
{
	float2 halfPixel = fullResPixel * 0.5 - 0.5;
	int2 basePixel = int2(floor(halfPixel));
	float2 fraction = halfPixel - basePixel;

	const int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
	float4 bilinearWeights = float4(
		(1.0 - fraction.x) * (1.0 - fraction.y),
		fraction.x * (1.0 - fraction.y),
		(1.0 - fraction.x) * fraction.y,
		fraction.x * fraction.y);

	float referenceDepth = SharedData::GetScreenDepth(fullResDepth);

	float weightedSum = 0.0;
	float weightSum = 0.0;
	[unroll]
	for (uint i = 0; i < 4; i++) {
		int2 tap = clamp(basePixel + offsets[i], int2(0, 0), ScreenSizeMin1);
		float tapDepth = SharedData::GetScreenDepth(RaymarchDepthTexture[tap]);
		float relativeDelta = abs(referenceDepth - tapDepth) / max(referenceDepth, 1e-4);
		float weight = bilinearWeights[i] * rcp(0.01 + relativeDelta);
		weightedSum += weight * BlurredShadowTexture[tap];
		weightSum += weight;
	}
	return weightedSum / weightSum;
}

// Bounded approximation: preserve the blurred native baseline, applying only the
// current ray's solar loss fraction. IBL must retain the original scalar B.
float SolarLossFraction(float3 ray, float2 pixel)
{
	if (!GPUParticlesTransmittanceIsEnabled())
		return 0.0;
	float noise = Random::InterleavedGradientNoise(pixel, SharedData::FrameCount);
	float extinctionLength = SharedData::enbSettings.VolumetricRaysExtinction * length(ray);
	float viewTransmittance = 1.0;
	float scattering = 0.0;
	float loss = 0.0;
	[unroll] for (uint i = 0; i < 16; ++i) {
		float t0 = float(i) / 16.0;
		float t1 = float(i + 1) / 16.0;
		t0 *= t0;
		t1 *= t1;
		float3 samplePosition = ray * lerp(t0, t1, noise);
		float shadow = 1.0;
#if defined(TERRAIN_SHADOWS)
		shadow = TerrainShadows::GetTerrainShadow(samplePosition + FrameBuffer::CameraPosAdjust.xyz, LinearSampler);
#endif
#if defined(CLOUD_SHADOWS)
		shadow *= CloudShadows::GetCloudShadowMult(samplePosition, LinearSampler);
#endif
		float stepTransmittance = exp(-extinctionLength * (t1 - t0));
		float weight = shadow * shadow * (1.0 - stepTransmittance) * viewTransmittance;
		scattering += weight;
		loss += weight * (1.0 - GPUParticlesTransmittanceAtWorldPosition(samplePosition + FrameBuffer::CameraPosAdjust.xyz));
		viewTransmittance *= stepTransmittance;
	}
	return scattering > 0.0 && isfinite(scattering) && isfinite(loss) ? saturate(loss / scattering) : 0.0;
}

float4 main(VS_OUTPUT_POST input) : SV_Target0
{
	float2 uv = input.txcoord0;

	float depth = SharedData::GetDepth(uv);
	float volumetricShadow = UpsampleScattering(input.pos.xy, depth);

	float4 positionCS = float4(2 * float2(uv.x, -uv.y + 1) - 1, depth, 1);
	float4 positionMS = mul(FrameBuffer::CameraViewProjInverse, positionCS);
	positionMS.xyz /= positionMS.w;

	float3 viewDirection = normalize(positionMS.xyz);

	float phase = dot(viewDirection, SharedData::SunDirection.xyz) * 0.5 + 0.5;
	float3 lightColor = SharedData::SunColor.xyz * phase;
	lightColor *= 1.0 - SolarLossFraction(positionMS.xyz, input.pos.xy);

#if defined(IBL)
	float3 ibl = ImageBasedLighting::GetSkyIBL(float3(0, 0, -1));
	ibl = lerp(dot(ibl, 1.0 / 3.0), ibl, 2.0);
	lightColor += ibl * SharedData::enbSettings.VolumetricRaysSkyColorAmount;
#endif

	float3 volumetricColor = volumetricShadow * lightColor * SharedData::enbSettings.VolumetricRaysIntensity * SharedData::SunColor.w;

	return float4(volumetricColor, 0);
}
