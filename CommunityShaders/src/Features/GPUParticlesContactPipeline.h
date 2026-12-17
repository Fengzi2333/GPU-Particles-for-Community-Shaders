#pragma once

#include "GPUParticlesContactCore.h"
#include "GPUParticlesNativeInputsCore.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace GPUParticlesContact
{
	// The SKSE listener, render owner and game task only share this generation, not engine objects.
	inline std::atomic<uint64_t> sceneEpoch{ 1 };
	inline void RevokeScene() noexcept { sceneEpoch.fetch_add(1, std::memory_order_acq_rel); }

	struct Scene
	{
		uint64_t epoch = 0;
		uint32_t cell = 0;
		uint32_t worldspace = 0;
		explicit operator bool() const noexcept { return cell != 0; }
		bool operator==(const Scene&) const = default;
	};

	struct Ticket
	{
		Scene scene;
		uint64_t pool = 0, revision = 0;
		uint32_t frame = 0;
		bool CanConsume(const Ticket& now) const noexcept
		{
			// A full test batch can span several render frames. Only the still-owned
			// scene/pool/revision may consume it, and never on its submission frame.
			const uint32_t age = now.frame - frame;
			return scene && scene == now.scene && pool == now.pool && revision == now.revision && age != 0u && age < 0x80000000u;
		}
	};

	inline constexpr uint32_t kPublishThreads = 128; // NativeContactPublishCS

	inline constexpr bool RangeFits(uint32_t first, uint32_t count, uint32_t capacity) noexcept
	{
		return first <= capacity && count <= capacity - first;
	}

	inline constexpr uint32_t PublishGroups(uint32_t count) noexcept
	{
		return count / kPublishThreads + (count % kPublishThreads != 0u ? 1u : 0u);
	}

	struct Counts
	{
		uint32_t segments = 0, rays = 0, bounce = 0, kill = 0, miss = 0, unknown = 0;
		double cpuMilliseconds = 0;
	};

	struct ContactPublishSpan
	{
		uint32_t contactBase = 0;
		uint32_t slotBase = 0;
		uint32_t quota = 0;
		uint32_t deadCountIndex = 0;
		uint32_t emitterIndex = 0;
		uint32_t freeCount = 0;
		float dt = 0.0f;
		uint32_t clear = 0;
		std::array<float, 4> birthOrientation{ 0.0f, 0.0f, 0.0f, 1.0f };
	};
	static_assert(sizeof(ContactPublishSpan) == 48);

	struct Work
	{
		struct Schedule
		{
			float accumulator = 0, timer = 0;
			int32_t fired = 0;
			uint32_t manual = 0;
			uint32_t nativeBursts = 0;
			GPUParticlesNativeInputs::SourceTicket nativeSource;
			Vec3 origin;
			std::array<float, 4> birthOrientation{ 0, 0, 0, 1 };
			Vec3 smoothedNodeVelocity{};
			const void* nodeIdentity = nullptr;
			Vec3 hostFollowVelWS{};
			float hostFollowWeight = 0.0f;
			float hostFollowFalloff = 0.0f;
		};
		struct Input
		{
			uint64_t instanceToken = 0;
			uint32_t emitterIndex = 0;
			uint32_t deadCountIndex = 0;
			uint32_t slotBase = 0;
			uint32_t begin = 0, quota = 0;
			uint32_t variant = 0;
			uint32_t outFreeCount = 0;
			Config config;
			Forces forces{};
			bool active = false;
			Schedule schedule;
		};
		Ticket ticket;
		float dt = 0;
		float totalTime = 0.0f;
		std::vector<Input> inputs; // per admitted emitter/instance, sorted by ascending begin
		std::vector<Row> rows;
		Counts counts;
		bool usable = false; // game task writes this before its release receipt
		std::atomic<bool> cancelled{ false }, complete{ false };

		Work(uint32_t slots, uint32_t emitters) : rows(slots)
		{
			inputs.reserve(std::max<uint32_t>(emitters, 16u));
		}

		// Only the render owner calls this on an idle request or after acquiring its receipt.
		void Begin(const Ticket& next, float deltaTime, float simTotalTime = 0.0f) noexcept
		{
			ticket = next;
			dt = deltaTime;
			totalTime = simTotalTime;
			counts = {};
			usable = false;
			inputs.clear();
			cancelled.store(false, std::memory_order_relaxed);
			complete.store(false, std::memory_order_relaxed);
		}

		bool Matches(uint32_t slots, uint32_t) const noexcept
		{
			return rows.size() == slots;
		}

		bool HasInput(uint32_t emitterIndex, uint32_t begin, uint32_t quota, uint64_t instanceToken = 0) const noexcept
		{
			for (const auto& input : inputs) {
				if (input.active && input.instanceToken == instanceToken &&
					input.emitterIndex == emitterIndex && input.begin == begin && input.quota == quota)
					return true;
			}
			return false;
		}
	};

	// Pick receives the actual engine-call counter: it may reject an unloaded segment before invoking TES::Pick.
	template <class Continue, class Pick>
	bool RunRows(Work& work, Continue&& proceed, Pick&& pick)
	{
		uint32_t end = 0;
		for (auto& input : work.inputs) {
			if (!input.active) continue;
			if (input.quota == 0 || input.begin < end || !RangeFits(input.begin, input.quota, static_cast<uint32_t>(work.rows.size())))
				return false;
			end = input.begin + input.quota;
			uint32_t freeCount = 0;
			for (uint32_t i = input.begin; i < end; ++i) {
				if (!proceed()) return false;
				const auto result = Step(work.rows[i], input.config, input.forces, work.dt, work.totalTime, [&](Vec3 from, Vec3 to) -> Query {
					++work.counts.segments;
					return pick(from, to, work.counts.rays);
				});
				switch (result) {
				case StepResult::Miss: ++work.counts.miss; break;
				case StepResult::Unknown: ++work.counts.unknown; break;
				case StepResult::Bounce: ++work.counts.bounce; break;
				case StepResult::Kill: ++work.counts.kill; break;
				default: break;
				}
				if (work.rows[i].particle.maxLife <= 0.0f)
					++freeCount;
			}
			input.outFreeCount = freeCount;
		}
		return true;
	}
}
