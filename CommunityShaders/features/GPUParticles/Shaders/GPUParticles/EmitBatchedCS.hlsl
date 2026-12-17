#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/BatchCommon.hlsli"
#include "GPUParticles/EmitCommon.hlsli"
#ifdef GPUPARTICLES_CROSS_BILLBOARD
#include "GPUParticles/CrossBillboard.hlsli"
#endif
#ifdef GPUPARTICLES_MESH
#ifdef GPUPARTICLES_CROSS_BILLBOARD
#error EmitBatchedCS cannot enable both GPUPARTICLES_CROSS_BILLBOARD and GPUPARTICLES_MESH
#endif
#include "GPUParticles/MeshState.hlsli"
#endif

RWStructuredBuffer<ParticleData> particles : register(u0);
RWStructuredBuffer<uint> deadList : register(u1);
RWStructuredBuffer<uint> deadCounts : register(u2);
#ifdef GPUPARTICLES_CROSS_BILLBOARD
RWStructuredBuffer<GPUParticles_CrossState> GPUParticles_CrossStates : register(u3);
#elif defined(GPUPARTICLES_MESH)
RWStructuredBuffer<MeshState> GPUParticles_MeshStates : register(u3);
#endif

StructuredBuffer<InstanceSimData> instanceSimData : register(t0);
StructuredBuffer<EmitPrefixEntry> emitPrefixTable : register(t1);
#ifdef GPUPARTICLES_CROSS_BILLBOARD
StructuredBuffer<GPUParticles_CrossEmitterData> GPUParticles_CrossEmitters : register(t2);
#elif defined(GPUPARTICLES_MESH)
StructuredBuffer<MeshEmitterGpu> GPUParticles_MeshEmitters : register(t2);
cbuffer MeshUpdatePublicationCB : register(b3)
{
	uint4 GPUParticles_MeshExpectedPublication;
};
#endif

cbuffer EmitBatchedCB : register(b0)
{
	uint totalSpawns;
	uint prefixCount;
	uint frameIndex;
	float deltaTime;
};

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
	uint slotIndex = GPUParticles_AcquireSlotInRange(deadList, deadCounts, inst.slotParams.x, inst.slotParams.y, inst.slotParams.w);
	if (slotIndex == GPUPARTICLES_NO_SLOT)
		return;

	uint seed = slotIndex * 1973u + frameIndex * 9277u + localSpawnIdx * 6151u + 26699u;
	float t = 0.0f;
	uint pointBursts = min(entry.burstSpawnCount, entry.spawnCount);
	if (localSpawnIdx < pointBursts) {
		t = saturate(entry.burstTime);
	} else {
		uint rateIdx = localSpawnIdx - pointBursts;
		uint rateCount = max(entry.spawnCount - pointBursts, 1u);
		uint jitterSeed = seed ^ 0xA511E9B3u;
		t = (float(rateIdx) + GPUParticles_Rand(jitterSeed)) / float(rateCount);
	}
	float w0 = saturate(inst.hostFollowDeltaAndWeight.w);
	float3 emitEndPos = lerp(inst.prevPositionAndSpread.xyz, inst.positionAndRadius.xyz, 1.0f - w0);
	float3 origin = lerp(inst.prevPositionAndSpread.xyz, emitEndPos, t);

	GPUParticles_AnalyticShapeParams shape;
	shape.shapeType = inst.shapeParams.x;
	shape.shapeMode = inst.shapeParams.y & 0xFFFFu;
	shape.radius = inst.positionAndRadius.w;
	shape.shapeHeight = inst.lifeAndShapeBias.w;
	shape.halfExtents = inst.halfExtentsAndJitter.xyz;
	shape.surfaceBias = inst.lifeAndShapeBias.z;
	shape.direction = inst.directionAndSpeedMin.xyz;
	shape.shapeOrientation = inst.shapeOrientation;

	float3 shapeNormalWS = float3(0.0f, 0.0f, 1.0f);
	float3 worldOffset = GPUParticles_SampleAnalyticShapeWithNormal(shape, seed, shapeNormalWS);
	uint velMode = (inst.shapeParams.y >> GPUPARTICLES_VELOCITY_MODE_SHIFT) & GPUPARTICLES_VELOCITY_MODE_MASK;
	float3 launchAxis = inst.directionAndSpeedMin.xyz;
	if (velMode == GPUPARTICLES_VELOCITY_RADIAL) {
		float lenSq = dot(worldOffset, worldOffset);
		if (lenSq > 1e-12f)
			launchAxis = worldOffset * rsqrt(lenSq);
	} else if (velMode == GPUPARTICLES_VELOCITY_SHAPE_NORMAL) {
		float lenSq = dot(shapeNormalWS, shapeNormalWS);
		if (lenSq > 1e-12f)
			launchAxis = shapeNormalWS * rsqrt(lenSq);
	} else if (velMode == GPUPARTICLES_VELOCITY_RADIAL_CENTER) {
		float3 radial = worldOffset - GPUParticles_ShapeRadialCenterWS(shape);
		float lenSq = dot(radial, radial);
		if (lenSq > 1e-12f)
			launchAxis = radial * rsqrt(lenSq);
	}

	GPUParticles_BirthParams birth;
	birth.position = origin + worldOffset;
	birth.spawnAxis = launchAxis;
	birth.spread = inst.prevPositionAndSpread.w;
	birth.speedMin = inst.directionAndSpeedMin.w;
	birth.speedMax = inst.gravityAndSpeedMax.w;
	birth.nativeBirthVelocity = inst.nativeBirthVelocity;
	birth.lifeMin = inst.lifeAndShapeBias.x;
	birth.lifeMax = inst.lifeAndShapeBias.y;
	birth.sizeJitterRange = inst.overrides.w;
	birth.emitterIndex = inst.shapeParams.w != 0u ? inst.shapeParams.w : inst.slotParams.z;
	birth.deltaTime = deltaTime;
	birth.subFrameT = t;

	ParticleData particle = GPUParticles_BuildParticle(birth, seed);
	particles[slotIndex] = particle;
	float preSimulationTime = GPUParticles_SubFramePreTime(deltaTime, t);

#ifdef GPUPARTICLES_CROSS_BILLBOARD
	uint crossEmitterCount = 0u, crossEmitterStride = 0u;
	GPUParticles_CrossEmitters.GetDimensions(crossEmitterCount, crossEmitterStride);
	if (particle.emitterIndex < crossEmitterCount) {
		GPUParticles_CrossEmitterData ce = GPUParticles_CrossEmitters[particle.emitterIndex];
		uint stateCount = 0u, stateStride = 0u;
		GPUParticles_CrossStates.GetDimensions(stateCount, stateStride);
		uint auxIdx = 0u;
		if (GPUParticles_CrossStateIndex(ce, slotIndex, stateCount, auxIdx))
			GPUParticles_CrossStates[auxIdx] = GPUParticles_CrossBirthState(ce, particle.velocity, seed, preSimulationTime);
	}
#elif defined(GPUPARTICLES_MESH)
	uint meshEmitterCount = 0u, meshEmitterStride = 0u;
	GPUParticles_MeshEmitters.GetDimensions(meshEmitterCount, meshEmitterStride);
	if (particle.emitterIndex < meshEmitterCount) {
		MeshEmitterGpu me = GPUParticles_MeshEmitters[particle.emitterIndex];
		uint meshStateCount = 0u, meshStateStride = 0u;
		GPUParticles_MeshStates.GetDimensions(meshStateCount, meshStateStride);
		uint meshAuxIdx = 0u;
		if (MeshPublicationValid(me, GPUParticles_MeshExpectedPublication) &&
			MeshStateIndex(slotIndex, meshStateCount, me, meshAuxIdx)) {
			GPUParticles_MeshStates[meshAuxIdx] = MeshBirthState(
				me, particle.velocity, seed, preSimulationTime, GPUParticles_MeshExpectedPublication);
		}
	}
#endif
}
