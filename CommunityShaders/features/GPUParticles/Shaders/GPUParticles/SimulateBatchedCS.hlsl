#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/BatchCommon.hlsli"

RWStructuredBuffer<ParticleData> particles : register(u0);
RWStructuredBuffer<uint> deadList : register(u1);
RWStructuredBuffer<uint> deadCounts : register(u2);

StructuredBuffer<InstanceSimData> instanceSimData : register(t0);
StructuredBuffer<ActiveSlabChunk> activeSlabs : register(t1);

cbuffer SimulateBatchedCB : register(b0)
{
	float deltaTime;
	uint activeChunkCount;
	uint2 padding;
};

[numthreads(64, 1, 1)] void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
	if (groupID.x >= activeChunkCount)
		return;

	ActiveSlabChunk chunk = activeSlabs[groupID.x];
	uint globalSlot = chunk.chunkBase + groupThreadID.x;
	InstanceSimData inst = instanceSimData[chunk.instanceSlot];
	if (globalSlot < inst.slotParams.x || globalSlot - inst.slotParams.x >= inst.slotParams.y)
		return;

	ParticleData particle = particles[globalSlot];
	if (particle.maxLife <= 0.0)
		return;

	if (particle.life >= particle.maxLife) {
		particle.maxLife = 0.0;
		particles[globalSlot] = particle;

		uint localSlot = globalSlot - inst.slotParams.x;
		uint freeIdx = 0u;
		InterlockedAdd(deadCounts[inst.slotParams.w], 1u, freeIdx);
		if (freeIdx < inst.slotParams.y)
			deadList[inst.slotParams.x + freeIdx] = localSlot;
		return;
	}

	particle.velocity += inst.gravityAndSpeedMax.xyz * deltaTime;
	particle.position += particle.velocity * deltaTime;
	particle.life += deltaTime;
	particles[globalSlot] = particle;
}
