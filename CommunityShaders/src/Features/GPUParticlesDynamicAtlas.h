#pragma once

// Deferred per docs/design/runtime-control-plane.md §11.4:
// Retained only for historical probe compatibility (dynamic_atlas_warp_probe.cpp).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace GPUParticlesAtlas
{
	enum class Channel : uint8_t
	{
		BaseColor = 0,
		Emission = 1,
		Opacity = 2,
		OpticalDepth = 3
	};

	inline constexpr uint32_t kInvalidSlice = 0xFFFFFFFFu;

	struct ChannelSpec
	{
		uint32_t maxSlices = 0;
		bool isSRGB = false;
		bool isSingleChannelR8 = false;
	};

	class DynamicAtlasAllocator
	{
	public:
		DynamicAtlasAllocator()
		{
			Configure();
		}

		void Configure(uint32_t a_baseSlices = 64u, uint32_t a_emissionSlices = 32u, uint32_t a_opacitySlices = 64u, uint32_t a_opticalDepthSlices = 32u)
		{
			specs_[0] = { a_baseSlices, true, false };
			specs_[1] = { a_emissionSlices, true, false };
			specs_[2] = { a_opacitySlices, false, true };
			specs_[3] = { a_opticalDepthSlices, false, true };

			for (size_t i = 0; i < 4; ++i) {
				channels_[i].slices.assign(specs_[i].maxSlices, SliceEntry{});
				channels_[i].keyToSlice.clear();
			}
		}

		bool Acquire(Channel a_channel, std::string_view a_key, uint64_t a_currentFrame, uint32_t& a_outSlice, bool& a_outNeedsUpload)
		{
			a_outSlice = kInvalidSlice;
			a_outNeedsUpload = false;
			if (a_key.empty())
				return true;

			auto& state = channels_[static_cast<size_t>(a_channel)];
			if (const auto it = state.keyToSlice.find(std::string(a_key)); it != state.keyToSlice.end()) {
				auto& entry = state.slices[it->second];
				++entry.refCount;
				entry.lastUsedFrame = a_currentFrame;
				a_outSlice = it->second;
				return true;
			}

			// 1. Prefer never-occupied free slices.
			for (uint32_t i = 0; i < static_cast<uint32_t>(state.slices.size()); ++i) {
				if (!state.slices[i].occupied) {
					OccupySlice(state, i, a_key, a_currentFrame);
					a_outSlice = i;
					a_outNeedsUpload = true;
					return true;
				}
			}

			// 2. LRU eviction with >= 1 frame delayed retirement after refCount hits 0.
			uint32_t bestSlice = kInvalidSlice;
			uint64_t bestLastUsed = UINT64_MAX;
			for (uint32_t i = 0; i < static_cast<uint32_t>(state.slices.size()); ++i) {
				const auto& entry = state.slices[i];
				if (entry.refCount == 0 && a_currentFrame > entry.retiredFrame) {
					if (entry.lastUsedFrame < bestLastUsed) {
						bestLastUsed = entry.lastUsedFrame;
						bestSlice = i;
					}
				}
			}

			if (bestSlice == kInvalidSlice)
				return false;

			state.keyToSlice.erase(state.slices[bestSlice].key);
			OccupySlice(state, bestSlice, a_key, a_currentFrame);
			a_outSlice = bestSlice;
			a_outNeedsUpload = true;
			return true;
		}

		void Release(Channel a_channel, uint32_t a_slice, uint64_t a_currentFrame)
		{
			if (a_slice == kInvalidSlice)
				return;
			auto& state = channels_[static_cast<size_t>(a_channel)];
			if (a_slice >= state.slices.size())
				return;
			auto& entry = state.slices[a_slice];
			if (!entry.occupied || entry.refCount == 0)
				return;
			--entry.refCount;
			if (entry.refCount == 0)
				entry.retiredFrame = a_currentFrame;
		}

		const ChannelSpec& Spec(Channel a_channel) const noexcept
		{
			return specs_[static_cast<size_t>(a_channel)];
		}

		uint32_t OccupiedCount(Channel a_channel) const noexcept
		{
			const auto& state = channels_[static_cast<size_t>(a_channel)];
			uint32_t count = 0;
			for (const auto& s : state.slices) {
				if (s.occupied)
					++count;
			}
			return count;
		}

	private:
		struct SliceEntry
		{
			std::string key;
			uint32_t refCount = 0;
			uint64_t retiredFrame = 0;
			uint64_t lastUsedFrame = 0;
			bool occupied = false;
		};

		struct ChannelState
		{
			std::vector<SliceEntry> slices;
			std::unordered_map<std::string, uint32_t> keyToSlice;
		};

		static void OccupySlice(ChannelState& a_state, uint32_t a_slice, std::string_view a_key, uint64_t a_currentFrame)
		{
			auto& entry = a_state.slices[a_slice];
			entry.key = std::string(a_key);
			entry.refCount = 1;
			entry.retiredFrame = 0;
			entry.lastUsedFrame = a_currentFrame;
			entry.occupied = true;
			a_state.keyToSlice[entry.key] = a_slice;
		}

		std::array<ChannelSpec, 4> specs_{};
		std::array<ChannelState, 4> channels_{};
	};

	inline uint8_t LinearToSRGB8(float a_linear) noexcept
	{
		const float c = std::clamp(a_linear, 0.0f, 1.0f);
		const float srgb = (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
		return static_cast<uint8_t>(std::clamp(std::lround(srgb * 255.0f), 0l, 255l));
	}

	inline void ConvertLinearRGBA8ToSRGB8(const uint8_t* a_srcRGBA, uint8_t* a_dstRGBA, size_t a_pixelCount) noexcept
	{
		for (size_t i = 0; i < a_pixelCount; ++i) {
			const size_t base = i * 4;
			a_dstRGBA[base + 0] = LinearToSRGB8(static_cast<float>(a_srcRGBA[base + 0]) / 255.0f);
			a_dstRGBA[base + 1] = LinearToSRGB8(static_cast<float>(a_srcRGBA[base + 1]) / 255.0f);
			a_dstRGBA[base + 2] = LinearToSRGB8(static_cast<float>(a_srcRGBA[base + 2]) / 255.0f);
			a_dstRGBA[base + 3] = a_srcRGBA[base + 3];
		}
	}

	inline void ExtractChannelToR8(const uint8_t* a_srcRGBA, uint8_t* a_dstR8, size_t a_pixelCount, uint32_t a_channelIndex) noexcept
	{
		const uint32_t ch = std::min(a_channelIndex, 3u);
		for (size_t i = 0; i < a_pixelCount; ++i) {
			a_dstR8[i] = a_srcRGBA[i * 4 + ch];
		}
	}

	inline void BoxDownsampleRGBA8(const uint8_t* a_src, uint32_t a_srcW, uint32_t a_srcH, uint8_t* a_dst) noexcept
	{
		const uint32_t dstW = std::max(1u, a_srcW / 2u);
		const uint32_t dstH = std::max(1u, a_srcH / 2u);
		for (uint32_t y = 0; y < dstH; ++y) {
			const uint32_t y0 = std::min(a_srcH - 1u, y * 2u);
			const uint32_t y1 = std::min(a_srcH - 1u, y * 2u + 1u);
			for (uint32_t x = 0; x < dstW; ++x) {
				const uint32_t x0 = std::min(a_srcW - 1u, x * 2u);
				const uint32_t x1 = std::min(a_srcW - 1u, x * 2u + 1u);
				const size_t i00 = (static_cast<size_t>(y0) * a_srcW + x0) * 4;
				const size_t i10 = (static_cast<size_t>(y0) * a_srcW + x1) * 4;
				const size_t i01 = (static_cast<size_t>(y1) * a_srcW + x0) * 4;
				const size_t i11 = (static_cast<size_t>(y1) * a_srcW + x1) * 4;
				const size_t d = (static_cast<size_t>(y) * dstW + x) * 4;
				for (size_t c = 0; c < 4; ++c) {
					const uint32_t sum = a_src[i00 + c] + a_src[i10 + c] + a_src[i01 + c] + a_src[i11 + c];
					a_dst[d + c] = static_cast<uint8_t>((sum + 2u) / 4u);
				}
			}
		}
	}

	inline void BoxDownsampleR8(const uint8_t* a_src, uint32_t a_srcW, uint32_t a_srcH, uint8_t* a_dst) noexcept
	{
		const uint32_t dstW = std::max(1u, a_srcW / 2u);
		const uint32_t dstH = std::max(1u, a_srcH / 2u);
		for (uint32_t y = 0; y < dstH; ++y) {
			const uint32_t y0 = std::min(a_srcH - 1u, y * 2u);
			const uint32_t y1 = std::min(a_srcH - 1u, y * 2u + 1u);
			for (uint32_t x = 0; x < dstW; ++x) {
				const uint32_t x0 = std::min(a_srcW - 1u, x * 2u);
				const uint32_t x1 = std::min(a_srcW - 1u, x * 2u + 1u);
				const uint32_t sum = a_src[static_cast<size_t>(y0) * a_srcW + x0] +
				                     a_src[static_cast<size_t>(y0) * a_srcW + x1] +
				                     a_src[static_cast<size_t>(y1) * a_srcW + x0] +
				                     a_src[static_cast<size_t>(y1) * a_srcW + x1];
				a_dst[static_cast<size_t>(y) * dstW + x] = static_cast<uint8_t>((sum + 2u) / 4u);
			}
		}
	}
}
