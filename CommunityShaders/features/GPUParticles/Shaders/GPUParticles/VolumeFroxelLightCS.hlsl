#include "Common/SharedData.hlsli"
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/VolumeFroxelCommon.hlsli"
SamplerState SampColorSampler : register(s0);
SamplerState GPUParticles_MaterialSampler : register(s1);
#define LinearSampler GPUParticles_MaterialSampler
#define SKYLIGHTING_PROBE_REGISTER t50
#include "GPUParticles/ParticleLighting.hlsli"
#undef LinearSampler

#if defined(LIGHT_LIMIT_FIX)
#include "LightLimitFix/LightLimitFix.hlsli"
#include "Common/LocalLightReceiver.hlsli"
#if defined(ISL)
#include "InverseSquareLighting/InverseSquareLighting.hlsli"
#endif
#endif

Texture3D<float4> froxelAlbedoSigma : register(t0);
Texture3D<float4> froxelEmission : register(t1);
Texture3D<float4> froxelParams : register(t2);
Texture3D<float4> froxelBounce : register(t3);
Texture3D<float> froxelScale : register(t4);

RWTexture3D<float4> outLit : register(u0);

float VolumeHenyeyGreenstein(float cosTheta, float g)
{
	const float g2 = g * g;
	const float denom = max(1.0f + g2 - 2.0f * g * cosTheta, 1e-4f);
	return (1.0f - g2) / (12.5663706f * denom * sqrt(denom));
}

float SampleFroxelSigmaWS(float3 worldPos, float tNear, float tFar)
{
	float3 uvw = 0.0f.xxx;
	if (!FroxelWorldToUVW(worldPos, froxelEye.xyz, froxelViewProj, tNear, tFar, uvw))
		return 0.0f;
	return max(0.0f, froxelAlbedoSigma.SampleLevel(GPUParticles_MaterialSampler, uvw, 0).a);
}

#if defined(LIGHT_LIMIT_FIX)
cbuffer VolumePointLightingCB : register(b7)
{
	row_major float4x4 VolumePointView;
	row_major float4x4 VolumePointProjection;
	float4 VolumePointCamera;
	float4 VolumePointDepth;
	uint4 VolumePointCluster;
	uint4 VolumePointCounts; // x = lightCount, y = roomCount, z = centerCount, w = shadowEpoch
};
StructuredBuffer<LightLimitFix::Light> VolumePointLights : register(t60);
StructuredBuffer<uint> VolumePointList : register(t61);
StructuredBuffer<LightLimitFix::LightGrid> VolumePointGrid : register(t62);
StructuredBuffer<ParticlePointShadow> VolumePointShadows : register(t63);
StructuredBuffer<ParticlePointRoom> VolumePointRooms : register(t64);
Texture2DArray<float> VolumePointShadowMap : register(t65);

float3 VolumeEvaluateFrozenPointLight(uint lightIdx, float3 sampleWS, float3 cameraPosWS, uint4 rooms, out float3 outToLight, out float outDist)
{
	outToLight = 0.0f.xxx;
	outDist = 0.0f;
	uint lightCount = 0u, stride = 0u;
	VolumePointLights.GetDimensions(lightCount, stride);
	if (lightIdx >= min(lightCount, VolumePointCounts.x))
		return 0.0f.xxx;

	const LightLimitFix::Light light = VolumePointLights[lightIdx];
	if ((light.lightFlags & LightLimitFix::LightFlags::Disabled) != 0u)
		return 0.0f.xxx;
	if (!isfinite(light.radius) || light.radius <= 0.0f || !isfinite(light.fade) || light.fade <= 0.0f)
		return 0.0f.xxx;
	if ((light.lightFlags & LightLimitFix::LightFlags::PortalStrict) != 0u && any(rooms != 0u) && !any((rooms & light.roomFlags) != 0u))
		return 0.0f.xxx;

	outToLight = (VolumePointCamera.xyz + light.positionWS.xyz) - sampleWS;
	outDist = length(outToLight);
	if (!isfinite(outDist) || outDist <= 1e-4f || outDist >= light.radius)
		return 0.0f.xxx;

#if defined(ISL)
	LightLimitFix::Light evalLight = light;
	evalLight.invRadius = rcp(evalLight.radius);
	evalLight.sizeBias = max(isfinite(evalLight.sizeBias) ? evalLight.sizeBias : 0.0f, 1e-4f);
	if (!isfinite(evalLight.fadeZone) || evalLight.fadeZone < 0.0f)
		return 0.0f.xxx;
	const float atten = InverseSquareLighting::GetAttenuation(outDist, evalLight);
	if (atten < 1e-5f)
		return 0.0f.xxx;
#else
	const float factor = saturate(outDist / light.radius);
	if (factor >= 1.0f)
		return 0.0f.xxx;
	const float atten = 1.0f - factor * factor;
#endif

	const float shadowVis = LocalLightReceiver::Shadow(lightIdx, sampleWS, VolumePointShadows, VolumePointShadowMap, GPUParticles_MaterialSampler, VolumePointCounts.w);
	const bool isLinear = (light.lightFlags & LightLimitFix::LightFlags::Linear) != 0u;
	// 0.25x volumetric 4*pi spherical scattering normalization relative to 1/pi surface BRDF.
	return Color::PointLight(light.color.xyz, isLinear) * atten * light.fade * shadowVis * Color::VanillaNormalization() * 0.25f;
}

float3 VolumeGatherSpatialPointLighting(float3 sampleWS, float2 screenUV, float3 cameraPosWS, out float3 dominantPointDirWS, out bool hasPointDir)
{
	dominantPointDirWS = float3(0.0f, 0.0f, 1.0f);
	hasPointDir = false;
	if (VolumePointCounts.x == 0u)
		return 0.0f.xxx;

	const uint4 rooms = LocalLightReceiver::Rooms(sampleWS, VolumePointRooms, VolumePointCounts.y);
	const float3 relPos = sampleWS - cameraPosWS;
	const float3 viewPos = FrameBuffer::WorldToView(relPos);
	uint clusterIndex = 0u;
	const bool hasCluster = all(VolumePointCluster.xyz > 0u) &&
		VolumePointDepth.x > 0.0f && VolumePointDepth.y > VolumePointDepth.x &&
		LightLimitFix::TryGetLogarithmicClusterIndex(screenUV, viewPos.z, VolumePointDepth.x, VolumePointDepth.y, VolumePointCluster.xyz, clusterIndex);

	float3 accum = 0.0f.xxx;
	float3 weightedDir = 0.0f.xxx;
	if (hasCluster) {
		const uint gridCount = VolumePointGrid[clusterIndex].lightCount;
		const uint lightOffset = VolumePointGrid[clusterIndex].offset;
		[loop] for (uint i = 0u; i < gridCount; ++i)
		{
			const uint lightIdx = VolumePointList[lightOffset + i];
			float3 toLight = 0.0f.xxx;
			float dist = 0.0f;
			const float3 contrib = VolumeEvaluateFrozenPointLight(lightIdx, sampleWS, cameraPosWS, rooms, toLight, dist);
			if (any(contrib > 1e-6f)) {
				accum += contrib;
				const float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
				weightedDir += (toLight / dist) * lum;
			}
		}
		// Unclustered tail lights (particle lights / extras beyond VolumePointCluster.w).
		[loop] for (uint j = VolumePointCluster.w; j < VolumePointCounts.x; ++j)
		{
			float3 toLight = 0.0f.xxx;
			float dist = 0.0f;
			const float3 contrib = VolumeEvaluateFrozenPointLight(j, sampleWS, cameraPosWS, rooms, toLight, dist);
			if (any(contrib > 1e-6f)) {
				accum += contrib;
				const float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
				weightedDir += (toLight / dist) * lum;
			}
		}
	} else {
		[loop] for (uint k = 0u; k < min(VolumePointCounts.x, 64u); ++k)
		{
			float3 toLight = 0.0f.xxx;
			float dist = 0.0f;
			const float3 contrib = VolumeEvaluateFrozenPointLight(k, sampleWS, cameraPosWS, rooms, toLight, dist);
			if (any(contrib > 1e-6f)) {
				accum += contrib;
				const float lum = dot(contrib, float3(0.2126f, 0.7152f, 0.0722f));
				weightedDir += (toLight / dist) * lum;
			}
		}
	}

	const float dirLenSq = dot(weightedDir, weightedDir);
	if (dirLenSq > 1e-8f) {
		dominantPointDirWS = weightedDir * rsqrt(dirLenSq);
		hasPointDir = true;
	}
	return accum;
}
#endif

[numthreads(8, 8, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= kFroxelDimX || id.y >= kFroxelDimY || id.z >= kFroxelDimZ)
		return;

	const float4 albedoSigma = froxelAlbedoSigma[id];
	const float sigma = albedoSigma.a;
	if (sigma <= 1e-5f) {
		outLit[id] = 0.0f.xxxx;
		return;
	}
	if (froxelEye.w > 0.5f) {
		const float debugLitWeight = froxelParams[id].w;
		outLit[id] = float4(albedoSigma.rgb * froxelBounce[id].rgb * debugLitWeight, sigma);
		return;
	}

	const float4 emissionSample = froxelEmission[id];
	const float3 emission = emissionSample.rgb;
	const float multiScatter = saturate(emissionSample.a);
	const float4 packedParams = froxelParams[id];
	const float shadowStrength = packedParams.x * 4.0f;
	const float scatteringG = clamp(packedParams.y * 2.0f - 1.0f, -0.85f, 0.85f);
	const float aoStrength = packedParams.z * 4.0f;
	const float litWeight = packedParams.w;

	if (litWeight <= 1e-4f) {
		outLit[id] = float4(albedoSigma.rgb + emission, sigma);
		return;
	}

	const float2 screenUV = (float2(id.xy) + 0.5f) / float2(kFroxelDimX, kFroxelDimY);
	float3 ray = 0.0f.xxx;
	float nearT = 0.0f;
	bool reverseDepth = false;
	if (!FroxelRayFromUV(screenUV, ray, nearT, reverseDepth)) {
		outLit[id] = float4(albedoSigma.rgb + emission, sigma);
		return;
	}

	const float tNear = max(froxelDepthRange.z, nearT);
	const float tFar = max(froxelDepthRange.w, tNear + 1.0f);
	const float t = FroxelSliceDepth((float(id.z) + 0.5f) / float(kFroxelDimZ), tNear, tFar);
	const float sliceT0 = FroxelSliceDepth(float(id.z) / float(kFroxelDimZ), tNear, tFar);
	const float sliceT1 = FroxelSliceDepth(float(id.z + 1u) / float(kFroxelDimZ), tNear, tFar);
	const float sliceDt = max(sliceT1 - sliceT0, 1.0f);
	const float cloudScale = max(froxelScale[id], sliceDt);
	const float3 posWS = froxelEye.xyz + ray * t;

	const float2 pixelCoord = screenUV * froxelViewport.zw + froxelViewport.xy;
	const ParticleLightingTerms terms = GPUParticles_GatherLightingTerms(posWS, froxelEye.xyz, pixelCoord, 1.0f);

	float3 pointLight = 0.0f.xxx;
	float3 dominantPointDirWS = float3(0.0f, 0.0f, 1.0f);
	bool hasPointDir = false;
#if defined(LIGHT_LIMIT_FIX)
	pointLight = VolumeGatherSpatialPointLighting(posWS, screenUV, froxelEye.xyz, dominantPointDirWS, hasPointDir);
#endif

	const float3 dirLight = terms.directional * GPUParticles_ShadowFactor(terms);
	const float3 ambBase = terms.ambient * terms.probeVisibility + froxelBounce[id].rgb;

	float3 lightDirWS = float3(0.0f, 0.0f, 1.0f);
	const float3 rawLightDir = SharedData::DirLightDirection.xyz;
	const float dirLenSq = dot(rawLightDir, rawLightDir);
	if (dirLenSq > 1e-6f)
		lightDirWS = rawLightDir * rsqrt(dirLenSq);

	const float cosTheta = dot(ray, lightDirWS);
	const float hgFwd = VolumeHenyeyGreenstein(cosTheta, scatteringG);
	const float hgBack = VolumeHenyeyGreenstein(cosTheta, -0.2f * scatteringG);
	// terms.directional already includes 1/pi surface normalization; multiply by pi * HG for 1/(4*pi) volumetric scattering.
	const float phase = 3.14159265f * lerp(hgBack, hgFwd, 0.75f);

	// Scale-adaptive cross-cloud froxel self-shadowing (dimensionless cloud-scale fractions guarded by slice thickness).
	const float sd1 = max(sliceDt, 0.06f * cloudScale);
	const float sd2 = max(2.0f * sliceDt, 0.16f * cloudScale);
	const float sd3 = max(3.5f * sliceDt, 0.34f * cloudScale);
	const float sw1 = sd1;
	const float sw2 = sd2 - sd1;
	const float sw3 = sd3 - sd2;

	float dirTrans = 1.0f;
	if (shadowStrength > 0.0f && any(dirLight > 1e-5f)) {
		const float s1 = SampleFroxelSigmaWS(posWS + lightDirWS * sd1, tNear, tFar);
		const float s2 = SampleFroxelSigmaWS(posWS + lightDirWS * sd2, tNear, tFar);
		const float s3 = SampleFroxelSigmaWS(posWS + lightDirWS * sd3, tNear, tFar);
		const float lightTau = (s1 * sw1 + s2 * sw2 + s3 * sw3) * shadowStrength;
		dirTrans = max(exp(-lightTau), multiScatter * exp(-0.25f * lightTau));
	}

	float pointTrans = 1.0f;
	if (hasPointDir && shadowStrength > 0.0f && any(pointLight > 1e-5f)) {
		const float p1 = SampleFroxelSigmaWS(posWS + dominantPointDirWS * sd1, tNear, tFar);
		const float p2 = SampleFroxelSigmaWS(posWS + dominantPointDirWS * sd2, tNear, tFar);
		const float p3 = SampleFroxelSigmaWS(posWS + dominantPointDirWS * sd3, tNear, tFar);
		const float pointTau = (p1 * sw1 + p2 * sw2 + p3 * sw3) * shadowStrength;
		pointTrans = max(exp(-pointTau), multiScatter * exp(-0.25f * pointTau));
	}

	// Scale-adaptive 2-tap upward Volume AO in shared froxel space + unified dual-octave multi-scattering.
	float ambTrans = 1.0f;
	if (aoStrength > 0.0f) {
		const float a1 = max(sliceDt, 0.08f * cloudScale);
		const float a2 = max(2.5f * sliceDt, 0.24f * cloudScale);
		const float u1 = SampleFroxelSigmaWS(posWS + float3(0.0f, 0.0f, a1), tNear, tFar);
		const float u2 = SampleFroxelSigmaWS(posWS + float3(0.0f, 0.0f, a2), tNear, tFar);
		const float ambTau = (sigma * (0.5f * a1) + u1 * (0.5f * a2) + u2 * (a2 - a1)) * aoStrength;
		ambTrans = max(exp(-ambTau), multiScatter * exp(-0.25f * ambTau));
	}

	const float3 stepLighting = ambBase * ambTrans + pointLight * pointTrans + dirLight * dirTrans * phase;
	const float3 litAlbedoSigma = albedoSigma.rgb * lerp(1.0f.xxx, stepLighting, litWeight);
	outLit[id] = float4(litAlbedoSigma + emission, sigma);
}
