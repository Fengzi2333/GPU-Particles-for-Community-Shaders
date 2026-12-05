#include "GPUParticles/GPUParticles.hlsli"

RWStructuredBuffer<ParticleData> particles : register(u0);
RWStructuredBuffer<uint> deadList : register(u1);
RWStructuredBuffer<uint> deadCounts : register(u2);

cbuffer ClearSlabCB : register(b0)
{
	uint slotBase;
	uint quota;
	uint deadCountIndex;
	uint resetDeadCount;
};

[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	uint localSlot = dispatchThreadID.x;
	if (localSlot >= quota)
		return;

	uint globalSlot = slotBase + localSlot;
	particles[globalSlot] = (ParticleData)0;
	deadList[globalSlot] = localSlot;

	if (localSlot == 0 && resetDeadCount != 0) {
		uint initialDead = (resetDeadCount & 0x80000000u) != 0u
			? min(resetDeadCount & 0x7FFFFFFFu, quota)
			: quota;
		deadCounts[deadCountIndex] = initialDead;
	}
}
