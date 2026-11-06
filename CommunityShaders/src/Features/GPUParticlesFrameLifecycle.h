#pragma once

#include <cstdint>

namespace GPUParticlesFrame
{
	enum class Phase { Early, LateFallback };

	/// CPU submission freshness only; never a GPU completion fence.
	class Lifecycle
	{
	public:
		/** @brief Render-thread only: closes this frame's attempt gate before mutable work. */
		bool TryBegin(uint32_t frame, Phase phase)
		{
			if (attempted && attemptFrame == frame)
				return false;
			attempted = true;
			active = true;
			attemptFrame = frame;
			attemptPhase = phase;
			published = false;
			return true;
		}

		/** @brief Publishes only an active matching attempt using the current resource generation. */
		void Publish(uint32_t frame, bool advanced)
		{
			if (!active || attemptFrame != frame)
				return;
			publishedFrame = frame;
			publishedGeneration = generation;
			publishedPhase = attemptPhase;
			publishedAdvanced = advanced;
			published = true;
			active = false;
		}

		/** @brief Withdraws publication and ends the attempt without reopening its frame gate. */
		void Fail() { published = false; active = false; }
		/** @brief Revokes publication, retaining active preparation and the same-frame attempt gate.
		 * An active attempt may publish the NEW generation after resource preparation succeeds.
		 */
		void Invalidate() { published = false; ++generation; }
		/** @brief Render-thread freshness query only, not a GPU completion fence. */
		bool IsReady(uint32_t frame, bool requireEarly) const
		{
			return published && publishedFrame == frame && publishedGeneration == generation &&
			       (!requireEarly || publishedPhase == Phase::Early);
		}
		/** @brief Current resource generation; use IsReady before consuming published metadata. */
		uint64_t Generation() const { return generation; }
		/** @brief Generation of the most recent publication, for last-submission diagnostics only. */
		uint64_t PublishedGeneration() const { return publishedGeneration; }
		/** @brief Most recently published frame, possibly stale. */
		uint32_t Frame() const { return publishedFrame; }
		/** @brief Most recently published update source, possibly stale. */
		Phase Source() const { return publishedPhase; }
		/** @brief Whether the last publication advanced physics, possibly stale. */
		bool Advanced() const { return publishedAdvanced; }

	private:
		uint64_t generation = 0, publishedGeneration = 0;
		uint32_t attemptFrame = 0, publishedFrame = 0;
		Phase attemptPhase = Phase::Early, publishedPhase = Phase::Early;
		bool attempted = false, active = false, published = false, publishedAdvanced = false;
	};
}
