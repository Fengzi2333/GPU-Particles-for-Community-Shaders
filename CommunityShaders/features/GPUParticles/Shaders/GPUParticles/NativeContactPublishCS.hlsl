#include "GPUParticles/GPUParticles.hlsli"

#if defined(GPUPARTICLES_CROSS_BILLBOARD) && defined(GPUPARTICLES_MESH)
#error Native contact cannot bind both Cross and Mesh sidecars
#endif
#if defined(GPUPARTICLES_MESH_HISTORY) && !defined(GPUPARTICLES_MESH)
#error Native contact Mesh history requires GPUPARTICLES_MESH
#endif

#ifdef GPUPARTICLES_CROSS_BILLBOARD
#define GPUPARTICLES_CROSS_UPDATE
#include "GPUParticles/CrossBillboard.hlsli"
#elif defined(GPUPARTICLES_MESH)
#include "GPUParticles/MeshUpdate.hlsli"
#ifdef GPUPARTICLES_MESH_HISTORY
#include "GPUParticles/MeshMotion.hlsli"
#endif
#endif

// One row per local slot, in the same order as the emitter's main-pool range.
// Structured stride: 96 bytes. The CPU has already integrated ParticleData.
struct NativeContactRow
{
	ParticleData particle;
	float3 birthVelocity;
	uint birthSeed;
	float birthAgeOffset; // signed pre-step time, just as in EmitCS
	uint birth;
	uint2 reserved;
};

StructuredBuffer<NativeContactRow> NativeContactRows : register(t0);
RWStructuredBuffer<ParticleData> particles : register(u0);
RWStructuredBuffer<uint> deadCounts : register(u2); // CPU free count for diagnostics, not a GPU freelist head here

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

#if defined(GPUPARTICLES_CROSS_BILLBOARD) || defined(GPUPARTICLES_MESH)
cbuffer PerFrameCB : register(b1)
{
	// Only the timing/identity header of PerFrameData. The current frame labels
	// sidecar metadata; its delta time must not advance the completed CPU batch.
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Padding0;
};
#endif

cbuffer NativeContactCB : register(b7)
{
	uint4 NativeContactRange; // upload base, emitter quota, CPU free count, mode (0 publish / 1 clear)
	float4 NativeContactTime; // x: dt of the completed CPU step
	float4 NativeContactBirthOrientation; // Cross base or Mesh frame orientation captured with the request
};

bool NativeContactRangeFits(uint base, uint count, uint capacity)
{
	return base <= capacity && count <= capacity - base;
}

bool NativeContactLiveRow(NativeContactRow row, float deltaTime)
{
	const ParticleData particle = row.particle;
	// Do not retire a slot that only just crossed maxLife: the CPU will retire
	// it next step. Non-finite or foreign rows fail closed like a dead slot.
	if (particle.emitterIndex != emitter.emitterIndex || !(particle.maxLife > 0.0) ||
		!isfinite(particle.maxLife) || !isfinite(particle.life) || !isfinite(particle.size) ||
		!all(isfinite(particle.position)) || !all(isfinite(particle.velocity)) ||
		!all(isfinite(particle.color)) || !all(isfinite(particle.padding)))
		return false;

	return row.birth == 0u || (row.birth == 1u && all(isfinite(row.birthVelocity)) &&
		isfinite(row.birthAgeOffset) && row.birthAgeOffset >= -deltaTime && row.birthAgeOffset <= 0.0);
}

#ifdef GPUPARTICLES_CROSS_BILLBOARD
void NativeContactValidateCross(inout GPUParticles_CrossState state)
{
	state.valid = all(isfinite(state.baseOrientation)) && isfinite(state.angleRadians) && isfinite(state.angularVelocityRadians);
	if (state.valid != 0u) {
		state.angleRadians = GPUParticles_CrossPhase(state.angleRadians);
		state.valid = isfinite(state.angleRadians) && abs(state.angleRadians) <= 3.141593;
	}
	if (state.valid == 0u)
		state = (GPUParticles_CrossState)0;
}

void NativeContactPublishCross(uint index, NativeContactRow row, float deltaTime)
{
	const GPUParticles_CrossEmitterData config = GPUParticles_CrossEmitter;
	GPUParticles_CrossState state;
	[branch]
	if (row.birth != 0u) {
		// Same derived RNG and phase at birth as EmitCS, before any bounce.
		state = (GPUParticles_CrossState)0;
		state.baseOrientation = NativeContactBirthOrientation;
		if (config.modeParams.x == 2u)
			state.baseOrientation = GPUParticles_CrossVelocityOrientation(row.birthVelocity, NativeContactBirthOrientation,
				NativeContactBirthOrientation, config.velocityParams.x, false);
		uint crossSeed = row.birthSeed ^ 0xB5297A4Du;
		state.angleRadians = config.layoutAngles.z + lerp(config.rotationRanges.x, config.rotationRanges.y, GPUParticles_Rand(crossSeed));
		state.angularVelocityRadians = lerp(config.rotationRanges.z, config.rotationRanges.w, GPUParticles_Rand(crossSeed));
		state.angleRadians += state.angularVelocityRadians * row.birthAgeOffset;
		NativeContactValidateCross(state);
	} else {
		state = GPUParticles_CrossStates[index];
	}

	// Same pose-only update as SimulateCS, now using the completed velocity.
	if (state.valid != 0u) {
		if (config.modeParams.y == 0u) {
			state.baseOrientation = config.modeParams.x == 2u
				? GPUParticles_CrossVelocityOrientation(row.particle.velocity, state.baseOrientation, config.baseOrientation, config.velocityParams.x, true)
				: config.baseOrientation;
		}
		state.angleRadians += state.angularVelocityRadians * deltaTime;
		NativeContactValidateCross(state);
	}
	GPUParticles_CrossStates[index] = state;
}
#endif

[numthreads(128, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	const uint quota = NativeContactRange.y;
	const uint localSlot = dispatchThreadID.x;
	const uint mode = NativeContactRange.w;
	if (any(dispatchThreadID.yz != 0u) || localSlot >= quota ||
		quota != emitter.maxParticles || NativeContactRange.z > quota || mode > 1u)
		return;

	uint poolCount, poolStride, counterCount, counterStride;
	particles.GetDimensions(poolCount, poolStride);
	deadCounts.GetDimensions(counterCount, counterStride);
	if (!NativeContactRangeFits(emitter.slotBase, quota, poolCount) || emitter.emitterIndex >= counterCount)
		return;

	// Validate the whole dense sidecar range by checking its last slot. These
	// helpers' logical bounds do not replace CPU validation of the actual views.
#if defined(GPUPARTICLES_CROSS_BILLBOARD) || defined(GPUPARTICLES_MESH)
	const uint lastSlot = emitter.slotBase + (quota - 1u);
	uint auxiliaryLast;
#endif
#ifdef GPUPARTICLES_CROSS_BILLBOARD
	const GPUParticles_CrossEmitterData crossConfig = GPUParticles_CrossEmitter;
	if (crossConfig.modeParams.x > 2u || crossConfig.modeParams.y > 1u ||
		!all(crossConfig.stateParams.yz == uint2(quota, emitter.slotBase)) ||
		!all(crossConfig.identityParams.xyz == uint3(emitter.emitterIndex, GPUParticles_FrameIndex, crossConfig.stateParams.w)) ||
		crossConfig.stateParams.w == 0u || !GPUParticles_CrossIndex(lastSlot, auxiliaryLast))
		return;
#elif defined(GPUPARTICLES_MESH)
	const MeshEmitterGpu meshConfig = GPUParticles_MeshEmitter;
	if (!MeshPublicationValid(meshConfig, GPUParticles_MeshExpectedPublication) ||
		GPUParticles_MeshExpectedPublication.z != GPUParticles_FrameIndex ||
		!all(meshConfig.states.yzw == uint3(quota, emitter.slotBase, emitter.emitterIndex)) ||
		!GPUParticles_MeshUpdateIndex(lastSlot, auxiliaryLast))
		return;
#ifdef GPUPARTICLES_MESH_HISTORY
	if (!MeshMotionCanEmit(emitter, GPUParticles_FrameIndex, meshConfig, GPUParticles_MeshExpectedPublication))
		return;
#endif
#endif

	const float deltaTime = NativeContactTime.x;
	NativeContactRow row = (NativeContactRow)0;
	[branch]
	if (mode == 0u) {
		uint rowCount, rowStride;
		NativeContactRows.GetDimensions(rowCount, rowStride);
		if (!NativeContactRangeFits(NativeContactRange.x, quota, rowCount) ||
			!isfinite(deltaTime) || deltaTime < 0.0)
			return;
		row = NativeContactRows[NativeContactRange.x + localSlot];
	}

	if (localSlot == 0u)
		deadCounts[emitter.emitterIndex] = NativeContactRange.z;

	const uint slotIndex = emitter.slotBase + localSlot;
#if defined(GPUPARTICLES_CROSS_BILLBOARD) || defined(GPUPARTICLES_MESH)
	const uint auxiliaryIndex = auxiliaryLast - (quota - 1u - localSlot);
#endif
	if (!NativeContactLiveRow(row, deltaTime)) {
		particles[slotIndex] = (ParticleData)0;
#ifdef GPUPARTICLES_CROSS_BILLBOARD
		GPUParticles_CrossStates[auxiliaryIndex] = (GPUParticles_CrossState)0;
#elif defined(GPUPARTICLES_MESH)
		GPUParticles_MeshStates[auxiliaryIndex] = (MeshState)0;
#ifdef GPUPARTICLES_MESH_HISTORY
		GPUParticles_MeshHistory[MeshMotionEmitRange.x + localSlot] = (MeshMotionHistory)0;
#endif
#endif
		return;
	}

#ifdef GPUPARTICLES_CROSS_BILLBOARD
	NativeContactPublishCross(auxiliaryIndex, row, deltaTime);
#elif defined(GPUPARTICLES_MESH)
	MeshState state;
	[branch]
	if (row.birth != 0u) {
		MeshEmitterGpu birthConfig = meshConfig;
		birthConfig.frameOrientation = NativeContactBirthOrientation;
		state = MeshBirthState(birthConfig, row.birthVelocity, row.birthSeed, row.birthAgeOffset, GPUParticles_MeshExpectedPublication);
#ifdef GPUPARTICLES_MESH_HISTORY
		MeshMotionInvalidateBirth(slotIndex);
#endif
	} else {
		state = GPUParticles_MeshStates[auxiliaryIndex];
	}
	// The legacy Mesh pose dies at the end of its last step, even though the
	// main particle's maxLife still marks it occupied until the next step.
	MeshSimulateState(state, meshConfig, row.particle.velocity, deltaTime,
		row.particle.life < row.particle.maxLife, GPUParticles_MeshExpectedPublication);
	GPUParticles_MeshStates[auxiliaryIndex] = state;
#endif

	particles[slotIndex] = row.particle;
}
