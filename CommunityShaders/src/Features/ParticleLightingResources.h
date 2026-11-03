#pragma once
#include <cstdint>
#include <d3d11.h>

namespace ParticleLighting
{
	/** Exact reusable allocation identity; source content identity is deliberately excluded. */
	struct DepthSnapshotKey
	{
		ID3D11Device* device{};
		UINT width{}, height{}, arraySize{}, firstSlice{}, viewSize{};
		DXGI_FORMAT textureFormat{ DXGI_FORMAT_UNKNOWN }, viewFormat{ DXGI_FORMAT_UNKNOWN };
		bool operator==(const DepthSnapshotKey& other) const noexcept
		{
			return device == other.device && width == other.width && height == other.height &&
				arraySize == other.arraySize && firstSlice == other.firstSlice && viewSize == other.viewSize &&
				textureFormat == other.textureFormat && viewFormat == other.viewFormat;
		}
	};

	/** Pure description of a whole-array, same-format depth snapshot, including rejected input. */
	struct DepthSnapshotPlan
	{
		D3D11_TEXTURE2D_DESC texture{};
		D3D11_SHADER_RESOURCE_VIEW_DESC view{};
		DepthSnapshotKey key{}; // Device is supplied by the executor, not inferred from descriptors.
		UINT bytesPerTexel{};
		uint64_t bytes{};
		const char* reason{ "source_specification" };
		bool accepted{};
	};

	/** Validate source descriptors without resource access, allocation, or GPU commands. */
	inline DepthSnapshotPlan DescribeDepthSnapshot(const D3D11_TEXTURE2D_DESC& texture,
		const D3D11_SHADER_RESOURCE_VIEW_DESC& view) noexcept
	{
		DepthSnapshotPlan plan{};
		plan.texture = texture;
		plan.view = view;
		struct FormatFamily { DXGI_FORMAT texture, view; UINT bytes; };
		static constexpr FormatFamily families[]{
			{ DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM, 2 },
			{ DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, 4 }
		};
		plan.reason = "source_format_unknown";
		for (const auto& family : families) {
			if (texture.Format != family.texture) continue;
			plan.reason = "source_format_pair";
			if (view.Format != family.view) return plan;
			plan.bytesPerTexel = family.bytes;
			break;
		}
		if (!plan.bytesPerTexel) return plan;
		plan.reason = "source_specification";
		if (!texture.Width || !texture.Height || !texture.ArraySize ||
			texture.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			texture.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			texture.ArraySize > D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION ||
			texture.MipLevels != 1 || texture.SampleDesc.Count != 1 || texture.SampleDesc.Quality != 0 ||
			texture.Usage != D3D11_USAGE_DEFAULT || texture.CPUAccessFlags != 0 || texture.MiscFlags != 0 ||
			view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY) return plan;
		const auto& range = view.Texture2DArray;
		plan.reason = "source_view_range";
		if (range.MostDetailedMip != 0 || range.MipLevels != 1 || !range.ArraySize ||
			range.FirstArraySlice >= texture.ArraySize || range.ArraySize > texture.ArraySize - range.FirstArraySlice) return plan;
		// D3D11 bounds above limit the product to 2^41 bytes, safely within uint64_t.
		plan.bytes = uint64_t{ texture.Width } * texture.Height * texture.ArraySize * plan.bytesPerTexel;
		plan.reason = "budget_32_mib";
		if (plan.bytes > 32ull * 1024 * 1024) return plan;
		plan.key = { nullptr, texture.Width, texture.Height, texture.ArraySize,
			range.FirstArraySlice, range.ArraySize, texture.Format, view.Format };
		plan.accepted = true;
		plan.reason = "supported";
		return plan;
	}
}
