#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/BatchCommon.hlsli"

RWStructuredBuffer<ParticleData> particles : register(u0);
RWStructuredBuffer<uint> deadList : register(u1);
RWStructuredBuffer<uint> deadCounts : register(u2);

StructuredBuffer<InstanceSimData> instanceSimData : register(t0);
StructuredBuffer<EmitPrefixEntry> emitPrefixTable : register(t1);

cbuffer EmitBatchedCB : register(b0)
{
	uint totalSpawns;
	uint prefixCount;
	uint frameIndex;
	uint padding;
};

#define GPUPARTICLES_NO_SLOT 0xFFFFFFFFu

uint GPUParticles_AcquireInstanceSlot(uint slotBase, uint deadCountIndex)
{
	uint available = 0u;
	InterlockedAdd(deadCounts[deadCountIndex], 0u, available);
	[allow_uav_condition]
	while (available != 0u) {
		uint observed = 0u;
		InterlockedCompareExchange(deadCounts[deadCountIndex], available, available - 1u, observed);
		if (observed == available)
			return slotBase + deadList[slotBase + available - 1u];
		available = observed;
	}
	return GPUPARTICLES_NO_SLOT;
}

float3 GPUParticles_BatchBasisRight(float3 axis)
{
	float lenSq = dot(axis, axis);
	float3 dir = lenSq > 1e-8 ? axis * rsqrt(lenSq) : float3(0.0, 0.0, 1.0);
	float3 up = abs(dir.z) < 0.99 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
	return normalize(cross(up, dir));
}

float3 GPUParticles_BatchSampleAnalytic(InstanceSimData inst, inout uint seed)
{
	uint shapeType = inst.shapeParams.x;
	uint shapeMode = inst.shapeParams.y;
	bool surface = (shapeMode & 3u) == 3u ? (GPUParticles_Rand(seed) < inst.lifeAndShapeBias.z) : ((shapeMode & 2u) != 0u);
	float radius = inst.positionAndRadius.w;
	float height = inst.lifeAndShapeBias.w;
	float3 halfExtents = inst.halfExtentsAndJitter.xyz;

	float3 axis = inst.directionAndSpeedMin.xyz;
	float axisLenSq = dot(axis, axis);
	axis = axisLenSq > 1e-8 ? axis * rsqrt(axisLenSq) : float3(0.0, 0.0, 1.0);
	float3 tangent = GPUParticles_BatchBasisRight(axis);
	float3 bitangent = cross(axis, tangent);

	if (shapeType == 1u) { // Box
		float3 u = float3(GPUParticles_Rand(seed), GPUParticles_Rand(seed), GPUParticles_Rand(seed)) * 2.0 - 1.0;
		if (surface) {
			uint face = min(uint(GPUParticles_Rand(seed) * 3.0), 2u);
			float sgn = GPUParticles_Rand(seed) < 0.5 ? -1.0 : 1.0;
			if (face == 0u) u.x = sgn;
			else if (face == 1u) u.y = sgn;
			else u.z = sgn;
		}
		float3 local = u * halfExtents;
		return tangent * local.x + bitangent * local.y + axis * local.z;
	}

	if (shapeType == 2u || shapeType == 3u) { // Cone or Cylinder
		float zFrac = GPUParticles_Rand(seed);
		float theta = GPUParticles_Rand(seed) * 6.2831853;
		float rFrac = surface ? 1.0 : sqrt(GPUParticles_Rand(seed));
		float r = radius * rFrac * (shapeType == 2u ? zFrac : 1.0);
		return tangent * (cos(theta) * r) + bitangent * (sin(theta) * r) + axis * (zFrac * height);
	}

	// Default: Sphere (shapeType == 0)
	float z = GPUParticles_Rand(seed) * 2.0 - 1.0;
	float phi = GPUParticles_Rand(seed) * 6.2831853;
	float sinTheta = sqrt(max(0.0, 1.0 - z * z));
	float3 dir = float3(sinTheta * cos(phi), sinTheta * sin(phi), z);
	float r = surface ? radius : radius * pow(GPUParticles_Rand(seed), 1.0 / 3.0);
	return dir * r;
}

float3 GPUParticles_BatchConeDirection(inout uint seed, float3 mainDir, float spread)
{
	float lenSq = dot(mainDir, mainDir);
	float3 axis = lenSq > 1e-8 ? mainDir * rsqrt(lenSq) : float3(0.0, 0.0, 1.0);
	float3 tangent = GPUParticles_BatchBasisRight(axis);
	float3 bitangent = cross(axis, tangent);
	float cosTheta = lerp(1.0, 0.0, saturate(spread) * GPUParticles_Rand(seed));
	float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
	float phi = GPUParticles_Rand(seed) * 6.2831853;
	return normalize(tangent * (cos(phi) * sinTheta) + bitangent * (sin(phi) * sinTheta) + axis * cosTheta);
}

[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	uint gid = dispatchThreadID.x;
	if (gid >= totalSpawns || prefixCount == 0u)
		return;

	// Binary search emitPrefixTable for gid < prefixEnd
	uint lo = 0u;
	uint hi = prefixCount - 1u;
	while (lo < hi) {
		uint mid = (lo + hi) >> 1u;
		if (gid < emitPrefixTable[mid].prefixEnd)
			hi = mid;
		else
			lo = mid + 1u;
	}

	EmitPrefixEntry entry = emitPrefixTable[lo];
	if (gid < entry.prefixStart || gid >= entry.prefixEnd)
		return;

	InstanceSimData inst = instanceSimData[entry.instanceSlot];
	if (inst.overrides.z <= 0.0)
		return;

	uint localSpawnIdx = gid - entry.prefixStart;
	uint slotIndex = GPUParticles_AcquireInstanceSlot(inst.slotParams.x, inst.slotParams.w);
	if (slotIndex == GPUPARTICLES_NO_SLOT)
		return;

	uint seed = slotIndex * 1973u + frameIndex * 9277u + localSpawnIdx * 6151u + 26699u;
	float t = (localSpawnIdx + 0.5) / max(entry.spawnCount, 1u);
	float3 origin = lerp(inst.prevPositionAndSpread.xyz, inst.positionAndRadius.xyz, t);

	ParticleData particle;
	particle.position = origin + GPUParticles_BatchSampleAnalytic(inst, seed);
	float speed = lerp(inst.directionAndSpeedMin.w, inst.gravityAndSpeedMax.w, GPUParticles_Rand(seed));
	particle.velocity = GPUParticles_BatchConeDirection(seed, inst.directionAndSpeedMin.xyz, inst.prevPositionAndSpread.w) * speed;
	if (inst.nativeBirthVelocity.w == 1.0f) {
		float3 inherited = particle.velocity + inst.nativeBirthVelocity.xyz;
		if (all(isfinite(inherited)))
			particle.velocity = inherited;
	}
	particle.maxLife = lerp(inst.lifeAndShapeBias.x, inst.lifeAndShapeBias.y, GPUParticles_Rand(seed));
	particle.life = particle.maxLife * GPUParticles_Rand(seed) * 0.05;
	particle.size = lerp(0.75, 1.25, GPUParticles_Rand(seed));
	float brightness = lerp(0.85, 1.15, GPUParticles_Rand(seed));
	particle.color = float3(brightness, brightness, brightness);
	particle.emitterIndex = inst.slotParams.z;
	particle.padding = 0.0;

	particles[slotIndex] = particle;
}
