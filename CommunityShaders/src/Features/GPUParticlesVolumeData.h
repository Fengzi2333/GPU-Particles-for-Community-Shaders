#pragma once
#include "GPUParticlesVolumeAsset.h"
#include <DirectXMath.h>
#include <cfloat>
#include <cstddef>

namespace GPUParticlesVolume
{
	struct Metadata
	{
		DirectX::XMFLOAT4X4 normalizedWorldToUVW{};
		DirectX::XMFLOAT4 atlasOffset{}, atlasScale{}, dimensions{};
		DirectX::XMUINT4 slots{};
	};
	struct Frame
	{
		DirectX::XMFLOAT4X4 inverseClip{};
		DirectX::XMFLOAT4 eye{}, viewport{}, depthRange{};
		DirectX::XMUINT4 control{};
	};
	static_assert(sizeof(Metadata) == 128 && sizeof(Frame) == 128);
	static_assert(offsetof(Metadata, atlasOffset) == 64 && offsetof(Metadata, slots) == 112 && offsetof(Frame, control) == 112);

	/// Deterministic padded Z-stack allocation, including XY holes and both borders.
	/// No allocation is made until the final dimensions of all accepted assets exist.
	inline std::array<uint32_t, 3> ProposedAtlasDimensions(const std::array<uint32_t, 3>& current, const std::array<uint32_t, 3>& source)
	{
		(void)GPUParticlesVolumeAsset::EstimateGpuBytes(source);
		std::array<uint32_t, 3> proposed{ std::max(current[0], source[0] + 2), std::max(current[1], source[1] + 2), current[2] + source[2] + 2 };
		if (GPUParticlesVolumeAsset::EstimateGpuBytes(proposed) > GPUParticlesVolumeAsset::BudgetBytes)
			throw std::runtime_error("padded density atlas exceeds 128 MiB GPU asset budget; affected volume emitter disabled");
		return proposed;
	}

	/// Map normalized game-world offsets into original source-index UVW, retaining
	/// all affine rotation, anisotropy, shear, translation and negative index origins.
	/// Particle center corresponds to the source WORLD AABB center. A game instance
	/// longest edge is one here; the PS divides its world offset by its live size.
	inline Metadata MakeMetadata(const GPUParticlesVolumeAsset::Asset& asset)
	{
		DirectX::XMFLOAT4X4 source;
		std::memcpy(&source, asset.indexToWorld.data(), sizeof(source));
		const auto indexToWorld = DirectX::XMLoadFloat4x4(&source);
		const auto lower = asset.IndexBoundsMinimum(), upper = asset.IndexBoundsMaximum();
		DirectX::XMFLOAT3 minimum{ FLT_MAX, FLT_MAX, FLT_MAX }, maximum{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		for (unsigned corner = 0; corner < 8; ++corner) {
			auto position = DirectX::XMVector3TransformCoord(DirectX::XMVectorSet(float((corner & 1) ? upper[0] : lower[0]), float((corner & 2) ? upper[1] : lower[1]), float((corner & 4) ? upper[2] : lower[2]), 1), indexToWorld);
			DirectX::XMFLOAT3 p;
			DirectX::XMStoreFloat3(&p, position);
			minimum = { std::min(minimum.x, p.x), std::min(minimum.y, p.y), std::min(minimum.z, p.z) };
			maximum = { std::max(maximum.x, p.x), std::max(maximum.y, p.y), std::max(maximum.z, p.z) };
		}
		const float length = std::max({ maximum.x - minimum.x, maximum.y - minimum.y, maximum.z - minimum.z });
		if (!(length > 0) || !std::isfinite(length))
			throw std::runtime_error("volume source world bounds are invalid");
		const auto& d = asset.dimensions;
		const auto transform = DirectX::XMMatrixScaling(length, length, length) * DirectX::XMMatrixTranslation((minimum.x + maximum.x) * .5f, (minimum.y + maximum.y) * .5f, (minimum.z + maximum.z) * .5f) * DirectX::XMMatrixInverse(nullptr, indexToWorld) * DirectX::XMMatrixTranslation(float(-lower[0]), float(-lower[1]), float(-lower[2])) * DirectX::XMMatrixScaling(1.f / d[0], 1.f / d[1], 1.f / d[2]);
		Metadata metadata;
		DirectX::XMStoreFloat4x4(&metadata.normalizedWorldToUVW, transform);
		const float* values = &metadata.normalizedWorldToUVW._11;
		for (unsigned i = 0; i < 16; ++i)
			if (!std::isfinite(values[i]))
				throw std::runtime_error("volume inverse transform exceeds float range");
		metadata.dimensions = { float(d[0]), float(d[1]), float(d[2]), 0 };
		return metadata;
	}
}
