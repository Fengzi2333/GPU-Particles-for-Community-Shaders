#pragma once

#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <new>

namespace Util::D3D11ShaderMetadata
{
	enum class Stage : uint32_t { Vertex, Pixel, Geometry, Hull, Domain, Compute };
	inline constexpr size_t MaximumBytecodeBytes = 16 * 1024 * 1024;
	struct Record
	{
		Microsoft::WRL::ComPtr<ID3DBlob> bytecode;
		Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
		Stage stage = Stage::Pixel;
		bool writeFree = false;
		bool streamOutput = false;
	};
	namespace detail
	{
		inline constexpr GUID metadataKey{ 0x7c9b41e2, 0x4614, 0x4e62, { 0xa9, 0x3e, 0x75, 0x61, 0xba, 0xfd, 0x28, 0x0e } };
		struct __declspec(uuid("5462AF35-7294-4D14-A767-881F98DBE366")) MetadataInterface : IUnknown
		{
			virtual void STDMETHODCALLTYPE CopyRecord(Record& result) noexcept = 0;
		};
		class Metadata final : public MetadataInterface
		{
			std::atomic<ULONG> references{ 1 };
			Record record;
		public:
			explicit Metadata(const Record& value) noexcept : record(value) {}
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) noexcept override
			{
				if (!result) return E_POINTER;
				*result = nullptr;
				if (iid != __uuidof(IUnknown) && iid != __uuidof(MetadataInterface)) return E_NOINTERFACE;
				*result = static_cast<MetadataInterface*>(this); AddRef(); return S_OK;
			}
			ULONG STDMETHODCALLTYPE AddRef() noexcept override { return references.fetch_add(1, std::memory_order_relaxed) + 1; }
			ULONG STDMETHODCALLTYPE Release() noexcept override
			{
				const ULONG count = references.fetch_sub(1, std::memory_order_acq_rel) - 1;
				if (!count) delete this;
				return count;
			}
			void STDMETHODCALLTYPE CopyRecord(Record& result) noexcept override { result = record; }
		};
		inline D3D11_SHADER_VERSION_TYPE Version(Stage stage) noexcept
		{
			switch (stage) {
			case Stage::Vertex: return D3D11_SHVER_VERTEX_SHADER;
			case Stage::Pixel: return D3D11_SHVER_PIXEL_SHADER;
			case Stage::Geometry: return D3D11_SHVER_GEOMETRY_SHADER;
			case Stage::Hull: return D3D11_SHVER_HULL_SHADER;
			case Stage::Domain: return D3D11_SHVER_DOMAIN_SHADER;
			case Stage::Compute: return D3D11_SHVER_COMPUTE_SHADER;
			}
			return D3D11_SHVER_RESERVED0;
		}
	}
	/** @brief Query identity comes exclusively from this exact shader's own private COM metadata.
	 *  Absent/malformed metadata clears all output; it is not evidence of a write-free shader.
	 */
	inline bool Query(ID3D11DeviceChild* shader, Record& result) noexcept
	{
		result = {};
		if (!shader) return false;
		Microsoft::WRL::ComPtr<IUnknown> unknown;
		UINT size = sizeof(IUnknown*);
		if (FAILED(shader->GetPrivateData(detail::metadataKey, &size, unknown.GetAddressOf())) || size != sizeof(IUnknown*) || !unknown) return false;
		Microsoft::WRL::ComPtr<detail::MetadataInterface> metadata;
		if (FAILED(unknown.As(&metadata))) return false;
		metadata->CopyRecord(result);
		return result.bytecode && result.reflection && result.bytecode->GetBufferSize() && result.bytecode->GetBufferSize() <= MaximumBytecodeBytes;
	}
	/** @brief CPU-only exact DXBC copy + one reflection, registered after real successful Create*Shader.
	 *  The shader owns the metadata; metadata never owns the shader. SO factories mark their
	 *  geometry shaders conservatively. Creation/rendering continue normally if this fails.
	 */
	inline bool Register(ID3D11DeviceChild* shader, const void* bytes, size_t size, Stage stage, bool streamOutput = false) noexcept
	{
		if (!shader || !bytes || !size || size > MaximumBytecodeBytes) return false;
		Record existing;
		if (Query(shader, existing)) return existing.stage == stage && existing.streamOutput == streamOutput &&
			existing.bytecode->GetBufferSize() == size && std::memcmp(existing.bytecode->GetBufferPointer(), bytes, size) == 0;
		Record record;
		if (FAILED(D3DCreateBlob(size, &record.bytecode))) return false;
		std::memcpy(record.bytecode->GetBufferPointer(), bytes, size);
		if (FAILED(D3DReflect(record.bytecode->GetBufferPointer(), size, IID_PPV_ARGS(&record.reflection)))) return false;
		D3D11_SHADER_DESC description{};
		if (FAILED(record.reflection->GetDesc(&description)) || D3D11_SHVER_GET_TYPE(description.Version) != static_cast<UINT>(detail::Version(stage))) return false;
		record.stage = stage; record.streamOutput = streamOutput; record.writeFree = !streamOutput;
		for (UINT index = 0; index < description.BoundResources; ++index) {
			D3D11_SHADER_INPUT_BIND_DESC binding{};
			if (FAILED(record.reflection->GetResourceBindingDesc(index, &binding))) return false;
			if (binding.Type != D3D_SIT_CBUFFER && binding.Type != D3D_SIT_TBUFFER && binding.Type != D3D_SIT_TEXTURE &&
				binding.Type != D3D_SIT_SAMPLER && binding.Type != D3D_SIT_STRUCTURED && binding.Type != D3D_SIT_BYTEADDRESS) record.writeFree = false;
		}
		auto* metadata = new (std::nothrow) detail::Metadata(record);
		if (!metadata) return false;
		const HRESULT result = shader->SetPrivateDataInterface(detail::metadataKey, metadata);
		metadata->Release();
		return SUCCEEDED(result);
	}
}
