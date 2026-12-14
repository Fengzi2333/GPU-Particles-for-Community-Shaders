#pragma once

#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <d3d11_1.h>
#include <span>
#include <wrl/client.h>

namespace GPUParticlesSunShadow
{
	using Microsoft::WRL::ComPtr;

	struct DepthView
	{
		ComPtr<ID3D11Resource> resource;
		UINT mip{}, firstSlice{}, slices{};
		bool Covers(const DepthView& other) const noexcept
		{
			return resource && resource.Get() == other.resource.Get() && mip == other.mip &&
				other.slices == 1 && other.firstSlice >= firstSlice && other.firstSlice - firstSlice < slices;
		}
	};

	/** @brief Identify an actual depth attachment, never a shader-relative array index. */
	inline DepthView Describe(ID3D11DepthStencilView* view) noexcept
	{
		DepthView result;
		if (!view) return result;
		D3D11_DEPTH_STENCIL_VIEW_DESC description{};
		view->GetDesc(&description);
		if (description.Flags & D3D11_DSV_READ_ONLY_DEPTH) return result;
		if (description.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D) {
			result.mip = description.Texture2D.MipSlice;
			result.slices = 1;
		} else if (description.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY) {
			result.mip = description.Texture2DArray.MipSlice;
			result.firstSlice = description.Texture2DArray.FirstArraySlice;
			result.slices = description.Texture2DArray.ArraySize;
		} else return result;
		view->GetResource(&result.resource);
		return result;
	}

	/** @brief Record the latest native depth clear for each covered slice during this producer only. */
	class Clears
	{
		struct Entry { DepthView view; float depth{}; bool allSubresources{}; };
		std::array<Entry, 32> entries{};
		uint32_t next{};

		void Record(DepthView&& view, float depth, bool all = false) noexcept
		{
			entries[next++ % entries.size()] = { std::move(view), depth, all };
		}

	public:
		void Observe(ID3D11DepthStencilView* view, UINT flags, float value) noexcept
		{
			if (!(flags & D3D11_CLEAR_DEPTH)) return;
			auto attachment = Describe(view);
			if (attachment.resource) Record(std::move(attachment), value);
		}
		void Overwrite(ID3D11Resource* resource, UINT subresource) noexcept
		{
			if (!resource) { entries = {}; ++next; return; }
			if (std::none_of(entries.begin(), entries.end(), [resource](const Entry& entry) { return entry.view.resource.Get() == resource; })) return;
			DepthView target;
			target.resource = resource;
			ComPtr<ID3D11Texture2D> texture;
			if (subresource != UINT(-1) && SUCCEEDED(target.resource.As(&texture))) {
				D3D11_TEXTURE2D_DESC desc{};
				texture->GetDesc(&desc);
				target.mip = subresource % desc.MipLevels;
				target.firstSlice = subresource / desc.MipLevels;
				target.slices = 1;
				Record(std::move(target), 0.f);
			} else Record(std::move(target), 0.f, true);
		}
		uint32_t Revision() const noexcept { return next; }
		uint32_t Fresh(const DepthView& target) const noexcept
		{
			for (uint32_t candidate = next, left = static_cast<uint32_t>(entries.size()); candidate && left; --candidate, --left) {
				const auto& entry = entries[(candidate - 1) % entries.size()];
				if ((entry.allSubresources && entry.view.resource.Get() == target.resource.Get()) || entry.view.Covers(target))
					// Directional Utility compares receiver <= stored; the empty map must be lit.
					return entry.depth == 1.f ? candidate : 0;
			}
			return 0;
		}
	};

	struct Projection
	{
		DirectX::XMFLOAT4X4 fromWorld;
		DirectX::XMFLOAT4 xyToClip;
		DirectX::XMFLOAT4 depthToClip;
	};
	struct DrawControl { DirectX::XMUINT4 publication{}, control{}; };
	static_assert(sizeof(Projection) == 96 && sizeof(DrawControl) == 32);

	/** @brief Invert the hardware viewport from native world->(u,v,depth), without touching it. */
	inline bool MakeProjection(const DirectX::XMFLOAT4X4& worldToShadow, UINT width, UINT height,
		const D3D11_VIEWPORT& port, bool nearClamp, Projection& result) noexcept
	{
		using namespace DirectX;
		for (const auto& row : worldToShadow.m)
			for (float value : row)
				if (!std::isfinite(value)) return false;
		if (worldToShadow._14 != 0 || worldToShadow._24 != 0 || worldToShadow._34 != 0 ||
			std::abs(worldToShadow._44 - 1.f) > 4.f * 1.192092896e-7f) return false;
		const float determinant = XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&worldToShadow)));
		if (!std::isfinite(determinant) || determinant == 0 || !width || !height ||
			!std::isfinite(port.Width) || !std::isfinite(port.Height) ||
			!std::isfinite(port.TopLeftX) || !std::isfinite(port.TopLeftY) ||
			!std::isfinite(port.MinDepth) || !std::isfinite(port.MaxDepth) ||
			port.TopLeftX < 0 || port.TopLeftY < 0 || port.Width < 1 || port.Height < 1 ||
			port.TopLeftX + port.Width > width || port.TopLeftY + port.Height > height ||
			port.MinDepth < 0 || port.MaxDepth > 1 || port.MinDepth >= port.MaxDepth) return false;
		const float invZ = 1.f / (port.MaxDepth - port.MinDepth);
		if (!std::isfinite(invZ)) return false;
		result = { worldToShadow,
			{ 2.f * width / port.Width, -2.f * height / port.Height,
				-1.f - 2.f * port.TopLeftX / port.Width, 1.f + 2.f * port.TopLeftY / port.Height },
			{ invZ, -port.MinDepth * invZ, nearClamp ? 1.f : 0.f, 0.f } };
		return true;
	}

	struct Packet
	{
		std::array<std::byte, 304> emitter{};
		DrawControl draw;
	};
	using Views = std::array<ID3D11ShaderResourceView*, 7>; // t0, t11..15, t19
	struct Resources
	{
		ID3D11VertexShader* vertex{};
		ID3D11Buffer* emitter{};
		ID3D11Buffer* projection{};
		ID3D11Buffer* control{};
	};

	class Restore
	{
		ID3D11DeviceContext* context;
		ComPtr<ID3D11DeviceContext1> context1;
		ComPtr<ID3D11VertexShader> vertex;
		ComPtr<ID3D11PixelShader> pixel;
		std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES> vertexInstances{}, pixelInstances{};
		UINT vertexCount = static_cast<UINT>(vertexInstances.size()), pixelCount = static_cast<UINT>(pixelInstances.size());
		static constexpr std::array<UINT, 3> slots{ 0, 1, 4 };
		std::array<ID3D11Buffer*, slots.size()> buffers{};
		std::array<UINT, slots.size()> offsets{}, sizes{};
		Views views{};
		ComPtr<ID3D11InputLayout> layout;
		D3D11_PRIMITIVE_TOPOLOGY topology{};
		ID3D11RasterizerState* raster; // held by the caller

	public:
		Restore(ID3D11DeviceContext* immediate, ID3D11RasterizerState* savedRaster) noexcept : context(immediate), raster(savedRaster)
		{
			context->QueryInterface(IID_PPV_ARGS(&context1));
			context->VSGetShader(&vertex, vertexInstances.data(), &vertexCount);
			context->PSGetShader(&pixel, pixelInstances.data(), &pixelCount);
			for (size_t i = 0; i < slots.size(); ++i) {
				if (context1) context1->VSGetConstantBuffers1(slots[i], 1, &buffers[i], &offsets[i], &sizes[i]);
				else context->VSGetConstantBuffers(slots[i], 1, &buffers[i]);
			}
			context->VSGetShaderResources(0, 1, views.data());
			context->VSGetShaderResources(11, 5, views.data() + 1);
			context->VSGetShaderResources(19, 1, views.data() + 6);
			context->IAGetInputLayout(&layout);
			context->IAGetPrimitiveTopology(&topology);
		}
		Restore(const Restore&) = delete;
		Restore& operator=(const Restore&) = delete;
		~Restore()
		{
			context->VSSetShader(vertex.Get(), vertexInstances.data(), vertexCount);
			context->PSSetShader(pixel.Get(), pixelInstances.data(), pixelCount);
			for (size_t i = 0; i < slots.size(); ++i) {
				if (context1) context1->VSSetConstantBuffers1(slots[i], 1, &buffers[i], &offsets[i], &sizes[i]);
				else context->VSSetConstantBuffers(slots[i], 1, &buffers[i]);
				if (buffers[i]) buffers[i]->Release();
			}
			context->VSSetShaderResources(0, 1, views.data());
			context->VSSetShaderResources(11, 5, views.data() + 1);
			context->VSSetShaderResources(19, 1, views.data() + 6);
			context->IASetInputLayout(layout.Get());
			context->IASetPrimitiveTopology(topology);
			context->RSSetState(raster);
			for (auto* view : views) if (view) view->Release();
			for (auto* instance : vertexInstances) if (instance) instance->Release();
			for (auto* instance : pixelInstances) if (instance) instance->Release();
		}
	};

	inline bool Upload(ID3D11DeviceContext* context, ID3D11Buffer* buffer, const void* data, size_t size) noexcept
	{
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
		std::memcpy(mapped.pData, data, size);
		context->Unmap(buffer, 0);
		return true;
	}

	/** @brief Native depth comparison only. Do not execute with stencil/predication/extra stages or SO. */
	inline bool DepthPipeline(ID3D11DeviceContext* context) noexcept
	{
		ComPtr<ID3D11DepthStencilState> state;
		UINT reference{};
		context->OMGetDepthStencilState(&state, &reference);
		if (state) {
			D3D11_DEPTH_STENCIL_DESC description{};
			state->GetDesc(&description);
			if (!description.DepthEnable || description.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ALL || description.StencilEnable ||
				(description.DepthFunc != D3D11_COMPARISON_LESS && description.DepthFunc != D3D11_COMPARISON_LESS_EQUAL)) return false;
		}
		ComPtr<ID3D11Predicate> predicate;
		BOOL value{};
		context->GetPredication(&predicate, &value);
		if (predicate) return false;
		ComPtr<ID3D11GeometryShader> gs;
		ComPtr<ID3D11HullShader> hs;
		ComPtr<ID3D11DomainShader> ds;
		context->GSGetShader(&gs, nullptr, nullptr);
		context->HSGetShader(&hs, nullptr, nullptr);
		context->DSGetShader(&ds, nullptr, nullptr);
		if (gs || hs || ds) return false;
		std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> outputs{};
		context->SOGetTargets(static_cast<UINT>(outputs.size()), outputs.data());
		bool streamOutput = false;
		for (auto* output : outputs) if (output) { output->Release(); streamOutput = true; }
		return !streamOutput;
	}

	/** @brief Writes only through the already bound depth state/attachment; no OM rebind, clear, or receiver. */
	inline uint32_t Draw(ID3D11DeviceContext* context, const Resources& resources, const Views& views,
		const Projection& projection, std::span<const Packet> packets, ID3D11RasterizerState* original,
		ID3D11RasterizerState* twoSided, std::span<uint8_t> submittedPackets = {}) noexcept
	{
		if (!context || !resources.vertex || !resources.emitter || !resources.projection || !resources.control || !twoSided ||
			packets.empty() || (!submittedPackets.empty() && submittedPackets.size() != packets.size()) ||
			std::any_of(views.begin(), views.begin() + 6, [](auto* view) { return !view; }) || !DepthPipeline(context) ||
			!Upload(context, resources.projection, &projection, sizeof(projection))) return 0;
		Restore restore(context, original);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->RSSetState(twoSided);
		context->VSSetShader(resources.vertex, nullptr, 0);
		context->PSSetShader(nullptr, nullptr, 0);
		context->VSSetConstantBuffers(0, 1, &resources.emitter);
		context->VSSetConstantBuffers(1, 1, &resources.projection);
		context->VSSetConstantBuffers(4, 1, &resources.control);
		context->VSSetShaderResources(0, 1, views.data());
		context->VSSetShaderResources(11, 5, views.data() + 1);
		context->VSSetShaderResources(19, 1, views.data() + 6);
		uint32_t submitted = 0;
		for (size_t index = 0; index < packets.size(); ++index) {
			if (!submittedPackets.empty() && submittedPackets[index]) continue;
			const auto& packet = packets[index];
			if (!packet.draw.control.x || !Upload(context, resources.emitter, packet.emitter.data(), packet.emitter.size()) ||
				!Upload(context, resources.control, &packet.draw, sizeof(packet.draw))) continue;
			context->DrawInstanced(3, packet.draw.control.x, 0, 0);
			if (!submittedPackets.empty()) submittedPackets[index] = 1;
			++submitted;
		}
		return submitted;
	}
}
