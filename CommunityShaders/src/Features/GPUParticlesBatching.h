#pragma once

#include <cstdint>
#include <vector>

namespace GPUParticlesBatch
{
	inline constexpr uint32_t kSlabChunkSize = 64u;
	inline constexpr uint32_t kSlabMetaPageSlots = 64u;
	inline constexpr uint32_t kSlabMetaNoSidecar = 0xFFFFFFFFu;
	inline constexpr uint32_t kSlabMetaFlagActive = 1u << 0;
	inline constexpr uint32_t kSlabMetaFlagDraining = 1u << 1;
	inline constexpr uint32_t kSlabMetaFlagOcclude = 1u << 2;
	inline constexpr uint32_t kSlabMetaFlagLocalSpace = 1u << 3;

	struct alignas(16) SlabMetaEntry
	{
		uint32_t instanceId = 0xFFFFFFFFu;
		uint32_t sidecarSlabBase = kSlabMetaNoSidecar;
		uint32_t renderMode = 0;
		uint32_t flags = 0;
	};
	static_assert(sizeof(SlabMetaEntry) == 16);

	struct alignas(16) InstancePoseEntry
	{
		float curPos[4]{};   // xyz = world origin, w = 1.0f if LocalSpace else 0.0f
		float curRot[4]{};   // unit quaternion (x, y, z, w)
		float prevPos[4]{};  // xyz = previous world origin, w = 1.0f if prev valid else 0.0f
		float prevRot[4]{};  // unit quaternion (x, y, z, w)
	};
	static_assert(sizeof(InstancePoseEntry) == 64);

	struct alignas(16) SortWorkSpan
	{
		uint32_t entryStart = 0;
		uint32_t entryEnd = 0;
		uint32_t slotBase = 0;
		uint32_t maxParticles = 0;
		uint32_t crossPlanes = 0;
		uint32_t pad0 = 0;
		uint32_t pad1 = 0;
		uint32_t pad2 = 0;
	};
	static_assert(sizeof(SortWorkSpan) == 32);

	struct DynamicRenderParticipant
	{
		uint32_t slot = 0;
		uint32_t globalInstanceId = 0;
		uint32_t slotBase = 0;
		uint32_t quota = 0;
		uint32_t renderMode = 0;
		uint32_t crossPlanes = 0;
		uint32_t sidecarSlabBase = kSlabMetaNoSidecar;
		uint32_t presetEmitterIndex = 0xFFFFFFFFu;
		uint32_t meshTriangles = 0;
		uint32_t ribbonDense = 0xFFFFFFFFu;
		uint32_t ribbonEntries = 0;
		uint8_t sidecarKind = 0;
		bool occlude = true;
		bool draining = false;
		bool isOpaque = false;
		bool localSpace = false;
		float litAmount = 0.0f;
		uint32_t receiveParticleLights = 0u;
		uint32_t receiveLightMask = 0xFFu;
		uint32_t lightCacheMode = 0u;
		bool emitsLight = false;
		float dirWrap = 0.0f;
	};

	struct alignas(16) InstanceSimData
	{
		float positionAndRadius[4]{};       // xyz = position, w = radius
		float prevPositionAndSpread[4]{};   // xyz = prevPosition, w = spread
		float directionAndSpeedMin[4]{};    // xyz = direction, w = speedMin
		float gravityAndSpeedMax[4]{};      // xyz = gravity, w = speedMax
		float lifeAndShapeBias[4]{};        // x = lifeMin, y = lifeMax, z = surfaceBias, w = shapeHeight
		float halfExtentsAndJitter[4]{};    // xyz = halfExtents, w = shapeJitter
		float nativeBirthVelocity[4]{};     // xyz = velocity, w = validFlag
		uint32_t slotParams[4]{};           // x = slotBase, y = quota, z = instanceSlot, w = deadCountIndex
		uint32_t shapeParams[4]{};          // x = shapeType, y = shapeMode, z = spawnCount, w = reserved
		float overrides[4]{};               // x = rateScale, y = emissiveScale, z = activeFlag, w = effectiveSizeJitterRange (0 = off, 0.25 = 0.75..1.25)
		float forceParams[4]{};             // x = drag, y = axialAccel, z = turbulenceStrength, w = turbulenceFreq
		float shapeOrientation[4]{};        // unit quaternion (x,y,z,w); w=0 && xyz=0 => legacy Direction-derived frame
		float collisionParams[4]{};         // x = mode (0=Off,1=Bounce,2=Kill), y = restitution, z = tangentialDamping, w = thickness
		float forceParams2[4]{};            // x = windScale, y = effectiveAirDrag, z = hostFollowFalloff, w = reserved
		float hostFollowDeltaAndWeight[4]{}; // xyz = safeFollowDelta, w = effectiveFollowWeight
	};
	static_assert(sizeof(InstanceSimData) == 240);

	struct alignas(16) SimulateBatchedCBData
	{
		float deltaTime = 0.0f;
		uint32_t activeChunkCount = 0;
		uint32_t localAtlasActiveSlots = 0;
		float totalTime = 0.0f;
		float worldWind[4]{};               // xyz = world wind velocity (units/s), w = reserved
	};
	static_assert(sizeof(SimulateBatchedCBData) == 32);

	struct alignas(16) EmitPrefixEntry
	{
		uint32_t prefixEnd = 0;
		uint32_t prefixStart = 0;
		uint32_t instanceSlot = 0;
		uint32_t spawnCount = 0;
		uint32_t burstSpawnCount = 0; // Point-spread bursts occupy [0, burstSpawnCount); 0 => all Path
		float burstTime = 1.0f;
		uint32_t pad0 = 0;
		uint32_t pad1 = 0;
	};
	static_assert(sizeof(EmitPrefixEntry) == 32);

	struct ActiveSlabChunk
	{
		uint32_t chunkBase = 0;
		uint32_t instanceSlot = 0;
	};
	static_assert(sizeof(ActiveSlabChunk) == 8);

	inline constexpr bool IsAnalyticFastPath(uint32_t a_shapeType) noexcept
	{
		// 0=Sphere, 1=Box, 2=Cone, 3=Cylinder; 4=PointCloud, 5=Mesh use dedicated SRV paths.
		return a_shapeType <= 3u;
	}

	class BatchFrameBuilder
	{
	public:
		static uint32_t BuildEmitPrefixTable(
			const std::vector<InstanceSimData>& a_instances,
			std::vector<EmitPrefixEntry>& a_outPrefix,
			std::vector<uint32_t>& a_outDedicatedSlots)
		{
			a_outPrefix.clear();
			a_outDedicatedSlots.clear();
			uint32_t totalFastSpawns = 0;

			for (const auto& inst : a_instances) {
				const uint32_t quota = inst.slotParams[1];
				const uint32_t instanceSlot = inst.slotParams[2];
				const uint32_t shapeType = inst.shapeParams[0];
				const uint32_t spawnCount = inst.shapeParams[2];
				if (quota == 0 || spawnCount == 0 || inst.overrides[2] <= 0.0f)
					continue;

				if (IsAnalyticFastPath(shapeType)) {
					EmitPrefixEntry entry{};
					entry.prefixStart = totalFastSpawns;
					totalFastSpawns += spawnCount;
					entry.prefixEnd = totalFastSpawns;
					entry.instanceSlot = instanceSlot;
					entry.spawnCount = spawnCount;
					a_outPrefix.push_back(entry);
				} else {
					a_outDedicatedSlots.push_back(instanceSlot);
				}
			}
			return totalFastSpawns;
		}

		static void BuildActiveSlabTable(
			const std::vector<InstanceSimData>& a_instances,
			std::vector<ActiveSlabChunk>& a_outChunks)
		{
			a_outChunks.clear();
			for (const auto& inst : a_instances) {
				const uint32_t slotBase = inst.slotParams[0];
				const uint32_t quota = inst.slotParams[1];
				const uint32_t instanceSlot = inst.slotParams[2];
				if (quota == 0)
					continue;

				const uint32_t chunkCount = (quota + kSlabChunkSize - 1u) / kSlabChunkSize;
				for (uint32_t c = 0; c < chunkCount; ++c) {
					a_outChunks.push_back(ActiveSlabChunk{
						slotBase + c * kSlabChunkSize,
						instanceSlot });
				}
			}
		}
	};
}
