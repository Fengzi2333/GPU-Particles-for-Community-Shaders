#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/BatchCommon.hlsli"
#include "GPUParticles/InstancePose.hlsli"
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
StructuredBuffer<GPUParticles_InstancePose> GPUParticles_InstancePoses : register(t4);
Texture2D<float> GPUParticles_PrevLinearDepth : register(t5);

cbuffer SimulateBatchedCB : register(b0)
{
	float deltaTime;
	uint activeChunkCount;
	uint localAtlasActiveSlots;
	float totalTime;
	float4 worldWind;
};

cbuffer DepthCollisionCB : register(b1)
{
	row_major float4x4 DepthPrevViewProj;
	row_major float4x4 DepthPrevInvViewProj;
	float4 DepthPrevCameraPos;  // xyz, w = 1.0 if valid else 0.0
	float4 DepthTexInfo;        // x = w, y = h, z = 1/w, w = 1/h
	float4 DepthNearFar;        // x = near, y = far
};

groupshared uint gsAtlasBounds[6];

float GPUParticles_HashLattice3D(int3 cell, uint seed)
{
	uint3 c = uint3(cell & 2047);
	uint h = (c.x * 73856093u) ^ (c.y * 19349663u) ^ (c.z * 83492791u) ^ (seed * 2654435761u);
	h ^= h >> 16u;
	h *= 0x7feb352du;
	h ^= h >> 15u;
	h *= 0x846ca68bu;
	h ^= h >> 16u;
	return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

float3 GPUParticles_ValueNoise3DGrad(float3 p, uint seed)
{
	int3 i = int3(floor(p));
	float3 f = p - float3(i);
	float3 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
	float3 du = 30.0f * f * f * (f - 1.0f) * (f - 1.0f);

	float n000 = GPUParticles_HashLattice3D(i + int3(0, 0, 0), seed);
	float n100 = GPUParticles_HashLattice3D(i + int3(1, 0, 0), seed);
	float n010 = GPUParticles_HashLattice3D(i + int3(0, 1, 0), seed);
	float n110 = GPUParticles_HashLattice3D(i + int3(1, 1, 0), seed);
	float n001 = GPUParticles_HashLattice3D(i + int3(0, 0, 1), seed);
	float n101 = GPUParticles_HashLattice3D(i + int3(1, 0, 1), seed);
	float n011 = GPUParticles_HashLattice3D(i + int3(0, 1, 1), seed);
	float n111 = GPUParticles_HashLattice3D(i + int3(1, 1, 1), seed);

	float k0 = n000;
	float k1 = n100 - n000;
	float k2 = n010 - n000;
	float k3 = n001 - n000;
	float k4 = n000 - n100 - n010 + n110;
	float k5 = n000 - n010 - n001 + n011;
	float k6 = n000 - n100 - n001 + n101;
	float k7 = -n000 + n100 + n010 - n110 + n001 - n101 - n011 + n111;

	float dNdx = du.x * (k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z);
	float dNdy = du.y * (k2 + k4 * u.x + k5 * u.z + k7 * u.x * u.z);
	float dNdz = du.z * (k3 + k5 * u.y + k6 * u.x + k7 * u.x * u.y);
	return float3(dNdx, dNdy, dNdz) * 2.0f;
}

float3 GPUParticles_CurlNoise3D(float3 q, float simTime)
{
	float s = simTime * 0.5f;
	float3 gX = GPUParticles_ValueNoise3DGrad(q + float3(s, 0.0f, 0.0f), 0u);
	float3 gY = GPUParticles_ValueNoise3DGrad(q + float3(0.0f, s, 0.0f), 1u);
	float3 gZ = GPUParticles_ValueNoise3DGrad(q + float3(0.0f, 0.0f, -s), 2u);
	return float3(gZ.y - gY.z, gX.z - gZ.x, gY.x - gX.y);
}

uint GPUParticles_FloatToOrderedUint(float f)
{
	uint u = asuint(f);
	uint mask = ((u & 0x80000000u) != 0u) ? 0xFFFFFFFFu : 0x80000000u;
	return u ^ mask;
}

float3 GPUParticles_UnprojectLinearDepth(int2 px, float linearZ)
{
	float2 uv = (float2(px) + 0.5f) * DepthTexInfo.zw;
	float2 ndcXY = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
	float nearZ = DepthNearFar.x;
	float farZ = DepthNearFar.y;
	float ndcZ = (farZ * (linearZ - nearZ)) / max(linearZ * (farZ - nearZ), 1e-5f);
	float4 relH = mul(DepthPrevInvViewProj, float4(ndcXY, ndcZ, 1.0f));
	float invW = abs(relH.w) > 1e-6f ? rcp(relH.w) : 1.0f;
	return relH.xyz * invW;
}

float3 GPUParticles_ReconstructDepthNormal5Tap(int2 px, int2 maxPx, float dC)
{
	float3 pC = GPUParticles_UnprojectLinearDepth(px, dC);
	int2 pxL = clamp(px + int2(-1, 0), int2(0, 0), maxPx);
	int2 pxR = clamp(px + int2( 1, 0), int2(0, 0), maxPx);
	int2 pxU = clamp(px + int2( 0,-1), int2(0, 0), maxPx);
	int2 pxD = clamp(px + int2( 0, 1), int2(0, 0), maxPx);
	float dL = GPUParticles_PrevLinearDepth.Load(int3(pxL, 0));
	float dR = GPUParticles_PrevLinearDepth.Load(int3(pxR, 0));
	float dU = GPUParticles_PrevLinearDepth.Load(int3(pxU, 0));
	float dD = GPUParticles_PrevLinearDepth.Load(int3(pxD, 0));
	float3 dPdx = (abs(dL - dC) < abs(dR - dC)) ? (pC - GPUParticles_UnprojectLinearDepth(pxL, dL)) : (GPUParticles_UnprojectLinearDepth(pxR, dR) - pC);
	float3 dPdy = (abs(dU - dC) < abs(dD - dC)) ? (pC - GPUParticles_UnprojectLinearDepth(pxU, dU)) : (GPUParticles_UnprojectLinearDepth(pxD, dD) - pC);
	float3 n = cross(dPdy, dPdx);
	float lenSq = dot(n, n);
	if (!isfinite(lenSq) || lenSq <= 1e-12f) {
		float cLenSq = dot(pC, pC);
		return cLenSq > 1e-12f ? (-pC * rsqrt(cLenSq)) : float3(0.0f, 0.0f, 1.0f);
	}
	n *= rsqrt(lenSq);
	if (dot(n, pC) > 0.0f)
		n = -n;
	return n;
}

[numthreads(64, 1, 1)] void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
	if (groupID.x >= activeChunkCount)
		return;

	ActiveSlabChunk chunk = activeSlabs[groupID.x];
	uint globalSlot = chunk.chunkBase + groupThreadID.x;
	InstanceSimData inst = instanceSimData[chunk.instanceSlot];

	uint atlasSlotPlusOne = 0u;
	if (localAtlasActiveSlots > 0u) {
		uint mapCount = 0u, mapStride = 0u;
		LocalAtlasInstanceMap.GetDimensions(mapCount, mapStride);
		if (chunk.instanceSlot < mapCount) {
			uint candidateSlot = LocalAtlasInstanceMap[chunk.instanceSlot];
			if (candidateSlot > 0u && candidateSlot <= localAtlasActiveSlots)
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
				if (inst.forceParams.y != 0.0f) {
					float speedSq = dot(particle.velocity, particle.velocity);
					if (speedSq > 1e-8f) {
						float speed = sqrt(speedSq);
						float newSpeed = max(0.0f, speed + inst.forceParams.y * deltaTime);
						particle.velocity *= (newSpeed / speed);
					}
				}
				if (inst.forceParams.z > 0.0f && inst.forceParams.w > 0.0f) {
					float3 curl = GPUParticles_CurlNoise3D(particle.position * inst.forceParams.w, totalTime);
					particle.velocity += curl * (inst.forceParams.z * deltaTime);
				}
				float airDrag = inst.forceParams2.y > 0.0f ? inst.forceParams2.y : inst.forceParams.x;
				float windScale = inst.forceParams2.x;
				GPUParticles_InstancePose localPose = (GPUParticles_InstancePose)0;
				bool hasLocalPose = false;
				if ((windScale > 0.0f && airDrag > 0.0f) || atlasSlotPlusOne > 0u)
					hasLocalPose = GPUParticles_LoadLocalPose(chunk.instanceSlot, GPUParticles_InstancePoses, localPose);
				if (airDrag > 0.0f) {
					float3 targetWind = 0.0f.xxx;
					if (windScale > 0.0f) {
						float3 windVec = worldWind.xyz * windScale;
						if (hasLocalPose) {
							float4 invRot = float4(-localPose.curRot.xyz, localPose.curRot.w);
							windVec = GPUParticles_PoseQuatRotate(invRot, windVec);
						}
						targetWind = windVec;
					}
					float decay = exp(-airDrag * deltaTime);
					particle.velocity = targetWind + (particle.velocity - targetWind) * decay;
				}
				float3 followDelta = 0.0f.xxx;
				if (inst.hostFollowDeltaAndWeight.w > 0.0f) {
					float u = saturate(max(particle.life, 0.0f) / max(particle.maxLife, 1e-5f));
					float k = inst.forceParams2.z;
					float w = (k > 0.0f) ? (inst.hostFollowDeltaAndWeight.w * pow(max(1.0f - u, 0.0f), k)) : inst.hostFollowDeltaAndWeight.w;
					followDelta = inst.hostFollowDeltaAndWeight.xyz * w;
				}
				float3 prevPos = particle.position;
				particle.position += followDelta + particle.velocity * deltaTime;
				particle.life += deltaTime;

				bool killedByDepth = false;
				if (inst.collisionParams.x > 0.5f && DepthPrevCameraPos.w > 0.5f && deltaTime > 0.0f &&
					DepthTexInfo.x >= 2.0f && DepthTexInfo.y >= 2.0f) {
					float4 clipNext = mul(DepthPrevViewProj, float4(particle.position - DepthPrevCameraPos.xyz, 1.0f));
					float4 clipPrev = mul(DepthPrevViewProj, float4(prevPos - DepthPrevCameraPos.xyz, 1.0f));
					if (clipNext.w > DepthNearFar.x && clipPrev.w > DepthNearFar.x) {
						float2 uvNext = (clipNext.xy / clipNext.w) * float2(0.5f, -0.5f) + 0.5f;
						if (uvNext.x > 0.0f && uvNext.x < 1.0f && uvNext.y > 0.0f && uvNext.y < 1.0f) {
							int2 maxPx = int2(int(DepthTexInfo.x) - 1, int(DepthTexInfo.y) - 1);
							int2 px = clamp(int2(floor(uvNext * DepthTexInfo.xy)), int2(0, 0), maxPx);
							float sceneZ = GPUParticles_PrevLinearDepth.Load(int3(px, 0));
							float pen = clipNext.w - sceneZ;
							if (isfinite(sceneZ) && sceneZ > DepthNearFar.x && sceneZ < DepthNearFar.y * 0.995f &&
								pen > 0.0f && pen < inst.collisionParams.w &&
								clipPrev.w <= sceneZ + max(particle.size * 0.5f, 4.0f)) {
								if (inst.collisionParams.x > 1.5f) {
									killedByDepth = true;
								} else {
									float3 nWS = GPUParticles_ReconstructDepthNormal5Tap(px, maxPx, sceneZ);
									float vn = dot(particle.velocity, nWS);
									if (vn < 0.0f) {
										float3 vNormal = nWS * vn;
										float3 vTangent = particle.velocity - vNormal;
										particle.velocity = vTangent * saturate(1.0f - inst.collisionParams.z) - vNormal * inst.collisionParams.y;
									}
									particle.position = prevPos + nWS * 0.5f;
								}
							}
						}
					}
				}

				if (killedByDepth) {
					particle.maxLife = 0.0f;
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
					float3 worldPos = particle.position;
					if (hasLocalPose)
						worldPos = GPUParticles_TransformPointToWorld(worldPos, localPose);
					pMin = worldPos - extent;
					pMax = worldPos + extent;
					aliveForBounds = true;
				}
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
