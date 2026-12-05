#ifndef __GPUPARTICLES_SORTCOMMON_HLSLI__
#define __GPUPARTICLES_SORTCOMMON_HLSLI__

// Shared definitions for the depth sort passes, see docs/design/depth-sorting.md.
//
// The sort is a counting sort over the distance from the camera: every slot of an
// emitter is binned by how far away it is, and the bins are laid out back to front.
// The vertex shader then reads the resulting list in draw order, and an alpha
// blended sprite composites against the sprites behind it.
//
// The bin index comes out of the IEEE 754 bit pattern of the distance. For a
// positive float that pattern is monotonic in the value, so the bins inherit the
// ordering without a comparison sort ever running.
//
// The number of bins is what the top fifteen bits of the pattern can distinguish.
// The resolution that leaves is one part in 128 of the distance itself: two
// particles closer together than that may swap places, and at any range that is
// far below the thickness of a sprite, so the order they come out in is the order
// they should be composited in.
static const uint GPUPARTICLES_SORT_BIN_COUNT = 32768u;
static const uint GPUPARTICLES_MAX_SORT_PRIMITIVES = 16777216u;
static const uint GPUPARTICLES_SORT_INVALID = 0xFFFFFFFFu;
static const uint GPUPARTICLES_SORT_RIBBON_BIT = 0x80000000u;
static const uint GPUPARTICLES_SORT_CROSS_BIT = 0x40000000u;
static const uint GPUPARTICLES_SORT_CROSS_PLANE_SHIFT = 25u;
static const uint GPUPARTICLES_SORT_CROSS_PLANE_MASK = 0x1Fu;
static const uint GPUPARTICLES_SORT_CROSS_SLOT_MASK = 0x1FFFFFFu;

uint GPUParticles_PackCrossPrimitive(uint a_slotIndex, uint a_plane)
{
	return GPUPARTICLES_SORT_CROSS_BIT |
		((a_plane & GPUPARTICLES_SORT_CROSS_PLANE_MASK) << GPUPARTICLES_SORT_CROSS_PLANE_SHIFT) |
		(a_slotIndex & GPUPARTICLES_SORT_CROSS_SLOT_MASK);
}

bool GPUParticles_IsCrossPrimitive(uint a_ref)
{
	return a_ref != GPUPARTICLES_SORT_INVALID &&
		(a_ref & GPUPARTICLES_SORT_RIBBON_BIT) == 0u &&
		(a_ref & GPUPARTICLES_SORT_CROSS_BIT) != 0u;
}

uint GPUParticles_UnpackCrossSlot(uint a_ref)
{
	return a_ref & GPUPARTICLES_SORT_CROSS_SLOT_MASK;
}

uint GPUParticles_UnpackCrossPlane(uint a_ref)
{
	return (a_ref >> GPUPARTICLES_SORT_CROSS_PLANE_SHIFT) & GPUPARTICLES_SORT_CROSS_PLANE_MASK;
}

struct GPUParticles_SortWorkSpan
{
	uint entryStart;
	uint entryEnd;
	uint slotBase;
	uint maxParticles;
	uint crossPlanes;
	uint pad0;
	uint pad1;
	uint pad2;
};

// The scan pass runs as one workgroup, so the thread count is also the number of
// bins each thread owns.
static const uint GPUPARTICLES_SORT_BIN_THREADS = 256u;
static const uint GPUPARTICLES_SORT_BINS_PER_THREAD = GPUPARTICLES_SORT_BIN_COUNT / GPUPARTICLES_SORT_BIN_THREADS;

// The bin of one particle.
//
// Smaller bin means farther from the camera, so an ascending bin order is a back
// to front order - which is the order an alpha blended sprite has to be drawn in.
//
// The distance is the radial one rather than a view space Z on purpose. The view
// matrix's handedness and its translation row have both been open questions in
// this project (docs/issues/camera-space-saga.md), and getting either of them
// wrong would silently invert the whole order; the camera position has no such
// question hanging over it, because the entire draw pipeline subtracts it.
uint GPUParticles_SortBin(float3 a_particlePosition, float3 a_cameraPosition)
{
	const float distance = length(a_particlePosition - a_cameraPosition);
	// asuint of a positive float is monotonic in the value. Shifting right by
	// sixteen keeps the sign, the exponent and the top seven mantissa bits, which
	// is fifteen bits in [0, 32767] because the sign bit of a distance is zero.
	const uint magnitude = asuint(distance) >> 16;
	// Inverted, so that ascending bins mean descending distance: farthest first.
	return (GPUPARTICLES_SORT_BIN_COUNT - 1u) - magnitude;
}

#endif  // __GPUPARTICLES_SORTCOMMON_HLSLI__
