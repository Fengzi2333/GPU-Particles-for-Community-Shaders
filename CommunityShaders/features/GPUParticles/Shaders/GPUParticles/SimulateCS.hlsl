#include "GPUParticles/GPUParticles.hlsli"
#ifdef GPUPARTICLES_CROSS_BILLBOARD
#define GPUPARTICLES_CROSS_UPDATE
#include "GPUParticles/CrossBillboard.hlsli"
#endif

#ifdef GPUPARTICLES_MESH
#if defined(GPUPARTICLES_CROSS_BILLBOARD)
#error Mesh simulation uses its own optional sidecar variant
#endif
#include "GPUParticles/MeshUpdate.hlsli"
#endif

RWStructuredBuffer<ParticleData> particles : register(u0);
// The freelist EmitCS.hlsl pops from; this pass only pushes onto it, see
// docs/particle-emission-pool.md section 6.3.
RWStructuredBuffer<uint> deadList : register(u1);
// One stack pointer per emitter into deadList, indexed by emitter.emitterIndex.
RWStructuredBuffer<uint> deadCounts : register(u2);

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Padding0;
	// Mirrors GPUParticles.h:PerFrameData; this pass reads only the timing fields,
	// but the block must stay byte for byte identical to that struct and to the
	// copies in EmitCS.hlsl / RenderVS.hlsl / CullCS.hlsl.
	float4 GPUParticles_CameraPosAdjust;
	// The projection probe's injected position (docs/particle-emission-pool.md section 17).
	// Declared here only to keep the block identical to PerFrameData; RenderVS.hlsl is its one
	// consumer, and a simulation that read it would defeat the point of the probe.
	float4 GPUParticles_DebugParticlePos;
	// The matrices RenderVS.hlsl projects with, copied verbatim out of the engine's per frame
	// buffer by GPUParticles::Draw() (docs/issues/camera-space-saga.md section 39.11). Declared
	// for the same layout reason as the field above; this pass reads none of them - the simulation
	// stays in absolute world space and never involves the camera at all.
	row_major float4x4 GPUParticles_CameraView;
	row_major float4x4 GPUParticles_CameraProj;
	row_major float4x4 GPUParticles_CameraViewProj;
	row_major float4x4 GPUParticles_CameraViewInverse;
};

// Advances one slot per thread. Thread j owns local slot j of this emitter, i.e.
// the pool slot emitter.slotBase + j (docs/particle-emission-pool.md section 6.5).
//
// Emission is no longer part of this pass: an expired slot is handed back to the
// freelist and EmitCS.hlsl decides whether anything is refilled into it, which is
// what makes SpawnRate the real spawn rate instead of "respawn on death".
[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
#ifdef GPUPARTICLES_MESH
	uint meshMainCount, meshMainStride, meshFreeCount, meshFreeStride, meshCounterCount, meshCounterStride;
	particles.GetDimensions(meshMainCount, meshMainStride);
	deadList.GetDimensions(meshFreeCount, meshFreeStride);
	deadCounts.GetDimensions(meshCounterCount, meshCounterStride);
	if (!GPUParticles_MeshCanUpdate(emitter, GPUParticles_FrameIndex, meshMainCount, meshFreeCount, meshCounterCount)) return;
#endif
	uint localSlot = dispatchThreadID.x;
	if (localSlot >= emitter.maxParticles)
		return;

	uint slotIndex = emitter.slotBase + localSlot;

	ParticleData particle = particles[slotIndex];

	// maxLife == 0 marks a slot that is not alive: never simulated (the buffer is
	// zero initialised on creation) or already recycled. Leaving it alone is what
	// lets a slot rest on the freelist instead of ageing.
	if (particle.maxLife <= 0.0)
		return;

	if (particle.life >= particle.maxLife) {
		// Retire the slot before publishing it: EmitCS.hlsl runs first next frame and
		// only takes a slot back out of the freelist while it is marked dead.
		particle.maxLife = 0.0;
#ifdef GPUPARTICLES_MESH
		uint meshDeadAuxiliary;
		if (GPUParticles_MeshUpdateIndex(slotIndex, meshDeadAuxiliary)) GPUParticles_MeshStates[meshDeadAuxiliary] = (MeshState)0;
#endif
#ifdef GPUPARTICLES_CROSS_BILLBOARD
		uint deadAuxiliary;
		if (GPUParticles_CrossIndex(slotIndex, deadAuxiliary)) GPUParticles_CrossStates[deadAuxiliary] = (GPUParticles_CrossState)0;
#endif
		particles[slotIndex] = particle;

		// Push. The value returned is the entry position, taken from the same counter
		// EmitCS.hlsl pops from, so the pair needs no locking beyond the atomic
		// itself. A matched freelist cannot overflow; the guard only keeps a
		// desynchronised head from spilling into the next emitter's region.
		uint pushIndex;
		InterlockedAdd(deadCounts[emitter.emitterIndex], 1u, pushIndex);
		if (pushIndex < emitter.maxParticles)
			deadList[emitter.slotBase + pushIndex] = localSlot;
		return;
	}

	float deltaTime = GPUParticles_DeltaTimeAndTime.x;
	particle.velocity += emitter.gravity * deltaTime;
	particle.position += particle.velocity * deltaTime;
	particle.life += deltaTime;
#ifdef GPUPARTICLES_CROSS_BILLBOARD
	uint auxiliaryIndex;
	if (GPUParticles_CrossIndex(slotIndex, auxiliaryIndex)) {
		GPUParticles_CrossState state = GPUParticles_CrossStates[auxiliaryIndex];
		if (state.valid != 0u) {
			if (GPUParticles_CrossEmitter.modeParams.y == 0u) {
				state.baseOrientation = GPUParticles_CrossEmitter.modeParams.x == 2u
					? GPUParticles_CrossVelocityOrientation(particle.velocity, state.baseOrientation, GPUParticles_CrossEmitter.baseOrientation, GPUParticles_CrossEmitter.velocityParams.x, true)
					: GPUParticles_CrossEmitter.baseOrientation;
			}
			state.angleRadians += state.angularVelocityRadians * deltaTime;
			state.valid = all(isfinite(state.baseOrientation)) && isfinite(state.angleRadians);
			if (state.valid != 0u) {
				state.angleRadians = GPUParticles_CrossPhase(state.angleRadians);
				state.valid = isfinite(state.angleRadians) && abs(state.angleRadians) <= 3.141593;
			}
			if (state.valid == 0u) state = (GPUParticles_CrossState)0;
		}
		GPUParticles_CrossStates[auxiliaryIndex] = state;
	}
#endif

#ifdef GPUPARTICLES_MESH
	uint meshAuxiliaryIndex;
	if (GPUParticles_MeshUpdateIndex(slotIndex, meshAuxiliaryIndex)) {
		MeshState meshState = GPUParticles_MeshStates[meshAuxiliaryIndex];
		MeshSimulateState(meshState, GPUParticles_MeshEmitter, particle.velocity, deltaTime,
			particle.life < particle.maxLife, GPUParticles_MeshExpectedPublication);
		GPUParticles_MeshStates[meshAuxiliaryIndex] = meshState;
	}
#endif
	particles[slotIndex] = particle;
}
