#include "GPUParticles/GPUParticles.hlsli"

// Emission pass, step 1 of docs/particle-emission-pool.md section 10. It runs
// before SimulateCS.hlsl every frame and does three things:
//
//   1. turns the per frame spawn count the CPU published into particles, spread
//      along the path the emitter travelled during this frame (section 5.3),
//   2. takes a free pool slot for each of them off that emitter's freelist,
//   3. leaves the spawn position in absolute world space (section 4.2); the
//      camera relative conversion happens in the consumers, so the simulation
//      never mixes two different camera reference frames.
//
// A slot this pass fills is alive, so the simulation advances it in the same frame;
// a slot the simulation frees only becomes available again on the next frame, so
// neither pass can ever see a slot in a half written state.

RWStructuredBuffer<ParticleData> particles : register(u0);
// Free slots of every emitter, partitioned exactly like the slot ranges: emitter i
// owns [slotBase_i, slotBase_i + quota_i) and the entries hold local indices, so the
// pool slot is emitter.slotBase + entry.
RWStructuredBuffer<uint> deadList : register(u1);
// One stack pointer per emitter into deadList. deadCounts[i] counts the free entries
// in emitter i's region, so it starts at that emitter's quota.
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
	// copies in SimulateCS.hlsl / RenderVS.hlsl / CullCS.hlsl.
	float4 GPUParticles_CameraPosAdjust;
	// The projection probe's injected position (docs/particle-emission-pool.md section 17):
	// declared only to keep the block identical to PerFrameData, read only by RenderVS.hlsl.
	float4 GPUParticles_DebugParticlePos;
};

// Returned by GPUParticles_AcquireSlot() when the emitter already holds its whole
// quota. Not a valid slot index, so it cannot be confused with a real one.
#define GPUPARTICLES_NO_SLOT 0xFFFFFFFFu

// Pops the top free slot of this emitter's freelist and returns it as a pool slot
// index, or GPUPARTICLES_NO_SLOT when the quota is full, in which case the caller
// drops that particle rather than overwriting a live one (section 6.3).
uint GPUParticles_AcquireSlot()
{
	// The decrement is the pop: the value handed back is the count before it, so 0
	// means there was nothing to take and the decrement has to be undone.
	// InterlockedAdd cannot fail, so the rollback is what keeps two threads that race
	// on the last entry from both inventing a slot. previous is initialised because
	// FXC otherwise flags the out parameter it receives as potentially uninitialised.
	uint previous = 0u;
	InterlockedAdd(deadCounts[emitter.emitterIndex], 0xFFFFFFFFu, previous);
	if (previous == 0) {
		InterlockedAdd(deadCounts[emitter.emitterIndex], 1u);
		return GPUPARTICLES_NO_SLOT;
	}

	return emitter.slotBase + deadList[emitter.slotBase + previous - 1];
}

// Builds one freshly spawned particle at the given world space origin.
ParticleData GPUParticles_Spawn(uint seed, float3 worldOrigin)
{
	ParticleData particle;

	// The sphere jitter is a world space offset, so it matches the world space
	// origin the particle keeps all the way through the pipeline.
	particle.position = worldOrigin + GPUParticles_RandomPointInSphere(seed) * emitter.radius;
	particle.velocity = GPUParticles_RandomConeDirection(seed, emitter.direction, emitter.spread) * lerp(emitter.speedMinMax.x, emitter.speedMinMax.y, GPUParticles_Rand(seed));

	particle.maxLife = lerp(emitter.lifeMin, emitter.lifeMax, GPUParticles_Rand(seed));
	// Staggering the first life value spreads the deaths out instead of retiring a
	// whole batch of particles at once.
	particle.life = particle.maxLife * GPUParticles_Rand(seed) * 0.05;

	// Per particle variation on top of the emitter level birth/death curves.
	particle.size = lerp(0.75, 1.25, GPUParticles_Rand(seed));
	float brightness = lerp(0.85, 1.15, GPUParticles_Rand(seed));
	particle.color = float3(brightness, brightness, brightness);

	particle.emitterIndex = emitter.emitterIndex;
	particle.padding = 0.0;

	return particle;
}

[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	// Thread j spawns particle j of this frame. The dispatch is sized from
	// emitter.spawnCount, so this guard only trims the last group.
	uint spawnIndex = dispatchThreadID.x;
	if (spawnIndex >= emitter.spawnCount)
		return;

	// Fraction of the frame this particle is born at. Spreading the spawns across the
	// frame instead of stacking them on one instant is what keeps a fast moving
	// emitter from leaving a string of identical points behind (section 5.3).
	float t = (spawnIndex + 0.5) / max(emitter.spawnCount, 1u);

	uint slotIndex = GPUParticles_AcquireSlot();
	if (slotIndex == GPUPARTICLES_NO_SLOT)
		return;

	// Depends on the slot, the frame and the spawn index, so a recycled slot still
	// gets fresh random values every time while staying deterministic.
	uint seed = slotIndex * 1973u + GPUParticles_FrameIndex * 9277u + spawnIndex * 6151u + 26699u;

	// Interpolated in world space: the camera relative origin moves every frame the
	// camera does, so interpolating there would drag the particles along with the
	// view instead of following the emitter (section 4.2).
	ParticleData particle = GPUParticles_Spawn(seed, lerp(emitter.prevPosition, emitter.position, t));

	// A particle born at the end of the frame has experienced almost none of it, so
	// its life starts behind the ones born at the start and catches up during this
	// frame's SimulateCS.hlsl step (section 5.3).
	particle.life -= (1.0 - t) * GPUParticles_DeltaTimeAndTime.x;

	// position stays in absolute world space here: SimulateCS.hlsl integrates it in
	// that same space, so a moving camera never leaks into the particle motion. The
	// camera relative conversion is done by the consumers (RenderVS.hlsl and
	// CullCS.hlsl), each subtracting PerFrameData::cameraPosAdjust - our own per frame
	// block, filled by GPUParticles::Draw() - and NOT FrameBuffer::CameraPosAdjust out
	// of the engine's register(b12) block, which is not guaranteed to hold the active
	// camera for those stages (docs/particle-emission-pool.md section 28).
	particles[slotIndex] = particle;
}
