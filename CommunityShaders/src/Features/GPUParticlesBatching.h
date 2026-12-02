#pragma once

#include <cstdint>
#include <vector>

namespace GPUParticlesBatch
{
	inline constexpr uint32_t kSlabChunkSize = 64u;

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
		float overrides[4]{};               // x = rateScale, y = emissiveScale, z = activeFlag, w = reserved
	};
	static_assert(sizeof(InstanceSimData) == 160);

	struct alignas(16) EmitPrefixEntry
	{
		uint32_t prefixEnd = 0;
		uint32_t prefixStart = 0;
		uint32_t instanceSlot = 0;
		uint32_t spawnCount = 0;
	};
	static_assert(sizeof(EmitPrefixEntry) == 16);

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
