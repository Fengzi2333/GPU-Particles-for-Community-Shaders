#ifndef GPUPARTICLES_VOLUME_FROXEL_COMMON
#define GPUPARTICLES_VOLUME_FROXEL_COMMON

#include "GPUParticles/VolumeIntegration.hlsli"

static const uint kFroxelDimX = 160u;
static const uint kFroxelDimY = 90u;
static const uint kFroxelDimZ = 64u;

cbuffer VolumeFroxelCB : register(b2)
{
	row_major float4x4 froxelInverseClip;
	row_major float4x4 froxelViewProj;
	float4 froxelEye;
	float4 froxelViewport;
	float4 froxelDepthRange; // x = MinDepth, y = MaxDepth, z = tNear, w = tFar
	uint4 froxelControl;     // x = instanceCount, y = validDepth, z = useTextureColor, w = frameCount
	uint4 froxelFlags;       // x = receiveParticleLights (1=All, 2=Off), y/z/w = reserved
};

float FroxelSliceDepth(float zNorm, float tNear, float tFar)
{
	const float ratio = max(tFar / max(tNear, 1e-3f), 1.0001f);
	return tNear * pow(ratio, saturate(zNorm));
}

float FroxelDepthToSliceNorm(float dist, float tNear, float tFar)
{
	const float ratio = max(tFar / max(tNear, 1e-3f), 1.0001f);
	const float clamped = clamp(dist, tNear, tFar);
	return saturate(log(clamped / tNear) / log(ratio));
}

bool FroxelRayFromUV(float2 screenUV, out float3 ray, out float nearT, out bool reverseDepth)
{
	const float2 ndc = screenUV * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
	const float4 endpoint0 = mul(float4(ndc, 0.0f, 1.0f), froxelInverseClip);
	const float4 endpoint1 = mul(float4(ndc, 1.0f, 1.0f), froxelInverseClip);
	const float distance0 = endpoint0.w != 0.0f ? length(endpoint0.xyz / endpoint0.w) : 3.402823466e38f;
	const float distance1 = endpoint1.w != 0.0f ? length(endpoint1.xyz / endpoint1.w) : 3.402823466e38f;
	reverseDepth = distance0 > distance1;
	const float4 farPoint = reverseDepth ? endpoint0 : endpoint1;
	const float4 nearPoint = reverseDepth ? endpoint1 : endpoint0;
	ray = normalize(farPoint.w != 0.0f ? farPoint.xyz / farPoint.w : farPoint.xyz);
	nearT = nearPoint.w != 0.0f ? max(0.0f, dot(nearPoint.xyz / nearPoint.w, ray)) : 0.0f;
	return GPUParticles_VolumeFinite(ray) && nearPoint.w != 0.0f;
}

float3 FroxelUnproject(float2 ndc, float z)
{
	const float4 p = mul(float4(ndc, z, 1.0f), froxelInverseClip);
	return p.xyz / p.w + froxelEye.xyz;
}

bool FroxelWorldToUVW(float3 worldPos, float3 eyePos, float4x4 viewProj, float tNear, float tFar, out float3 uvw)
{
	uvw = 0.0f.xxx;
	const float3 relWorld = worldPos - eyePos;
	const float4 clip = mul(viewProj, float4(relWorld, 1.0f));
	if (clip.w <= 1e-4f)
		return false;
	const float2 ndc = clip.xy / clip.w;
	const float2 uv = ndc * float2(0.5f, -0.5f) + 0.5f;
	if (any(uv < 0.0f.xx) || any(uv > 1.0f.xx))
		return false;
	const float dist = length(relWorld);
	if (dist < tNear || dist > tFar)
		return false;
	uvw = float3(uv, FroxelDepthToSliceNorm(dist, tNear, tFar));
	return true;
}

float FroxelIGN(float2 pixelXY, uint frameCount)
{
	const float framePhase = float(frameCount & 63u) * 5.588238f;
	return frac(52.9829189f * frac(dot(pixelXY + framePhase, float2(0.06711056f, 0.00583715f))));
}

#endif
