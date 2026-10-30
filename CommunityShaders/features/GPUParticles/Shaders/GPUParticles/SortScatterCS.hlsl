#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/SortCommon.hlsli"

// Depth sort, pass 4 of 4: write the slots into the sorted list.
//
// Every entry goes to the base offset of its bin plus its rank inside that bin.
// The rank comes from an atomic counter per bin, which is cleared by the CPU
// once per render group, before the group's first emitter runs.
//
// Both the base offsets and the counters belong to the whole group, not to one
// emitter: the histogram the scan pass read was the group's, and the counters
// are shared, so the entries of different emitters land in one list and
// interleave by depth.
//
// The order inside one bin is whatever the atomics happen to produce. That is not
// a problem: the entries of one bin are within one part in 128 of each other in
// distance, so the order between them cannot be seen.

StructuredBuffer<uint> sortKeys : register(t0);
StructuredBuffer<uint> sortSlots : register(t1);
StructuredBuffer<uint> sortBins : register(t2);

// How many entries of each bin have been placed so far.
RWStructuredBuffer<uint> sortRank : register(u0);
// The sorted list the vertex shader reads.
RWStructuredBuffer<uint> sortSortedSlots : register(u1);

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

[numthreads(256, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	const uint index = dispatchThreadID.x;
	if (index >= emitter.maxParticles)
		return;

	// The emitter's first entry inside its render group's list.
	const uint groupBase = emitter.groupParams.x;
	const uint bin = sortKeys[groupBase + index];
	uint rank;
	InterlockedAdd(sortRank[bin], 1u, rank);

	const uint destination = sortBins[bin] + rank;
	sortSortedSlots[destination] = sortSlots[groupBase + index];
}
