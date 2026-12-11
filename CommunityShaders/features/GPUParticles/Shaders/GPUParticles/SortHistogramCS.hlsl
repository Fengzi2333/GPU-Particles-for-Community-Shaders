#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/SortCommon.hlsli"

// Depth sort, pass 2 of 4: count how many entries fall into each distance bin.
//
// The counter is the histogram the scan pass turns into the base offsets. It is
// cleared by the CPU once per render group, before the group's first emitter
// runs, because the bins of the previous frame would otherwise still be in it -
// and because the whole group has to land in ONE histogram: the bins are the
// group's bins, so that the scan produces one list for the group and the
// particles of different emitters interleave by depth.

StructuredBuffer<uint> sortKeys : register(t0);
RWStructuredBuffer<uint> sortBins : register(u0);

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

[numthreads(256, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	const uint index = dispatchThreadID.x + dispatchThreadID.y * (1024u * 256u);
	const uint entryCount = emitter.groupParams.y > 0u ? emitter.groupParams.y : emitter.maxParticles;
	if (index >= entryCount)
		return;

	// The emitter's first entry inside its render group's list.
	const uint groupBase = emitter.groupParams.x;
	const uint maxPrimitives = emitter.groupParams.w > 0u ? min(emitter.groupParams.w, GPUPARTICLES_MAX_SORT_PRIMITIVES) : GPUPARTICLES_MAX_SORT_PRIMITIVES;
	uint keyCount = 0u, keyStride = 0u;
	sortKeys.GetDimensions(keyCount, keyStride);
	const uint limit = min(keyCount, maxPrimitives);
	if (groupBase > limit || index >= limit - groupBase)
		return;
	const uint bin = min(sortKeys[groupBase + index], GPUPARTICLES_SORT_BIN_COUNT - 1u);
	InterlockedAdd(sortBins[bin], 1u);
}
