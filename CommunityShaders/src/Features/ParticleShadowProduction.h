#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

// CPU-only producer evidence. The caller supplies actual DSV resource/subresource
// metadata and invokes clear observations only for depth (not stencil-only) clears.
namespace ParticleShadowProduction
{
	struct Record
	{
		uintptr_t light = 0;
		uintptr_t source = 0;
		uint32_t mip = 0;
		uint32_t slice = 0;
		// 1 = upper half, 2 = lower half, 4 = full extent (including depth clear).
		// valid establishes attribution, NOT dual-hemisphere completeness.
		uint32_t coverage = 0;
		bool valid = false;
	};

	class Tracker
	{
	public:
		/** Start an independent epoch, discarding all prior evidence/publication. */
		void Begin(uint32_t frame, uintptr_t source, uint32_t width, uint32_t height, uint32_t slices, bool enabled) noexcept
		{
			Invalidate();
			if (++epoch_ == 0)
				++epoch_;
			frame_ = frame;
			source_ = source;
			width_ = width;
			height_ = height;
			slices_ = slices;
			active_ = enabled && source != 0 && width != 0 && height != 0 && slices != 0 && slices <= 2048;
		}

		/** Discard the current epoch without rewinding its identity. */
		void Invalidate() noexcept
		{
			active_ = false;
			sealed_ = false;
			count_ = 0;
			records_ = {};
			ownsSlice_ = {};
		}

		/** Monotonic nonzero Begin identity (zero only before the first Begin). */
		uint64_t Epoch() const noexcept { return epoch_; }
		/** Frame supplied by the last Begin; never sufficient alone for readiness. */
		uint32_t Frame() const noexcept { return frame_; }
		/** True only while an enabled, valid epoch is accepting observations. */
		bool Active() const noexcept { return active_; }
		/** Publication exists only after Seal and for this exact frame/epoch. */
		bool Ready(uint32_t frame, uint64_t epoch) const noexcept
		{
			return sealed_ && frame == frame_ && epoch != 0 && epoch == epoch_;
		}

		/** Observe one actual draw/clear; no allocation, GPU access or diagnostic arm. */
		void Observe(uintptr_t light, uintptr_t source, uint32_t mip, uint32_t first, uint32_t count,
			float x, float y, float width, float height, float minDepth, float maxDepth, bool clear) noexcept
		{
			if (!active_)
				return;
			Record* current = Lookup(light);
			if (source != source_) {
				// Foreign atlases never affect target slice ownership. A previously
				// observed light changing resource nevertheless loses its own proof.
				if (current)
					current->valid = false;
				return;
			}

			const bool rangeValid = count != 0 && first < slices_ && count <= slices_ - first;
			const uint32_t coverage = clear ? 4 : Coverage(x, y, width, height, minDepth, maxDepth);
			const bool attributable = light != 0 && mip == 0 && count == 1 && rangeValid && coverage != 0;

			// An unknown/multilayer/malformed write is still a write. Invalidate
			// only previously recorded intersecting owners, without reserving any
			// unowned slices (notably the startup full-atlas clear).
			bool conflict = false;
			for (std::size_t i = 0; i < count_; ++i) {
				auto& previous = records_[i];
				if (!ownsSlice_[i])
					continue;
				if (previous.slice >= first && previous.slice - first < count && previous.light != light) {
					previous.valid = false;
					conflict = true;
				} else if (!attributable && previous.slice >= first && previous.slice - first < count) {
					previous.valid = false;
				}
			}
			if (light == 0)
				return;
			if (!current) {
				if (count_ == records_.size()) {
					Invalidate();
					return;
				}
				// Rejected multilayer/invalid observations remember the light's
				// rejection, but do not invent single-slice ownership.
				ownsSlice_[count_] = attributable;
				current = &records_[count_++];
				*current = { light, source, mip, first, 0, attributable && !conflict };
			}
			if (!attributable || conflict || current->source != source || current->mip != mip || current->slice != first)
				current->valid = false;
			if (current->valid)
				current->coverage |= coverage;
		}

		/** Freeze evidence. Repeated Seal and all subsequent Observe calls are inert. */
		void Seal() noexcept
		{
			if (active_) {
				active_ = false;
				sealed_ = true;
			}
		}

		/** Published record, including incomplete/invalid evidence; null before Seal. */
		const Record* Find(uintptr_t light) const noexcept
		{
			if (sealed_ && light != 0) {
				for (std::size_t i = 0; i < count_; ++i)
					if (records_[i].light == light)
						return &records_[i];
			}
			return nullptr;
		}

	private:
		Record* Lookup(uintptr_t light) noexcept
		{
			if (light != 0) {
				for (std::size_t i = 0; i < count_; ++i)
					if (records_[i].light == light)
						return &records_[i];
			}
			return nullptr;
		}

		uint32_t Coverage(float x, float y, float width, float height, float minDepth, float maxDepth) const noexcept
		{
			if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) ||
				!std::isfinite(minDepth) || !std::isfinite(maxDepth) || minDepth < 0 || minDepth >= maxDepth || maxDepth > 1 ||
				x != 0 || width <= 0 || height <= 0 || width != static_cast<float>(width_))
				return 0;
			if (y == 0 && height == static_cast<float>(height_))
				return 4;
			const float halfHeight = static_cast<float>(height_) * 0.5f;
			if (height == halfHeight) {
				if (y == 0)
					return 1;
				if (y == halfHeight)
					return 2;
			}
			return 0;
		}

		std::array<Record, 1024> records_{};
		std::array<bool, 1024> ownsSlice_{};
		std::size_t count_ = 0;
		uint64_t epoch_ = 0;
		uintptr_t source_ = 0;
		uint32_t frame_ = 0;
		uint32_t width_ = 0;
		uint32_t height_ = 0;
		uint32_t slices_ = 0;
		bool active_ = false;
		bool sealed_ = false;
	};
}
