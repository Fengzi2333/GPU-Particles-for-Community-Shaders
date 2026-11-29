#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/VolumeFroxelCommon.hlsli"

#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1 && !defined(GPUPARTICLES_CLIP_PROBE)
#define GPUPARTICLES_VOLUME_MOTION
#include "GPUParticles/ParticleMotion.hlsli"
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Flags;
};
Texture3D<float4> froxelMotion : register(t1);
#endif

SamplerState GPUParticles_MaterialSampler : register(s1);
Texture3D<float4> froxelIntegrated : register(t0);
Texture2D<float> volumeDepth : register(t17);

float4 GPUParticles_ApplyFroxel(float4 svPosition
#ifdef GPUPARTICLES_VOLUME_MOTION
	, out float3 motionPosWS, out float3 motionVelWS, out bool motionValid
#endif
)
{
#ifdef GPUPARTICLES_VOLUME_MOTION
	motionPosWS = 0.0f.xxx;
	motionVelWS = 0.0f.xxx;
	motionValid = false;
#endif
	const float2 screenUV = (svPosition.xy - froxelViewport.xy) / froxelViewport.zw;
	if (any(screenUV < 0.0f.xx) || any(screenUV > 1.0f.xx))
		return 0.0f.xxxx;

	float3 ray = 0.0f.xxx;
	float nearT = 0.0f;
	bool reverseDepth = false;
	if (!FroxelRayFromUV(screenUV, ray, nearT, reverseDepth))
		return 0.0f.xxxx;

	const float tNear = max(froxelDepthRange.z, nearT);
	const float tFar = max(froxelDepthRange.w, tNear + 1.0f);
	float depthT = tFar;

	if (froxelControl.y != 0u) {
		uint width = 0u, height = 0u;
		volumeDepth.GetDimensions(width, height);
		const int2 pixel = int2(svPosition.xy);
		if (any(pixel < 0) || pixel.x >= int(width) || pixel.y >= int(height)) {
			return 0.0f.xxxx;
		}
		const float z = (volumeDepth.Load(int3(pixel, 0)) - froxelDepthRange.x) / (froxelDepthRange.y - froxelDepthRange.x);
		if (!GPUParticles_VolumeFinite(z) || z < 0.0f || z > 1.0f)
			return 0.0f.xxxx;
		if (z != (reverseDepth ? 0.0f : 1.0f)) {
			const float2 ndc = screenUV * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
			depthT = max(0.0f, dot(FroxelUnproject(ndc, z) - froxelEye.xyz, ray));
		}
	}

	if (depthT <= tNear)
		return 0.0f.xxxx;

	const float sliceF = FroxelDepthToSliceNorm(depthT, tNear, tFar);
	const float nearRamp = saturate(sliceF * float(kFroxelDimZ));
	const float w = saturate((sliceF * float(kFroxelDimZ) - 0.5f) / float(kFroxelDimZ));
	const float4 integrated = froxelIntegrated.SampleLevel(GPUParticles_MaterialSampler, float3(screenUV, w), 0);
	const float alpha = saturate(1.0f - integrated.a) * nearRamp;
#ifdef GPUPARTICLES_VOLUME_MOTION
	if (alpha > 1e-4f) {
		const float4 m = froxelMotion.SampleLevel(GPUParticles_MaterialSampler, float3(screenUV, w), 0);
		if (m.w > 0.0f && GPUParticles_VolumeFinite(m.xyz) && GPUParticles_VolumeFinite(m.w)) {
			motionPosWS = froxelEye.xyz + ray * m.w;
			motionVelWS = m.xyz;
			motionValid = true;
		}
	}
#endif
	return float4(integrated.rgb * nearRamp, alpha);
}

#ifdef GPUPARTICLES_VOLUME_MOTION
GPUParticles_MotionTargets main(float4 position : SV_POSITION)
{
	const bool motionEnabled = (GPUParticles_Flags & GPUParticles_MotionDrawFlag) != 0u;
	float3 motionPosWS = 0.0f.xxx;
	float3 motionVelWS = 0.0f.xxx;
	bool motionValid = false;
	const float4 color = GPUParticles_ApplyFroxel(position, motionPosWS, motionVelWS, motionValid);
	return GPUParticles_ApplyMotion(color, motionPosWS, froxelEye.xyz,
		GPUParticles_MotionDisplacement(motionVelWS, GPUParticles_DeltaTimeAndTime.x), motionEnabled && motionValid);
}
#else
float4 main(float4 position : SV_POSITION) : SV_TARGET
{
	return GPUParticles_ApplyFroxel(position);
}
#endif
