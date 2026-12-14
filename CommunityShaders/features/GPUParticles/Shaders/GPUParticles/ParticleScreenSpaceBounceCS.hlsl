// Reuses Screen Space GI's prefiltered depth/radiance/normal pyramids and SSGICB
// settings, without invoking single-hemisphere CalculateGI or temporal noise.
#include "Common/Color.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "Common/Math.hlsli"
#include "ScreenSpaceGI/common.hlsli"
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/InstancePose.hlsli"

Texture2D<float> srcWorkingDepth : register(t0);
Texture2D<float3> srcRadiance : register(t2);
Texture2D<float2> srcNormal : register(t8);

#ifdef GPUPARTICLES_BOUNCE_FROXEL
#include "GPUParticles/VolumeFroxelCommon.hlsli"
Texture3D<float4> GPUParticles_FroxelAlbedoSigma : register(t9);
RWTexture3D<float4> GPUParticles_FroxelBounceOut : register(u5);
#elif defined(GPUPARTICLES_BOUNCE_RIBBON)
#include "GPUParticles/Ribbon.hlsli"
StructuredBuffer<RibbonEndpoint> GPUParticles_BouncePositions : register(t9);
StructuredBuffer<RibbonEmitterData> GPUParticles_BounceRibbonEmitters : register(t12);
#else
StructuredBuffer<ParticleData> GPUParticles_BouncePositions : register(t9);
StructuredBuffer<GPUParticles_InstancePose> GPUParticles_InstancePoses : register(t13);
#endif

// Matches both the legacy center RGB/unused word and the Ribbon RGB/epoch transport.
struct GPUParticlesBounceResult
{
	float3 irradiance;
	uint epoch;
};
StructuredBuffer<GPUParticlesBounceResult> GPUParticles_BounceDirect : register(t10);
StructuredBuffer<EmitterRenderData> GPUParticles_BounceEmitters : register(t11);
RWStructuredBuffer<GPUParticlesBounceResult> GPUParticles_BounceResults : register(u5);

cbuffer GPUParticlesScreenSpaceBounceCB : register(b0)
{
	uint GPUParticles_BounceCount;
	uint GPUParticles_BounceHasDirect;
	uint GPUParticles_BounceFrame;
	uint GPUParticles_BouncePadding;
};

float3 GPUParticles_SampleScreenSpaceBounce(float3 absolutePosition)
{
	// b12 is a private copy of the SSGI pass's camera, not the late draw's b12.
	const float3 view = mul(FrameBuffer::CameraView, float4(absolutePosition - FrameBuffer::CameraPosAdjust.xyz, 1)).xyz;
	const float4 clip = mul(FrameBuffer::CameraProj, float4(view, 1));
	if (!all(isfinite(clip)) || !(clip.w > 0 && view.z > FP_Z && view.z < DepthFadeRange.y) || clip.z < 0 || clip.z > clip.w)
		return 0;

	const float2 uv = clip.xy / clip.w * float2(0.5f, -0.5f) + 0.5f;
	if (any(uv < 0) || any(uv >= 1) || any(OUT_FRAME_DIM < 1))
		return 0;

	const float giRadiusWS = GIRadius * EffectRadius;
	if (!isfinite(giRadiusWS) || giRadiusWS <= 1e-4f)
		return 0;

	const float2 frameScale = FrameDim * RcpTexDim;
	const float3 centerViewPos = ScreenToViewPosition(uv, view.z);
	const float pixelSizeWS = abs(view.z * NDCToViewMul.x * RCP_OUT_FRAME_DIM.x);
	const float screenspaceRadius = max(MinScreenRadius, giRadiusWS / max(pixelSizeWS, 1e-5f));
	const float minS = 1.3f / max(screenspaceRadius, 1e-5f);

	const float rcpNumSlices = rcp((float)NumSlices);
	const float rcpNumSteps = rcp((float)NumSteps);
	const float giRadiusSq = giRadiusWS * giRadiusWS;

	float3 accumRadiance = 0.0f.xxx;

	for (uint slice = 0; slice < NumSlices; ++slice) {
		[unroll] for (int sideSign = -1; sideSign <= 1; sideSign += 2)
		{
			[loop] for (uint step = 0; step < NumSteps; ++step)
			{
				// Deterministic golden-ratio phase per step avoids both temporal flicker and radial spokes.
				const float stepPhase = frac((float(step) + 0.5f) * 0.61803398875f);
				const float phi = (Math::PI * rcpNumSlices) * (float(slice) + stepPhase);
				float sinPhi = 0.0f, cosPhi = 0.0f;
				sincos(phi, sinPhi, cosPhi);

				const float u = (float(step) + 0.5f) * rcpNumSteps;
				const float s = u * u + minS;
				if (s > 1.0f)
					continue;

				const float pxDist = s * screenspaceRadius;
				const float2 dir2D = float2(cosPhi, -sinPhi) * float(sideSign);
				const float2 sampleUV = uv + dir2D * pxDist * RCP_OUT_FRAME_DIM;
				if (any(sampleUV <= 0.0f) || any(sampleUV >= 1.0f))
					continue;

				const float radMip = clamp(log2(max(pxDist, 1.0f)) - 2.0f, 0.0f, 4.0f);
				const float depthMip = clamp(float(RES_MIP) + radMip, float(RES_MIP), 4.0f);

				const float sz = srcWorkingDepth.SampleLevel(samplerPointClamp, sampleUV * frameScale, depthMip);
				if (!isfinite(sz) || sz <= FP_Z || sz >= DepthFadeRange.y)
					continue;

				const float3 samplePos = ScreenToViewPosition(sampleUV, sz);
				const float3 sampleDelta = samplePos - centerViewPos;
				const float distSq = dot(sampleDelta, sampleDelta);
				if (!isfinite(distSq) || distSq <= 1e-4f || distSq >= giRadiusSq)
					continue;

				const float dist = sqrt(distSq);
				const float2 radUV = min(sampleUV * OUT_FRAME_SCALE, max(0.0f.xx, OUT_FRAME_SCALE - 0.5f * RcpTexDim * exp2(radMip)));
				float3 normalSample = GBuffer::DecodeNormal(srcNormal.SampleLevel(samplerPointClamp, radUV, radMip));
				if (dot(samplePos, normalSample) > 0.0f)
					normalSample = -normalSample;

				// Only accept energy from surfaces facing toward the particle (Euclidean, no camera-facing particle normal).
				const float frontFace = saturate(-dot(normalSample, sampleDelta / dist));
				if (frontFace <= 0.0f)
					continue;

				const float t = saturate(dist / giRadiusWS);
				const float distWeight = (1.0f - t) * (1.0f - t);
				const float3 sampleRad = max(0.0f.xxx, srcRadiance.SampleLevel(samplerLinearClamp, radUV, radMip).rgb);
				accumRadiance += sampleRad * (frontFace * distWeight);
			}
		}
	}

	const float3 rawBounce = accumRadiance / max(1.0f, float(2u * NumSlices * NumSteps));
	const float depthFade = saturate((view.z - DepthFadeRange.x) * DepthFadeScaleConst);
	const float3 yCoCg = Color::RGBToYCoCg(rawBounce);
	const float3 bounce = max(0.0f.xxx, Color::YCoCgToRGB(float3(yCoCg.x, yCoCg.yz * GISaturation)) * (1.0f - depthFade));
	return all(isfinite(bounce)) ? bounce : 0.0f.xxx;
}

#ifdef GPUPARTICLES_BOUNCE_FROXEL
[numthreads(8, 8, 4)]
void GatherParticleScreenSpaceBounce(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= kFroxelDimX || id.y >= kFroxelDimY || id.z >= kFroxelDimZ)
		return;
	if (GPUParticles_FroxelAlbedoSigma[id].a <= 1e-5f) {
		GPUParticles_FroxelBounceOut[id] = 0.0f.xxxx;
		return;
	}
	float3 bounce = 0.0f.xxx;
	if (FrameIndex == GPUParticles_BounceFrame && NumSlices >= 1 && NumSlices <= 10 && NumSteps >= 1 && NumSteps <= 20 &&
		GIRadius > 0 && EffectRadius > 0) {
		const float2 screenUV = (float2(id.xy) + 0.5f) / float2(kFroxelDimX, kFroxelDimY);
		float3 ray = 0.0f.xxx;
		float nearT = 0.0f;
		bool reverseDepth = false;
		if (FroxelRayFromUV(screenUV, ray, nearT, reverseDepth)) {
			const float tNear = max(froxelDepthRange.z, nearT);
			const float tFar = max(froxelDepthRange.w, tNear + 1.0f);
			const float t = FroxelSliceDepth((float(id.z) + 0.5f) / float(kFroxelDimZ), tNear, tFar);
			bounce = GPUParticles_SampleScreenSpaceBounce(froxelEye.xyz + ray * t);
		}
	}
	GPUParticles_FroxelBounceOut[id] = float4(bounce, 0.0f);
}
#else
bool GPUParticles_BounceEmitterLit(uint emitterIndex, uint slot, bool endpoint)
{
	uint count, stride;
	GPUParticles_BounceEmitters.GetDimensions(count, stride);
	if (emitterIndex >= count)
		return false;
	const EmitterRenderData material = GPUParticles_BounceEmitters[emitterIndex];
	return material.slotParams.y == emitterIndex && material.lightParams.x > 0 &&
		(endpoint || (slot >= material.slotParams.z && slot - material.slotParams.z < material.slotParams.w));
}

[numthreads(64, 1, 1)]
void GatherParticleScreenSpaceBounce(uint3 id : SV_DispatchThreadID)
{
	// Same bounded dispatch geometry as the existing center point-light pass.
	const uint slot = id.x + id.y * (1024u * 64u);
	uint capacity, stride, outputCount;
	GPUParticles_BouncePositions.GetDimensions(capacity, stride);
	GPUParticles_BounceResults.GetDimensions(outputCount, stride);
	if (slot >= min(GPUParticles_BounceCount, min(capacity, outputCount)))
		return;

	GPUParticlesBounceResult result = (GPUParticlesBounceResult)0;
	[branch] if (GPUParticles_BounceHasDirect != 0) {
		uint directCount;
		GPUParticles_BounceDirect.GetDimensions(directCount, stride);
		if (slot < directCount) {
			const GPUParticlesBounceResult direct = GPUParticles_BounceDirect[slot];
#ifdef GPUPARTICLES_BOUNCE_RIBBON
			if (direct.epoch == GPUParticles_BounceFrame)
#endif
				result.irradiance = direct.irradiance;
		}
	}

	// The same b1 supplies quality, sample coordinates and view bounds.
	if (FrameIndex == GPUParticles_BounceFrame && NumSlices >= 1 && NumSlices <= 10 && NumSteps >= 1 && NumSteps <= 20 &&
		GIRadius > 0 && EffectRadius > 0) {
		float3 bounce = 0;
#ifdef GPUPARTICLES_BOUNCE_RIBBON
		const RibbonEndpoint endpoint = GPUParticles_BouncePositions[slot];
		uint emitterCount;
		GPUParticles_BounceRibbonEmitters.GetDimensions(emitterCount, stride);
		if (endpoint.valid == 1 && endpoint.emitterDense < emitterCount) {
			const RibbonEmitterData ribbon = GPUParticles_BounceRibbonEmitters[endpoint.emitterDense];
			if ((ribbon.publication.w & 1u) != 0 && ribbon.publication.x == GPUParticles_BounceFrame &&
				((ribbon.publication.w >> 2) & 0x3ffffu) == endpoint.emitterDense && ribbon.mode.x <= 1 &&
				slot >= ribbon.render.x && slot - ribbon.render.x < ribbon.ranges.y + (ribbon.mode.x == 0 ? 1u : 0u) &&
				GPUParticles_BounceEmitterLit(ribbon.render.w, slot, true))
				bounce = GPUParticles_SampleScreenSpaceBounce(endpoint.position);
		}
#else
		const ParticleData particle = GPUParticles_BouncePositions[slot];
		if (particle.maxLife > 0 && particle.life < particle.maxLife && particle.size > 0 &&
			GPUParticles_BounceEmitterLit(particle.emitterIndex, slot, false)) {
			float3 bounceWorldPos = particle.position;
			GPUParticles_InstancePose pose;
			if (GPUParticles_LoadLocalPose(particle.emitterIndex, GPUParticles_InstancePoses, pose))
				bounceWorldPos = GPUParticles_TransformPointToWorld(bounceWorldPos, pose);
			bounce = GPUParticles_SampleScreenSpaceBounce(bounceWorldPos);
		}
#endif
		const float3 sum = (GPUParticles_BouncePadding != 0u) ? bounce : (result.irradiance + bounce);
		if (all(isfinite(sum)))
			result.irradiance = sum;
	}
#ifdef GPUPARTICLES_BOUNCE_RIBBON
	result.epoch = GPUParticles_BounceFrame;
#endif
	GPUParticles_BounceResults[slot] = result;
}
#endif
