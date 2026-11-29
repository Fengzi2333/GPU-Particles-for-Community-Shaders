#include "Common/SharedData.hlsli"
#include "Common/Color.hlsli"
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/VolumeCommon.hlsli"
#include "GPUParticles/VolumeFroxelCommon.hlsli"
#define GPUPARTICLES_MATERIAL_SAMPLE(tex, coordinates) tex.SampleLevel(GPUParticles_MaterialSampler, coordinates, 0)
#include "GPUParticles/MaterialInputs.hlsli"
#include "GPUParticles/VolumeDensity.hlsli"
SamplerState SampColorSampler : register(s0);
#include "GPUParticles/ParticleSceneFog.hlsli"

struct VolumeShadingParams
{
	float4 lightingParams; // x = shadowStrength, y = scatteringG, z = ambientOcclusion, w = maxSteps
	float4 extraParams;
};

StructuredBuffer<ParticleData> volumeParticles : register(t0);
StructuredBuffer<EmitterRenderData> emitterRenderData : register(t1);
StructuredBuffer<GPUParticlesVolumeMetadata> volumeMetadata : register(t2);
Texture3D<float> volumeDensity : register(t3);
StructuredBuffer<uint4> froxelInstances : register(t4); // x = metaIdx, y = slot
StructuredBuffer<VolumeShadingParams> volumeShading : register(t5);
Texture2DArray<float4> volumePreparedTextures : register(t16);

RWTexture3D<float4> outAlbedoSigma : register(u0);
RWTexture3D<float4> outEmission : register(u1);
RWTexture3D<float4> outParams : register(u2);
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
RWTexture3D<float4> outVelocity : register(u3);
#endif
RWTexture3D<float> outScale : register(u4);

[numthreads(8, 8, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= kFroxelDimX || id.y >= kFroxelDimY || id.z >= kFroxelDimZ)
		return;

	const float2 screenUV = (float2(id.xy) + 0.5f) / float2(kFroxelDimX, kFroxelDimY);
	float3 ray = 0.0f.xxx;
	float nearT = 0.0f;
	bool reverseDepth = false;
	if (!FroxelRayFromUV(screenUV, ray, nearT, reverseDepth) || froxelControl.x == 0u) {
		outAlbedoSigma[id] = 0.0f.xxxx;
		outEmission[id] = 0.0f.xxxx;
		outParams[id] = float4(0.25f, 0.5f, 0.25f, 0.0f);
		outScale[id] = 0.0f;
		return;
	}

	const float tNear = max(froxelDepthRange.z, nearT);
	const float tFar = max(froxelDepthRange.w, tNear + 1.0f);

	float3 accumAlbedoSigma = 0.0f.xxx;
	float accumSigma = 0.0f;
	float3 accumEmission = 0.0f.xxx;
	float accumShadow = 0.0f;
	float accumG = 0.0f;
	float accumAO = 0.0f;
	float accumLit = 0.0f;
	float accumMultiScatter = 0.0f;
	float accumScale = 0.0f;
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
	float3 accumVelSigma = 0.0f.xxx;
#endif

	uint shadingCount = 0u, shadingStride = 0u;
	volumeShading.GetDimensions(shadingCount, shadingStride);

	const uint instCount = froxelControl.x;
	// Deterministic 2-tap slice supersampling (0.25 & 0.75) eliminates temporal noise jumping and ghosting.
	[loop] for (uint tap = 0u; tap < 2u; ++tap)
	{
		const float zNorm = (float(id.z) + (tap == 0u ? 0.25f : 0.75f)) / float(kFroxelDimZ);
		const float t = FroxelSliceDepth(zNorm, tNear, tFar);
		const float3 posWS = froxelEye.xyz + ray * t;

		float fogTransmittance = 1.0f;
		if (SharedData::exponentialHeightFogSettings.enabled)
			fogTransmittance = GPUParticles_SceneFogTransmittance(posWS - froxelEye.xyz, froxelEye.xyz);

		[loop] for (uint i = 0u; i < instCount; ++i)
		{
			const uint2 info = froxelInstances[i].xy;
			const uint metaIdx = info.x;
			const uint slot = info.y;

			const ParticleData p = volumeParticles[slot];
			if (p.maxLife <= 0.0f || p.life >= p.maxLife || p.life < 0.0f)
				continue;

			const GPUParticlesVolumeMetadata m = volumeMetadata[metaIdx];
			const EmitterRenderData r = emitterRenderData[m.slots.z];
			const float L = GPUParticles_SampleCurve4(r.sizeKeys, p.life / p.maxLife).x * p.size;
			if (!(L > 0.0f) || !GPUParticles_VolumeFinite(L))
				continue;

			const float3 delta = posWS - p.position;
			if (dot(delta, delta) > 0.80f * L * L)
				continue;

			const float3 uvw = GPUParticles_VolumeUVW(posWS, p, L, m);
			if (any(uvw <= 0.0f.xxx) || any(uvw >= 1.0f.xxx))
				continue;

			const float minEdgeDist = min(min(min(uvw.x, 1.0f - uvw.x), min(uvw.y, 1.0f - uvw.y)), min(uvw.z, 1.0f - uvw.z));
			const float edgeFade = smoothstep(0.0f, 0.06f, minEdgeDist);
			const float density = max(0.0f, volumeDensity.SampleLevel(GPUParticles_MaterialSampler, GPUParticles_VolumeAtlasUVW(uvw, m), 0)) * edgeFade;
			if (density <= 1e-4f)
				continue;

			float4 tint = GPUParticles_SampleCurve4(r.colorKeys, p.life / p.maxLife);
			tint.rgb *= p.color;
			const float tintAlpha = saturate(tint.a);

			float4 prepared = 0.0f.xxxx;
			if (r.slotParams.x != 0xFFFFFFFFu)
				prepared = volumePreparedTextures.SampleLevel(GPUParticles_MaterialSampler, float3(uvw.xy * r.uvScale.xy, r.slotParams.x), 0);

			const GPUParticlesMaterialInputs material = GPUParticles_SampleMaterial(
				r.materialBaseOpacity, r.materialEmission, r.materialParams.x,
				r.materialTextureIndices, uvw.xy, tint, froxelControl.z != 0u,
				uint(r.materialParams.y), prepared);

			const float displayWeight = saturate(material.opacity) * fogTransmittance;
			const float sigma = GPUParticles_PhysicalVolumeSigma(density, material, tintAlpha, L) * displayWeight;
			if (sigma <= 1e-6f)
				continue;

			const float3 albedo = Color::Diffuse(max(material.baseColor, 0.0f.xxx));
			const float3 emission = material.emission * (density * tintAlpha * displayWeight / L);

			float4 sp = float4(1.0f, 0.45f, 1.0f, 48.0f);
			float multiScatter = 0.25f;
			if (metaIdx < shadingCount && shadingStride == 32u) {
				sp = volumeShading[metaIdx].lightingParams;
				multiScatter = saturate(volumeShading[metaIdx].extraParams.x);
			}

			accumAlbedoSigma += albedo * sigma;
			accumSigma += sigma;
			accumEmission += emission;
			accumShadow += max(sp.x, 0.0f) * sigma;
			accumG += clamp(sp.y, -0.85f, 0.85f) * sigma;
			accumAO += max(sp.z, 0.0f) * sigma;
			accumLit += saturate(r.lightParams.x) * sigma;
			accumMultiScatter += multiScatter * sigma;
			accumScale += L * sigma;
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
			accumVelSigma += p.velocity * sigma;
#endif
		}
	}

	accumAlbedoSigma *= 0.5f;
	accumSigma *= 0.5f;
	accumEmission *= 0.5f;

	outAlbedoSigma[id] = float4(accumAlbedoSigma, accumSigma);
	if (accumSigma > 1e-6f) {
		const float invSigma = 1.0f / (accumSigma * 2.0f);
		outEmission[id] = float4(accumEmission, saturate(accumMultiScatter * invSigma));
		outParams[id] = float4(
			saturate((accumShadow * invSigma) * 0.25f),
			saturate((accumG * invSigma) * 0.5f + 0.5f),
			saturate((accumAO * invSigma) * 0.25f),
			saturate(accumLit * invSigma));
		outScale[id] = accumScale * invSigma;
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
		outVelocity[id] = float4(accumVelSigma * invSigma, 1.0f);
#endif
	} else {
		outEmission[id] = 0.0f.xxxx;
		outParams[id] = float4(0.25f, 0.5f, 0.25f, 0.0f);
		outScale[id] = 0.0f;
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
		outVelocity[id] = 0.0f.xxxx;
#endif
	}
}
