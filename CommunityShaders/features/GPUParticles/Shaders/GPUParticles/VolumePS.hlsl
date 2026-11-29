#include "Common/SharedData.hlsli"
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/VolumeCommon.hlsli"
#include "GPUParticles/VolumeIntegration.hlsli"
// Ray marching has no screen-space derivatives; fixed source-index LOD 0.
#define GPUPARTICLES_MATERIAL_SAMPLE(tex, coordinates) tex.SampleLevel(GPUParticles_MaterialSampler, coordinates, 0)
#include "GPUParticles/MaterialInputs.hlsli"
#include "GPUParticles/VolumeDensity.hlsli"
SamplerState SampColorSampler : register(s0);
#define LinearSampler GPUParticles_MaterialSampler
#include "GPUParticles/ParticleLighting.hlsli"
#undef LinearSampler
#include "GPUParticles/ParticleSceneFog.hlsli"

#if defined(LIGHT_LIMIT_FIX)
#include "LightLimitFix/LightLimitFix.hlsli"
#if defined(ISL)
#include "InverseSquareLighting/InverseSquareLighting.hlsli"
#endif
#endif

#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1 && !defined(GPUPARTICLES_CLIP_PROBE)
#define GPUPARTICLES_VOLUME_MOTION
#include "GPUParticles/ParticleMotion.hlsli"
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Flags;
};
struct VolumeMotionSample
{
	float3 positionWS;
	float3 velocityWS;
	bool valid;
};
#endif

struct VolumeShadingParams
{
	float4 lightingParams; // x = shadowStrength, y = scatteringG, z = ambientOcclusion, w = maxSteps
	float4 extraParams;
};

StructuredBuffer<ParticleData> volumeParticles : register(t0);
StructuredBuffer<EmitterRenderData> emitterRenderData : register(t1);
StructuredBuffer<GPUParticlesVolumeMetadata> volumeMetadata : register(t2);
Texture3D<float> volumeDensity : register(t3);
StructuredBuffer<float4> volumePointLighting : register(t4);
StructuredBuffer<VolumeShadingParams> volumeShading : register(t5);
Texture2DArray<float4> volumePreparedTextures : register(t16);
Texture2D<float> volumeDepth : register(t17);

struct VolumeVSOutput
{
	float4 position : SV_POSITION;
	nointerpolation uint2 metaAndSlot : TEXCOORD0;
};

float3 VolumeUnproject(float2 ndc, float z)
{
	float4 p = mul(float4(ndc, z, 1.0f), volumeInverseClip);
	return p.xyz / p.w + volumeEye.xyz;
}

float VolumeHenyeyGreenstein(float cosTheta, float g)
{
	const float g2 = g * g;
	const float denom = max(1.0f + g2 - 2.0f * g * cosTheta, 1e-4f);
	return (1.0f - g2) / (12.5663706f * denom * sqrt(denom));
}

float SampleVolumeDensitySafe(float3 uvw, GPUParticlesVolumeMetadata m)
{
	if (any(uvw < 0.0f.xxx) || any(uvw > 1.0f.xxx))
		return 0.0f;
	return max(0.0f, volumeDensity.SampleLevel(GPUParticles_MaterialSampler, GPUParticles_VolumeAtlasUVW(uvw, m), 0));
}

#if defined(LIGHT_LIMIT_FIX)
float3 VolumeGatherSpatialPointLighting(float3 sampleWS, float2 screenUV, float3 cameraPosWS, out float3 dominantPointDirWS, out bool hasPointDir)
{
	dominantPointDirWS = float3(0.0f, 0.0f, 1.0f);
	hasPointDir = false;
	const float3 relPos = sampleWS - cameraPosWS;
	const float3 viewPos = FrameBuffer::WorldToView(relPos);
	uint clusterIndex = 0u;
	if (!LightLimitFix::GetClusterIndex(screenUV, viewPos.z, clusterIndex))
		return 0.0f.xxx;

	const uint gridCount = LightLimitFix::lightGrid[clusterIndex].lightCount;
	const uint lightOffset = LightLimitFix::lightGrid[clusterIndex].offset;
	float3 accum = 0.0f.xxx;
	float3 weightedDir = 0.0f.xxx;
	[loop] for (uint i = 0u; i < gridCount; ++i)
	{
		const uint lightIdx = LightLimitFix::lightList[lightOffset + i];
		const LightLimitFix::Light light = LightLimitFix::lights[lightIdx];
		if ((light.lightFlags & LightLimitFix::LightFlags::Disabled) != 0u)
			continue;
		if (!isfinite(light.radius) || light.radius <= 0.0f || !isfinite(light.fade) || light.fade <= 0.0f)
			continue;

		const float3 toLight = light.positionWS.xyz - relPos;
		const float dist = length(toLight);
		if (!isfinite(dist) || dist <= 1e-4f || dist >= light.radius)
			continue;

#if defined(ISL)
		LightLimitFix::Light evalLight = light;
		evalLight.invRadius = rcp(evalLight.radius);
		evalLight.sizeBias = max(isfinite(evalLight.sizeBias) ? evalLight.sizeBias : 0.0f, 1e-4f);
		if (!isfinite(evalLight.fadeZone) || evalLight.fadeZone < 0.0f)
			continue;
		const float atten = InverseSquareLighting::GetAttenuation(dist, evalLight);
		if (atten < 1e-5f)
			continue;
#else
		const float factor = saturate(dist * light.invRadius);
		if (factor >= 1.0f)
			continue;
		const float atten = 1.0f - factor * factor;
#endif
		const bool isLinear = (light.lightFlags & LightLimitFix::LightFlags::Linear) != 0u;
		const float3 contrib = Color::PointLight(light.color.xyz, isLinear) * atten * light.fade * Color::VanillaNormalization() * 0.25f;
		accum += contrib;
		const float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
		weightedDir += (toLight / dist) * lum;
	}
	const float dirLenSq = dot(weightedDir, weightedDir);
	if (dirLenSq > 1e-8f) {
		dominantPointDirWS = weightedDir * rsqrt(dirLenSq);
		hasPointDir = true;
	}
	return accum;
}
#endif

float4 GPUParticles_ShadeVolume(VolumeVSOutput input
#ifdef GPUPARTICLES_VOLUME_MOTION
	, bool motionEnabled, out VolumeMotionSample motion
#endif
)
{
#ifdef GPUPARTICLES_VOLUME_MOTION
	motion = (VolumeMotionSample)0;
#endif
	const uint metaIdx = input.metaAndSlot.x;
	const uint slot = input.metaAndSlot.y;
	if (volumeControl.x == 0u || metaIdx >= volumeControl.x)
		return 0.0f.xxxx;

	const GPUParticlesVolumeMetadata m = volumeMetadata[metaIdx];
	const EmitterRenderData r = emitterRenderData[m.slots.z];
	const ParticleData p = volumeParticles[slot];

	float4 shadingParams = float4(1.0f, 0.45f, 1.0f, 48.0f);
	float multiScatter = 0.25f;
	uint shadingCount = 0u, shadingStride = 0u;
	volumeShading.GetDimensions(shadingCount, shadingStride);
	if (metaIdx < shadingCount && shadingStride == 32u) {
		shadingParams = volumeShading[metaIdx].lightingParams;
		multiScatter = saturate(volumeShading[metaIdx].extraParams.x);
	}

	const float shadowStrength = max(shadingParams.x, 0.0f);
	const float scatteringG = clamp(shadingParams.y, -0.85f, 0.85f);
	const float aoStrength = max(shadingParams.z, 0.0f);
	const uint maxStepsCap = clamp(uint(shadingParams.w), 8u, 96u);

	const float2 screenUV = (input.position.xy - volumeViewport.xy) / volumeViewport.zw;
	const float2 ndc = screenUV * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
	const float4 endpoint0 = mul(float4(ndc, 0.0f, 1.0f), volumeInverseClip);
	const float4 endpoint1 = mul(float4(ndc, 1.0f, 1.0f), volumeInverseClip);
	const float distance0 = endpoint0.w != 0.0f ? length(endpoint0.xyz / endpoint0.w) : 3.402823466e38f;
	const float distance1 = endpoint1.w != 0.0f ? length(endpoint1.xyz / endpoint1.w) : 3.402823466e38f;
	const bool reverseDepth = distance0 > distance1;
	const float4 farPoint = reverseDepth ? endpoint0 : endpoint1;
	const float4 nearPoint = reverseDepth ? endpoint1 : endpoint0;
	const float3 ray = normalize(farPoint.w != 0.0f ? farPoint.xyz / farPoint.w : farPoint.xyz);
	if (!GPUParticles_VolumeFinite(ray) || nearPoint.w == 0.0f)
		return 0.0f.xxxx;

	const float nearT = max(0.0f, dot(nearPoint.xyz / nearPoint.w, ray));
	float depthT = 3.402823466e38f;
	if (volumeControl.y != 0u) {
		uint width, height;
		volumeDepth.GetDimensions(width, height);
		const int2 pixel = int2(input.position.xy);
		if (any(pixel < 0) || pixel.x >= int(width) || pixel.y >= int(height)) {
			depthT = -1.0f;
		} else {
			const float z = (volumeDepth.Load(int3(pixel, 0)) - volumeDepthRange.x) / (volumeDepthRange.y - volumeDepthRange.x);
			if (!GPUParticles_VolumeFinite(z) || z < 0.0f || z > 1.0f)
				depthT = -1.0f;
			else if (z != (reverseDepth ? 0.0f : 1.0f))
				depthT = max(0.0f, dot(VolumeUnproject(ndc, z) - volumeEye.xyz, ray));
		}
	}

	float entry = 0.0f, exit = 0.0f, L = 0.0f;
	if (!GPUParticles_PhysicalVolumeInterval(p, r, m, volumeEye.xyz, ray, entry, exit, L))
		return 0.0f.xxxx;
	if (m.slots.w != 0u && (volumeControl.y == 0u || depthT < 0.0f))
		return 0.0f.xxxx;
	entry = max(entry, nearT);
	if (m.slots.w != 0u)
		exit = min(exit, depthT);
	const float marchLen = exit - entry;
	if (marchLen <= 1e-4f)
		return 0.0f.xxxx;

	float4 tint = GPUParticles_SampleCurve4(r.colorKeys, p.life / p.maxLife);
	tint.rgb *= p.color;
	const float tintAlpha = saturate(tint.a);

	// Split directional, point, and ambient lighting so self-shadowing and Volume AO attenuate them physically.
	const bool isLit = r.lightParams.x > 0.0f;
	float3 dirLight = 0.0f.xxx;
	float3 pointLight = 0.0f.xxx;
	float3 ambBase = 1.0f.xxx;
	float3 lightDirWS = float3(0.0f, 0.0f, 1.0f);
	float3 dominantPointDirWS = float3(0.0f, 0.0f, 1.0f);
	bool hasPointDir = false;
	float phase = 1.0f;
	const float3 rayMidWS = volumeEye.xyz + ray * (0.5f * (entry + exit));
	if (isLit) {
		const ParticleLightingTerms terms = GPUParticles_GatherLightingTerms(p.position, volumeEye.xyz, input.position.xy, r.lightParams.y);
#if defined(LIGHT_LIMIT_FIX)
		pointLight = VolumeGatherSpatialPointLighting(rayMidWS, screenUV, volumeEye.xyz, dominantPointDirWS, hasPointDir);
#else
		pointLight = volumePointLighting[slot].rgb;
#endif
		dirLight = terms.directional * GPUParticles_ShadowFactor(terms);
		ambBase = terms.ambient * terms.probeVisibility;

		const float3 rawLightDir = SharedData::DirLightDirection.xyz;
		const float dirLenSq = dot(rawLightDir, rawLightDir);
		if (dirLenSq > 1e-6f)
			lightDirWS = rawLightDir * rsqrt(dirLenSq);
		const float cosTheta = dot(ray, lightDirWS);
		// Dual-lobe HG phase normalized around volumetric 1/(4*pi) given 1/pi directional term.
		const float hgFwd = VolumeHenyeyGreenstein(cosTheta, scatteringG);
		const float hgBack = VolumeHenyeyGreenstein(cosTheta, -0.2f * scatteringG);
		phase = 3.14159265f * lerp(hgBack, hgFwd, 0.75f);
	}

	float fogTransmittance = 1.0f;
	if (SharedData::exponentialHeightFogSettings.enabled)
		fogTransmittance = GPUParticles_SceneFogTransmittance(rayMidWS - volumeEye.xyz, volumeEye.xyz);

	const float3 uvwSlope = mul(float4(ray / L, 0.0f), m.normalizedWorldToUVW).xyz;
	const float3 voxelVelocity = abs(uvwSlope) * m.dimensions.xyz;
	const float maxVoxelVel = max(voxelVelocity.x, max(voxelVelocity.y, voxelVelocity.z));
	const uint stepCount = clamp(uint(ceil(marchLen * maxVoxelVel)), 8u, maxStepsCap);
	const float stepSize = marchLen / float(stepCount);

	// Temporal IGN jitter smoothed across frames by TAA/DLSS.
	const float framePhase = float(volumeControl.w & 63u) * 5.588238f;
	const float jitter = frac(52.9829189f * frac(dot(input.position.xy + framePhase, float2(0.06711056f, 0.00583715f))));
	float t = entry + jitter * stepSize;
	float3 uvw = GPUParticles_VolumeUVW(volumeEye.xyz + ray * t, p, L, m);
	const float3 uvwStep = uvwSlope * stepSize;

	const float3 lightUvwDir = mul(float4(lightDirWS, 0.0f), m.normalizedWorldToUVW).xyz;
	const float3 upUvwDir = mul(float4(float3(0.0f, 0.0f, 1.0f), 0.0f), m.normalizedWorldToUVW).xyz;
	const float3 pointUvwDir = hasPointDir ? mul(float4(dominantPointDirWS, 0.0f), m.normalizedWorldToUVW).xyz : float3(0.0f, 0.0f, 0.0f);

	const bool hasMaterialTextures = any(r.materialTextureIndices != 0xFFFFFFFFu.xxxx) || (r.slotParams.x != 0xFFFFFFFFu && volumeControl.z != 0u);
	GPUParticlesMaterialInputs constMat = (GPUParticlesMaterialInputs)0;
	float constDisplayWeight = 1.0f;
	float constSigmaFactor = 0.0f;
	float3 constAlbedo = 1.0f.xxx;
	float3 constEmissionTerm = 0.0f.xxx;
	if (!hasMaterialTextures) {
		constMat = GPUParticles_SampleMaterial(r.materialBaseOpacity, r.materialEmission, r.materialParams.x, r.materialTextureIndices, 0.5f.xx, tint, false, uint(r.materialParams.y), 0.0f.xxxx);
		constDisplayWeight = saturate(constMat.opacity) * fogTransmittance;
		constSigmaFactor = max(0.0f, constMat.opticalDepth * tintAlpha) * constDisplayWeight / L;
		constAlbedo = Color::Diffuse(max(constMat.baseColor, 0.0f.xxx));
		constEmissionTerm = constMat.emission * (tintAlpha * constDisplayWeight / L);
	}

	float3 radiance = 0.0f.xxx;
	float transmittance = 1.0f;
#ifdef GPUPARTICLES_VOLUME_MOTION
	float motionWeight = 0.0f;
	float weightedDepth = 0.0f;
#endif

	[loop] for (uint s = 0u; s < stepCount; ++s)
	{
		const float dt = min(stepSize, max(exit - t, 0.0f));
		if (dt <= 0.0f)
			break;

		const float density = SampleVolumeDensitySafe(uvw, m);
		if (density > 1e-4f) {
			float displayedSigma = 0.0f;
			float3 albedo = constAlbedo;
			float3 emissionTerm = 0.0f.xxx;
			float opticalDepthBase = 1.0f;

			if (!hasMaterialTextures) {
				displayedSigma = density * constSigmaFactor;
				emissionTerm = density * constEmissionTerm;
				opticalDepthBase = constMat.opticalDepth;
			} else {
				float4 prepared = 0.0f.xxxx;
				if (r.slotParams.x != 0xFFFFFFFFu)
					prepared = volumePreparedTextures.SampleLevel(GPUParticles_MaterialSampler, float3(uvw.xy * r.uvScale.xy, r.slotParams.x), 0);
				const GPUParticlesMaterialInputs material = GPUParticles_SampleMaterial(r.materialBaseOpacity, r.materialEmission, r.materialParams.x, r.materialTextureIndices, uvw.xy, tint, volumeControl.z != 0u, uint(r.materialParams.y), prepared);
				const float displayWeight = saturate(material.opacity) * fogTransmittance;
				displayedSigma = GPUParticles_PhysicalVolumeSigma(density, material, tintAlpha, L) * displayWeight;
				albedo = Color::Diffuse(max(material.baseColor, 0.0f.xxx));
				emissionTerm = material.emission * (density * tintAlpha * displayWeight / L);
				opticalDepthBase = material.opticalDepth;
			}

			float3 stepLighting = 1.0f.xxx;
			if (isLit) {
				const float tauScale = max(opticalDepthBase, 0.5f);
				// 3-tap directional light self-shadowing + dual-octave multi-scattering approximation.
				float dirTrans = 1.0f;
				if (shadowStrength > 0.0f && any(dirLight > 1e-5f)) {
					const float d1 = SampleVolumeDensitySafe(uvw + lightUvwDir * 0.06f, m);
					const float d2 = SampleVolumeDensitySafe(uvw + lightUvwDir * 0.16f, m);
					const float d3 = SampleVolumeDensitySafe(uvw + lightUvwDir * 0.34f, m);
					const float lightTau = (d1 * 0.06f + d2 * 0.10f + d3 * 0.18f) * tauScale * shadowStrength;
					dirTrans = max(exp(-lightTau), multiScatter * exp(-0.25f * lightTau));
				}
				// 3-tap dominant point-light self-shadowing (critical for interior dungeons without sun light).
				float pointTrans = 1.0f;
				if (hasPointDir && shadowStrength > 0.0f && any(pointLight > 1e-5f)) {
					const float p1 = SampleVolumeDensitySafe(uvw + pointUvwDir * 0.06f, m);
					const float p2 = SampleVolumeDensitySafe(uvw + pointUvwDir * 0.16f, m);
					const float p3 = SampleVolumeDensitySafe(uvw + pointUvwDir * 0.34f, m);
					const float pointTau = (p1 * 0.06f + p2 * 0.10f + p3 * 0.18f) * tauScale * shadowStrength;
					pointTrans = max(exp(-pointTau), multiScatter * exp(-0.25f * pointTau));
				}
				// 2-tap ambient/local Volume AO (absorbs interior & underside light in dungeons/overcast).
				float ambTrans = 1.0f;
				if (aoStrength > 0.0f) {
					const float u1 = SampleVolumeDensitySafe(uvw + upUvwDir * 0.08f, m);
					const float u2 = SampleVolumeDensitySafe(uvw + upUvwDir * 0.22f, m);
					const float ambTau = (density * 0.04f + u1 * 0.11f + u2 * 0.14f) * tauScale * aoStrength;
					ambTrans = max(exp(-ambTau), multiScatter * exp(-0.25f * ambTau));
				}
				stepLighting = ambBase * ambTrans + pointLight * pointTrans + dirLight * dirTrans * phase;
			}

			const float3 litColor = albedo * lerp(1.0f.xxx, stepLighting, saturate(r.lightParams.x));
			const float segTau = displayedSigma * dt;
			const float segTrans = exp(-segTau);
			const float segAlpha = 1.0f - segTrans;
			const float weight = (segTau < 0.01f) ? (dt * (1.0f - 0.5f * segTau)) : (segAlpha / max(displayedSigma, 1e-6f));

			radiance += transmittance * (displayedSigma * litColor * weight + emissionTerm * weight);
			transmittance *= segTrans;

#ifdef GPUPARTICLES_VOLUME_MOTION
			if (motionEnabled && segAlpha > 0.0f) {
				const float segWeight = transmittance * segAlpha;
				weightedDepth += t * segWeight;
				motionWeight += segWeight;
			}
#endif

			if (transmittance < 0.005f) {
				transmittance = 0.0f;
				break;
			}
		}

		uvw += uvwStep;
		t += stepSize;
	}

#ifdef GPUPARTICLES_VOLUME_MOTION
	if (motionWeight > 0.0f) {
		motion.positionWS = volumeEye.xyz + ray * (weightedDepth / motionWeight);
		motion.velocityWS = p.velocity;
		motion.valid = GPUParticles_VolumeFinite(motion.positionWS) && GPUParticles_VolumeFinite(motion.velocityWS);
	}
#endif

	return float4(radiance, 1.0f - transmittance);
}

#ifdef GPUPARTICLES_VOLUME_MOTION
GPUParticles_MotionTargets main(VolumeVSOutput input)
{
	const bool motionEnabled = (GPUParticles_Flags & GPUParticles_MotionDrawFlag) != 0u;
	VolumeMotionSample motion;
	const float4 color = GPUParticles_ShadeVolume(input, motionEnabled, motion);
	return GPUParticles_ApplyMotion(color, motion.positionWS, volumeEye.xyz,
		GPUParticles_MotionDisplacement(motion.velocityWS, GPUParticles_DeltaTimeAndTime.x), motionEnabled && motion.valid);
}
#else
float4 main(VolumeVSOutput input) : SV_TARGET
{
	return GPUParticles_ShadeVolume(input);
}
#endif
