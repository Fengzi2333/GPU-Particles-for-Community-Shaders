#pragma once

#include "../Buffer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>

namespace GPUParticlesBatch
{
	enum class DynamicTailPolicy
	{
		LeaveUninitialized,
		ZeroUnused,
		FillFFUnused,
	};

	template <class T, class BufferPtr>
	inline bool EnsureDynamicStructuredBuffer(
		BufferPtr& a_buf,
		uint32_t& a_cap,
		uint32_t a_needed,
		const char* a_name,
		uint32_t a_minCap = 64u,
		bool a_exactSize = false)
	{
		if (a_needed == 0u)
			return false;
		if (!a_buf || (a_exactSize ? (a_cap != a_needed) : (a_cap < a_needed))) {
			const uint32_t newCap = a_exactSize
				? a_needed
				: std::max(a_needed, std::max(a_minCap, a_cap * 2u));
			if (uint64_t(newCap) * sizeof(T) > UINT32_MAX)
				throw std::overflow_error("Dynamic structured buffer ByteWidth exceeds UINT32");
			D3D11_BUFFER_DESC desc = StructuredBufferDesc<T>(uint64_t(newCap), false, true);
			auto buf = BufferPtr(new Buffer(desc, nullptr, a_name));
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_UNKNOWN;
			srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			srv.Buffer.FirstElement = 0;
			srv.Buffer.NumElements = newCap;
			buf->CreateSRV(srv);
			a_buf = std::move(buf);
			a_cap = newCap;
		}
		return a_buf && a_buf->srv;
	}

	template <class T>
	inline bool UploadDynamicStructuredBuffer(
		Buffer& a_buf,
		std::span<const T> a_data,
		DynamicTailPolicy a_tail = DynamicTailPolicy::LeaveUninitialized)
	{
		if (a_data.empty() && a_tail == DynamicTailPolicy::LeaveUninitialized)
			return true;
		const uint64_t copyBytes = static_cast<uint64_t>(a_data.size_bytes());
		if (copyBytes > a_buf.desc.ByteWidth)
			throw std::overflow_error("Dynamic structured buffer upload exceeds allocated ByteWidth");
		auto* context = globals::d3d::context;
		if (!context || !a_buf.resource)
			return false;
		D3D11_MAPPED_SUBRESOURCE mapped{};
		DX::ThrowIfFailed(context->Map(a_buf.resource.get(), 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped));
		if (copyBytes > 0u)
			std::memcpy(mapped.pData, a_data.data(), static_cast<size_t>(copyBytes));
		if (copyBytes < a_buf.desc.ByteWidth && a_tail != DynamicTailPolicy::LeaveUninitialized) {
			const uint8_t fill = (a_tail == DynamicTailPolicy::FillFFUnused) ? 0xFFu : 0x00u;
			std::memset(static_cast<std::byte*>(mapped.pData) + copyBytes, fill,
				static_cast<size_t>(a_buf.desc.ByteWidth - copyBytes));
		}
		context->Unmap(a_buf.resource.get(), 0u);
		return true;
	}

	template <class T, class BufferPtr>
	inline BufferPtr CreateStructuredResourceBuffer(
		uint32_t a_count,
		bool a_createSrv,
		bool a_createUav,
		bool a_dynamic,
		const char* a_name,
		const D3D11_SUBRESOURCE_DATA* a_init = nullptr)
	{
		if (a_count == 0u || uint64_t(a_count) * sizeof(T) > UINT32_MAX)
			throw std::overflow_error("Structured buffer capacity invalid or exceeds UINT32");
		D3D11_BUFFER_DESC desc = StructuredBufferDesc<T>(uint64_t(a_count), a_createUav, a_dynamic);
		auto buf = BufferPtr(new Buffer(desc, const_cast<D3D11_SUBRESOURCE_DATA*>(a_init), a_name));
		if (a_createSrv) {
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_UNKNOWN;
			srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			srv.Buffer.FirstElement = 0;
			srv.Buffer.NumElements = a_count;
			buf->CreateSRV(srv);
		}
		if (a_createUav) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.Format = DXGI_FORMAT_UNKNOWN;
			uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uav.Buffer.FirstElement = 0;
			uav.Buffer.NumElements = a_count;
			uav.Buffer.Flags = 0;
			buf->CreateUAV(uav);
		}
		return buf;
	}
}
