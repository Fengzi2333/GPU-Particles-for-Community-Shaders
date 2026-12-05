#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/BatchCommon.hlsli"
#ifdef GPUPARTICLES_CROSS_BILLBOARD
#include "GPUParticles/CrossBillboard.hlsli"
#endif
#ifdef GPUPARTICLES_MESH
#ifdef GPUPARTICLES_CROSS_BILLBOARD
#error SimulateBatchedCS cannot enable both GPUPARTICLES_CROSS_BILLBOARD and GPUPARTICLES_MESH
#endif
#include "GPUParticles/MeshState.hlsli"
#endif

RWStructuredBuffer<ParticleData> particles : register(u0);
RWStructuredBuffer<uint> deadList : register(u1);
RWStructuredBuffer<uint> deadCounts : register(u2);
#ifdef GPUPARTICLES_CROSS_BILLBOARD
RWStructuredBuffer<GPUParticles_CrossState> GPUParticles_CrossStates : register(u3);
#elif defined(GPUPARTICLES_MESH)
RWStructuredBuffer<MeshState> GPUParticles_MeshStates : register(u3);
#endif

StructuredBuffer<InstanceSimData> instanceSimData : register(t0);
StructuredBuffer<ActiveSlabChunk> activeSlabs : register(t1);
#ifdef GPUPARTICLES_CROSS_BILLBOARD
StructuredBuffer<GPUParticles_CrossEmitterData> GPUParticles_CrossEmitters : register(t2);
#elif defined(GPUPARTICLES_MESH)
StructuredBuffer<MeshEmitterGpu> GPUParticles_MeshEmitters : register(t2);
cbuffer MeshUpdatePublicationCB : register(b3)
{
	uint4 GPUParticles_MeshExpectedPublication;
};
#endif

cbuffer SimulateBatchedCB : register(b0)
{
	float deltaTime;
	uint activeChunkCount;
	uint2 padding;
};

[numthreads(64, 1, 1)] void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
	if (groupID.x >= activeChunkCount)
		return;

	ActiveSlabChunk chunk = activeSlabs[groupID.x];
	uint globalSlot = chunk.chunkBase + groupThreadID.x;
	InstanceSimData inst = instanceSimData[chunk.instanceSlot];
	if (globalSlot < inst.slotParams.x || globalSlot - inst.slotParams.x >= inst.slotParams.y)
		return;

	ParticleData particle = particles[globalSlot];
	if (particle.maxLife <= 0.0)
		return;

	if (particle.life >= particle.maxLife) {
		particle.maxLife = 0.0;
		particles[globalSlot] = particle;

#ifdef GPUPARTICLES_CROSS_BILLBOARD
		uint crossEmitterCount = 0u, crossEmitterStride = 0u;
		GPUParticles_CrossEmitters.GetDimensions(crossEmitterCount, crossEmitterStride);
		if (particle.emitterIndex < crossEmitterCount) {
			GPUParticles_CrossEmitterData ce = GPUParticles_CrossEmitters[particle.emitterIndex];
			if (ce.modeParams.x != 0xFFFFFFFFu && globalSlot >= ce.stateParams.z && globalSlot - ce.stateParams.z < ce.stateParams.y) {
				uint auxIdx = ce.stateParams.x + (globalSlot - ce.stateParams.z);
				uint stateCount = 0u, stateStride = 0u;
				GPUParticles_CrossStates.GetDimensions(stateCount, stateStride);
				if (auxIdx >= ce.stateParams.x && auxIdx < stateCount)
					GPUParticles_CrossStates[auxIdx] = (GPUParticles_CrossState)0;
			}
		}
#elif defined(GPUPARTICLES_MESH)
		uint meshEmitterCount = 0u, meshEmitterStride = 0u;
		GPUParticles_MeshEmitters.GetDimensions(meshEmitterCount, meshEmitterStride);
		if (particle.emitterIndex < meshEmitterCount) {
			MeshEmitterGpu me = GPUParticles_MeshEmitters[particle.emitterIndex];
			uint meshStateCount = 0u, meshStateStride = 0u;
			GPUParticles_MeshStates.GetDimensions(meshStateCount, meshStateStride);
			uint meshAuxIdx = 0u;
			if (MeshStateIndex(globalSlot, meshStateCount, me, meshAuxIdx))
				GPUParticles_MeshStates[meshAuxIdx] = (MeshState)0;
		}
#endif

		uint localSlot = globalSlot - inst.slotParams.x;
		uint freeIdx = 0u;
		InterlockedAdd(deadCounts[inst.slotParams.w], 1u, freeIdx);
		if (freeIdx < inst.slotParams.y)
			deadList[inst.slotParams.x + freeIdx] = localSlot;
		return;
	}

	particle.velocity += inst.gravityAndSpeedMax.xyz * deltaTime;
	particle.position += particle.velocity * deltaTime;
	particle.life += deltaTime;

#ifdef GPUPARTICLES_CROSS_BILLBOARD
	uint crossEmitterCount = 0u, crossEmitterStride = 0u;
	GPUParticles_CrossEmitters.GetDimensions(crossEmitterCount, crossEmitterStride);
	if (particle.emitterIndex < crossEmitterCount) {
		GPUParticles_CrossEmitterData ce = GPUParticles_CrossEmitters[particle.emitterIndex];
		if (ce.modeParams.x != 0xFFFFFFFFu && ce.modeParams.z > 0u &&
			globalSlot >= ce.stateParams.z && globalSlot - ce.stateParams.z < ce.stateParams.y) {
			uint auxIdx = ce.stateParams.x + (globalSlot - ce.stateParams.z);
			uint stateCount = 0u, stateStride = 0u;
			GPUParticles_CrossStates.GetDimensions(stateCount, stateStride);
			if (auxIdx >= ce.stateParams.x && auxIdx < stateCount) {
				GPUParticles_CrossState state = GPUParticles_CrossStates[auxIdx];
				if (state.valid != 0u) {
					if (ce.modeParams.y == 0u) {
						state.baseOrientation = ce.modeParams.x == 2u
							? GPUParticles_CrossVelocityOrientation(particle.velocity, state.baseOrientation, ce.baseOrientation, ce.velocityParams.x, true)
							: ce.baseOrientation;
					}
					state.angleRadians += state.angularVelocityRadians * deltaTime;
					state.valid = all(isfinite(state.baseOrientation)) && isfinite(state.angleRadians);
					if (state.valid != 0u) {
						state.angleRadians = GPUParticles_CrossPhase(state.angleRadians);
						state.valid = isfinite(state.angleRadians) && abs(state.angleRadians) <= 3.141593;
					}
					if (state.valid == 0u)
						state = (GPUParticles_CrossState)0;
				}
				GPUParticles_CrossStates[auxIdx] = state;
			}
		}
	}
#elif defined(GPUPARTICLES_MESH)
	uint meshEmitterCount = 0u, meshEmitterStride = 0u;
	GPUParticles_MeshEmitters.GetDimensions(meshEmitterCount, meshEmitterStride);
	if (particle.emitterIndex < meshEmitterCount) {
		MeshEmitterGpu me = GPUParticles_MeshEmitters[particle.emitterIndex];
		uint meshStateCount = 0u, meshStateStride = 0u;
		GPUParticles_MeshStates.GetDimensions(meshStateCount, meshStateStride);
		uint meshAuxIdx = 0u;
		if (MeshPublicationValid(me, GPUParticles_MeshExpectedPublication) &&
			MeshStateIndex(globalSlot, meshStateCount, me, meshAuxIdx)) {
			MeshState meshState = GPUParticles_MeshStates[meshAuxIdx];
			MeshSimulateState(meshState, me, particle.velocity, deltaTime,
				particle.life < particle.maxLife, GPUParticles_MeshExpectedPublication);
			GPUParticles_MeshStates[meshAuxIdx] = meshState;
		}
	}
#endif

	particles[globalSlot] = particle;
}
