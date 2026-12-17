#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace GPUParticlesKernel
{
	using InstanceToken = uint64_t;
	inline constexpr InstanceToken kInvalidToken = 0;

	inline constexpr uint32_t TokenSlot(InstanceToken a_token) noexcept
	{
		return static_cast<uint32_t>(a_token & 0xFFFFFFFFull);
	}

	inline constexpr uint32_t TokenGeneration(InstanceToken a_token) noexcept
	{
		return static_cast<uint32_t>(a_token >> 32);
	}

	inline constexpr InstanceToken MakeToken(uint32_t a_generation, uint32_t a_slot) noexcept
	{
		return (static_cast<uint64_t>(a_generation) << 32) | static_cast<uint64_t>(a_slot);
	}

	struct SubpoolDemand
	{
		uint32_t crossSlots = 0;
		uint32_t ribbonStreams = 0;
		uint32_t meshInstances = 0;
		uint32_t surfaceBounceSlots = 0;
		uint32_t sceneMeshCaptureTargets = 0;
		uint32_t sceneLights = 0;
	};

	enum class SimBackend : uint8_t
	{
		GpuBatched = 0,
		CpuNativePick = 1,
		GpuDistanceField = 2,
		DrainOnly = 3
	};

	enum class CollisionOverflowPolicy : uint8_t
	{
		RejectSpawn = 0,
		DowngradeToGpu = 1,
		PreemptThenReject = 2,
		PreemptThenDowngrade = 3
	};

	struct PreemptionUtility
	{
		uint8_t priority = 1u;
		bool hasDist = false;
		float distSq = 0.0f;
		uint64_t token = 0;

		static bool CanPreempt(const PreemptionUtility& a_cand, const PreemptionUtility& a_victim, float a_hysteresis = 150.0f) noexcept
		{
			if (a_victim.priority < a_cand.priority)
				return true;
			if (a_victim.priority > a_cand.priority)
				return false;
			if (!a_cand.hasDist || !a_victim.hasDist)
				return false;
			const float threshold = std::sqrt(a_cand.distSq) + a_hysteresis;
			return a_victim.distSq > threshold * threshold;
		}
	};

	struct ContactAdmissionTelemetry
	{
		uint32_t usedSlots = 0;
		uint32_t capacitySlots = 0;
		uint32_t cpuActiveCount = 0;
		uint32_t drainOnlyCount = 0;
		uint32_t downgradedActiveCount = 0;
		uint64_t preemptedTotal = 0;
		uint64_t downgradedTotal = 0;
		uint64_t rejectedTotal = 0;
		uint64_t infeasibleTotal = 0;
		std::string lastEventPreset;
		uint32_t lastEventNeed = 0;
		uint32_t lastEventAvail = 0;
		const char* lastEventReason = "";
		uint64_t eventVersion = 0;
	};

	struct ContactSlabAllocation
	{
		uint32_t offset = 0;
		uint32_t count = 0;
		bool valid = false;
	};

	class Tier1ContactArena
	{
	public:
		struct Interval
		{
			uint32_t offset = 0;
			uint32_t count = 0;
		};

		void Configure(uint32_t a_capacity) noexcept
		{
			capacity_ = a_capacity;
			Reset();
		}

		void Reset() noexcept
		{
			allocatedSlots_ = 0;
			freeIntervals_.clear();
			if (capacity_ > 0u) {
				freeIntervals_.push_back({ 0u, capacity_ });
			}
		}

		bool Allocate(uint32_t a_count, ContactSlabAllocation& a_out) noexcept
		{
			a_out = {};
			if (a_count == 0u || a_count > capacity_)
				return false;
			for (size_t i = 0; i < freeIntervals_.size(); ++i) {
				auto& seg = freeIntervals_[i];
				if (seg.count < a_count)
					continue;
				a_out = { seg.offset, a_count, true };
				if (seg.count == a_count) {
					freeIntervals_.erase(freeIntervals_.begin() + static_cast<ptrdiff_t>(i));
				} else {
					seg.offset += a_count;
					seg.count -= a_count;
				}
				allocatedSlots_ += a_count;
				return true;
			}
			return false;
		}

		void Free(ContactSlabAllocation& a_alloc) noexcept
		{
			if (!a_alloc.valid || a_alloc.count == 0u) {
				a_alloc = {};
				return;
			}
			InsertAndCoalesce(freeIntervals_, { a_alloc.offset, a_alloc.count });
			allocatedSlots_ -= std::min(allocatedSlots_, a_alloc.count);
			a_alloc = {};
		}

		bool CanFitWithFreed(uint32_t a_count, const std::vector<ContactSlabAllocation>& a_freed) const noexcept
		{
			if (a_count == 0u || a_count > capacity_)
				return false;
			std::vector<Interval> merged = freeIntervals_;
			merged.reserve(merged.size() + a_freed.size());
			for (const auto& slab : a_freed) {
				if (slab.valid && slab.count > 0u)
					InsertAndCoalesce(merged, { slab.offset, slab.count });
			}
			for (const auto& seg : merged) {
				if (seg.count >= a_count)
					return true;
			}
			return false;
		}

		uint32_t Capacity() const noexcept { return capacity_; }
		uint32_t AllocatedSlots() const noexcept { return allocatedSlots_; }
		uint32_t FreeSlots() const noexcept { return capacity_ > allocatedSlots_ ? capacity_ - allocatedSlots_ : 0u; }

	private:
		static void InsertAndCoalesce(std::vector<Interval>& a_intervals, Interval a_item) noexcept
		{
			auto pos = std::lower_bound(a_intervals.begin(), a_intervals.end(), a_item.offset,
				[](const Interval& a_lhs, uint32_t a_off) { return a_lhs.offset < a_off; });
			pos = a_intervals.insert(pos, a_item);
			size_t idx = static_cast<size_t>(pos - a_intervals.begin());
			if (idx > 0u) {
				auto& prev = a_intervals[idx - 1u];
				if (prev.offset + prev.count == a_intervals[idx].offset) {
					prev.count += a_intervals[idx].count;
					a_intervals.erase(a_intervals.begin() + static_cast<ptrdiff_t>(idx));
					--idx;
				}
			}
			while (idx + 1u < a_intervals.size() &&
				   a_intervals[idx].offset + a_intervals[idx].count == a_intervals[idx + 1u].offset) {
				a_intervals[idx].count += a_intervals[idx + 1u].count;
				a_intervals.erase(a_intervals.begin() + static_cast<ptrdiff_t>(idx + 1u));
			}
		}

		uint32_t capacity_ = 0;
		uint32_t allocatedSlots_ = 0;
		std::vector<Interval> freeIntervals_;
	};

	struct SubpoolLimits
	{
		uint32_t crossSlots = 0;
		uint32_t ribbonStreams = 0;
		uint32_t meshInstances = 0;
		uint32_t surfaceBounceSlots = 0;
		uint32_t sceneMeshCaptureTargets = 8;
		uint32_t sceneLights = 64;
	};

	struct SubpoolReservation
	{
		SubpoolDemand used{};
		bool active = false;
	};

	class SubpoolArena
	{
	public:
		void Configure(const SubpoolLimits& a_limits) noexcept
		{
			limits_ = a_limits;
			used_ = {};
		}

		void SetSurfaceBounceLimit(uint32_t a_slots) noexcept
		{
			limits_.surfaceBounceSlots = a_slots;
		}

		void Reset() noexcept
		{
			used_ = {};
		}

		bool TryReserve(const SubpoolDemand& a_demand, SubpoolReservation& a_out) noexcept
		{
			if (used_.crossSlots + a_demand.crossSlots > limits_.crossSlots ||
				used_.ribbonStreams + a_demand.ribbonStreams > limits_.ribbonStreams ||
				used_.meshInstances + a_demand.meshInstances > limits_.meshInstances ||
				used_.surfaceBounceSlots + a_demand.surfaceBounceSlots > limits_.surfaceBounceSlots ||
				used_.sceneMeshCaptureTargets + a_demand.sceneMeshCaptureTargets > limits_.sceneMeshCaptureTargets ||
				used_.sceneLights + a_demand.sceneLights > limits_.sceneLights) {
				return false;
			}
			used_.crossSlots += a_demand.crossSlots;
			used_.ribbonStreams += a_demand.ribbonStreams;
			used_.meshInstances += a_demand.meshInstances;
			used_.surfaceBounceSlots += a_demand.surfaceBounceSlots;
			used_.sceneMeshCaptureTargets += a_demand.sceneMeshCaptureTargets;
			used_.sceneLights += a_demand.sceneLights;
			a_out.used = a_demand;
			a_out.active = true;
			return true;
		}

		void ReserveAdditionalSurfaceBounce(SubpoolReservation& a_res, uint32_t a_slots) noexcept
		{
			if (!a_res.active || a_slots == 0u)
				return;
			used_.surfaceBounceSlots += a_slots;
			a_res.used.surfaceBounceSlots += a_slots;
		}

		void ReleasePartialSurfaceBounce(SubpoolReservation& a_res) noexcept
		{
			if (!a_res.active || a_res.used.surfaceBounceSlots == 0u)
				return;
			used_.surfaceBounceSlots -= std::min(used_.surfaceBounceSlots, a_res.used.surfaceBounceSlots);
			a_res.used.surfaceBounceSlots = 0u;
		}

		void Release(SubpoolReservation& a_res) noexcept
		{
			if (!a_res.active)
				return;
			used_.crossSlots -= std::min(used_.crossSlots, a_res.used.crossSlots);
			used_.ribbonStreams -= std::min(used_.ribbonStreams, a_res.used.ribbonStreams);
			used_.meshInstances -= std::min(used_.meshInstances, a_res.used.meshInstances);
			used_.surfaceBounceSlots -= std::min(used_.surfaceBounceSlots, a_res.used.surfaceBounceSlots);
			used_.sceneMeshCaptureTargets -= std::min(used_.sceneMeshCaptureTargets, a_res.used.sceneMeshCaptureTargets);
			used_.sceneLights -= std::min(used_.sceneLights, a_res.used.sceneLights);
			a_res = {};
		}

		const SubpoolDemand& Used() const noexcept { return used_; }
		const SubpoolLimits& Limits() const noexcept { return limits_; }

	private:
		SubpoolLimits limits_{};
		SubpoolDemand used_{};
	};

	struct SlabAllocation
	{
		uint32_t slotBase = 0;
		uint32_t quota = 0;
		uint32_t superblockIndex = 0;
		uint32_t superblockCount = 1;
		uint32_t subIndex = 0;
		bool valid = false;
	};

	class TwoLevelSlabAllocator
	{
	public:
		static constexpr uint32_t kSuperblockSlots = 4096u;
		static constexpr std::array<uint32_t, 4> kSizeClasses = { 64u, 256u, 1024u, 4096u };

		static constexpr uint32_t QuantizeQuota(uint32_t a_requested, bool a_allowMultiSuperblock = false) noexcept
		{
			if (a_requested == 0)
				return 0;
			if (a_requested <= kSuperblockSlots) {
				for (uint32_t sc : kSizeClasses) {
					if (a_requested <= sc)
						return sc;
				}
				return kSuperblockSlots;
			}
			if (!a_allowMultiSuperblock)
				return kSuperblockSlots;
			if (a_requested > (UINT32_MAX - kSuperblockSlots))
				return 0;
			const uint32_t blocks = (a_requested + kSuperblockSlots - 1u) / kSuperblockSlots;
			return blocks * kSuperblockSlots;
		}

		static constexpr uint32_t ClassIndex(uint32_t a_sizeClass) noexcept
		{
			switch (a_sizeClass) {
			case 64u:
				return 0;
			case 256u:
				return 1;
			case 1024u:
				return 2;
			case 4096u:
				return 3;
			default:
				return 0;
			}
		}

		void Configure(uint32_t a_baseSlot, uint32_t a_superblockCount)
		{
			baseSlot_ = a_baseSlot;
			superblocks_.resize(a_superblockCount);
			Reset();
		}

		void Reset()
		{
			freeSuperblocks_.clear();
			for (auto& partial : partialByClass_)
				partial.clear();

			for (uint32_t i = 0; i < static_cast<uint32_t>(superblocks_.size()); ++i) {
				auto& sb = superblocks_[i];
				sb.baseSlot = baseSlot_ + i * kSuperblockSlots;
				sb.sizeClass = 0;
				sb.freeMask = 0;
				sb.allocatedCount = 0;
				sb.inPartialList = false;
			}
			// Push in reverse so index 0 is popped first.
			for (uint32_t i = static_cast<uint32_t>(superblocks_.size()); i > 0; --i) {
				freeSuperblocks_.push_back(i - 1);
			}
		}

		bool Allocate(uint32_t a_requestedSlots, SlabAllocation& a_out, bool a_allowMultiSuperblock = false)
		{
			a_out = {};
			const uint32_t sizeClass = QuantizeQuota(a_requestedSlots, a_allowMultiSuperblock);
			if (sizeClass == 0)
				return false;

			if (sizeClass > kSuperblockSlots) {
				const uint32_t blocks = sizeClass / kSuperblockSlots;
				if (blocks == 0 || blocks > superblocks_.size())
					return false;
				uint32_t runStart = UINT32_MAX;
				uint32_t runLen = 0;
				for (uint32_t i = 0; i < static_cast<uint32_t>(superblocks_.size()); ++i) {
					if (superblocks_[i].sizeClass == 0) {
						if (runLen == 0)
							runStart = i;
						if (++runLen == blocks)
							break;
					} else {
						runStart = UINT32_MAX;
						runLen = 0;
					}
				}
				if (runLen < blocks || runStart == UINT32_MAX)
					return false;
				for (uint32_t k = 0; k < blocks; ++k) {
					auto& sb = superblocks_[runStart + k];
					sb.sizeClass = kSuperblockSlots;
					sb.freeMask = 0;
					sb.allocatedCount = 1;
					sb.inPartialList = false;
				}
				a_out.slotBase = superblocks_[runStart].baseSlot;
				a_out.quota = sizeClass;
				a_out.superblockIndex = runStart;
				a_out.superblockCount = blocks;
				a_out.subIndex = 0;
				a_out.valid = true;
				return true;
			}

			const uint32_t clsIdx = ClassIndex(sizeClass);
			uint32_t sbIdx = UINT32_MAX;

			auto& partials = partialByClass_[clsIdx];
			while (!partials.empty()) {
				const uint32_t candidate = partials.back();
				if (superblocks_[candidate].sizeClass == sizeClass && superblocks_[candidate].freeMask != 0) {
					sbIdx = candidate;
					break;
				}
				superblocks_[candidate].inPartialList = false;
				partials.pop_back();
			}

			if (sbIdx == UINT32_MAX) {
				while (!freeSuperblocks_.empty()) {
					const uint32_t candidate = freeSuperblocks_.back();
					freeSuperblocks_.pop_back();
					if (superblocks_[candidate].sizeClass == 0) {
						sbIdx = candidate;
						break;
					}
				}
				if (sbIdx == UINT32_MAX)
					return false;
				auto& sb = superblocks_[sbIdx];
				sb.sizeClass = sizeClass;
				const uint32_t subCount = kSuperblockSlots / sizeClass;
				sb.freeMask = (subCount >= 64u) ? ~0ull : ((1ull << subCount) - 1ull);
				sb.allocatedCount = 0;
				sb.inPartialList = true;
				partials.push_back(sbIdx);
			}

			auto& sb = superblocks_[sbIdx];
			const uint32_t subIdx = static_cast<uint32_t>(std::countr_zero(sb.freeMask));
			sb.freeMask &= ~(1ull << subIdx);
			++sb.allocatedCount;

			if (sb.freeMask == 0 && !partials.empty() && partials.back() == sbIdx) {
				sb.inPartialList = false;
				partials.pop_back();
			}

			a_out.slotBase = sb.baseSlot + subIdx * sizeClass;
			a_out.quota = sizeClass;
			a_out.superblockIndex = sbIdx;
			a_out.superblockCount = 1u;
			a_out.subIndex = subIdx;
			a_out.valid = true;
			return true;
		}

		void Free(SlabAllocation& a_alloc)
		{
			if (!a_alloc.valid || a_alloc.superblockIndex >= superblocks_.size())
				return;
			if (a_alloc.superblockCount > 1u) {
				if (a_alloc.superblockIndex + a_alloc.superblockCount > superblocks_.size()) {
					a_alloc = {};
					return;
				}
				for (uint32_t k = 0; k < a_alloc.superblockCount; ++k) {
					const uint32_t idx = a_alloc.superblockIndex + k;
					auto& sb = superblocks_[idx];
					sb.sizeClass = 0;
					sb.freeMask = 0;
					sb.allocatedCount = 0;
					sb.inPartialList = false;
					freeSuperblocks_.push_back(idx);
				}
				a_alloc = {};
				return;
			}
			auto& sb = superblocks_[a_alloc.superblockIndex];
			if (sb.sizeClass != a_alloc.quota || a_alloc.subIndex >= 64u)
				return;

			const uint64_t bit = 1ull << a_alloc.subIndex;
			if ((sb.freeMask & bit) != 0) {
				a_alloc = {};
				return;
			}

			const bool wasFull = (sb.freeMask == 0);
			sb.freeMask |= bit;
			if (sb.allocatedCount > 0)
				--sb.allocatedCount;

			if (sb.allocatedCount == 0) {
				const uint32_t clsIdx = ClassIndex(sb.sizeClass);
				auto& partials = partialByClass_[clsIdx];
				if (sb.inPartialList) {
					auto it = std::find(partials.begin(), partials.end(), a_alloc.superblockIndex);
					if (it != partials.end()) {
						*it = partials.back();
						partials.pop_back();
					}
					sb.inPartialList = false;
				}
				sb.sizeClass = 0;
				sb.freeMask = 0;
				freeSuperblocks_.push_back(a_alloc.superblockIndex);
			} else if (wasFull && !sb.inPartialList) {
				const uint32_t clsIdx = ClassIndex(sb.sizeClass);
				sb.inPartialList = true;
				partialByClass_[clsIdx].push_back(a_alloc.superblockIndex);
			}
			a_alloc = {};
		}

		uint32_t SuperblockCount() const noexcept { return static_cast<uint32_t>(superblocks_.size()); }
		uint32_t FreeSuperblockCount() const noexcept
		{
			uint32_t count = 0;
			for (const auto& sb : superblocks_) {
				if (sb.sizeClass == 0)
					++count;
			}
			return count;
		}

	private:
		struct Superblock
		{
			uint32_t baseSlot = 0;
			uint32_t sizeClass = 0;
			uint64_t freeMask = 0;
			uint32_t allocatedCount = 0;
			bool inPartialList = false;
		};

		uint32_t baseSlot_ = 0;
		std::vector<Superblock> superblocks_;
		std::vector<uint32_t> freeSuperblocks_;
		std::array<std::vector<uint32_t>, 4> partialByClass_{};
	};

	enum class SidecarKind : uint8_t
	{
		None = 0,
		CrossState = 1,
		MeshState = 2,
		RibbonChain = 3,
		Count = 4
	};

	class SidecarSlabArena
	{
	public:
		void Configure(uint32_t a_baseSlot, uint32_t a_superblockCount, uint32_t a_elementStride, uint64_t a_budgetBytes = UINT64_MAX)
		{
			elementStride_ = a_elementStride;
			budgetBytes_ = a_budgetBytes;
			uint32_t effectiveSuperblocks = a_superblockCount;
			if (a_elementStride > 0 && a_budgetBytes < UINT64_MAX) {
				const uint64_t superblockBytes = static_cast<uint64_t>(TwoLevelSlabAllocator::kSuperblockSlots) * a_elementStride;
				const uint64_t maxSuperblocks = superblockBytes > 0 ? (a_budgetBytes / superblockBytes) : 0ull;
				effectiveSuperblocks = static_cast<uint32_t>(std::min<uint64_t>(a_superblockCount, maxSuperblocks));
			}
			allocator_.Configure(a_baseSlot, effectiveSuperblocks);
			allocatedSlots_ = 0;
		}

		void Reset()
		{
			allocator_.Reset();
			allocatedSlots_ = 0;
		}

		bool Allocate(uint32_t a_requestedSlots, SlabAllocation& a_out, bool a_allowMultiSuperblock = false)
		{
			if (!allocator_.Allocate(a_requestedSlots, a_out, a_allowMultiSuperblock))
				return false;
			allocatedSlots_ += a_out.quota;
			return true;
		}

		void Free(SlabAllocation& a_alloc)
		{
			const uint32_t freedQuota = a_alloc.valid ? a_alloc.quota : 0u;
			allocator_.Free(a_alloc);
			allocatedSlots_ -= std::min(allocatedSlots_, freedQuota);
		}

		uint32_t ElementStride() const noexcept { return elementStride_; }
		uint64_t BudgetBytes() const noexcept { return budgetBytes_; }
		uint32_t AllocatedSlots() const noexcept { return allocatedSlots_; }
		uint32_t TotalSlots() const noexcept { return allocator_.SuperblockCount() * TwoLevelSlabAllocator::kSuperblockSlots; }
		uint64_t AllocatedBytes() const noexcept { return static_cast<uint64_t>(allocatedSlots_) * elementStride_; }
		uint32_t SuperblockCount() const noexcept { return allocator_.SuperblockCount(); }
		uint32_t FreeSuperblockCount() const noexcept { return allocator_.FreeSuperblockCount(); }

	private:
		TwoLevelSlabAllocator allocator_{};
		uint32_t elementStride_ = 0;
		uint64_t budgetBytes_ = UINT64_MAX;
		uint32_t allocatedSlots_ = 0;
	};

	struct ArchetypeDesc
	{
		SidecarKind sidecarKind = SidecarKind::None;
		uint32_t sidecarStride = 0;
		uint32_t sortPrimitivesPerParticle = 1u;
		bool parallelSoAMotion = false;
		bool usesMainPool = true;
		SimBackend defaultSimBackend = SimBackend::GpuBatched;
	};

	struct ArchetypeSummary
	{
		std::string name;
		uint32_t requestedQuota = 0;
		uint32_t quantizedQuota = 0;
		float lifeMax = 1.0f;
		float ribbonLifetime = 0.0f;
		bool needsAsyncAsset = false;
		SubpoolDemand subpoolDemand{};
		ArchetypeDesc desc{};
		/** @brief TriggerBurst's default size, from ComputeDefaultBurstCount. */
		uint32_t defaultBurstCount = 0;
	};

	/** @brief TriggerBurst's default size: [Burst] Count, or 32 (the 1.36.0 size) when it is unset or 0, never more than MaxParticles. */
	inline constexpr uint32_t ComputeDefaultBurstCount(uint32_t a_burstCount, uint32_t a_maxParticles) noexcept
	{
		return std::min(a_burstCount > 0 ? a_burstCount : 32u, a_maxParticles);
	}

	class ArchetypeRegistry
	{
	public:
		explicit ArchetypeRegistry(std::vector<ArchetypeSummary> a_items) :
			items_(std::move(a_items))
		{
			nameToIndex_.reserve(items_.size());
			for (uint32_t i = 0; i < static_cast<uint32_t>(items_.size()); ++i) {
				nameToIndex_[items_[i].name] = i;
			}
		}

		const ArchetypeSummary* Find(std::string_view a_name) const noexcept
		{
			const auto it = nameToIndex_.find(std::string(a_name));
			if (it == nameToIndex_.end())
				return nullptr;
			return &items_[it->second];
		}

		size_t Size() const noexcept { return items_.size(); }

	private:
		std::vector<ArchetypeSummary> items_;
		std::unordered_map<std::string, uint32_t> nameToIndex_;
	};

	class ArchetypeStore
	{
	public:
		ArchetypeStore() :
			registry_(std::make_shared<const ArchetypeRegistry>(std::vector<ArchetypeSummary>{}))
		{}

		std::shared_ptr<const ArchetypeRegistry> Snapshot() const
		{
			std::shared_lock lock(mutex_);
			return registry_;
		}

		void Replace(std::shared_ptr<const ArchetypeRegistry> a_next)
		{
			if (!a_next)
				a_next = std::make_shared<const ArchetypeRegistry>(std::vector<ArchetypeSummary>{});
			std::unique_lock lock(mutex_);
			registry_ = std::move(a_next);
		}

	private:
		mutable std::shared_mutex mutex_;
		std::shared_ptr<const ArchetypeRegistry> registry_;
	};

	enum class HostKind : uint8_t
	{
		WorldPosition = 0,
		ObjectRefHandle,
		ObjectRefNode,
		ActiveEffectTriple
	};

	struct ActiveEffectKey
	{
		uint32_t actorHandle = 0;
		uint16_t uniqueId = 0;
		uint32_t effectFormId = 0;

		bool operator==(const ActiveEffectKey& a_other) const noexcept
		{
			return actorHandle == a_other.actorHandle &&
				   uniqueId == a_other.uniqueId &&
				   effectFormId == a_other.effectFormId;
		}
	};

	struct ActiveEffectKeyHash
	{
		size_t operator()(const ActiveEffectKey& a_key) const noexcept
		{
			uint64_t h = static_cast<uint64_t>(a_key.actorHandle) * 0x9E3779B97F4A7C15ull;
			h ^= static_cast<uint64_t>(a_key.uniqueId) * 0xBF58476D1CE4E5B9ull;
			h ^= static_cast<uint64_t>(a_key.effectFormId) * 0x94D049BB133111EBull;
			return static_cast<size_t>(h ^ (h >> 30));
		}
	};

	inline constexpr uint64_t HashTag(std::string_view a_str) noexcept
	{
		uint64_t h = 14695981039346656037ull;
		for (unsigned char c : a_str) {
			h ^= static_cast<uint64_t>(c);
			h *= 1099511628211ull;
		}
		return h;
	}

	struct TagKey
	{
		uint32_t targetHandle = 0;
		uint64_t tagHash = 0;

		bool operator==(const TagKey& a_other) const noexcept
		{
			return targetHandle == a_other.targetHandle && tagHash == a_other.tagHash;
		}
	};

	struct TagKeyHash
	{
		size_t operator()(const TagKey& a_key) const noexcept
		{
			uint64_t h = static_cast<uint64_t>(a_key.targetHandle) * 0x9E3779B97F4A7C15ull;
			h ^= a_key.tagHash;
			return static_cast<size_t>(h ^ (h >> 30));
		}
	};

	enum class InstanceState : uint8_t
	{
		Free = 0,
		PendingAsset,
		Active,
		Draining,
		Reaped
	};

	class TokenTable
	{
	public:
		explicit TokenTable(uint32_t a_maxInstances = 256u)
		{
			Configure(a_maxInstances);
		}

		void Configure(uint32_t a_maxInstances)
		{
			std::lock_guard lock(mutex_);
			entries_.assign(a_maxInstances, Entry{});
			freeSlots_.clear();
			freeSlots_.reserve(a_maxInstances);
			for (uint32_t i = a_maxInstances; i > 0; --i) {
				freeSlots_.push_back(i - 1);
			}
		}

		InstanceToken AllocateTokenSync()
		{
			std::lock_guard lock(mutex_);
			if (freeSlots_.empty())
				return kInvalidToken;
			const uint32_t slot = freeSlots_.back();
			freeSlots_.pop_back();
			auto& entry = entries_[slot];
			if (entry.generation == 0)
				entry.generation = 1;
			entry.allocated = true;
			return MakeToken(entry.generation, slot);
		}

		bool IsTokenValid(InstanceToken a_token) const
		{
			if (a_token == kInvalidToken)
				return false;
			const uint32_t slot = TokenSlot(a_token);
			const uint32_t gen = TokenGeneration(a_token);
			std::lock_guard lock(mutex_);
			if (slot >= entries_.size())
				return false;
			return entries_[slot].allocated && entries_[slot].generation == gen;
		}

		void RetireSlot(uint32_t a_slot)
		{
			std::lock_guard lock(mutex_);
			if (a_slot >= entries_.size())
				return;
			auto& entry = entries_[a_slot];
			if (!entry.allocated)
				return;
			entry.allocated = false;
			++entry.generation;
			if (entry.generation == 0)
				entry.generation = 1;
			freeSlots_.push_back(a_slot);
		}

		void InvalidateAll()
		{
			std::lock_guard lock(mutex_);
			freeSlots_.clear();
			freeSlots_.reserve(entries_.size());
			for (auto& entry : entries_) {
				entry.allocated = false;
				++entry.generation;
				if (entry.generation == 0)
					entry.generation = 1;
			}
			for (uint32_t i = static_cast<uint32_t>(entries_.size()); i > 0; --i) {
				freeSlots_.push_back(i - 1);
			}
		}

		uint32_t Capacity() const noexcept { return static_cast<uint32_t>(entries_.size()); }

	private:
		struct Entry
		{
			uint32_t generation = 1;
			bool allocated = false;
		};

		mutable std::mutex mutex_;
		std::vector<Entry> entries_;
		std::vector<uint32_t> freeSlots_;
	};

	struct DynamicOverrides
	{
		float rateScale = 1.0f;
		float colorTint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		float emissiveScale = 1.0f;
		float worldPos[3] = { 0.0f, 0.0f, 0.0f };
		bool hasWorldPos = false;
		bool active = true;
		float worldTransform[16] = {
			1.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f,
			0.0f, 0.0f, 0.0f, 1.0f
		};
		bool hasWorldTransform = false;
	};

	// Extracts world translation and orthonormal right-handed rotation columns (a_outCols[col][row])
	// from a DirectXMath row-vector 4x4 matrix (rows 0..2 = X/Y/Z axes, m[12..14] = translation).
	inline bool ExtractRigidBasisFromRowMajor4x4(
		const float a_m[16],
		float a_outPos[3],
		float a_outCols[3][3]) noexcept
	{
		if (!a_m || !a_outPos || !a_outCols)
			return false;
		if (!std::isfinite(a_m[12]) || !std::isfinite(a_m[13]) || !std::isfinite(a_m[14]))
			return false;
		a_outPos[0] = a_m[12];
		a_outPos[1] = a_m[13];
		a_outPos[2] = a_m[14];

		auto setIdentityCols = [&]() {
			for (int c = 0; c < 3; ++c) {
				for (int r = 0; r < 3; ++r) {
					a_outCols[c][r] = (c == r) ? 1.0f : 0.0f;
				}
			}
		};

		float x[3] = { a_m[0], a_m[1], a_m[2] };
		float y[3] = { a_m[4], a_m[5], a_m[6] };
		float z[3] = { a_m[8], a_m[9], a_m[10] };
		for (int i = 0; i < 3; ++i) {
			if (!std::isfinite(x[i]) || !std::isfinite(y[i]) || !std::isfinite(z[i])) {
				setIdentityCols();
				return true;
			}
		}

		auto dot3 = [](const float a[3], const float b[3]) noexcept {
			return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
		};

		const float xLenSq = dot3(x, x);
		if (xLenSq <= 1e-12f) {
			setIdentityCols();
			return true;
		}
		const float xInvLen = 1.0f / std::sqrt(xLenSq);
		for (int i = 0; i < 3; ++i)
			x[i] *= xInvLen;

		const float xyDot = dot3(x, y);
		for (int i = 0; i < 3; ++i)
			y[i] -= xyDot * x[i];
		const float yLenSq = dot3(y, y);
		if (yLenSq <= 1e-12f) {
			setIdentityCols();
			return true;
		}
		const float yInvLen = 1.0f / std::sqrt(yLenSq);
		for (int i = 0; i < 3; ++i)
			y[i] *= yInvLen;

		const float xzDot = dot3(x, z);
		const float yzDot = dot3(y, z);
		for (int i = 0; i < 3; ++i)
			z[i] -= xzDot * x[i] + yzDot * y[i];
		const float zLenSq = dot3(z, z);
		if (zLenSq <= 1e-12f) {
			setIdentityCols();
			return true;
		}
		const float zInvLen = 1.0f / std::sqrt(zLenSq);
		for (int i = 0; i < 3; ++i)
			z[i] *= zInvLen;

		const float crossXY[3] = {
			x[1] * y[2] - x[2] * y[1],
			x[2] * y[0] - x[0] * y[2],
			x[0] * y[1] - x[1] * y[0]
		};
		if (dot3(crossXY, z) < 0.0f) {
			setIdentityCols();
			return true;
		}

		for (int r = 0; r < 3; ++r) {
			a_outCols[0][r] = x[r];
			a_outCols[1][r] = y[r];
			a_outCols[2][r] = z[r];
		}
		return true;
	}

	struct SpawnRequest
	{
		std::string presetName;
		HostKind hostKind = HostKind::WorldPosition;
		uint32_t targetHandle = 0;
		uint64_t nodeNameHash = 0;
		std::string nodeName;
		ActiveEffectKey effectKey{};
		bool hasTag = false;
		TagKey tagKey{};
		float worldPos[3] = { 0.0f, 0.0f, 0.0f };
		bool hasInitialWorldPos = false;
		float durationSeconds = -1.0f;
		bool allowLargeQuota = false;
		bool rotateDirection = false;
		uint32_t maxQuotaOverride = 0u;
		uint8_t priority = 1u;
		bool hasCollisionOverflowOverride = false;
		CollisionOverflowPolicy collisionOverflowOverride = CollisionOverflowPolicy::PreemptThenReject;
	};

	enum class CommandKind : uint8_t
	{
		InitInstance = 0,
		SetDynamicOverrides,
		TriggerBurst,
		StopInstance,
		EvictInstance,
		StopByOwnerKey,
		StopByTag,
		TriggerBurstByTag
	};

	struct Command
	{
		CommandKind kind = CommandKind::InitInstance;
		InstanceToken token = kInvalidToken;
		SpawnRequest spawn{};
		DynamicOverrides overrides{};
		uint32_t burstCount = 0;
		uint32_t defaultBursts = 0;
		bool drain = true;
		ActiveEffectKey ownerKey{};
		TagKey tagKey{};
		bool rotateDirection = false;
	};

	inline constexpr uint32_t SaturatingAdd(uint32_t a_left, uint32_t a_right) noexcept
	{
		return a_right > UINT32_MAX - a_left ? UINT32_MAX : a_left + a_right;
	}

	class CommandQueue
	{
	public:
		void Enqueue(Command&& a_cmd)
		{
			std::lock_guard lock(mutex_);
			queue_.push_back(std::move(a_cmd));
		}

		void DrainInto(std::vector<Command>& a_out)
		{
			a_out.clear();
			std::lock_guard lock(mutex_);
			a_out.swap(queue_);
		}

		void Clear()
		{
			std::lock_guard lock(mutex_);
			queue_.clear();
		}

		/** @brief Adds a by-tag burst, folded into a queued one for the same tag so repeated calls cannot grow the queue.
		 * @param a_useDefault true: one burst of the instance's default size (ArchetypeSummary::defaultBurstCount), a_count ignored. */
		void EnqueueBurstByTag(const TagKey& a_tagKey, uint32_t a_count, bool a_useDefault)
		{
			std::lock_guard lock(mutex_);
			for (auto it = queue_.rbegin(); it != queue_.rend(); ++it) {
				auto& queued = *it;
				// A later Attach or Detach of this tag starts a new target, and a stop by token or owner may end this one:
				// bursts before it stay apart.
				if ((queued.kind == CommandKind::InitInstance && queued.spawn.hasTag && queued.spawn.tagKey == a_tagKey) ||
					(queued.kind == CommandKind::StopByTag && queued.tagKey == a_tagKey) ||
					queued.kind == CommandKind::StopInstance || queued.kind == CommandKind::EvictInstance || queued.kind == CommandKind::StopByOwnerKey)
					break;
				if (queued.kind == CommandKind::TriggerBurstByTag && queued.tagKey == a_tagKey) {
					if (a_useDefault)
						queued.defaultBursts = SaturatingAdd(queued.defaultBursts, 1u);
					else
						queued.burstCount = SaturatingAdd(queued.burstCount, a_count);
					return;
				}
			}
			Command cmd{};
			cmd.kind = CommandKind::TriggerBurstByTag;
			cmd.tagKey = a_tagKey;
			cmd.burstCount = a_useDefault ? 0u : a_count;
			cmd.defaultBursts = a_useDefault ? 1u : 0u;
			queue_.push_back(std::move(cmd));
		}

	private:
		std::mutex mutex_;
		std::vector<Command> queue_;
	};

	struct EmissionClockState
	{
		float accumulator = 0.0f;
		float burstTimer = 0.0f;
		int32_t burstsFired = 0;
	};

	struct PendingSlabClear
	{
		uint32_t slotBase = 0;
		uint32_t quota = 0;
		uint32_t deadCountIndex = 0;
		bool resetDeadCount = true;
		uint32_t logicalQuota = 0;
	};

	struct InstanceRecord
	{
		InstanceToken token = kInvalidToken;
		InstanceState state = InstanceState::Free;
		std::string presetName;
		HostKind hostKind = HostKind::WorldPosition;
		uint32_t targetHandle = 0;
		uint64_t nodeNameHash = 0;
		std::string nodeName;
		ActiveEffectKey effectKey{};
		bool hasTag = false;
		TagKey tagKey{};
		bool rotateDirection = false;
		SlabAllocation slab{};
		SidecarKind sidecarKind = SidecarKind::None;
		SlabAllocation sidecarSlab{};
		SubpoolReservation subpool{};
		uint8_t priority = 1u;
		SimBackend desiredSimBackend = SimBackend::GpuBatched;
		SimBackend simBackend = SimBackend::GpuBatched;
		ContactSlabAllocation contactSlab{};
		float contactPendingDt = 0.0f;
		DynamicOverrides overrides{};
		uint32_t pendingBurstCount = 0;
		uint32_t logicalQuota = 0;
		float ttlRemaining = -1.0f;
		float drainRemaining = 0.0f;
		float lifeMax = 1.0f;
		float ribbonLifetime = 0.0f;
		uint32_t defaultBurstCount = 0;
		EmissionClockState emissionClock{};
		float lastWorldPos[3] = { 0.0f, 0.0f, 0.0f };
		bool hasLastWorldPos = false;
		float prevHostRotation[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		bool hasPrevHostRotation = false;
		float smoothedNodeVelocity[3] = { 0.0f, 0.0f, 0.0f };
		const void* lastNodeIdentity = nullptr;

		[[nodiscard]] uint32_t EffectiveQuota() const noexcept
		{
			return (logicalQuota > 0 && logicalQuota < slab.quota) ? logicalQuota : slab.quota;
		}
	};

	class RuntimeKernel
	{
	public:
		explicit RuntimeKernel(uint32_t a_maxInstances = 256u) :
			tokens_(a_maxInstances),
			instances_(a_maxInstances),
			lastContactRejectedTokens_(a_maxInstances, kInvalidToken)
		{}

		void ConfigurePool(uint32_t a_dynamicSlotBase, uint32_t a_superblockCount, uint32_t a_deadCountBase, const SubpoolLimits& a_subpoolLimits = {})
		{
			dynamicSlotBase_ = a_dynamicSlotBase;
			dynamicDeadCountBase_ = a_deadCountBase;
			slabAllocator_.Configure(a_dynamicSlotBase, a_superblockCount);
			auto mergedLimits = a_subpoolLimits;
			if (mergedLimits.surfaceBounceSlots == 0u && contactArena_.Capacity() > 0u)
				mergedLimits.surfaceBounceSlots = contactArena_.Capacity();
			else if (a_subpoolLimits.surfaceBounceSlots > 0u)
				contactArena_.Configure(a_subpoolLimits.surfaceBounceSlots);
			subpoolArena_.Configure(mergedLimits);
			++contactStateEpoch_;
			RefreshContactTelemetryLiveCounts();
		}

		void SetCollisionOverflowPolicy(CollisionOverflowPolicy a_defaultOverflowPolicy) noexcept
		{
			defaultOverflowPolicy_ = a_defaultOverflowPolicy;
		}

		void ConfigureContactPool(uint32_t a_tier1Slots, CollisionOverflowPolicy a_defaultOverflowPolicy = CollisionOverflowPolicy::PreemptThenReject) noexcept
		{
			if (contactArena_.Capacity() != a_tier1Slots) {
				contactArena_.Configure(a_tier1Slots);
				++contactStateEpoch_;
			}
			defaultOverflowPolicy_ = a_defaultOverflowPolicy;
			subpoolArena_.SetSurfaceBounceLimit(a_tier1Slots);
			RefreshContactTelemetryLiveCounts();
		}

		const Tier1ContactArena& ContactArena() const noexcept { return contactArena_; }
		CollisionOverflowPolicy DefaultCollisionOverflowPolicy() const noexcept { return defaultOverflowPolicy_; }
		uint64_t ContactStateEpoch() const noexcept { return contactStateEpoch_; }
		uint32_t ContactCapacity() const noexcept { return contactArena_.Capacity(); }
		const ContactAdmissionTelemetry& ContactTelemetry() const noexcept { return contactTelemetry_; }

		bool ConsumeContactRejection(InstanceToken a_token) noexcept
		{
			if (a_token == kInvalidToken)
				return false;
			const uint32_t slot = TokenSlot(a_token);
			if (slot >= lastContactRejectedTokens_.size() || lastContactRejectedTokens_[slot] != a_token)
				return false;
			lastContactRejectedTokens_[slot] = kInvalidToken;
			return true;
		}

		void ConfigureSidecarPool(SidecarKind a_kind, uint32_t a_slotBase, uint32_t a_superblockCount, uint32_t a_elementStride, uint64_t a_budgetBytes = UINT64_MAX)
		{
			const size_t idx = static_cast<size_t>(a_kind);
			if (idx == 0 || idx >= sidecarArenas_.size())
				return;
			sidecarArenas_[idx].Configure(a_slotBase, a_superblockCount, a_elementStride, a_budgetBytes);
			auto limits = subpoolArena_.Limits();
			const uint32_t totalSlots = sidecarArenas_[idx].TotalSlots();
			const uint32_t maxInstances = static_cast<uint32_t>(instances_.size());
			switch (a_kind) {
			case SidecarKind::CrossState:
				limits.crossSlots = totalSlots;
				break;
			case SidecarKind::MeshState:
				limits.meshInstances = (a_superblockCount > 0) ? std::max(limits.meshInstances, maxInstances) : 0u;
				break;
			case SidecarKind::RibbonChain:
				limits.ribbonStreams = (a_superblockCount > 0) ? std::max(limits.ribbonStreams, maxInstances) : 0u;
				break;
			default:
				break;
			}
			subpoolArena_.Configure(limits);
		}

		void ConfigureCrossSidecarPool(uint32_t a_crossSlotBase, uint32_t a_crossSuperblockCount)
		{
			ConfigureSidecarPool(SidecarKind::CrossState, a_crossSlotBase, a_crossSuperblockCount, 32u);
		}

		void SetRibbonStreamLimit(uint32_t a_limit) noexcept
		{
			auto limits = subpoolArena_.Limits();
			limits.ribbonStreams = a_limit;
			subpoolArena_.Configure(limits);
		}

		const SidecarSlabArena& SidecarArena(SidecarKind a_kind) const noexcept
		{
			const size_t idx = static_cast<size_t>(a_kind);
			return (idx < sidecarArenas_.size()) ? sidecarArenas_[idx] : sidecarArenas_[0];
		}

		bool PromotePendingAsset(InstanceToken a_token) noexcept
		{
			auto* rec = FindActiveRecord(a_token);
			if (!rec || rec->state != InstanceState::PendingAsset)
				return false;
			rec->state = InstanceState::Active;
			return true;
		}

		ArchetypeStore& Archetypes() noexcept { return archetypes_; }
		const ArchetypeStore& Archetypes() const noexcept { return archetypes_; }

		InstanceToken SpawnInstanceSync(const SpawnRequest& a_req)
		{
			const auto registry = archetypes_.Snapshot();
			const auto* archetype = registry->Find(a_req.presetName);
			if (!archetype)
				return kInvalidToken;
			if (archetype->desc.usesMainPool && TwoLevelSlabAllocator::QuantizeQuota(archetype->requestedQuota, a_req.allowLargeQuota) == 0)
				return kInvalidToken;

			const InstanceToken token = tokens_.AllocateTokenSync();
			if (token == kInvalidToken)
				return kInvalidToken;

			Command cmd{};
			cmd.kind = CommandKind::InitInstance;
			cmd.token = token;
			cmd.spawn = a_req;
			queue_.Enqueue(std::move(cmd));
			return token;
		}

		bool EnqueueOverrides(InstanceToken a_token, const DynamicOverrides& a_overrides)
		{
			if (!tokens_.IsTokenValid(a_token))
				return false;
			Command cmd{};
			cmd.kind = CommandKind::SetDynamicOverrides;
			cmd.token = a_token;
			cmd.overrides = a_overrides;
			queue_.Enqueue(std::move(cmd));
			return true;
		}

		bool EnqueueBurst(InstanceToken a_token, uint32_t a_count)
		{
			if (!tokens_.IsTokenValid(a_token))
				return false;
			Command cmd{};
			cmd.kind = CommandKind::TriggerBurst;
			cmd.token = a_token;
			cmd.burstCount = a_count;
			queue_.Enqueue(std::move(cmd));
			return true;
		}

		bool EnqueueStop(InstanceToken a_token, bool a_drain = true)
		{
			if (!tokens_.IsTokenValid(a_token))
				return false;
			Command cmd{};
			cmd.kind = CommandKind::StopInstance;
			cmd.token = a_token;
			cmd.drain = a_drain;
			queue_.Enqueue(std::move(cmd));
			return true;
		}

		bool EnqueueEvict(InstanceToken a_token)
		{
			if (!tokens_.IsTokenValid(a_token))
				return false;
			Command cmd{};
			cmd.kind = CommandKind::EvictInstance;
			cmd.token = a_token;
			cmd.drain = false;
			queue_.Enqueue(std::move(cmd));
			return true;
		}

		void EnqueueStopByOwnerKey(const ActiveEffectKey& a_ownerKey, bool a_drain = true)
		{
			Command cmd{};
			cmd.kind = CommandKind::StopByOwnerKey;
			cmd.ownerKey = a_ownerKey;
			cmd.drain = a_drain;
			queue_.Enqueue(std::move(cmd));
		}

		void EnqueueStopByTag(const TagKey& a_tagKey, bool a_drain = true)
		{
			Command cmd{};
			cmd.kind = CommandKind::StopByTag;
			cmd.tagKey = a_tagKey;
			cmd.drain = a_drain;
			queue_.Enqueue(std::move(cmd));
		}

		/** @brief Queues a burst for the instance attached under a tag, resolved on the render thread.
		 * @param a_useDefault true: one burst of that instance's default size (ArchetypeSummary::defaultBurstCount), a_count ignored. */
		void EnqueueBurstByTag(const TagKey& a_tagKey, uint32_t a_count, bool a_useDefault)
		{
			queue_.EnqueueBurstByTag(a_tagKey, a_count, a_useDefault);
		}

		void OnMainMenuOpened()
		{
			ResetDynamicStateAndMarkWipe();
		}

		void OnSceneReset()
		{
			ResetDynamicStateAndMarkWipe();
		}

		void OnReloadEmitters(std::shared_ptr<const ArchetypeRegistry> a_newRegistry)
		{
			archetypes_.Replace(std::move(a_newRegistry));
			ResetDynamicStateAndMarkWipe();
		}

		void ConsumeAndAdvance(float a_simDt, bool a_paused, std::vector<PendingSlabClear>& a_outClears, bool& a_outFullWipe, const float* a_focusPos = nullptr)
		{
			a_outClears.clear();
			a_outFullWipe = pendingGpuPoolWipe_.exchange(false, std::memory_order_acq_rel);

			const auto registry = archetypes_.Snapshot();
			queue_.DrainInto(scratchCommands_);

			for (const auto& cmd : scratchCommands_) {
				switch (cmd.kind) {
				case CommandKind::InitInstance:
					HandleInitInstance(cmd, *registry, a_outClears, a_focusPos);
					break;
				case CommandKind::SetDynamicOverrides:
					if (auto* rec = FindActiveRecord(cmd.token)) {
						rec->overrides = cmd.overrides;
					}
					break;
				case CommandKind::TriggerBurst:
					if (auto* rec = FindActiveRecord(cmd.token)) {
						rec->pendingBurstCount = SaturatingAdd(rec->pendingBurstCount, cmd.burstCount);
					}
					break;
				case CommandKind::StopInstance:
					if (auto* rec = FindActiveRecord(cmd.token)) {
						TransitionToStop(*rec, cmd.drain, a_outClears);
					}
					break;
				case CommandKind::EvictInstance:
					if (auto* rec = FindActiveRecord(cmd.token)) {
						TransitionToStop(*rec, false, a_outClears);
					}
					break;
				case CommandKind::StopByOwnerKey:
					if (const auto it = ownerIndex_.find(cmd.ownerKey); it != ownerIndex_.end()) {
						auto& rec = instances_[it->second];
						if (rec.state != InstanceState::Free && rec.state != InstanceState::Reaped) {
							TransitionToStop(rec, cmd.drain, a_outClears);
						}
					}
					break;
				case CommandKind::StopByTag:
					if (const auto it = tagIndex_.find(cmd.tagKey); it != tagIndex_.end()) {
						auto& rec = instances_[it->second];
						if (rec.state != InstanceState::Free && rec.state != InstanceState::Reaped) {
							TransitionToStop(rec, cmd.drain, a_outClears);
						}
					}
					break;
				case CommandKind::TriggerBurstByTag:
					if (const auto it = tagIndex_.find(cmd.tagKey); it != tagIndex_.end()) {
						auto& rec = instances_[it->second];
						// A preempted instance drains with its tag still indexed.
						if (rec.state == InstanceState::Active || rec.state == InstanceState::PendingAsset) {
							const uint64_t defaults = uint64_t(cmd.defaultBursts) * rec.defaultBurstCount;
							rec.pendingBurstCount = SaturatingAdd(rec.pendingBurstCount, cmd.burstCount);
							rec.pendingBurstCount = SaturatingAdd(rec.pendingBurstCount, static_cast<uint32_t>(std::min<uint64_t>(defaults, UINT32_MAX)));
						}
					}
					break;
				}
			}

			if (a_paused || a_simDt <= 0.0f)
				return;

			for (auto& rec : instances_) {
				if (rec.state == InstanceState::Active && rec.ttlRemaining > 0.0f) {
					rec.ttlRemaining -= a_simDt;
					if (rec.ttlRemaining <= 0.0f) {
						TransitionToStop(rec, true, a_outClears);
					}
				}
				if (rec.state == InstanceState::Draining) {
					rec.drainRemaining -= a_simDt;
					if (rec.drainRemaining <= 0.0f) {
						ReapRecord(rec, a_outClears);
					}
				}
			}
			RefreshContactTelemetryLiveCounts();
		}

		const InstanceRecord* GetRecord(InstanceToken a_token) const noexcept
		{
			if (a_token == kInvalidToken)
				return nullptr;
			const uint32_t slot = TokenSlot(a_token);
			if (slot >= instances_.size())
				return nullptr;
			const auto& rec = instances_[slot];
			if (rec.state == InstanceState::Free || rec.token != a_token)
				return nullptr;
			return &rec;
		}

		const TwoLevelSlabAllocator& Slabs() const noexcept { return slabAllocator_; }
		const SubpoolArena& Subpools() const noexcept { return subpoolArena_; }
		bool PendingGpuPoolWipe() const noexcept { return pendingGpuPoolWipe_.load(std::memory_order_acquire); }
		std::vector<InstanceRecord>& MutableInstances() noexcept { return instances_; }
		const std::vector<InstanceRecord>& Instances() const noexcept { return instances_; }

		void MarkHostLost(InstanceToken a_token, std::vector<PendingSlabClear>& a_outClears)
		{
			if (auto* rec = FindActiveRecord(a_token)) {
				TransitionToStop(*rec, true, a_outClears);
			}
		}

		uint32_t ActiveOrDrainingCount() const noexcept
		{
			uint32_t count = 0;
			for (const auto& rec : instances_) {
				if (rec.state == InstanceState::PendingAsset || rec.state == InstanceState::Active || rec.state == InstanceState::Draining)
					++count;
			}
			return count;
		}

	private:
		void ResetDynamicStateAndMarkWipe()
		{
			queue_.Clear();
			tokens_.InvalidateAll();
			slabAllocator_.Reset();
			for (auto& arena : sidecarArenas_)
				arena.Reset();
			subpoolArena_.Reset();
			contactArena_.Reset();
			tagIndex_.clear();
			ownerIndex_.clear();
			for (auto& rec : instances_) {
				rec = {};
			}
			std::fill(lastContactRejectedTokens_.begin(), lastContactRejectedTokens_.end(), kInvalidToken);
			++contactStateEpoch_;
			RefreshContactTelemetryLiveCounts();
			pendingGpuPoolWipe_.store(true, std::memory_order_release);
		}

		static float DistSq3(const float a_p0[3], const float a_p1[3]) noexcept
		{
			const float dx = a_p0[0] - a_p1[0];
			const float dy = a_p0[1] - a_p1[1];
			const float dz = a_p0[2] - a_p1[2];
			return dx * dx + dy * dy + dz * dz;
		}

		void RefreshContactTelemetryLiveCounts() noexcept
		{
			contactTelemetry_.usedSlots = contactArena_.AllocatedSlots();
			contactTelemetry_.capacitySlots = contactArena_.Capacity();
			uint32_t cpuActive = 0u;
			uint32_t drainOnly = 0u;
			uint32_t downgraded = 0u;
			for (const auto& rec : instances_) {
				if (rec.state != InstanceState::PendingAsset &&
					rec.state != InstanceState::Active &&
					rec.state != InstanceState::Draining)
					continue;
				if (rec.simBackend == SimBackend::CpuNativePick)
					++cpuActive;
				else if (rec.simBackend == SimBackend::DrainOnly)
					++drainOnly;
				else if (rec.desiredSimBackend == SimBackend::CpuNativePick && rec.simBackend == SimBackend::GpuBatched)
					++downgraded;
			}
			contactTelemetry_.cpuActiveCount = cpuActive;
			contactTelemetry_.drainOnlyCount = drainOnly;
			contactTelemetry_.downgradedActiveCount = downgraded;
		}

		InstanceRecord* FindActiveRecord(InstanceToken a_token) noexcept
		{
			if (a_token == kInvalidToken)
				return nullptr;
			const uint32_t slot = TokenSlot(a_token);
			if (slot >= instances_.size())
				return nullptr;
			auto& rec = instances_[slot];
			if (rec.state == InstanceState::Free || rec.state == InstanceState::Reaped || rec.token != a_token)
				return nullptr;
			return &rec;
		}

		void HandleInitInstance(const Command& a_cmd, const ArchetypeRegistry& a_registry, std::vector<PendingSlabClear>& a_outClears, const float* a_focusPos = nullptr)
		{
			if (!tokens_.IsTokenValid(a_cmd.token))
				return;
			const uint32_t slot = TokenSlot(a_cmd.token);
			const auto* archetype = a_registry.Find(a_cmd.spawn.presetName);
			if (!archetype || slot >= instances_.size()) {
				tokens_.RetireSlot(slot);
				return;
			}

			// Idempotent tag overwrite: stop previous instance before allocating the new one.
			if (a_cmd.spawn.hasTag) {
				if (const auto it = tagIndex_.find(a_cmd.spawn.tagKey); it != tagIndex_.end()) {
					auto& oldRec = instances_[it->second];
					if (oldRec.state != InstanceState::Free && oldRec.state != InstanceState::Reaped) {
						TransitionToStop(oldRec, false, a_outClears);
					}
				}
			}

			const uint32_t effectiveRequestedQuota = (a_cmd.spawn.maxQuotaOverride > 0u)
				? std::min(archetype->requestedQuota, a_cmd.spawn.maxQuotaOverride)
				: archetype->requestedQuota;

			SlabAllocation slab{};
			if (archetype->desc.usesMainPool) {
				if (!slabAllocator_.Allocate(effectiveRequestedQuota, slab, a_cmd.spawn.allowLargeQuota)) {
					tokens_.RetireSlot(slot);
					return;
				}
			}

			SubpoolDemand nonContactDemand = archetype->subpoolDemand;
			nonContactDemand.surfaceBounceSlots = 0u;
			SubpoolReservation subpool{};
			if (!subpoolArena_.TryReserve(nonContactDemand, subpool)) {
				if (slab.valid)
					slabAllocator_.Free(slab);
				tokens_.RetireSlot(slot);
				return;
			}

			SidecarKind sidecarKind = archetype->desc.sidecarKind;
			if (sidecarKind == SidecarKind::None && archetype->subpoolDemand.crossSlots > 0)
				sidecarKind = SidecarKind::CrossState;

			SlabAllocation sidecarSlab{};
			if (sidecarKind != SidecarKind::None) {
				const size_t arenaIdx = static_cast<size_t>(sidecarKind);
				const uint32_t sidecarQuota = slab.valid ? slab.quota : effectiveRequestedQuota;
				if (arenaIdx >= sidecarArenas_.size() || sidecarQuota == 0 ||
					!sidecarArenas_[arenaIdx].Allocate(sidecarQuota, sidecarSlab, a_cmd.spawn.allowLargeQuota)) {
					subpoolArena_.Release(subpool);
					if (slab.valid)
						slabAllocator_.Free(slab);
					tokens_.RetireSlot(slot);
					return;
				}
			}

			const uint32_t logicalQuota = slab.valid ? std::min(std::max(1u, effectiveRequestedQuota), slab.quota) : 0u;
			const SimBackend desiredBackend = archetype->desc.defaultSimBackend;
			SimBackend chosenBackend = desiredBackend;
			if (chosenBackend == SimBackend::GpuDistanceField || chosenBackend == SimBackend::DrainOnly)
				chosenBackend = SimBackend::GpuBatched;
			ContactSlabAllocation contactSlab{};
			if (chosenBackend == SimBackend::CpuNativePick) {
				const uint32_t contactNeed = logicalQuota;
				const CollisionOverflowPolicy policy = a_cmd.spawn.hasCollisionOverflowOverride
					? a_cmd.spawn.collisionOverflowOverride
					: defaultOverflowPolicy_;
				const bool allowPreempt =
					(policy == CollisionOverflowPolicy::PreemptThenReject || policy == CollisionOverflowPolicy::PreemptThenDowngrade);
				const bool allowDowngrade =
					(policy == CollisionOverflowPolicy::DowngradeToGpu || policy == CollisionOverflowPolicy::PreemptThenDowngrade);

				const auto tryAllocateContact = [&]() -> bool {
					if (contactNeed == 0u)
						return false;
					if (subpoolArena_.Used().surfaceBounceSlots + contactNeed > subpoolArena_.Limits().surfaceBounceSlots)
						return false;
					if (!contactArena_.Allocate(contactNeed, contactSlab))
						return false;
					subpoolArena_.ReserveAdditionalSurfaceBounce(subpool, contactNeed);
					return true;
				};

				if (!tryAllocateContact() && allowPreempt && contactNeed > 0u && contactNeed <= contactArena_.Capacity()) {
					PreemptionUtility candUtil{};
					candUtil.priority = a_cmd.spawn.priority;
					candUtil.hasDist = (a_focusPos != nullptr) && (a_cmd.spawn.hasInitialWorldPos || a_cmd.spawn.hostKind == HostKind::WorldPosition);
					if (candUtil.hasDist)
						candUtil.distSq = DistSq3(a_cmd.spawn.worldPos, a_focusPos);
					candUtil.token = a_cmd.token;

					struct CandidateVictim
					{
						uint32_t slot = 0;
						PreemptionUtility util{};
					};
					std::vector<CandidateVictim> candidates;
					for (uint32_t idx = 0; idx < static_cast<uint32_t>(instances_.size()); ++idx) {
						if (idx == slot)
							continue;
						const auto& v = instances_[idx];
						if ((v.state == InstanceState::Active || v.state == InstanceState::Draining || v.state == InstanceState::PendingAsset) &&
							v.simBackend == SimBackend::CpuNativePick &&
							v.contactSlab.valid && v.contactSlab.count > 0u) {
							PreemptionUtility victimUtil{};
							victimUtil.priority = v.priority;
							victimUtil.hasDist = (a_focusPos != nullptr) && v.hasLastWorldPos;
							if (victimUtil.hasDist)
								victimUtil.distSq = DistSq3(v.lastWorldPos, a_focusPos);
							victimUtil.token = v.token;
							if (PreemptionUtility::CanPreempt(candUtil, victimUtil, 150.0f)) {
								candidates.push_back({ idx, victimUtil });
							}
						}
					}
					std::sort(candidates.begin(), candidates.end(), [](const CandidateVictim& a_lhs, const CandidateVictim& a_rhs) {
						if (a_lhs.util.priority != a_rhs.util.priority)
							return a_lhs.util.priority < a_rhs.util.priority;
						if (a_lhs.util.hasDist != a_rhs.util.hasDist)
							return a_lhs.util.hasDist && !a_rhs.util.hasDist;
						if (a_lhs.util.hasDist && a_lhs.util.distSq != a_rhs.util.distSq)
							return a_lhs.util.distSq > a_rhs.util.distSq;
						return a_lhs.util.token < a_rhs.util.token;
					});
					uint32_t freedSlots = 0u;
					std::vector<ContactSlabAllocation> freedSlabs;
					std::vector<uint32_t> chosenVictims;
					const uint32_t limit = subpoolArena_.Limits().surfaceBounceSlots;
					const uint32_t used = subpoolArena_.Used().surfaceBounceSlots;
					for (const auto& candVictim : candidates) {
						const auto& v = instances_[candVictim.slot];
						freedSlots += v.subpool.used.surfaceBounceSlots;
						freedSlabs.push_back(v.contactSlab);
						chosenVictims.push_back(candVictim.slot);
						const uint32_t usedAfter = used > freedSlots ? (used - freedSlots) : 0u;
						if (usedAfter + contactNeed <= limit && contactArena_.CanFitWithFreed(contactNeed, freedSlabs)) {
							for (uint32_t vIdx : chosenVictims) {
								auto& victim = instances_[vIdx];
								ReleaseContactResources(victim);
								victim.simBackend = SimBackend::DrainOnly;
								victim.overrides.active = false;
								if (victim.state == InstanceState::Active || victim.state == InstanceState::PendingAsset) {
									victim.state = InstanceState::Draining;
									victim.drainRemaining = std::max(0.0f, std::max(victim.lifeMax, victim.ribbonLifetime));
								}
								++contactTelemetry_.preemptedTotal;
							}
							tryAllocateContact();
							break;
						}
					}
				}
				if (!contactSlab.valid) {
					const bool singleInfeasible = (contactNeed > contactArena_.Capacity() || contactArena_.Capacity() == 0u);
					if (singleInfeasible)
						++contactTelemetry_.infeasibleTotal;
					contactTelemetry_.lastEventPreset = a_cmd.spawn.presetName;
					contactTelemetry_.lastEventNeed = contactNeed;
					contactTelemetry_.lastEventAvail = contactArena_.FreeSlots();
					contactTelemetry_.lastEventReason = singleInfeasible
						? "single_instance_exceeds_tier1_limit"
						: (allowPreempt ? "insufficient_tier1_slots_after_preemption" : "tier1_pool_full_no_preemption");
					++contactTelemetry_.eventVersion;

					if (!allowDowngrade) {
						++contactTelemetry_.rejectedTotal;
						lastContactRejectedTokens_[slot] = a_cmd.token;
						if (sidecarKind != SidecarKind::None && sidecarSlab.valid) {
							const size_t arenaIdx = static_cast<size_t>(sidecarKind);
							if (arenaIdx < sidecarArenas_.size())
								sidecarArenas_[arenaIdx].Free(sidecarSlab);
						}
						subpoolArena_.Release(subpool);
						if (slab.valid)
							slabAllocator_.Free(slab);
						tokens_.RetireSlot(slot);
						return;
					}
					++contactTelemetry_.downgradedTotal;
					chosenBackend = SimBackend::GpuBatched;
				}
			}

			auto& rec = instances_[slot];
			rec = {};
			rec.token = a_cmd.token;
			rec.state = archetype->needsAsyncAsset ? InstanceState::PendingAsset : InstanceState::Active;
			rec.presetName = a_cmd.spawn.presetName;
			rec.hostKind = a_cmd.spawn.hostKind;
			rec.targetHandle = a_cmd.spawn.targetHandle;
			rec.nodeNameHash = a_cmd.spawn.nodeNameHash;
			rec.nodeName = a_cmd.spawn.nodeName;
			rec.effectKey = a_cmd.spawn.effectKey;
			rec.hasTag = a_cmd.spawn.hasTag;
			rec.tagKey = a_cmd.spawn.tagKey;
			rec.rotateDirection = a_cmd.spawn.rotateDirection;
			rec.slab = slab;
			rec.logicalQuota = logicalQuota;
			rec.sidecarKind = sidecarKind;
			rec.sidecarSlab = sidecarSlab;
			rec.subpool = subpool;
			rec.priority = a_cmd.spawn.priority;
			rec.desiredSimBackend = desiredBackend;
			rec.simBackend = chosenBackend;
			rec.contactSlab = contactSlab;
			rec.overrides.worldPos[0] = a_cmd.spawn.worldPos[0];
			rec.overrides.worldPos[1] = a_cmd.spawn.worldPos[1];
			rec.overrides.worldPos[2] = a_cmd.spawn.worldPos[2];
			rec.overrides.hasWorldPos = (a_cmd.spawn.hostKind == HostKind::WorldPosition);
			rec.lastWorldPos[0] = a_cmd.spawn.worldPos[0];
			rec.lastWorldPos[1] = a_cmd.spawn.worldPos[1];
			rec.lastWorldPos[2] = a_cmd.spawn.worldPos[2];
			rec.hasLastWorldPos = (a_cmd.spawn.hasInitialWorldPos || a_cmd.spawn.hostKind == HostKind::WorldPosition);
			rec.ttlRemaining = a_cmd.spawn.durationSeconds;
			rec.lifeMax = archetype->lifeMax;
			rec.ribbonLifetime = archetype->ribbonLifetime;
			rec.defaultBurstCount = archetype->defaultBurstCount;

			if (rec.hasTag)
				tagIndex_[rec.tagKey] = slot;
			if (rec.hostKind == HostKind::ActiveEffectTriple)
				ownerIndex_[rec.effectKey] = slot;

			if (slab.valid) {
				a_outClears.push_back(PendingSlabClear{
					slab.slotBase,
					slab.quota,
					dynamicDeadCountBase_ + slot,
					true,
					logicalQuota });
			}
		}

		void TransitionToStop(InstanceRecord& a_rec, bool a_drain, std::vector<PendingSlabClear>& a_outClears)
		{
			if (a_rec.state == InstanceState::Free || a_rec.state == InstanceState::Reaped)
				return;

			// Detach tag / owner indexes immediately so a new instance can reuse the key cleanly.
			if (a_rec.hasTag) {
				if (const auto it = tagIndex_.find(a_rec.tagKey); it != tagIndex_.end() && instances_[it->second].token == a_rec.token)
					tagIndex_.erase(it);
				a_rec.hasTag = false;
			}
			if (a_rec.hostKind == HostKind::ActiveEffectTriple) {
				if (const auto it = ownerIndex_.find(a_rec.effectKey); it != ownerIndex_.end() && instances_[it->second].token == a_rec.token)
					ownerIndex_.erase(it);
			}

			if (!a_drain) {
				ReapRecord(a_rec, a_outClears);
				return;
			}

			if (a_rec.state != InstanceState::Draining) {
				a_rec.state = InstanceState::Draining;
				a_rec.drainRemaining = std::max(0.0f, std::max(a_rec.lifeMax, a_rec.ribbonLifetime));
				a_rec.overrides.active = false;
			}
		}

		void ReleaseContactResources(InstanceRecord& a_rec) noexcept
		{
			if (a_rec.contactSlab.valid) {
				contactArena_.Free(a_rec.contactSlab);
				++contactStateEpoch_;
			}
			if (a_rec.subpool.active && a_rec.subpool.used.surfaceBounceSlots > 0u) {
				subpoolArena_.ReleasePartialSurfaceBounce(a_rec.subpool);
			}
			a_rec.contactPendingDt = 0.0f;
		}

		void ReapRecord(InstanceRecord& a_rec, std::vector<PendingSlabClear>& a_outClears)
		{
			if (a_rec.state == InstanceState::Free)
				return;
			const uint32_t slot = TokenSlot(a_rec.token);
			if (a_rec.slab.valid) {
				a_outClears.push_back(PendingSlabClear{
					a_rec.slab.slotBase,
					a_rec.slab.quota,
					dynamicDeadCountBase_ + slot,
					true });
				slabAllocator_.Free(a_rec.slab);
			}
			if (a_rec.sidecarKind != SidecarKind::None && a_rec.sidecarSlab.valid) {
				const size_t arenaIdx = static_cast<size_t>(a_rec.sidecarKind);
				if (arenaIdx < sidecarArenas_.size())
					sidecarArenas_[arenaIdx].Free(a_rec.sidecarSlab);
			}
			ReleaseContactResources(a_rec);
			subpoolArena_.Release(a_rec.subpool);
			a_rec = {};
			tokens_.RetireSlot(slot);
		}

		uint32_t dynamicSlotBase_ = 0;
		uint32_t dynamicDeadCountBase_ = 0;
		ArchetypeStore archetypes_;
		TwoLevelSlabAllocator slabAllocator_;
		std::array<SidecarSlabArena, static_cast<size_t>(SidecarKind::Count)> sidecarArenas_{};
		SubpoolArena subpoolArena_;
		Tier1ContactArena contactArena_;
		CollisionOverflowPolicy defaultOverflowPolicy_ = CollisionOverflowPolicy::PreemptThenReject;
		uint64_t contactStateEpoch_ = 1ull;
		ContactAdmissionTelemetry contactTelemetry_{};
		TokenTable tokens_;
		CommandQueue queue_;
		std::vector<InstanceRecord> instances_;
		std::vector<InstanceToken> lastContactRejectedTokens_;
		std::vector<Command> scratchCommands_;
		std::unordered_map<TagKey, uint32_t, TagKeyHash> tagIndex_;
		std::unordered_map<ActiveEffectKey, uint32_t, ActiveEffectKeyHash> ownerIndex_;
		std::atomic<bool> pendingGpuPoolWipe_{ false };
	};
}
