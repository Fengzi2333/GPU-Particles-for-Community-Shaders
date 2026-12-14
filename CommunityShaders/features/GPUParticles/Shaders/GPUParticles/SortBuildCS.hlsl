#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/SortCommon.hlsli"
#include "GPUParticles/InstancePose.hlsli"

// Depth sort, pass 1 of 4: build the list of slots and the distance key of each.
//
// The list holds every slot of the emitter, alive or not. The draw covers the whole
// range either way - a dead slot collapses to a zero sized quad in the vertex
// shader - so there is nothing to gain from compacting the list here, and keeping
// it dense means the sort needs no count read back and the draw's instance count
// stays the emitter's quota.
//
// The entries of a whole render group share one list, so this emitter writes at
// its own offset inside it (emitter.groupParams.x). That is what lets the
// histogram and the per bin counters be shared by the whole group, and therefore
// what lets the group be sorted as one list.

StructuredBuffer<ParticleData> particles : register(t0);
#ifdef GPUPARTICLES_BATCHED_SORT
StructuredBuffer<GPUParticles_SortWorkSpan> sortWorkSpans : register(t1);
#endif
StructuredBuffer<GPUParticles_InstancePose> GPUParticles_InstancePoses : register(t2);

// The pool slot of each entry, in the emitter's local numbering. The scatter pass
// copies these into the sorted list.
RWStructuredBuffer<uint> sortSlots : register(u0);
// The distance bin of each entry, parallel to sortSlots.
RWStructuredBuffer<uint> sortKeys : register(u1);

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

#ifdef GPUPARTICLES_BATCHED_SORT
cbuffer SortBatchedCB : register(b2)
{
	uint sortSpanCount;
	uint sortTotalEntries;
	uint sortMaxPrimitives;
	uint sortBatchedPad;
};
#endif

// Per frame constants, byte for byte the same block SimulateCS.hlsl / EmitCS.hlsl
// declare and GPUParticles.h:PerFrameData mirrors. This pass reads the camera
// position and nothing else, but the block has to stay identical to that struct.
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Padding0;
	float4 GPUParticles_CameraPosAdjust;
	float4 GPUParticles_DebugParticlePos;
	row_major float4x4 GPUParticles_CameraView;
	row_major float4x4 GPUParticles_CameraProj;
	row_major float4x4 GPUParticles_CameraViewProj;
	row_major float4x4 GPUParticles_CameraViewInverse;
};

[numthreads(256, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	const uint linearThread = dispatchThreadID.x + dispatchThreadID.y * (1024u * 256u);

#ifdef GPUPARTICLES_BATCHED_SORT
	if (linearThread >= sortTotalEntries || sortSpanCount == 0u)
		return;

	uint lo = 0u;
	uint hi = sortSpanCount - 1u;
	while (lo < hi) {
		const uint mid = (lo + hi) >> 1u;
		if (linearThread < sortWorkSpans[mid].entryEnd)
			hi = mid;
		else
			lo = mid + 1u;
	}
	const GPUParticles_SortWorkSpan span = sortWorkSpans[lo];
	if (linearThread < span.entryStart || linearThread >= span.entryEnd)
		return;

	const uint localEntry = linearThread - span.entryStart;
	const uint output = linearThread;
	const uint slotBase = span.slotBase;
	const uint maxParticles = span.maxParticles;
	const uint crossPlanes = span.crossPlanes;
	const uint maxPrimitives = sortMaxPrimitives > 0u ? min(sortMaxPrimitives, GPUPARTICLES_MAX_SORT_PRIMITIVES) : GPUPARTICLES_MAX_SORT_PRIMITIVES;
#else
	const uint localEntry = linearThread;
	const uint entryCount = emitter.groupParams.y > 0u ? emitter.groupParams.y : emitter.maxParticles;
	if (localEntry >= entryCount)
		return;

	const uint groupBase = emitter.groupParams.x;
	const uint slotBase = emitter.slotBase;
	const uint maxParticles = emitter.maxParticles;
	const uint crossPlanes = emitter.groupParams.z;
	const uint maxPrimitives = emitter.groupParams.w > 0u ? min(emitter.groupParams.w, GPUPARTICLES_MAX_SORT_PRIMITIVES) : GPUPARTICLES_MAX_SORT_PRIMITIVES;
#endif

	uint slotCount = 0u, slotStride = 0u;
	uint keyCount = 0u, keyStride = 0u;
	sortSlots.GetDimensions(slotCount, slotStride);
	sortKeys.GetDimensions(keyCount, keyStride);
	const uint limit = min(min(slotCount, keyCount), maxPrimitives);
#ifdef GPUPARTICLES_BATCHED_SORT
	if (output >= limit)
		return;
#else
	if (groupBase > limit || localEntry >= limit - groupBase)
		return;
	const uint output = groupBase + localEntry;
#endif

	uint particleCount = 0u, particleStride = 0u;
	particles.GetDimensions(particleCount, particleStride);

	if (crossPlanes > 0u) {
		const uint localSlot = localEntry / crossPlanes;
		const uint plane = localEntry % crossPlanes;
		const uint slotIndex = slotBase + localSlot;
		if (localSlot >= maxParticles ||
			slotIndex < slotBase ||
			slotIndex >= particleCount ||
			slotIndex > GPUPARTICLES_SORT_CROSS_SLOT_MASK ||
			plane > GPUPARTICLES_SORT_CROSS_PLANE_MASK) {
			sortSlots[output] = GPUPARTICLES_SORT_INVALID;
			sortKeys[output] = GPUPARTICLES_SORT_BIN_COUNT - 1u;
			return;
		}
		const ParticleData particle = particles[slotIndex];
		if (!isfinite(particle.maxLife) || particle.maxLife <= 0.0 || particle.life >= particle.maxLife || !all(isfinite(particle.position))) {
			sortSlots[output] = GPUPARTICLES_SORT_INVALID;
			sortKeys[output] = GPUPARTICLES_SORT_BIN_COUNT - 1u;
			return;
		}
		sortSlots[output] = GPUParticles_PackCrossPrimitive(slotIndex, plane);
		float3 sortPos = particle.position;
		GPUParticles_InstancePose pose;
		if (GPUParticles_LoadLocalPose(particle.emitterIndex, GPUParticles_InstancePoses, pose))
			sortPos = GPUParticles_TransformPointToWorld(sortPos, pose);
		const uint maxBaseBin = (GPUPARTICLES_SORT_BIN_COUNT - 1u) - min(crossPlanes - 1u, GPUPARTICLES_SORT_BIN_COUNT - 1u);
		const uint baseBin = min(GPUParticles_SortBin(sortPos, GPUParticles_CameraPosAdjust.xyz), maxBaseBin);
		sortKeys[output] = baseBin + plane;
		return;
	}

	const uint slotIndex = slotBase + localEntry;
	if (slotIndex < slotBase || slotIndex >= particleCount) {
		sortSlots[output] = GPUPARTICLES_SORT_INVALID;
		sortKeys[output] = GPUPARTICLES_SORT_BIN_COUNT - 1u;
		return;
	}
	const ParticleData particle = particles[slotIndex];
	sortSlots[output] = slotIndex;
	float3 sortPos = particle.position;
	if (all(isfinite(sortPos))) {
		GPUParticles_InstancePose pose;
		if (GPUParticles_LoadLocalPose(particle.emitterIndex, GPUParticles_InstancePoses, pose))
			sortPos = GPUParticles_TransformPointToWorld(sortPos, pose);
		sortKeys[output] = GPUParticles_SortBin(sortPos, GPUParticles_CameraPosAdjust.xyz);
	} else {
		sortKeys[output] = GPUPARTICLES_SORT_BIN_COUNT - 1u;
	}
}
