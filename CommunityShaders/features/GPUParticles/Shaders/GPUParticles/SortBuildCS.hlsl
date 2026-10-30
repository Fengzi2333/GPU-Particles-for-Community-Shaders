#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/SortCommon.hlsli"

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

// The pool slot of each entry, in the emitter's local numbering. The scatter pass
// copies these into the sorted list.
RWStructuredBuffer<uint> sortSlots : register(u0);
// The distance bin of each entry, parallel to sortSlots.
RWStructuredBuffer<uint> sortKeys : register(u1);

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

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
	const uint localSlot = dispatchThreadID.x;
	if (localSlot >= emitter.maxParticles)
		return;

	// The emitter's first entry inside its render group's list.
	const uint groupBase = emitter.groupParams.x;
	const uint slotIndex = emitter.slotBase + localSlot;
	const ParticleData particle = particles[slotIndex];

	sortSlots[groupBase + localSlot] = slotIndex;
	sortKeys[groupBase + localSlot] = GPUParticles_SortBin(particle.position, GPUParticles_CameraPosAdjust.xyz);
}
