#pragma once
// Standalone post-sort bridge contract; no engine, asset, or D3D ownership.
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace GPUParticlesMesh::Geometry
{
	inline constexpr std::uint32_t ScanWidth = 256;
	// D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP == 27. This is a
	// representation bound, NOT a promise that a device can allocate that much.
	// Counts/prefixes use 4B, refs 8B, descriptors 16B: each ByteWidth fits UINT.
	inline constexpr std::uint32_t MaximumBufferElements = 1u << 27;
	inline constexpr std::uint32_t MaximumEntries = MaximumBufferElements;
	inline constexpr std::uint32_t MaximumDispatchGroups = 65535;
	struct Dispatch { std::uint32_t baseIndex, groups; };
	/// Split any supported list (including particle + SourceHistory Ribbon entries)
	/// into legal X dispatches. baseIndex is in entries, also for the Scan stage.
	inline std::vector<Dispatch> Dispatches(std::uint32_t count,
		std::uint32_t groupLimit = MaximumDispatchGroups)
	{
		std::vector<Dispatch> result;
		if (count > MaximumBufferElements || !groupLimit || groupLimit > MaximumDispatchGroups) return result;
		const auto totalGroups = (count + ScanWidth - 1) / ScanWidth;
		for (std::uint32_t group = 0; group < totalGroups;) {
			const auto groups = (totalGroups - group < groupLimit) ? totalGroups - group : groupLimit;
			result.push_back({group * ScanWidth, groups});
			group += groups;
		}
		return result;
	}
	inline constexpr std::uint32_t DefaultTriangleLimit = 1048576;
	inline constexpr std::uint64_t DefaultBudget = 256ull * 1024 * 1024;
	struct Descriptor { std::uint32_t type, meshTriangleCount, crossPlaneCount, valid; };
	struct TriangleReference { std::uint32_t sortedEntryIndex, triangleLocalIndex; };
	// b0, mirrored by MeshTriangleCommon.hlsli. All counts are explicit logical
	// ranges, also checked against actual SRV/UAV dimensions by the shaders.
	struct alignas(16) Constants {
		std::uint32_t entryCount{}, particleCount{}, descriptorCount{}, ribbonCount{};
		std::uint32_t outputCapacity{}, triangleLimit{DefaultTriangleLimit}, epoch{}, expectedEpoch{};
		std::uint32_t ready{}, scanCount{}, baseIndex{}, phase{};
		std::uint32_t reserved[4]{};
	};
	static_assert(sizeof(Descriptor) == 16 && sizeof(TriangleReference) == 8 && sizeof(Constants) == 64);
	static_assert(offsetof(Constants, outputCapacity) == 16 && offsetof(Constants, ready) == 32);
	struct Level { std::uint32_t count, blocks; };
	struct ResourcePlan {
		bool valid{};
		std::uint64_t bytes{}, potentialTriangles{};
		std::uint32_t entryCapacity{}, triangleCapacity{}, descriptorCapacity{};
		std::vector<Level> levels;
	};
	struct Population { Descriptor geometry; std::uint32_t entries; };
	/// Conservative upper bound, including ALL old forms (Ribbon entries are segments).
	/// Unknown/Volume/unready descriptors are rejected, never treated as Billboard.
	inline bool PotentialTriangles(const std::vector<Population>& populations, std::uint64_t& total)
	{
		total = 0;
		for (const auto& population : populations) {
			const auto& d = population.geometry;
			std::uint64_t triangles = 0;
			if (d.valid != 1) return false;
			switch (d.type) {
			case 0: case 3: triangles = 2; break;
			case 2: if (!d.crossPlaneCount || d.crossPlaneCount > 0x7fffffffu) return false; triangles = 2ull * d.crossPlaneCount; break;
			case 4: if (!d.meshTriangleCount) return false; triangles = d.meshTriangleCount; break;
			default: return false;
			}
			const auto contribution = triangles * population.entries; // uint32 * uint32 fits uint64
			if (contribution > std::numeric_limits<std::uint64_t>::max() - total) return false;
			total += contribution;
		}
		return true;
	}
	/// Resource bytes include descriptor, count, every prefix/block sum level,
	/// 8B triangle refs, 16B status, 16B indirect args, and the 64B constant buffer.
	/// Existing sort/particle SRVs are borrowed, not charged twice. Caller must add
	/// assets/sidecars/transaction overlap to the global Mesh peak independently.
	/// potential may exceed capacity: GPU actual-count guard then rejects that frame.
	inline ResourcePlan Plan(std::uint32_t entries, std::uint32_t triangles,
		std::uint32_t descriptors, std::uint64_t potential, std::uint64_t budget = DefaultBudget)
	{
		ResourcePlan p;
		if (entries > MaximumEntries || !triangles || triangles > MaximumBufferElements || !descriptors ||
			descriptors > MaximumBufferElements || potential > 0xffffffffull) return p;
		p.entryCapacity = entries; p.triangleCapacity = triangles; p.descriptorCapacity = descriptors;
		p.potentialTriangles = potential;
		const auto count = entries ? entries : 1u; // D3D buffers cannot be empty
		p.bytes = 16ull * descriptors + 4ull * count + 8ull * triangles + 16 + 16 + sizeof(Constants);
		for (auto n = count;;) {
			const auto blocks = (n + ScanWidth - 1) / ScanWidth;
			p.levels.push_back({n, blocks});
			p.bytes += 4ull * n + 4ull * blocks;
			if (blocks == 1) break;
			n = blocks;
		}
		p.valid = p.bytes <= budget;
		return p;
	}
}
