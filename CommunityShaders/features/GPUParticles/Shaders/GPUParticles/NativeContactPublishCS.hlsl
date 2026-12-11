#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/BatchCommon.hlsli"

#if defined(GPUPARTICLES_CROSS_BILLBOARD) && defined(GPUPARTICLES_MESH)
#error Native contact cannot bind both Cross and Mesh sidecars
#endif

#ifdef GPUPARTICLES_CROSS_BILLBOARD
#include "GPUParticles/CrossBillboard.hlsli"
#elif defined(GPUPARTICLES_MESH)
#include "GPUParticles/MeshState.hlsli"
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

// Matches C++ GPUParticlesContact::ContactPublishSpan (48 bytes).
struct ContactPublishSpan
{
	uint contactBase;
	uint slotBase;
	uint quota;
	uint deadCountIndex;
	uint emitterIndex;
	uint freeCount;
	float dt;
	uint clear;
	float4 birthOrientation;
};

StructuredBuffer<NativeContactRow> NativeContactRows : register(t0);
StructuredBuffer<ContactPublishSpan> ContactSpans : register(t1);
StructuredBuffer<ActiveSlabChunk> ContactChunks : register(t3);
RWStructuredBuffer<ParticleData> particles : register(u0);
RWStructuredBuffer<uint> deadCounts : register(u2); // CPU free count for diagnostics and DrainOnly handoff

#ifdef GPUPARTICLES_CROSS_BILLBOARD
StructuredBuffer<GPUParticles_CrossEmitterData> GPUParticles_CrossEmitters : register(t2);
RWStructuredBuffer<GPUParticles_CrossState> GPUParticles_CrossStates : register(u3);
#elif defined(GPUPARTICLES_MESH)
StructuredBuffer<MeshEmitterGpu> GPUParticles_MeshEmitters : register(t2);
RWStructuredBuffer<MeshState> GPUParticles_MeshStates : register(u3);
cbuffer MeshUpdatePublicationCB : register(b3)
{
	uint4 GPUParticles_MeshExpectedPublication;
};
#endif

cbuffer ContactPublishBatchCB : register(b0)
{
	uint chunkCount;
	uint3 padding;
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

bool NativeContactRangeFits(uint base, uint count, uint capacity)
{
	return base <= capacity && count <= capacity - base;
}

bool NativeContactLiveRow(NativeContactRow row, float deltaTime, uint expectedEmitterIndex)
{
	const ParticleData particle = row.particle;
	// Do not retire a slot that only just crossed maxLife: the CPU will retire
	// it next step. Non-finite or foreign rows fail closed like a dead slot.
	if (particle.emitterIndex != expectedEmitterIndex || !(particle.maxLife > 0.0) ||
		!isfinite(particle.maxLife) || !isfinite(particle.life) || !isfinite(particle.size) ||
		!all(isfinite(particle.position)) || !all(isfinite(particle.velocity)) ||
		!all(isfinite(particle.color)) || !all(isfinite(particle.padding)))
		return false;

	return row.birth == 0u || (row.birth == 1u && all(isfinite(row.birthVelocity)) &&
		isfinite(row.birthAgeOffset) && row.birthAgeOffset >= -deltaTime && row.birthAgeOffset <= 0.0);
}

[numthreads(64, 1, 1)] void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
	if (groupID.x >= chunkCount)
		return;

	uint chunkBufCount, chunkBufStride, spanBufCount, spanBufStride;
	ContactChunks.GetDimensions(chunkBufCount, chunkBufStride);
	ContactSpans.GetDimensions(spanBufCount, spanBufStride);
	if (groupID.x >= chunkBufCount)
		return;

	const ActiveSlabChunk chunk = ContactChunks[groupID.x];
	if (chunk.instanceSlot >= spanBufCount)
		return;

	const ContactPublishSpan span = ContactSpans[chunk.instanceSlot];
	const uint globalSlot = chunk.chunkBase + groupThreadID.x;
	if (globalSlot < span.slotBase)
		return;

	const uint localSlot = globalSlot - span.slotBase;
	const uint quota = span.quota;
	const uint mode = span.clear;
	if (quota == 0u || localSlot >= quota || span.freeCount > quota || mode > 1u)
		return;

	uint poolCount, poolStride, counterCount, counterStride;
	particles.GetDimensions(poolCount, poolStride);
	deadCounts.GetDimensions(counterCount, counterStride);
	if (!NativeContactRangeFits(span.slotBase, quota, poolCount) || span.deadCountIndex >= counterCount)
		return;

	// Validate the whole dense sidecar range by checking its last slot.
#if defined(GPUPARTICLES_CROSS_BILLBOARD) || defined(GPUPARTICLES_MESH)
	const uint lastSlot = span.slotBase + (quota - 1u);
	uint auxiliaryLast = 0u;
	uint auxiliaryIndex = 0u;
#endif
#ifdef GPUPARTICLES_CROSS_BILLBOARD
	uint crossEmitterCount, crossEmitterStride, crossStateCount, crossStateStride;
	GPUParticles_CrossEmitters.GetDimensions(crossEmitterCount, crossEmitterStride);
	GPUParticles_CrossStates.GetDimensions(crossStateCount, crossStateStride);
	if (span.emitterIndex >= crossEmitterCount)
		return;
	const GPUParticles_CrossEmitterData crossConfig = GPUParticles_CrossEmitters[span.emitterIndex];
	if (crossConfig.modeParams.x > 2u || crossConfig.modeParams.y > 1u ||
		!all(crossConfig.stateParams.yz == uint2(quota, span.slotBase)) ||
		!all(crossConfig.identityParams.xyz == uint3(span.emitterIndex, GPUParticles_FrameIndex, crossConfig.stateParams.w)) ||
		crossConfig.stateParams.w == 0u ||
		!GPUParticles_CrossStateIndex(crossConfig, lastSlot, crossStateCount, auxiliaryLast) ||
		!GPUParticles_CrossStateIndex(crossConfig, globalSlot, crossStateCount, auxiliaryIndex))
		return;
#elif defined(GPUPARTICLES_MESH)
	uint meshEmitterCount, meshEmitterStride, meshStateCount, meshStateStride;
	GPUParticles_MeshEmitters.GetDimensions(meshEmitterCount, meshEmitterStride);
	GPUParticles_MeshStates.GetDimensions(meshStateCount, meshStateStride);
	if (span.emitterIndex >= meshEmitterCount)
		return;
	const MeshEmitterGpu meshConfig = GPUParticles_MeshEmitters[span.emitterIndex];
	if (!MeshPublicationValid(meshConfig, GPUParticles_MeshExpectedPublication) ||
		GPUParticles_MeshExpectedPublication.z != GPUParticles_FrameIndex ||
		!all(meshConfig.states.yzw == uint3(quota, span.slotBase, span.emitterIndex)) ||
		!MeshStateIndex(lastSlot, meshStateCount, meshConfig, auxiliaryLast) ||
		!MeshStateIndex(globalSlot, meshStateCount, meshConfig, auxiliaryIndex))
		return;
#endif

	const float deltaTime = span.dt;
	NativeContactRow row = (NativeContactRow)0;
	[branch]
	if (mode == 0u) {
		uint rowCount, rowStride;
		NativeContactRows.GetDimensions(rowCount, rowStride);
		if (!NativeContactRangeFits(span.contactBase, quota, rowCount) ||
			!isfinite(deltaTime) || deltaTime < 0.0)
			return;
		row = NativeContactRows[span.contactBase + localSlot];
	}

	if (localSlot == 0u)
		deadCounts[span.deadCountIndex] = span.freeCount;

	if (!NativeContactLiveRow(row, deltaTime, span.emitterIndex)) {
		particles[globalSlot] = (ParticleData)0;
#ifdef GPUPARTICLES_CROSS_BILLBOARD
		GPUParticles_CrossStates[auxiliaryIndex] = (GPUParticles_CrossState)0;
#elif defined(GPUPARTICLES_MESH)
		GPUParticles_MeshStates[auxiliaryIndex] = (MeshState)0;
#endif
		return;
	}

#ifdef GPUPARTICLES_CROSS_BILLBOARD
	GPUParticles_CrossState crossState;
	[branch]
	if (row.birth != 0u) {
		GPUParticles_CrossEmitterData birthCross = crossConfig;
		birthCross.baseOrientation = span.birthOrientation;
		crossState = GPUParticles_CrossBirthState(birthCross, row.birthVelocity, row.birthSeed, row.birthAgeOffset);
	} else {
		crossState = GPUParticles_CrossStates[auxiliaryIndex];
	}
	GPUParticles_CrossSimulateState(crossState, crossConfig, row.particle.velocity, deltaTime);
	GPUParticles_CrossStates[auxiliaryIndex] = crossState;
#elif defined(GPUPARTICLES_MESH)
	MeshState state;
	[branch]
	if (row.birth != 0u) {
		MeshEmitterGpu birthConfig = meshConfig;
		birthConfig.frameOrientation = span.birthOrientation;
		state = MeshBirthState(birthConfig, row.birthVelocity, row.birthSeed, row.birthAgeOffset, GPUParticles_MeshExpectedPublication);
	} else {
		state = GPUParticles_MeshStates[auxiliaryIndex];
	}
	// The legacy Mesh pose dies at the end of its last step, even though the
	// main particle's maxLife still marks it occupied until the next step.
	MeshSimulateState(state, meshConfig, row.particle.velocity, deltaTime,
		row.particle.life < row.particle.maxLife, GPUParticles_MeshExpectedPublication);
	GPUParticles_MeshStates[auxiliaryIndex] = state;
#endif

	particles[globalSlot] = row.particle;
}
