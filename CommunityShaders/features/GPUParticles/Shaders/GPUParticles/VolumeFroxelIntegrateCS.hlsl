#include "GPUParticles/VolumeFroxelCommon.hlsli"

Texture3D<float4> froxelLit : register(t0);
RWTexture3D<float4> outIntegrated : register(u0);

#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
Texture3D<float4> froxelVelocity : register(t1);
RWTexture3D<float4> outIntegratedMotion : register(u1);
#endif

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= kFroxelDimX || id.y >= kFroxelDimY)
		return;

	const float tNear = max(froxelDepthRange.z, 1e-3f);
	const float tFar = max(froxelDepthRange.w, tNear + 1.0f);

	float3 accumRadiance = 0.0f.xxx;
	float transmittance = 1.0f;
	float prevT = tNear;
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
	float3 weightedVel = 0.0f.xxx;
	float weightedDepth = 0.0f;
	float motionWeight = 0.0f;
#endif

	[loop] for (uint z = 0u; z < kFroxelDimZ; ++z)
	{
		const float nextT = FroxelSliceDepth(float(z + 1u) / float(kFroxelDimZ), tNear, tFar);
		const float dt = max(nextT - prevT, 1e-4f);
		const float tMid = 0.5f * (prevT + nextT);
		prevT = nextT;

		const float4 slice = froxelLit[uint3(id.xy, z)];
		const float sigma = max(0.0f, slice.a);
		if (sigma > 1e-6f) {
			const float segTau = sigma * dt;
			const float segTrans = exp(-segTau);
			const float segAlpha = 1.0f - segTrans;
			const float3 intScat = (segTau < 0.01f)
				? (slice.rgb * dt * (1.0f - 0.5f * segTau))
				: (slice.rgb * (segAlpha / sigma));
			accumRadiance += transmittance * intScat;
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
			const float4 velSample = froxelVelocity[uint3(id.xy, z)];
			if (velSample.w > 0.5f && segAlpha > 0.0f) {
				const float segWeight = transmittance * segAlpha;
				weightedVel += velSample.xyz * segWeight;
				weightedDepth += tMid * segWeight;
				motionWeight += segWeight;
			}
#endif
			transmittance *= segTrans;
		}

		outIntegrated[uint3(id.xy, z)] = float4(accumRadiance, transmittance);
#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1
		outIntegratedMotion[uint3(id.xy, z)] = motionWeight > 1e-5f
			? float4(weightedVel / motionWeight, weightedDepth / motionWeight)
			: 0.0f.xxxx;
#endif
	}
}
