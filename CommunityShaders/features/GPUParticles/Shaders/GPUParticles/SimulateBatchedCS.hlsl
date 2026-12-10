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
RWStructuredBuffer<uint> LocalAtlasBoundsU32 : register(u4);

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
StructuredBuffer<uint> LocalAtlasInstanceMap : register(t3);

cbuffer SimulateBatchedCB : register(b0)
{
	float deltaTime;
	uint activeChunkCount;
	uint2 padding; // x = localAtlasActiveSlots
};

groupshared uint gsAtlasBounds[6];

uint GPUParticles_FloatToOrderedUint(float f)
{
	uint u = asuint(f);
	uint mask = ((u & 0x80000000u) != 0u) ? 0xFFFFFFFFu : 0x80000000u;
	return u ^ mask;
}

[numthreads(64, 1, 1)] void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
	if (groupID.x >= activeChunkCount)
		return;

	ActiveSlabChunk chunk = activeSlabs[groupID.x];
	uint globalSlot = chunk.chunkBase + groupThreadID.x;
	InstanceSimData inst = instanceSimData[chunk.instanceSlot];

	uint atlasSlotPlusOne = 0u;
	if (padding.x > 0u) {
		uint mapCount = 0u, mapStride = 0u;
		LocalAtlasInstanceMap.GetDimensions(mapCount, mapStride);
		if (chunk.instanceSlot < mapCount) {
			uint candidateSlot = LocalAtlasInstanceMap[chunk.instanceSlot];
			if (candidateSlot > 0u && candidateSlot <= padding.x)
				atlasSlotPlusOne = candidateSlot;
		}
	}
	if (atlasSlotPlusOne > 0u) {
		if (groupThreadID.x == 0u) {
			[unroll] for (uint k = 0u; k < 6u; ++k) {
				gsAtlasBounds[k] = 0xFFFFFFFFu;
			}
		}
		GroupMemoryBarrierWithGroupSync();
	}

	bool aliveForBounds = false;
	float3 pMin = 0.0f.xxx;
	float3 pMax = 0.0f.xxx;

	if (globalSlot >= inst.slotParams.x && (globalSlot - inst.slotParams.x) < inst.slotParams.y) {
		ParticleData particle = particles[globalSlot];
		if (particle.maxLife > 0.0) {
			if (particle.life >= particle.maxLife) {
				particle.maxLife = 0.0;
				particles[globalSlot] = particle;

#ifdef GPUPARTICLES_CROSS_BILLBOARD
				uint crossEmitterCount = 0u, crossEmitterStride = 0u;
				GPUParticles_CrossEmitters.GetDimensions(crossEmitterCount, crossEmitterStride);
				if (particle.emitterIndex < crossEmitterCount) {
					GPUParticles_CrossEmitterData ce = GPUParticles_CrossEmitters[particle.emitterIndex];
					uint stateCount = 0u, stateStride = 0u;
					GPUParticles_CrossStates.GetDimensions(stateCount, stateStride);
					uint auxIdx = 0u;
					if (GPUParticles_CrossStateIndex(ce, globalSlot, stateCount, auxIdx))
						GPUParticles_CrossStates[auxIdx] = (GPUParticles_CrossState)0;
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
			} else {
				particle.velocity += inst.gravityAndSpeedMax.xyz * deltaTime;
				particle.position += particle.velocity * deltaTime;
				particle.life += deltaTime;

#ifdef GPUPARTICLES_CROSS_BILLBOARD
				uint crossEmitterCount = 0u, crossEmitterStride = 0u;
				GPUParticles_CrossEmitters.GetDimensions(crossEmitterCount, crossEmitterStride);
				if (particle.emitterIndex < crossEmitterCount) {
					GPUParticles_CrossEmitterData ce = GPUParticles_CrossEmitters[particle.emitterIndex];
					uint stateCount = 0u, stateStride = 0u;
					GPUParticles_CrossStates.GetDimensions(stateCount, stateStride);
					uint auxIdx = 0u;
					if (GPUParticles_CrossStateIndex(ce, globalSlot, stateCount, auxIdx)) {
						GPUParticles_CrossState state = GPUParticles_CrossStates[auxIdx];
						GPUParticles_CrossSimulateState(state, ce, particle.velocity, deltaTime);
						GPUParticles_CrossStates[auxIdx] = state;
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
				if (atlasSlotPlusOne > 0u) {
					float extent = max(particle.size, 0.0f);
					pMin = particle.position - extent;
					pMax = particle.position + extent;
					aliveForBounds = true;
				}
			}
		}
	}

	if (atlasSlotPlusOne > 0u) {
		if (aliveForBounds && all(isfinite(pMin)) && all(isfinite(pMax))) {
			uint dummy = 0u;
			InterlockedMin(gsAtlasBounds[0], GPUParticles_FloatToOrderedUint(pMin.x), dummy);
			InterlockedMin(gsAtlasBounds[1], GPUParticles_FloatToOrderedUint(pMin.y), dummy);
			InterlockedMin(gsAtlasBounds[2], GPUParticles_FloatToOrderedUint(pMin.z), dummy);
			InterlockedMin(gsAtlasBounds[3], ~GPUParticles_FloatToOrderedUint(pMax.x), dummy);
			InterlockedMin(gsAtlasBounds[4], ~GPUParticles_FloatToOrderedUint(pMax.y), dummy);
			InterlockedMin(gsAtlasBounds[5], ~GPUParticles_FloatToOrderedUint(pMax.z), dummy);
		}
		GroupMemoryBarrierWithGroupSync();
		if (groupThreadID.x == 0u && gsAtlasBounds[0] != 0xFFFFFFFFu) {
			uint boundsCount = 0u, boundsStride = 0u;
			LocalAtlasBoundsU32.GetDimensions(boundsCount, boundsStride);
			uint baseIdx = (atlasSlotPlusOne - 1u) * 6u;
			if (baseIdx + 5u < boundsCount) {
				uint dummy = 0u;
				[unroll] for (uint k = 0u; k < 6u; ++k) {
					InterlockedMin(LocalAtlasBoundsU32[baseIdx + k], gsAtlasBounds[k], dummy);
				}
			}
		}
	}
}
