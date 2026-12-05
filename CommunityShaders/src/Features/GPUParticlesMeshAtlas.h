#pragma once

#include "GPUParticlesMeshAsset.h"
#include "GPUParticlesMeshGpu.h"
#include "GPUParticlesSpritePrep.h"
#include "../Utils/D3D.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <functional>
#include <memory>
#include <span>

namespace GPUParticlesMesh::Atlas
{
	using Asset::ErrorCode;
	using Asset::Fail;
	using Asset::Result;
	using Microsoft::WRL::ComPtr;
	inline constexpr size_t TextureKinds = 7;

	/** @brief A resolved material texture, before semantic-specific DDS normalization. */
	struct TextureRequest
	{
		std::string path;
		Asset::ColorSpace colorSpace = Asset::ColorSpace::Linear;
		bool normalXY = false;
	};
	/** @brief All constants already resolved by material precedence; no source parsing occurs on the GPU. */
	struct SurfaceInput
	{
		SurfaceGpu constants;
		std::array<TextureRequest, TextureKinds> textures; // base, opacity, emission, normal, metal, rough, AO
	};
	/** @brief Reader must enforce maximumBytes before allocating/reading its payload, not after returning it. */
	using ReadSource = std::function<Result<std::string>(std::string_view, uint64_t maximumBytes)>;
	struct TextureArray
	{
		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11ShaderResourceView> view;
		uint32_t width = 0, height = 0, slices = 0, mips = 0;
		uint64_t bytes = 0;
	};
	struct Prepared
	{
		std::array<TextureArray, TextureKinds> arrays;
		std::vector<SurfaceGpu> surfaces;
		uint64_t gpuBytes = 0;
		uint64_t cpuPeakBound = 0;
	};
	/** @brief Device-matched immutable cold semantic texture arrays shared across hot emitter/material reloads. */
	struct ColdCache
	{
		ComPtr<ID3D11Device> device;
		std::array<TextureArray, TextureKinds> arrays;
		std::array<std::vector<TextureRequest>, TextureKinds> sliceKeys;
		uint64_t textureBytes = 0;
	};

	inline bool ValidSurfaceConstants(const SurfaceGpu& material) noexcept
	{
		const auto finite = [](Float4 value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w); };
		return finite(material.baseOpacity) && finite(material.emission) && finite(material.parameters) && finite(material.normalParameters) &&
			material.baseOpacity.x >= 0 && material.baseOpacity.y >= 0 && material.baseOpacity.z >= 0 && material.baseOpacity.w >= 0 && material.baseOpacity.w <= 1 &&
			material.emission.x >= 0 && material.emission.y >= 0 && material.emission.z >= 0 && material.emission.w >= 0 &&
			material.parameters.x >= 0 && material.parameters.x <= 1 && material.parameters.y >= .04f && material.parameters.y <= 1 &&
			material.parameters.z >= 0 && material.parameters.z <= 1 && material.parameters.w >= 0 && material.parameters.w <= 1 &&
			material.normalParameters.x >= 0 && material.normalParameters.x <= 16 &&
			(material.normalParameters.y == 0 || material.normalParameters.y == 1) &&
			material.channelsAndFlags.x <= 3 && material.channelsAndFlags.y <= 3 && material.channelsAndFlags.z <= 3;
	}

	/** @brief Reuses resident cold semantic texture arrays when all texture keys match; updates hot SurfaceGpu constants in place. */
	inline bool TryReuseColdCache(ID3D11Device* device, const ColdCache& cache, std::span<const SurfaceInput> inputs, Prepared& output)
	{
		if (!device || cache.device.Get() != device || inputs.empty())
			return false;
		output = {};
		output.surfaces.reserve(inputs.size());
		for (const auto& input : inputs) {
			if (!ValidSurfaceConstants(input.constants))
				return false;
			output.surfaces.push_back(input.constants);
		}
		for (size_t kind = 0; kind < TextureKinds; ++kind) {
			const auto& keys = cache.sliceKeys[kind];
			for (size_t material = 0; material < inputs.size(); ++material) {
				const auto& request = inputs[material].textures[kind];
				uint32_t index = UINT32_MAX;
				if (!request.path.empty()) {
					if (!Paths::SafeRelative(request.path))
						return false;
					const auto it = std::find_if(keys.begin(), keys.end(), [&](const TextureRequest& item) {
						return item.path == request.path && item.colorSpace == request.colorSpace && item.normalXY == request.normalXY;
					});
					if (it == keys.end())
						return false;
					index = static_cast<uint32_t>(it - keys.begin());
				}
				auto& constants = output.surfaces[material];
				uint32_t* target = nullptr;
				switch (kind) {
				case 0: target = &constants.textures0.x; break;
				case 1: target = &constants.textures0.y; break;
				case 2: target = &constants.textures0.z; break;
				case 3: target = &constants.textures0.w; break;
				case 4: target = &constants.textures1.x; break;
				case 5: target = &constants.textures1.y; break;
				default: target = &constants.textures1.z; break;
				}
				*target = index;
			}
		}
		output.arrays = cache.arrays;
		output.gpuBytes = cache.textureBytes + uint64_t(inputs.size()) * sizeof(SurfaceGpu);
		output.cpuPeakBound = 0;
		return true;
	}

	/** @brief Exact RGBA8 mip bytes, including non-power-of-two dimensions and array layers. */
	inline bool MipBytes(size_t width, size_t height, size_t slices, uint64_t& bytes)
	{
		bytes = 0;
		if (!width || !height || !slices || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || slices > D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION)
			return false;
		for (;;) {
			const uint64_t level = uint64_t(width) * height * 4 * slices;
			if (level > UINT64_MAX - bytes) return false;
			bytes += level;
			if (width == 1 && height == 1) break;
			width = std::max<size_t>(1, width / 2);
			height = std::max<size_t>(1, height / 2);
		}
		return true;
	}

	/** @brief Renormalizes filtered data-space normals; never treats a normal map as sRGB color. */
	inline void NormalizeNormals(const DirectX::Image& image, bool reconstructZ)
	{
		for (size_t y = 0; y < image.height; ++y) {
			for (size_t x = 0; x < image.width; ++x) {
				auto* pixel = image.pixels + y * image.rowPitch + x * 4;
				float nx = float(pixel[0]) / 127.5f - 1;
				float ny = float(pixel[1]) / 127.5f - 1;
				float nz = reconstructZ ? std::sqrt(std::max(0.0f, 1 - nx * nx - ny * ny)) : float(pixel[2]) / 127.5f - 1;
				const float squared = nx * nx + ny * ny + nz * nz;
				if (!(squared > 1e-12f) || !std::isfinite(squared)) { nx = 0; ny = 0; nz = 1; }
				else { const float inverse = 1 / std::sqrt(squared); nx *= inverse; ny *= inverse; nz *= inverse; }
				pixel[0] = static_cast<uint8_t>(std::clamp(std::lround((nx * .5f + .5f) * 255), 0l, 255l));
				pixel[1] = static_cast<uint8_t>(std::clamp(std::lround((ny * .5f + .5f) * 255), 0l, 255l));
				pixel[2] = static_cast<uint8_t>(std::clamp(std::lround((nz * .5f + .5f) * 255), 0l, 255l));
			}
		}
	}

	/** @brief Builds unpublished semantic arrays; caller includes old assets and other Mesh resources in its remaining budgets. */
	inline Result<Prepared> Build(ID3D11Device* device, ID3D11DeviceContext* context,
		std::span<const SurfaceInput> inputs, const ReadSource& read, uint64_t gpuBudget,
		uint64_t cpuBudget, uint64_t maxFileBytes = 128ull * 1024 * 1024, ColdCache* outCache = nullptr)
	{
		if (!device || !context || !read || inputs.empty()) return Fail(ErrorCode::Empty, "Mesh atlas requires a device, source reader and surfaces");
		ComPtr<ID3D11Device> contextDevice;
		context->GetDevice(contextDevice.GetAddressOf());
		if (contextDevice.Get() != device) return Fail(ErrorCode::Unsupported, "Mesh atlas device/context mismatch");
		if (inputs.size() > UINT32_MAX / sizeof(SurfaceGpu)) return Fail(ErrorCode::Limit, "Mesh surface buffer ByteWidth overflow");
		Prepared output;
		output.gpuBytes = uint64_t(inputs.size()) * sizeof(SurfaceGpu);
		// Account borrowed input strings/records and owned output/metadata capacity conservatively.
		uint64_t residentCpu = uint64_t(inputs.size()) * (sizeof(SurfaceInput) + sizeof(SurfaceGpu)) + sizeof(Prepared) + 8 * 64;
		for (const auto& surface : inputs)
			for (const auto& request : surface.textures) {
				if (request.path.capacity() > cpuBudget - std::min(cpuBudget, residentCpu)) return Fail(ErrorCode::Memory, "Mesh atlas source identity CPU limit");
				residentCpu += request.path.capacity();
			}
		if (residentCpu > cpuBudget || output.gpuBytes > gpuBudget) return Fail(ErrorCode::Limit, "Mesh material table budget");
		struct Candidate { const TextureRequest* source; DirectX::TexMetadata metadata; std::shared_ptr<const std::string> encoded; };
		std::array<std::vector<Candidate>, TextureKinds> candidates;
		try {
			output.surfaces.reserve(inputs.size());
			for (const auto& input : inputs) {
				if (!ValidSurfaceConstants(input.constants))
					return Fail(ErrorCode::Material, "Invalid Mesh surface constants");
				output.surfaces.push_back(input.constants);
			}
			for (size_t kind = 0; kind < TextureKinds; ++kind) {
				if (uint64_t(inputs.size()) * sizeof(Candidate) > cpuBudget - residentCpu) return Fail(ErrorCode::Memory, "Mesh atlas metadata CPU limit");
				candidates[kind].reserve(inputs.size());
				const uint64_t candidateStorage = uint64_t(candidates[kind].capacity()) * sizeof(Candidate);
				if (candidateStorage > cpuBudget - residentCpu) return Fail(ErrorCode::Memory, "Mesh atlas metadata capacity limit");
				residentCpu += candidateStorage;
				for (size_t material = 0; material < inputs.size(); ++material) {
					const auto& request = inputs[material].textures[kind];
					uint32_t index = UINT32_MAX;
					if (!request.path.empty()) {
						if (!Paths::SafeRelative(request.path)) return Fail(ErrorCode::Path, "Unsafe Mesh atlas texture reference");
						const auto existing = std::find_if(candidates[kind].begin(), candidates[kind].end(), [&](const Candidate& item) {
							return item.source->path == request.path && item.source->colorSpace == request.colorSpace && item.source->normalXY == request.normalXY;
						});
						if (existing != candidates[kind].end()) index = static_cast<uint32_t>(existing - candidates[kind].begin());
						else {
							if (candidates[kind].size() >= D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION) return Fail(ErrorCode::Limit, "Mesh texture array layer limit");
							std::shared_ptr<const std::string> snapshot;
							DirectX::TexMetadata metadata{};
							for (const auto& category : candidates) {
								const auto prior = std::find_if(category.begin(), category.end(), [&](const Candidate& item) { return item.source->path == request.path; });
								if (prior != category.end()) { snapshot = prior->encoded; metadata = prior->metadata; break; }
							}
							if (!snapshot) {
								// Bound the allocation before asking for bytes. Reserve path copies, reader objects,
								// string capacity/alignment and immutable-snapshot control storage during the read.
								const uint64_t readAllowance = 4096 + uint64_t(request.path.size()) * 4;
								const uint64_t available = cpuBudget - residentCpu;
								if (available <= readAllowance) return Fail(ErrorCode::Memory, "Mesh DDS read workspace CPU limit");
								const auto sourceLimit = std::min(maxFileBytes, available - readAllowance);
								auto encoded = read(request.path, sourceLimit);
								if (!encoded) return std::unexpected(encoded.error());
								if (encoded->empty() || encoded->size() > sourceLimit) return Fail(ErrorCode::Memory, "Mesh DDS source byte limit");
								const HRESULT status = DirectX::GetMetadataFromDDSMemory(reinterpret_cast<const uint8_t*>(encoded->data()), encoded->size(), DirectX::DDS_FLAGS_NONE, metadata);
								if (FAILED(status) || metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D || metadata.arraySize != 1 || metadata.depth != 1 || metadata.IsCubemap() ||
									!metadata.width || !metadata.height || metadata.width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || metadata.height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
									metadata.mipLevels > GPUParticlesSpritePrep::MipLevelCount(static_cast<uint32_t>(metadata.width), static_cast<uint32_t>(metadata.height)))
									return Fail(ErrorCode::Unsupported, "Mesh texture must be a bounded single 2D DDS");
								if (encoded->capacity() > cpuBudget - residentCpu || 64 > cpuBudget - residentCpu - encoded->capacity())
									return Fail(ErrorCode::Memory, "Mesh DDS immutable snapshot CPU limit");
								residentCpu += encoded->capacity() + 64;
								snapshot = std::make_shared<const std::string>(std::move(*encoded));
							}
							index = static_cast<uint32_t>(candidates[kind].size());
							candidates[kind].push_back({ &request, metadata, std::move(snapshot) });
							output.cpuPeakBound = std::max(output.cpuPeakBound, residentCpu);
						}
					}
					uint32_t* target = nullptr;
					auto& constants = output.surfaces[material];
					switch (kind) {
					case 0: target = &constants.textures0.x; break;
					case 1: target = &constants.textures0.y; break;
					case 2: target = &constants.textures0.z; break;
					case 3: target = &constants.textures0.w; break;
					case 4: target = &constants.textures1.x; break;
					case 5: target = &constants.textures1.y; break;
					default: target = &constants.textures1.z; break;
					}
					*target = index;
				}
				auto& array = output.arrays[kind];
				for (const auto& candidate : candidates[kind]) {
					array.width = std::max(array.width, static_cast<uint32_t>(candidate.metadata.width));
					array.height = std::max(array.height, static_cast<uint32_t>(candidate.metadata.height));
				}
				array.slices = static_cast<uint32_t>(candidates[kind].size());
				if (!array.slices) continue;
				array.mips = GPUParticlesSpritePrep::MipLevelCount(array.width, array.height);
				if (!MipBytes(array.width, array.height, array.slices, array.bytes) || array.bytes > gpuBudget - output.gpuBytes)
					return Fail(ErrorCode::Limit, "Mesh semantic texture arrays exceed GPU peak budget");
				output.gpuBytes += array.bytes;
			}
			// Keep the complete upload batch alive until all fallible preparation and
			// resource creation has succeeded. A failed transaction must not abandon
			// already submitted texture writes outside the caller's retirement ledger.
			struct Upload { size_t kind; uint32_t slice; DirectX::ScratchImage mips; };
			std::vector<Upload> uploads;
			uint64_t uploadCount = 0, pendingMipBytes = 0, pendingMetadataBytes = 0;
			for (size_t kind = 0; kind < TextureKinds; ++kind) {
				uploadCount += candidates[kind].size();
				pendingMipBytes += output.arrays[kind].bytes;
				pendingMetadataBytes += uint64_t(candidates[kind].size()) * 128 * output.arrays[kind].mips;
			}
			const uint64_t batchBytes = pendingMipBytes + pendingMetadataBytes + uploadCount * sizeof(Upload);
			if (batchBytes > cpuBudget - residentCpu) return Fail(ErrorCode::Memory, "Mesh complete mip upload batch CPU limit");
			residentCpu += batchBytes;
			uploads.reserve(static_cast<size_t>(uploadCount));
			if (uploads.capacity() > uploadCount) {
				const uint64_t extra = uint64_t(uploads.capacity() - uploadCount) * sizeof(Upload);
				if (extra > cpuBudget - residentCpu) return Fail(ErrorCode::Memory, "Mesh upload metadata capacity CPU limit");
				residentCpu += extra;
			}
			// No GPU object or upload exists before complete CPU preparation.
			for (size_t kind = 0; kind < TextureKinds; ++kind) {
				auto& array = output.arrays[kind];
				if (!array.slices) continue;
				const bool color = kind == 0 || kind == 2;
				D3D11_TEXTURE2D_DESC description{};
				description.Width = array.width; description.Height = array.height;
				description.MipLevels = array.mips; description.ArraySize = array.slices;
				description.Format = color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
				description.SampleDesc.Count = 1; description.Usage = D3D11_USAGE_DEFAULT; description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				for (uint32_t slice = 0; slice < array.slices; ++slice) {
					const auto& candidate = candidates[kind][slice];
					// Use the exact bytes admitted in the metadata pass. Never reopen a path after admission.
					const auto& encoded = candidate.encoded;
					uint64_t sourceStorage = 0;
					for (size_t mip = 0; mip < candidate.metadata.mipLevels; ++mip) {
						size_t row = 0, pitch = 0;
						if (FAILED(DirectX::ComputePitch(candidate.metadata.format, std::max<size_t>(1, candidate.metadata.width >> mip), std::max<size_t>(1, candidate.metadata.height >> mip), row, pitch)))
							return Fail(ErrorCode::Unsupported, "Mesh DDS source pitch is invalid");
						if (pitch > cpuBudget - std::min(cpuBudget, sourceStorage)) return Fail(ErrorCode::Memory, "Mesh DDS source storage limit");
						sourceStorage += pitch;
					}
					uint64_t mipStorage = 0;
					if (!MipBytes(array.width, array.height, 1, mipStorage)) return Fail(ErrorCode::Limit, "Mesh mip representation limit");
					const uint64_t sourceBase = uint64_t(candidate.metadata.width) * candidate.metadata.height * 4;
					const uint64_t resizedBase = uint64_t(array.width) * array.height * 4;
					// Reserve scratch-image descriptors, alignment and fixed codec workspace in addition to pixel storage.
					// All output mip bytes/descriptors are already reserved in residentCpu.
					const uint64_t transient = sourceStorage + sourceBase + resizedBase + 4096 + 128ull * array.mips;
					if (transient > cpuBudget - residentCpu) return Fail(ErrorCode::Memory, "Mesh DDS decode/resize/mip CPU peak limit");
					output.cpuPeakBound = std::max(output.cpuPeakBound, residentCpu + transient);
					DirectX::TexMetadata actual{}; DirectX::ScratchImage source, decoded, resized, mips;
					if (FAILED(DirectX::LoadFromDDSMemory(reinterpret_cast<const uint8_t*>(encoded->data()), encoded->size(), DirectX::DDS_FLAGS_NONE, &actual, source)) ||
						actual.width != candidate.metadata.width || actual.height != candidate.metadata.height || actual.format != candidate.metadata.format || actual.mipLevels != candidate.metadata.mipLevels || actual.arraySize != 1 || actual.depth != 1)
						return Fail(ErrorCode::Syntax, "Mesh DDS decode or identity validation failed");
					const auto* base = source.GetImage(0, 0, 0);
					if (!base || FAILED(GPUParticlesSpritePrep::DecodeSprite(*base, DXGI_FORMAT_R8G8B8A8_UNORM, decoded))) return Fail(ErrorCode::Unsupported, "Mesh DDS pixel conversion failed");
					const bool bc5 = actual.format == DXGI_FORMAT_BC5_UNORM || actual.format == DXGI_FORMAT_BC5_SNORM;
					if (kind == 3) NormalizeNormals(decoded.GetImages()[0], candidate.source->normalXY || bc5);
					if (color) {
						if (candidate.source->colorSpace == Asset::ColorSpace::Linear) {
							const auto& image = decoded.GetImages()[0];
							for (size_t y = 0; y < image.height; ++y) for (size_t x = 0; x < image.width; ++x) for (size_t channel = 0; channel < 3; ++channel) {
								auto& value = image.pixels[y * image.rowPitch + x * 4 + channel];
								value = static_cast<uint8_t>(std::clamp(std::lround(GPUParticlesSpritePrep::LinearToSRGB(float(value) / 255) * 255), 0l, 255l));
							}
						}
						if (!decoded.OverrideFormat(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return Fail(ErrorCode::Unsupported, "Mesh color format tagging failed");
					}
					if (FAILED(resized.Initialize2D(description.Format, array.width, array.height, 1, 1))) return Fail(ErrorCode::Memory, "Mesh resize image allocation failed");
					GPUParticlesSpritePrep::ResampleImage(decoded.GetImages()[0], resized.GetImages()[0]);
					if (FAILED(GPUParticlesSpritePrep::BuildMipChain(resized.GetImages()[0], mips))) return Fail(ErrorCode::Memory, "Mesh mip generation failed");
					for (uint32_t mip = 0; mip < array.mips; ++mip) {
						const auto* image = mips.GetImage(mip, 0, 0);
						if (!image || image->rowPitch > UINT32_MAX || image->slicePitch > UINT32_MAX) return Fail(ErrorCode::Limit, "Mesh mip pitch representation limit");
						if (kind == 3) NormalizeNormals(*image, false);
					}
					uploads.push_back({ kind, slice, std::move(mips) });
				}
			}
			// All Create/SetName calls precede the first GPU upload as well.
			for (size_t kind = 0; kind < TextureKinds; ++kind) {
				auto& array = output.arrays[kind];
				if (!array.slices) continue;
				D3D11_TEXTURE2D_DESC description{};
				description.Width = array.width; description.Height = array.height;
				description.MipLevels = array.mips; description.ArraySize = array.slices;
				description.Format = kind == 0 || kind == 2 ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
				description.SampleDesc.Count = 1; description.Usage = D3D11_USAGE_DEFAULT; description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				if (FAILED(device->CreateTexture2D(&description, nullptr, array.texture.GetAddressOf()))) return Fail(ErrorCode::Memory, "Mesh texture array creation failed");
				Util::SetResourceName(array.texture.Get(), "GPUParticles::MeshTextureArray%u", static_cast<unsigned>(kind));
				D3D11_SHADER_RESOURCE_VIEW_DESC view{};
				view.Format = description.Format; view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
				view.Texture2DArray.MipLevels = array.mips; view.Texture2DArray.ArraySize = array.slices;
				if (FAILED(device->CreateShaderResourceView(array.texture.Get(), &view, array.view.GetAddressOf()))) return Fail(ErrorCode::Memory, "Mesh texture array SRV creation failed");
				Util::SetResourceName(array.view.Get(), "GPUParticles::MeshTextureArray%u SRV", static_cast<unsigned>(kind));
			}
			output.cpuPeakBound = std::max(output.cpuPeakBound, residentCpu);
			// Commit: image identity/pitches were checked above, all storage is owned,
			// and these void submissions are followed only by nonthrowing moves.
			for (const auto& upload : uploads) {
				const auto& array = output.arrays[upload.kind];
				for (uint32_t mip = 0; mip < array.mips; ++mip) {
					const auto* image = upload.mips.GetImage(mip, 0, 0);
					context->UpdateSubresource(array.texture.Get(), D3D11CalcSubresource(mip, upload.slice, array.mips), nullptr, image->pixels,
						static_cast<UINT>(image->rowPitch), static_cast<UINT>(image->slicePitch));
				}
			}
			if (outCache) {
				outCache->device = device;
				outCache->arrays = output.arrays;
				outCache->textureBytes = 0;
				for (size_t kind = 0; kind < TextureKinds; ++kind) {
					outCache->sliceKeys[kind].clear();
					outCache->sliceKeys[kind].reserve(candidates[kind].size());
					for (const auto& candidate : candidates[kind])
						outCache->sliceKeys[kind].push_back(*candidate.source);
					outCache->textureBytes += output.arrays[kind].bytes;
				}
			}
			return output;
		} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "Mesh atlas allocation failed"); }
	}
}
