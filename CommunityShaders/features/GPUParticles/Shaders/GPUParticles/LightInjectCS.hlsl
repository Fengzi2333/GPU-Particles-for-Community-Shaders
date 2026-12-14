#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/ParticleSceneLightContract.hlsli"
#include "GPUParticles/InstancePose.hlsli"
#include "LightLimitFix/Common.hlsli"

// GPU-only per-particle clustered light injection (F3 Phase 2).
// Reads Early-simulated ParticleData, applies frustum/distance/life culling
// and color/size curves, and appends Light entries into LightLimitFix::lights.

struct SceneLightEmitterEntry
{
	uint4 range;              // x = slotBase, y = quota, z = stride, w = workOffset
	uint4 countsAndFlags;     // x = workCount, y = flags (bit0: InverseSquare, bit1: FadeInOut, bit2: UseColorCurve), z = emitChannelMask (8-bit)
	float4 colorAndIntensity; // rgb = baseEmissive * tint, w = intensity
	float4 radiusParams;      // x = radius (<=0 uses size*sizeCurve*radiusScale), y = radiusScale, z = maxDistSq, w = sizeBias
	float4 falloffParams;     // x = fadeZoneOverride, y = fadeZoneBase
	float4 colorKeys[4];      // four-stop RGBA curve
	float4 sizeKeys;          // four-stop size curve
};

cbuffer SceneLightInjectCB : register(b0)
{
	float4 EyePositionAndFadeStartSq; // xyz = eyePositionCached, w = lightFadeStartSq
	uint4 Limits;                     // x = cpuLightCount, y = maxTotalLights, z = entryCount, w = totalWorkItems
	float4 FadeEndAndFlags;           // x = lightFadeEndSq, y = islLoaded (>0.5), z = hasFrustumPlanes (>0.5)
	float4 FrustumPlanes[6];          // normalized inward-pointing planes in camera-relative world space
};

StructuredBuffer<ParticleData> Particles : register(t0);
StructuredBuffer<SceneLightEmitterEntry> Entries : register(t1);
StructuredBuffer<GPUParticles_InstancePose> GPUParticles_InstancePoses : register(t2);

RWStructuredBuffer<Light> OutLights : register(u0);
RWStructuredBuffer<uint> OutTotalLightCount : register(u1);
RWStructuredBuffer<GPUParticles_SceneLightOwner> OutLightOwners : register(u2);

static const uint F3_FLAG_INVERSE_SQUARE = 1u << 0;
static const uint F3_FLAG_FADE_IN_OUT = 1u << 1;
static const uint F3_FLAG_USE_COLOR_CURVE = 1u << 2;

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const uint tid = dispatchThreadId.x;
	if (tid >= Limits.w || Limits.z == 0u)
		return;

	uint entryIndex = 0u;
	bool found = false;
	[loop] for (uint i = 0u; i < Limits.z; ++i)
	{
		const uint offset = Entries[i].range.w;
		const uint count = Entries[i].countsAndFlags.x;
		if (tid >= offset && tid < offset + count) {
			entryIndex = i;
			found = true;
			break;
		}
	}
	if (!found)
		return;

	const SceneLightEmitterEntry entry = Entries[entryIndex];
	const uint localIndex = tid - entry.range.w;
	const uint stride = max(entry.range.z, 1u);
	const uint slot = entry.range.x + localIndex * stride;
	if (slot >= entry.range.x + entry.range.y)
		return;

	const ParticleData p = Particles[slot];
	if (!all(isfinite(p.position)) || !all(isfinite(p.color)) ||
	    !all(isfinite(p.life)) || !all(isfinite(p.maxLife)) || !all(isfinite(p.size)))
		return;
	if (p.maxLife <= 0.0f || p.life >= p.maxLife || p.size <= 0.0f)
		return;

	float3 worldPos = p.position;
	GPUParticles_InstancePose pose;
	if (GPUParticles_LoadLocalPose(p.emitterIndex, GPUParticles_InstancePoses, pose))
		worldPos = GPUParticles_TransformPointToWorld(worldPos, pose);

	const float3 relPos = worldPos - EyePositionAndFadeStartSq.xyz;
	if (!all(isfinite(relPos)))
		return;

	const float distSq = dot(relPos, relPos);
	const float maxDistSq = entry.radiusParams.z;
	if (maxDistSq > 0.0f && distSq > maxDistSq)
		return;

	const float age = saturate(p.life / p.maxLife);

	float radius = entry.radiusParams.x;
	if (radius <= 0.0f) {
		float4 sizeKeyVecs[4] = {
			float4(entry.sizeKeys.x, 0.0f, 0.0f, 0.0f),
			float4(entry.sizeKeys.y, 0.0f, 0.0f, 0.0f),
			float4(entry.sizeKeys.z, 0.0f, 0.0f, 0.0f),
			float4(entry.sizeKeys.w, 0.0f, 0.0f, 0.0f)
		};
		const float curveSize = max(GPUParticles_SampleCurve4(sizeKeyVecs, age).x, 0.0f);
		radius = p.size * curveSize * entry.radiusParams.y;
	}
	if (!isfinite(radius) || radius <= 1e-4f)
		return;

	// Sphere frustum culling in camera-relative world space.
	if (FadeEndAndFlags.z > 0.5f) {
		[unroll] for (uint pIdx = 0u; pIdx < 6u; ++pIdx)
		{
			const float4 plane = FrustumPlanes[pIdx];
			if (dot(plane.xyz, relPos) + plane.w < -radius)
				return;
		}
	}

	float lifeFade = 1.0f;
	if ((entry.countsAndFlags.y & F3_FLAG_FADE_IN_OUT) != 0u) {
		lifeFade = smoothstep(0.0f, 0.15f, age) * smoothstep(1.0f, 0.85f, age);
	}

	float4 curveColor = float4(1.0f, 1.0f, 1.0f, 1.0f);
	if ((entry.countsAndFlags.y & F3_FLAG_USE_COLOR_CURVE) != 0u) {
		float4 cKeys[4] = { entry.colorKeys[0], entry.colorKeys[1], entry.colorKeys[2], entry.colorKeys[3] };
		curveColor = saturate(GPUParticles_SampleCurve4(cKeys, age));
	}

	const float fadeStartSq = EyePositionAndFadeStartSq.w;
	const float fadeEndSq = FadeEndAndFlags.x;
	const float effectiveDistSq = distSq - (radius * radius);
	float distFade = 0.0f;
	if (effectiveDistSq < fadeStartSq || fadeEndSq <= 0.0f || fadeEndSq <= fadeStartSq) {
		distFade = 1.0f;
	} else if (effectiveDistSq <= fadeEndSq) {
		distFade = 1.0f - ((effectiveDistSq - fadeStartSq) / (fadeEndSq - fadeStartSq));
	}
	if (maxDistSq > 0.0f) {
		const float edgeStartSq = maxDistSq * 0.7225f;
		distFade *= saturate(1.0f - smoothstep(edgeStartSq, maxDistSq, distSq));
	}

	const float fade = lifeFade * distFade * curveColor.a;
	const float invPi = 0.318309886f;
	const float3 lightColor = entry.colorAndIntensity.rgb * max(p.color, 0.0f) * curveColor.rgb * entry.colorAndIntensity.w * invPi;
	if ((lightColor.x + lightColor.y + lightColor.z) * fade <= 1e-4f)
		return;

	uint dstIdx = 0u;
	InterlockedAdd(OutTotalLightCount[0], 1u, dstIdx);
	if (dstIdx >= Limits.y)
		return;

	Light light = (Light)0;
	light.color = lightColor;
	light.fade = fade;
	light.radius = radius;
	light.invRadius = 1.0f / radius;

	uint flags = LightFlags::Simple;
	const bool useISL = ((entry.countsAndFlags.y & F3_FLAG_INVERSE_SQUARE) != 0u) && (FadeEndAndFlags.y > 0.5f);
	if (useISL) {
		flags |= LightFlags::InverseSquare;
		const float fadeZoneBase = entry.falloffParams.y > 0.0f ? entry.falloffParams.y : 100.0f;
		light.fadeZone = entry.falloffParams.x > 0.0f ?
		                     entry.falloffParams.x :
		                     (1.0f / max(radius * saturate(fadeZoneBase / radius), 1e-4f));
		light.sizeBias = entry.radiusParams.w > 0.0f ? entry.radiusParams.w : (0.8f * 4900.0f * 0.35f * 0.35f * 0.5f);
	} else {
		light.fadeZone = 0.0f;
		light.sizeBias = 0.0f;
	}

	light.positionWS = float4(relPos, 0.0f);
	light.roomFlags = uint4(0u, 0u, 0u, 0u);
	light.lightFlags = flags;
	light.shadowLightIndex = 0u;

	OutLights[dstIdx] = light;

	uint ownerCount = 0u, ownerStride = 0u;
	OutLightOwners.GetDimensions(ownerCount, ownerStride);
	if (dstIdx < ownerCount) {
		GPUParticles_SceneLightOwner owner;
		owner.emitterIndex = p.emitterIndex;
		owner.particleSlot = slot;
		owner.channelMask = entry.countsAndFlags.z & 0xFFu;
		owner.flags = 0u;
		OutLightOwners[dstIdx] = owner;
	}
}
