#pragma once
#include "GPUParticlesMeshNif.h"
#include <d3d11.h>
#include <wrl/client.h>

namespace GPUParticlesMesh::Nif
{
	using Microsoft::WRL::ComPtr;
	using MapBuffer = HRESULT (*)(ID3D11DeviceContext*, ID3D11Buffer*, D3D11_MAPPED_SUBRESOURCE*);
	inline HRESULT DefaultMap(ID3D11DeviceContext* context, ID3D11Buffer* buffer, D3D11_MAPPED_SUBRESOURCE* mapped) { return context->Map(buffer, 0, D3D11_MAP_READ, 0, mapped); }
	/// One-shot immediate-context readback. Source is never changed or rebound as SRV.
	/// Caller serializes the context on its owning render thread; not a per-frame operation.
	inline Result<std::vector<std::byte>> ReadBuffer(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Buffer* source, std::size_t maxBytes, MapBuffer map = DefaultMap, void (*nameResource)(ID3D11DeviceChild*, const char*) = nullptr)
	{
		if (!device || !context || !source || !map || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return Fail(ErrorCode::Unsupported, "NIF readback requires device/immediate context");
		ComPtr<ID3D11Device> sourceDevice, contextDevice; source->GetDevice(&sourceDevice); context->GetDevice(&contextDevice);
		if (sourceDevice.Get() != device || contextDevice.Get() != device) return Fail(ErrorCode::Unsupported, "NIF source/context device mismatch");
		D3D11_BUFFER_DESC description{}; source->GetDesc(&description);
		if (!description.ByteWidth || description.ByteWidth > maxBytes || description.MiscFlags != 0 || description.StructureByteStride != 0) return Fail(ErrorCode::Limit, "NIF source buffer size/layout unsupported");
		D3D11_BUFFER_DESC staging{}; staging.ByteWidth = description.ByteWidth; staging.Usage = D3D11_USAGE_STAGING; staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Buffer> buffer;
		if (FAILED(device->CreateBuffer(&staging, nullptr, &buffer))) return Fail(ErrorCode::Memory, "NIF staging CreateBuffer failed");
		if (nameResource) nameResource(buffer.Get(), "GPUParticles::MeshNifReadback");
		context->CopyResource(buffer.Get(), source);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(map(context, buffer.Get(), &mapped))) return Fail(ErrorCode::Memory, "NIF staging Map failed");
		struct Unmap { ID3D11DeviceContext* context; ID3D11Buffer* buffer; ~Unmap() { context->Unmap(buffer, 0); } } unmap{ context, buffer.Get() };
		if (!mapped.pData) return Fail(ErrorCode::Memory, "NIF staging Map returned null");
		try { std::vector<std::byte> bytes(description.ByteWidth); std::memcpy(bytes.data(), mapped.pData, bytes.size()); return bytes; }
		catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "NIF readback allocation failed"); }
	}
}
