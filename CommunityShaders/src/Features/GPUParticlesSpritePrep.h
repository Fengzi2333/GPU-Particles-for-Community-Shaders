#ifndef __GPUPARTICLES_SPRITEPREP_H__
#define __GPUPARTICLES_SPRITEPREP_H__

// The sprite preparation pipeline of the GPUParticles feature.
//
// A sprite goes into the emitter texture array in three steps, and the order is the
// whole point:
//
//   1. decode      - the file's own format becomes the array's 8 bit RGBA format,
//   2. premultiply - the colour is multiplied by the alpha ONCE, in linear light,
//                    BEFORE anything is resampled,
//   3. resize      - and the mip chain is generated from that.
//
// After step 2 every filter - the resize, the mip chain, the hardware's own bilinear
// and trilinear sampling - averages the colour and the coverage together, so the
// colour stays proportional to the coverage. Filtering the two apart is what puts a
// dark band around a sprite (docs/issues/blending-modes.md).
//
// The pipeline lives in a header of its own so that the offline probe
// (CommunityShaders/build/ALL/gp-audit) can call the production's functions
// themselves. A probe that carries its own copy of the equations only proves that
// the copy behaves as intended; this one measures the shipped code.
//
// Every function here is inline: the header is included by more than one translation
// unit, and a non-inline function at namespace scope would be defined twice.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

// DirectXTex.h pulls in windows.h, whose min and max macros break std::min and
// std::max. The guard is undone again below, so including this header does not change
// the macro state of the file that includes it.
#ifndef NOMINMAX
#define NOMINMAX
#define GPUPARTICLES_SPRITEPREP_DEFINED_NOMINMAX
#endif

#include <DirectXTex.h>

#ifdef GPUPARTICLES_SPRITEPREP_DEFINED_NOMINMAX
#undef NOMINMAX
#undef GPUPARTICLES_SPRITEPREP_DEFINED_NOMINMAX
#endif

namespace GPUParticlesSpritePrep
{
	/**
	 * @brief The size of one texel of an uncompressed format, in bytes.
	 * @details DirectXTex knows the layout of every format; asking it is cheaper and less
	 * error prone than keeping a table of our own.
	 */
	inline uint32_t BytesPerPixel(DXGI_FORMAT a_format)
	{
		const size_t bits = DirectX::BitsPerPixel(a_format);
		if (bits == 0 || (bits % 8) != 0)
			return 0;
		return static_cast<uint32_t>(bits / 8);
	}

	/**
	 * @brief The 8 bit value of a 16 bit one, rounded to the nearest.
	 * @details Taking the high byte instead would be a truncation, and the two do not
	 * agree: 0x00FF is 1 after rounding and 0 after truncation. Every narrowing in this
	 * file goes through here, so the 16 bit and the 16 bit grey source cannot drift
	 * apart.
	 */
	inline uint8_t Narrow16To8(uint16_t a_value)
	{
		return static_cast<uint8_t>((static_cast<uint32_t>(a_value) * 255u + 32767u) / 65535u);
	}

	/**
	 * @brief Reads one texel of an uncompressed source into the array's RGBA byte order.
	 * @details The bytes are taken in the source's own order and are NOT colour
	 * converted: the colour space belongs to the array, and the production converts the
	 * colour once, in PremultiplyImage. A source that is sRGB and an array that is sRGB
	 * therefore keep the bytes as they came, and a source that is linear keeps them too.
	 *
	 * A format this does not know is refused, and the caller falls back to DirectXTex.
	 */
	inline bool ReadUncompressedTexel(const uint8_t* a_texel, DXGI_FORMAT a_format, uint8_t a_out[4])
	{
		switch (a_format) {
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
			a_out[0] = a_texel[0];
			a_out[1] = a_texel[1];
			a_out[2] = a_texel[2];
			a_out[3] = a_texel[3];
			return true;

		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
			// The blue and the red are the wrong way round in the file.
			a_out[0] = a_texel[2];
			a_out[1] = a_texel[1];
			a_out[2] = a_texel[0];
			a_out[3] = a_texel[3];
			return true;

		case DXGI_FORMAT_R16G16B16A16_UNORM: {
			// Every channel is rounded to the nearest 8 bit value, the same way the
			// 16 bit grey source below is.
			const uint16_t r = static_cast<uint16_t>(static_cast<uint32_t>(a_texel[0]) | (static_cast<uint32_t>(a_texel[1]) << 8));
			const uint16_t g = static_cast<uint16_t>(static_cast<uint32_t>(a_texel[2]) | (static_cast<uint32_t>(a_texel[3]) << 8));
			const uint16_t b = static_cast<uint16_t>(static_cast<uint32_t>(a_texel[4]) | (static_cast<uint32_t>(a_texel[5]) << 8));
			const uint16_t a = static_cast<uint16_t>(static_cast<uint32_t>(a_texel[6]) | (static_cast<uint32_t>(a_texel[7]) << 8));
			a_out[0] = Narrow16To8(r);
			a_out[1] = Narrow16To8(g);
			a_out[2] = Narrow16To8(b);
			a_out[3] = Narrow16To8(a);
			return true;
		}

		case DXGI_FORMAT_R10G10B10A2_UNORM: {
			const uint32_t packed = static_cast<uint32_t>(a_texel[0]) | (static_cast<uint32_t>(a_texel[1]) << 8)
				| (static_cast<uint32_t>(a_texel[2]) << 16) | (static_cast<uint32_t>(a_texel[3]) << 24);
			const uint32_t r = packed & 0x3FFu;
			const uint32_t g = (packed >> 10) & 0x3FFu;
			const uint32_t b = (packed >> 20) & 0x3FFu;
			const uint32_t a = (packed >> 30) & 0x3u;
			a_out[0] = static_cast<uint8_t>((r * 255u + 511u) / 1023u);
			a_out[1] = static_cast<uint8_t>((g * 255u + 511u) / 1023u);
			a_out[2] = static_cast<uint8_t>((b * 255u + 511u) / 1023u);
			a_out[3] = static_cast<uint8_t>((a * 255u + 1u) / 3u);
			return true;
		}

		case DXGI_FORMAT_R8_UNORM: {
			// A single channel carries no alpha, so the sprite is opaque.
			a_out[0] = a_texel[0];
			a_out[1] = a_texel[0];
			a_out[2] = a_texel[0];
			a_out[3] = 255;
			return true;
		}

		case DXGI_FORMAT_R16_UNORM: {
			const uint16_t value = static_cast<uint16_t>(static_cast<uint32_t>(a_texel[0]) | (static_cast<uint32_t>(a_texel[1]) << 8));
			const uint8_t grey = Narrow16To8(value);
			a_out[0] = grey;
			a_out[1] = grey;
			a_out[2] = grey;
			a_out[3] = 255;
			return true;
		}

		default:
			return false;
		}
	}

	/**
	 * @brief Converts an uncompressed source into the array's 8 bit RGBA layout.
	 * @details The formats that a sprite realistically comes in - the two 8 bit RGBA
	 * orders, the 16 bit one, the packed 10:10:10:2 and the single channel ones - are
	 * converted here, because DirectXTex's Convert refuses them: it does not reorder
	 * the channels of the 8 bit formats (docs/issues/texture-array.md).
	 */
	inline HRESULT ConvertUncompressed(const DirectX::Image& a_base, DXGI_FORMAT a_format, DirectX::ScratchImage& a_out)
	{
		const uint32_t bytesPerPixel = BytesPerPixel(a_base.format);
		if (bytesPerPixel == 0)
			return E_NOTIMPL;

		DirectX::ScratchImage target;
		const HRESULT hr = target.Initialize2D(a_format, a_base.width, a_base.height, 1, 1);
		if (FAILED(hr))
			return hr;

		const DirectX::Image* source = &a_base;
		const DirectX::Image* destination = target.GetImages();
		for (uint32_t y = 0; y < source->height; ++y) {
			const uint8_t* sourceRow = source->pixels + static_cast<size_t>(y) * source->rowPitch;
			uint8_t* destinationRow = destination->pixels + static_cast<size_t>(y) * destination->rowPitch;
			for (uint32_t x = 0; x < source->width; ++x) {
				uint8_t texel[4] = { 0, 0, 0, 255 };
				if (!ReadUncompressedTexel(sourceRow + static_cast<size_t>(x) * bytesPerPixel, source->format, texel))
					return E_NOTIMPL;
				destinationRow[static_cast<size_t>(x) * 4 + 0] = texel[0];
				destinationRow[static_cast<size_t>(x) * 4 + 1] = texel[1];
				destinationRow[static_cast<size_t>(x) * 4 + 2] = texel[2];
				destinationRow[static_cast<size_t>(x) * 4 + 3] = texel[3];
			}
		}

		a_out = std::move(target);
		return S_OK;
	}

	/**
	 * @brief Decodes one sprite into the format the texture array uses.
	 * @details Every slice of a texture array has the same format, and the sprites do
	 * not have to agree on theirs: a compressed sprite is expanded to 8 bit RGBA, an
	 * uncompressed one is converted. A source that cannot be expressed as 8 bit RGBA
	 * fails here rather than coming out of the conversion wrong.
	 *
	 * The three kinds need three tools. DirectXTex's Decompress is the block
	 * decompressor: it knows the BC formats and answers E_INVALIDARG for everything
	 * else. DirectXTex's Convert knows the uncompressed formats but refuses to reorder
	 * the channels of the 8 bit ones, which is what an ordinary B8G8R8A8 DDS is. So the
	 * uncompressed sources are converted here, and only the formats this does not know
	 * (the float ones) go through DirectXTex.
	 */
	inline HRESULT DecodeSprite(const DirectX::Image& a_base, DXGI_FORMAT a_format, DirectX::ScratchImage& a_out)
	{
		if (a_base.format == a_format)
			return a_out.InitializeFromImage(a_base);

		if (DirectX::IsCompressed(a_base.format))
			return DirectX::Decompress(a_base, a_format, a_out);

		uint8_t probe[4] = { 0, 0, 0, 0 };
		if (ReadUncompressedTexel(a_base.pixels, a_base.format, probe))
			return ConvertUncompressed(a_base, a_format, a_out);

		return DirectX::Convert(a_base, a_format, DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, a_out);
	}

	/**
	 * @brief The number of mip levels an image of this size has.
	 * @details A level halves both dimensions until one of them is a single pixel, so
	 * a 512x512 sprite has ten levels.
	 */
	inline uint32_t MipLevelCount(uint32_t a_width, uint32_t a_height)
	{
		uint32_t levels = 1;
		uint32_t width = a_width;
		uint32_t height = a_height;
		while (width > 1 || height > 1) {
			width = std::max(1u, width / 2);
			height = std::max(1u, height / 2);
			++levels;
		}
		return levels;
	}

	/**
	 * @brief The sRGB transfer function, in both directions.
	 * @details A mip chain of an sRGB sprite has to be filtered in linear light:
	 * averaging gamma space values darkens the sprite, and a soft particle shows that
	 * as a dark halo around itself.
	 */
	inline float SRGBToLinear(float a_value)
	{
		return a_value <= 0.04045f ? a_value / 12.92f : std::pow((a_value + 0.055f) / 1.055f, 2.4f);
	}

	inline float LinearToSRGB(float a_value)
	{
		return a_value <= 0.0031308f ? a_value * 12.92f : 1.055f * std::pow(a_value, 1.0f / 2.4f) - 0.055f;
	}

	/**
	 * @brief Reads one texel of a sprite into the 0..1 range.
	 * @details The colour channels of an sRGB sprite come out in linear light, so the
	 * filtering happens there; the alpha channel is never gamma coded.
	 */
	inline void ReadTexel(const DirectX::Image& a_image, uint32_t a_x, uint32_t a_y, bool a_srgb, float a_out[4])
	{
		const uint8_t* pixel = a_image.pixels + static_cast<size_t>(a_y) * a_image.rowPitch + static_cast<size_t>(a_x) * 4;
		for (uint32_t channel = 0; channel < 4; ++channel)
			a_out[channel] = static_cast<float>(pixel[channel]) / 255.0f;
		if (a_srgb) {
			a_out[0] = SRGBToLinear(a_out[0]);
			a_out[1] = SRGBToLinear(a_out[1]);
			a_out[2] = SRGBToLinear(a_out[2]);
		}
	}

	/**
	 * @brief Resamples one sprite into a different size.
	 * @details Down scaling averages the source texels every destination texel covers
	 * (the area average, which is what a mip level is), up scaling interpolates
	 * bilinearly. The result is written back in the sprite's own colour space.
	 */
	inline void ResampleImage(const DirectX::Image& a_src, const DirectX::Image& a_dst)
	{
		const uint32_t srcWidth = static_cast<uint32_t>(a_src.width);
		const uint32_t srcHeight = static_cast<uint32_t>(a_src.height);
		const uint32_t dstWidth = static_cast<uint32_t>(a_dst.width);
		const uint32_t dstHeight = static_cast<uint32_t>(a_dst.height);
		if (srcWidth == 0 || srcHeight == 0 || dstWidth == 0 || dstHeight == 0)
			return;

		const bool srgb = DirectX::IsSRGB(a_src.format);
		const bool up = dstWidth > srcWidth || dstHeight > srcHeight;
		const float scaleX = static_cast<float>(srcWidth) / static_cast<float>(dstWidth);
		const float scaleY = static_cast<float>(srcHeight) / static_cast<float>(dstHeight);

		for (uint32_t y = 0; y < dstHeight; ++y) {
			uint8_t* dstRow = a_dst.pixels + static_cast<size_t>(y) * a_dst.rowPitch;

			for (uint32_t x = 0; x < dstWidth; ++x) {
				float accum[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

				if (up) {
					// Bilinear: the four texels around the sample point. The sample
					// point is clamped to the source's edge before the neighbours are
					// taken, so the border of the result is the border of the source
					// and not a blend of the source with itself.
					const float fx = std::clamp((static_cast<float>(x) + 0.5f) * scaleX - 0.5f, 0.0f, static_cast<float>(srcWidth - 1));
					const float fy = std::clamp((static_cast<float>(y) + 0.5f) * scaleY - 0.5f, 0.0f, static_cast<float>(srcHeight - 1));
					const float floorX = std::floor(fx);
					const float floorY = std::floor(fy);
					const float wx = fx - floorX;
					const float wy = fy - floorY;
					const uint32_t x0 = static_cast<uint32_t>(floorX);
					const uint32_t y0 = static_cast<uint32_t>(floorY);
					const uint32_t x1 = std::min(srcWidth - 1, x0 + 1);
					const uint32_t y1 = std::min(srcHeight - 1, y0 + 1);
					const uint32_t xs[4] = { x0, x1, x0, x1 };
					const uint32_t ys[4] = { y0, y0, y1, y1 };
					const float weights[4] = { (1.0f - wx) * (1.0f - wy), wx * (1.0f - wy), (1.0f - wx) * wy, wx * wy };
					for (uint32_t tap = 0; tap < 4; ++tap) {
						float texel[4];
						ReadTexel(a_src, xs[tap], ys[tap], srgb, texel);
						for (uint32_t channel = 0; channel < 4; ++channel)
							accum[channel] += texel[channel] * weights[tap];
					}
				} else {
					// Area average: every source texel contributes with the fraction of
					// itself that the destination texel covers.
					const float x0 = static_cast<float>(x) * scaleX;
					const float x1 = static_cast<float>(x + 1) * scaleX;
					const float y0 = static_cast<float>(y) * scaleY;
					const float y1 = static_cast<float>(y + 1) * scaleY;
					const uint32_t sx0 = static_cast<uint32_t>(std::floor(x0));
					const uint32_t sx1 = std::min(srcWidth, static_cast<uint32_t>(std::ceil(x1)));
					const uint32_t sy0 = static_cast<uint32_t>(std::floor(y0));
					const uint32_t sy1 = std::min(srcHeight, static_cast<uint32_t>(std::ceil(y1)));
					float total = 0.0f;
					for (uint32_t sy = sy0; sy < sy1; ++sy) {
						const float wy = std::min(static_cast<float>(sy) + 1.0f, y1) - std::max(static_cast<float>(sy), y0);
						if (wy <= 0.0f)
							continue;
						for (uint32_t sx = sx0; sx < sx1; ++sx) {
							const float wx = std::min(static_cast<float>(sx) + 1.0f, x1) - std::max(static_cast<float>(sx), x0);
							if (wx <= 0.0f)
								continue;
							const float weight = wx * wy;
							float texel[4];
							ReadTexel(a_src, sx, sy, srgb, texel);
							for (uint32_t channel = 0; channel < 4; ++channel)
								accum[channel] += texel[channel] * weight;
							total += weight;
						}
					}
					if (total > 0.0f) {
						for (uint32_t channel = 0; channel < 4; ++channel)
							accum[channel] /= total;
					}
				}

				uint8_t* out = dstRow + static_cast<size_t>(x) * 4;
				for (uint32_t channel = 0; channel < 4; ++channel) {
					float value = accum[channel];
					if (srgb && channel < 3)
						value = LinearToSRGB(value);
					out[channel] = static_cast<uint8_t>(std::clamp(value * 255.0f + 0.5f, 0.0f, 255.0f));
				}
			}
		}
	}

	/**
	 * @brief Multiplies a sprite's colour by its alpha, in linear light.
	 * @details The premultiplied representation of a sprite, and the ONLY one the array
	 * keeps: the colour is multiplied by the alpha ONCE, before anything is resampled, so
	 * that every filter afterwards - the resize and the mip chain - averages the colour
	 * and the alpha together and the colour stays proportional to the coverage. Filtering
	 * them apart is what puts the dark band around a sprite (docs/issues/blending-modes.md).
	 *
	 * For an sRGB sprite the multiplication happens in linear light and the result is encoded
	 * back, because the array stores the sprite the way it came: the hardware decodes it again
	 * when it samples, and the filtering happens in linear light as well.
	 */
	inline void PremultiplyImage(const DirectX::Image& a_src, const DirectX::Image& a_dst)
	{
		const bool srgb = DirectX::IsSRGB(a_src.format);
		for (uint32_t y = 0; y < a_src.height; ++y) {
			uint8_t* dstRow = a_dst.pixels + static_cast<size_t>(y) * a_dst.rowPitch;
			for (uint32_t x = 0; x < a_src.width; ++x) {
				float texel[4];
				ReadTexel(a_src, x, y, srgb, texel);
				for (uint32_t channel = 0; channel < 3; ++channel)
					texel[channel] *= texel[3];
				for (uint32_t channel = 0; channel < 4; ++channel) {
					float value = texel[channel];
					if (srgb && channel < 3)
						value = LinearToSRGB(value);
					dstRow[static_cast<size_t>(x) * 4 + channel] = static_cast<uint8_t>(std::clamp(value * 255.0f + 0.5f, 0.0f, 255.0f));
				}
			}
		}
	}

	/**
	 * @brief Builds the full mip chain of one sprite.
	 * @details The chain is generated rather than taken from the file: the file's own
	 * chain belongs to the sprite's own size, and the sprite may have been resampled to
	 * the array's size. A sprite that covers few pixels on screen is then sampled from a
	 * small mip instead of a magnified one.
	 *
	 * DirectXTex's own GenerateMipMaps is not used: it answers E_NOTIMPL for the
	 * formats this feature deals with (measured, docs/issues/texture-array.md), and a
	 * failed chain means the sprite is dropped and the emitter falls back to the
	 * procedural one.
	 */
	inline HRESULT BuildMipChain(const DirectX::Image& a_src, DirectX::ScratchImage& a_out)
	{
		const uint32_t width = static_cast<uint32_t>(a_src.width);
		const uint32_t height = static_cast<uint32_t>(a_src.height);
		if (width == 0 || height == 0)
			return E_FAIL;

		const uint32_t levels = MipLevelCount(width, height);
		const HRESULT hr = a_out.Initialize2D(a_src.format, width, height, 1, levels);
		if (FAILED(hr))
			return hr;

		auto* images = a_out.GetImages();

		// Level 0 is the sprite itself.
		const size_t rowBytes = static_cast<size_t>(width) * 4;
		for (uint32_t y = 0; y < height; ++y) {
			std::memcpy(images[0].pixels + static_cast<size_t>(y) * images[0].rowPitch,
				a_src.pixels + static_cast<size_t>(y) * a_src.rowPitch, rowBytes);
		}

		// Every further level is the area average of the one above it.
		for (uint32_t level = 1; level < levels; ++level)
			ResampleImage(images[level - 1], images[level]);

		return S_OK;
	}

	/**
	 * @brief Prepares one sprite for the texture array: premultiplied, resampled and with a
	 *        full mip chain.
	 * @details The sprites of one array share their dimensions, so a sprite that is not
	 * as large as the array is resampled into it first.
	 *
	 * The sprite is premultiplied FIRST, before anything is resampled: after that every
	 * filter averages the colour and the coverage together, which is what keeps the colour
	 * proportional to the coverage. The straight representation is not kept: a straight
	 * alpha sample of the same sprite would be filtered apart from its alpha again, which
	 * is what put the dark band around a sprite (docs/issues/blending-modes.md).
	 */
	inline HRESULT PrepareSprite(const DirectX::Image& a_base, DXGI_FORMAT a_format, size_t a_width, size_t a_height,
		DirectX::ScratchImage& a_out)
	{
		DirectX::ScratchImage decoded;
		if (FAILED(DecodeSprite(a_base, a_format, decoded)))
			return E_FAIL;

		// The premultiplied representation multiplies the colour by the alpha before anything
		// is resampled: after that every filter averages colour and alpha together, which is
		// what keeps the colour proportional to the coverage.
		{
			const DirectX::Image& source = decoded.GetImages()[0];
			DirectX::ScratchImage premultiplied;
			if (FAILED(premultiplied.Initialize2D(a_format, source.width, source.height, 1, 1)))
				return E_FAIL;
			PremultiplyImage(source, premultiplied.GetImages()[0]);
			decoded = std::move(premultiplied);
		}

		const DirectX::Image& image = decoded.GetImages()[0];
		if (image.width != a_width || image.height != a_height) {
			DirectX::ScratchImage resized;
			const HRESULT resizeHr = resized.Initialize2D(a_format, static_cast<uint32_t>(a_width), static_cast<uint32_t>(a_height), 1, 1);
			if (FAILED(resizeHr))
				return resizeHr;
			ResampleImage(image, resized.GetImages()[0]);
			decoded = std::move(resized);
		}

		return BuildMipChain(decoded.GetImages()[0], a_out);
	}
}  // namespace GPUParticlesSpritePrep

#endif  // __GPUPARTICLES_SPRITEPREP_H__
