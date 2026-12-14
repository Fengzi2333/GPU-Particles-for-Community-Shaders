#pragma once
#include "GPUParticlesVolumeData.h"
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <d3d11.h>
#include <limits>
#include <vector>

namespace GPUParticlesTransmittance
{
	constexpr uint64_t BudgetBytes = 32ull * 1024 * 1024;
	constexpr uint32_t BatchSlots = 1024, MaximumSlots = 1u << 22;
	constexpr float TauScale = 1.f / 281474976710656.f;
	enum class Mode : uint32_t
	{
		Off,
		Delta,
		Prefix,
		Transmittance
	};
	struct Configuration
	{
		uint32_t width = 256, height = 256, layers = 32;
		bool operator==(const Configuration&) const = default;
		/** @brief Checked logical storage of both textures, excluding driver residency. */
		uint64_t Bytes() const
		{
			if (!width || !height || !layers || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
				height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || layers > D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION / 2)
				return 0;
			uint64_t bytes = width;
			for (uint64_t factor : { uint64_t(height), uint64_t(layers), uint64_t(2), uint64_t(4), uint64_t(2) }) {
				if (bytes > BudgetBytes / factor)
					return 0;
				bytes *= factor;
			}
			return bytes;
		}
	};
	struct Light
	{
		DirectX::XMFLOAT4X4 projection[2]{}, inverse[2]{};
		DirectX::XMFLOAT3 travel{};
		uint32_t frame = 0;
		uint64_t generation = 0;
		const void* sun = nullptr;
		const void* directional = nullptr;
	};
	struct Identity
	{
		uint32_t frame = 0, slots = 0, emitters = 0, metadataCount = 0;
		uint64_t particle = 0, material = 0, assets = 0;
		std::array<ID3D11ShaderResourceView*, 9> views{};  // particle/material/metadata/density/prepared/material[4]
		bool textureColor = false;
		bool operator==(const Identity&) const = default;
	};
	enum class SurfaceKind { Billboard, Cross, Ribbon, Mesh };
	struct SurfaceConstants
	{
		DirectX::XMFLOAT4 direction{};  // Validated light travel, filled by Producer.
		DirectX::XMUINT4 control{}, meshPublication{};  // control: emitter index, flags (WrapU = 2 only), instance count, reserved zero
	};
	static_assert(sizeof(SurfaceConstants) == 48 && offsetof(SurfaceConstants, control) == 16 &&
		offsetof(SurfaceConstants, meshPublication) == 32);
	struct SurfaceDraw
	{
		SurfaceKind kind = SurfaceKind::Billboard;
		std::array<std::byte, 304> emitter{};
		std::array<ID3D11ShaderResourceView*, 16> views{};  // Borrowed VS slots for this render-thread submission.
		ID3D11ShaderResourceView* instancePoses = nullptr;  // Borrowed VS t19 for Local SimulationSpace.
		DirectX::XMUINT4 geometry{}, ribbonPublication{};
		SurfaceConstants constants;
		ID3D11ShaderResourceView* opticalDepthOverride = nullptr;  // Borrowed PS t22; null uses Identity::views[7].
	};
	struct Input
	{
		Identity identity;
		Light light;
		std::vector<GPUParticlesVolume::Metadata> metadata;
		std::vector<SurfaceDraw> surfaces;
		std::vector<uint32_t> disabledVolumeEmitters;  // Sorted, indexed by emitter, not metadata row.
	};
	struct Constants
	{
		DirectX::XMFLOAT4X4 projection[2]{}, inverse[2]{};
		DirectX::XMUINT4 configuration{}, batch{};
		DirectX::XMFLOAT4 sourceDepth{};
	};
	static_assert(sizeof(Constants) == 304);
	/** @brief Shared production R32 additive accumulator state, also exercised by isolated numeric probes. */
	inline D3D11_BLEND_DESC AdditiveBlendDescription()
	{
		D3D11_BLEND_DESC description{};
		auto& target = description.RenderTarget[0];
		target.BlendEnable = TRUE;
		target.SrcBlend = target.DestBlend = target.SrcBlendAlpha = target.DestBlendAlpha = D3D11_BLEND_ONE;
		target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED;
		return description;
	}
	struct Range
	{
		uint32_t end, base, metadata, emitter;
	};
	static_assert(sizeof(Range) == 16);
	struct Field
	{
		ID3D11ShaderResourceView* prefix = nullptr;  // Borrowed only until the same-thread pass ends.
		Configuration configuration;
		Constants constants;
		Identity identity;
		uint64_t outputGeneration = 0, lightGeneration = 0;
		explicit operator bool() const { return prefix != nullptr; }
	};

	// Pure CPU history: no Field, SRV, COM reference, or stale consumer authority.
	enum class SubmissionStatus { Off, Waiting, NoEligibleCasters, Submitted, Invalidated, InputsUnavailable, Failed };
	struct SubmissionFacts
	{
		SubmissionStatus status = SubmissionStatus::Waiting;
		bool exists = false;
		uint32_t frame = 0;
		uint64_t particle = 0, material = 0, assets = 0, light = 0, output = 0;
		Configuration configuration;
	};
	struct SubmissionHistory
	{
		SubmissionFacts success, attempt;
		SubmissionStatus status = SubmissionStatus::Off;
	};
	static_assert(offsetof(Constants, projection) == 0 && offsetof(Constants, inverse) == 128 &&
		offsetof(Constants, configuration) == 256 && offsetof(Constants, batch) == 272 && offsetof(Constants, sourceDepth) == 288);
	static_assert(offsetof(Range, end) == 0 && offsetof(Range, base) == 4 && offsetof(Range, metadata) == 8 && offsetof(Range, emitter) == 12);

	/** @brief Finite affine row-storage validation; HLSL column_major mul(M,p) uses these same bytes. */
	inline bool Affine(const DirectX::XMFLOAT4X4& m)
	{
		for (const float* v = &m._11; v != &m._11 + 16; ++v)
			if (!std::isfinite(*v))
				return false;
		// XMMatrixInverse can round affine homogeneous w by a few float ULPs.
		// Permit only a tiny absolute near-one error; never accept perspective terms
		// or rewrite the matrix bytes consumed by the GPU. Determinant/roundtrip
		// validation remains mandatory in ValidateLight and BuildRanges.
		return m._14 == 0 && m._24 == 0 && m._34 == 0 &&
		       std::abs(m._44 - 1.f) <= 4 * std::numeric_limits<float>::epsilon();
	}
	/** @brief Validates uploaded matrix/inverse roundtrips and sunlight endpoint orientation. No guessed sign. */
	inline bool ValidateLight(const Light& light, DirectX::XMFLOAT4& sourceDepth, DirectX::XMFLOAT3* unitTravel = nullptr)
	{
		using namespace DirectX;
		if (!light.sun || !light.directional)
			return false;
		auto travel = XMLoadFloat3(&light.travel);
		const float magnitude = XMVectorGetX(XMVector3Length(travel));
		if (!std::isfinite(magnitude) || magnitude < 1e-6f)
			return false;
		travel = XMVectorScale(travel, 1 / magnitude);
		bool reversed[2]{};
		for (uint32_t c = 0; c < 2; ++c) {
			if (!Affine(light.projection[c]) || !Affine(light.inverse[c]))
				return false;
			auto p = XMLoadFloat4x4(&light.projection[c]), inv = XMLoadFloat4x4(&light.inverse[c]);
			XMVECTOR determinant;
			XMMatrixInverse(&determinant, p);
			const float det = XMVectorGetX(determinant);
			if (!std::isfinite(det) || det == 0)
				return false;
			for (uint32_t corner = 0; corner < 8; ++corner) {
				auto uv = XMVectorSet(float(corner & 1), float((corner >> 1) & 1), float((corner >> 2) & 1), 1);
				auto world = XMVector4Transform(uv, inv);
				auto back = XMVector4Transform(world, p);
				XMFLOAT4 error, position;
				XMStoreFloat4(&error, XMVectorAbs(XMVectorSubtract(back, uv)));
				XMStoreFloat4(&position, world);
				if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
					!std::isfinite(error.x) || !std::isfinite(error.y) || !std::isfinite(error.z) ||
					error.x > 2e-3f || error.y > 2e-3f || error.z > 2e-3f || error.w > 2e-3f)
					return false;
			}
			for (uint32_t corner = 0; corner < 4; ++corner) {
				auto nearPoint = XMVector4Transform(XMVectorSet(float(corner & 1), float(corner >> 1), 0, 1), inv);
				auto farPoint = XMVector4Transform(XMVectorSet(float(corner & 1), float(corner >> 1), 1, 1), inv);
				auto delta = XMVectorSubtract(farPoint, nearPoint);
				float length = XMVectorGetX(XMVector3Length(delta));
				if (!std::isfinite(length) || length <= 0)
					return false;
				float alignment = XMVectorGetX(XMVector3Dot(XMVectorScale(delta, 1 / length), travel));
				if (!std::isfinite(alignment) || std::abs(alignment) < .999f)
					return false;
				if (corner == 0)
					reversed[c] = alignment < 0;
				else if (reversed[c] != (alignment < 0))
					return false;
			}
		}
		if (reversed[0] != reversed[1])
			return false;
		sourceDepth = { reversed[0] ? 1.f : 0.f, reversed[1] ? 1.f : 0.f, 0, 0 };
		if (unitTravel)
			XMStoreFloat3(unitTravel, travel);
		return true;
	}
	/** @brief Caster policy filters the draw ranges, not the index space of the metadata SRV. */
	inline bool VolumeEmitterDisabled(const Input& input, uint32_t emitter)
	{
		return std::binary_search(input.disabledVolumeEmitters.begin(), input.disabledVolumeEmitters.end(), emitter);
	}
	/** @brief Flattens accepted Volume quotas without emitter-boundary batch fragmentation or truncation. */
	inline bool BuildRanges(const Input& input, std::vector<Range>& ranges)
	{
		ranges.clear();
		const auto& identity = input.identity;
		if (!identity.slots || identity.slots > MaximumSlots || input.metadata.size() != identity.metadataCount)
			return false;
		uint32_t total = 0, previousEnd = 0;
		for (uint32_t i = 0; i < input.metadata.size(); ++i) {
			const auto& m = input.metadata[i];
			const auto& s = m.slots;
			if (VolumeEmitterDisabled(input, s.z))
				continue;
			if (!s.y || s.x < previousEnd || s.x > identity.slots || s.y > identity.slots - s.x ||
				s.y > MaximumSlots - total || s.z >= identity.emitters || !Affine(m.normalizedWorldToUVW) ||
				!std::isfinite(m.dimensions.x) || !std::isfinite(m.dimensions.y) || !std::isfinite(m.dimensions.z) ||
				m.dimensions.x < 1 || m.dimensions.y < 1 || m.dimensions.z < 1)
				return false;
			DirectX::XMVECTOR determinant;
			DirectX::XMMatrixInverse(&determinant, DirectX::XMLoadFloat4x4(&m.normalizedWorldToUVW));
			const float det = DirectX::XMVectorGetX(determinant);
			if (!std::isfinite(det) || det == 0)
				return false;
			const float* offset = &m.atlasOffset.x;
			const float* scale = &m.atlasScale.x;
			for (uint32_t axis = 0; axis < 3; ++axis)
				if (!std::isfinite(offset[axis]) || !std::isfinite(scale[axis]) || offset[axis] < 0 ||
					scale[axis] <= 0 || offset[axis] + scale[axis] > 1.00001f)
					return false;
			previousEnd = s.x + s.y;
			total += s.y;
			ranges.push_back({ total, s.x, i, s.z });
		}
		return !ranges.empty();
	}
	/** @brief Exact frame/identity and matrix facts comparison, without retained asset COM snapshots. */
	inline bool SameLight(const Light& a, const Light& b)
	{
		return a.frame == b.frame && a.generation == b.generation && a.sun == b.sun && a.directional == b.directional &&
		       std::memcmp(a.projection, b.projection, sizeof(a.projection)) == 0 && std::memcmp(a.inverse, b.inverse, sizeof(a.inverse)) == 0 &&
		       std::memcmp(&a.travel, &b.travel, sizeof(a.travel)) == 0;
	}
}
