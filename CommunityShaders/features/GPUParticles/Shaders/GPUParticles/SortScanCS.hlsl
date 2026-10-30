#include "GPUParticles/SortCommon.hlsli"

// Depth sort, pass 3 of 4: turn the histogram into the base offset of every bin.
//
// After this pass sortBins[bin] holds the index of the first entry of that bin in
// the sorted list, which is what lets the scatter pass place an entry without
// knowing how many entries the smaller bins hold.
//
// The scan runs as a single workgroup: 32768 bins over 256 threads, 128 bins each.
// The two levels are the per thread totals (a Hillis-Steele scan in shared memory)
// and the running offset inside each thread's own bins.
//
// The histogram is rewritten in place. That is safe because a thread only ever
// reads the bins it also writes, and it reads each of them before writing it - so
// no thread reads a bin another thread has already replaced.

RWStructuredBuffer<uint> sortBins : register(u0);

groupshared uint groupTotals[GPUPARTICLES_SORT_BIN_THREADS];
groupshared uint groupValues[GPUPARTICLES_SORT_BIN_THREADS];

[numthreads(256, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	const uint threadIndex = dispatchThreadID.x;
	const uint firstBin = threadIndex * GPUPARTICLES_SORT_BINS_PER_THREAD;

	uint total = 0u;
	for (uint i = 0; i < GPUPARTICLES_SORT_BINS_PER_THREAD; i++)
		total += sortBins[firstBin + i];

	groupValues[threadIndex] = total;
	groupTotals[threadIndex] = total;
	GroupMemoryBarrierWithGroupSync();

	// Inclusive scan over the per thread totals. The read has to happen before the
	// barrier and the write after it, otherwise a thread can pick up a value that
	// another thread has already updated in this same step.
	for (uint offset = 1u; offset < GPUPARTICLES_SORT_BIN_THREADS; offset <<= 1u) {
		const uint addend = (threadIndex >= offset) ? groupTotals[threadIndex - offset] : 0u;
		GroupMemoryBarrierWithGroupSync();
		groupTotals[threadIndex] += addend;
		GroupMemoryBarrierWithGroupSync();
	}

	// The exclusive prefix: the inclusive scan minus this thread's own value.
	const uint binBase = groupTotals[threadIndex] - groupValues[threadIndex];
	GroupMemoryBarrierWithGroupSync();

	uint running = binBase;
	for (uint binIndex = 0; binIndex < GPUPARTICLES_SORT_BINS_PER_THREAD; binIndex++) {
		const uint bin = firstBin + binIndex;
		const uint count = sortBins[bin];
		sortBins[bin] = running;
		running += count;
	}
}
