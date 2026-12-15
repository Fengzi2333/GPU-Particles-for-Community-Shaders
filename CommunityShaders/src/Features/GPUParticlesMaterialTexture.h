#pragma once
#include "GPUParticlesSpritePrep.h"
#include <limits>

namespace GPUParticlesMaterial
{
	/** @brief Checks complete mip allocation against integer overflow and D3D11's maximum resource size. */
	inline bool ValidAllocation(size_t width, size_t height, size_t slices, size_t bytesPerPixel = 4)
	{
		if (!width || !height || !slices || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || slices > D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION || !bytesPerPixel)
			return false;
		constexpr uint64_t maximum = uint64_t(D3D11_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_C_TERM) * 1024 * 1024;
		uint64_t total = 0;
		for (;;) {
			const uint64_t texels = uint64_t(width) * height * slices;
			if (texels > maximum / bytesPerPixel || total > maximum - texels * bytesPerPixel)
				return false;
			total += texels * bytesPerPixel;
			if (width == 1 && height == 1)
				return true;
			width = std::max<size_t>(1, width / 2);
			height = std::max<size_t>(1, height / 2);
		}
	}
	/** @brief Textures supply normalized 0..1 values; never silently clip float, signed or integer DDS. */
	inline bool NormalizedFormat(DXGI_FORMAT format)
	{
		switch (format) {
		case DXGI_FORMAT_R8_UNORM:
		case DXGI_FORMAT_R16_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_R16G16B16A16_UNORM:
		case DXGI_FORMAT_R10G10B10A2_UNORM:
		case DXGI_FORMAT_BC1_UNORM:
		case DXGI_FORMAT_BC1_UNORM_SRGB:
		case DXGI_FORMAT_BC2_UNORM:
		case DXGI_FORMAT_BC2_UNORM_SRGB:
		case DXGI_FORMAT_BC3_UNORM:
		case DXGI_FORMAT_BC3_UNORM_SRGB:
		case DXGI_FORMAT_BC4_UNORM:
		case DXGI_FORMAT_BC5_UNORM:
		case DXGI_FORMAT_BC7_UNORM:
		case DXGI_FORMAT_BC7_UNORM_SRGB:
			return true;
		default:
			return false;
		}
	}
	/** @brief Only ordinary 2D DDS assets are admitted; validate before allocating decoded pixels. */
	inline bool ValidMetadata(const DirectX::TexMetadata& metadata)
	{
		return metadata.dimension == DirectX::TEX_DIMENSION_TEXTURE2D && metadata.arraySize == 1 && metadata.depth == 1 && !metadata.IsCubemap() && metadata.mipLevels > 0 && metadata.mipLevels <= GPUParticlesSpritePrep::MipLevelCount(static_cast<uint32_t>(metadata.width), static_cast<uint32_t>(metadata.height)) && ValidAllocation(metadata.width, metadata.height, 1);
	}
	/** @brief Reuses safe sprite decode/filter primitives WITHOUT its alpha-premultiplication stage. */
	inline HRESULT PrepareTexture(const DirectX::Image& source, bool scalar, size_t width, size_t height, DirectX::ScratchImage& output)
	{
		if (!ValidAllocation(source.width, source.height, 1) || !ValidAllocation(width, height, 1) || !source.pixels || !NormalizedFormat(source.format) || (scalar && DirectX::IsSRGB(source.format)))
			return E_INVALIDARG;
		const bool sourceSRGB = DirectX::IsSRGB(source.format);
		const auto decodedFormat = sourceSRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
		DirectX::ScratchImage decoded;
		HRESULT hr = GPUParticlesSpritePrep::DecodeSprite(source, decodedFormat, decoded);
		if (FAILED(hr))
			return hr;
		// Colour pools ALWAYS use sRGB storage; each slice's original flag is interpreted here.
		// Filtering then uses the existing linear-light resampler, regardless of insertion order.
		const auto targetFormat = scalar ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
		DirectX::ScratchImage normalized;
		hr = normalized.Initialize2D(targetFormat, source.width, source.height, 1, 1);
		if (FAILED(hr))
			return hr;
		const auto& input = decoded.GetImages()[0];
		const auto& target = normalized.GetImages()[0];
		for (uint32_t y = 0; y < source.height; ++y)
			for (uint32_t x = 0; x < source.width; ++x) {
				float pixel[4];
				GPUParticlesSpritePrep::ReadTexel(input, x, y, sourceSRGB, pixel);
				auto* destination = target.pixels + size_t(y) * target.rowPitch + size_t(x) * 4;
				for (size_t channel = 0; channel < 3; ++channel) {
					const float value = scalar ? pixel[0] : GPUParticlesSpritePrep::LinearToSRGB(pixel[channel]);
					destination[channel] = static_cast<uint8_t>(std::clamp(value * 255.0f + .5f, 0.0f, 255.0f));
				}
				destination[3] = 255;  // All source A is deliberately ignored.
			}
		DirectX::ScratchImage resized;
		hr = resized.Initialize2D(targetFormat, width, height, 1, 1);
		if (FAILED(hr))
			return hr;
		GPUParticlesSpritePrep::ResampleImage(target, resized.GetImages()[0]);
		if (!scalar)
			return GPUParticlesSpritePrep::BuildMipChain(resized.GetImages()[0], output);

		DirectX::ScratchImage rgbaMips;
		hr = GPUParticlesSpritePrep::BuildMipChain(resized.GetImages()[0], rgbaMips);
		if (FAILED(hr))
			return hr;

		const size_t mipCount = rgbaMips.GetImageCount();
		DirectX::ScratchImage r8Mips;
		hr = r8Mips.Initialize2D(DXGI_FORMAT_R8_UNORM, width, height, 1, mipCount);
		if (FAILED(hr))
			return hr;

		const auto* srcImages = rgbaMips.GetImages();
		const auto* dstImages = r8Mips.GetImages();
		for (size_t mip = 0; mip < mipCount; ++mip) {
			const auto& srcMip = srcImages[mip];
			const auto& dstMip = dstImages[mip];
			for (size_t y = 0; y < srcMip.height; ++y) {
				const uint8_t* srcRow = srcMip.pixels + y * srcMip.rowPitch;
				uint8_t* dstRow = dstMip.pixels + y * dstMip.rowPitch;
				for (size_t x = 0; x < srcMip.width; ++x)
					dstRow[x] = srcRow[x * 4];
			}
		}
		output = std::move(r8Mips);
		return S_OK;
	}
}
