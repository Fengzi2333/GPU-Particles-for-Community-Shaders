#pragma once

#include <d3d11.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <utility>
#include <vector>

// Delegate naming to the existing canonical implementation without pulling in engine headers.
namespace Util
{
	void SetResourceName(ID3D11DeviceChild* Resource, const char* Format, ...);
}

namespace GPUParticlesMesh::Opaque
{
	/**
	 * @brief Lazy Mesh-only depth copies. Begin never changes bindings or the viewport.
	 *
	 * Supports single-mip, single-layer, non-MSAA Texture2D views, including read-only
	 * source DSVs. Copies stay within the source's DXGI typeless compatibility family.
	 * Unsupported layouts fail closed before submitting any copy/clear.
	 * The caller unbinds destination outputs before Begin, calls it once per used mode per
	 * frame, and only consumes a view after that mode's successful Begin this frame.
	 * Keep this owner alive through its GPU use (the enclosing Mesh runtime retires it).
	 */
	class DepthResources
	{
		// D3D11 exposes texture payload sizes, not physical driver residency or object
		// allocation sizes. Charge payload plus a nominal 4 KiB per texture/view/query/
		// state object. This is an owned logical-allocation budget, not a VRAM reading.
		static constexpr uint64_t ObjectCharge = 4096;
		struct Cache
		{
			winrt::com_ptr<ID3D11Texture2D> texture;
			winrt::com_ptr<ID3D11DepthStencilView> writable;
			winrt::com_ptr<ID3D11DepthStencilView> readOnly;
			winrt::com_ptr<ID3D11Query> completion;
			D3D11_TEXTURE2D_DESC description{};
			DXGI_FORMAT sourceFormat = DXGI_FORMAT_UNKNOWN;
			DXGI_FORMAT viewFormat = DXGI_FORMAT_UNKNOWN;
			uint64_t bytes = 0;
			bool ready = false;
		};
		std::array<Cache, 2> caches;
		std::vector<Cache> retired;
		winrt::com_ptr<ID3D11Device> resourceDevice;
		winrt::com_ptr<ID3D11DeviceContext> resourceContext;
		std::array<winrt::com_ptr<ID3D11DepthStencilState>, 2> writeStates;
		winrt::com_ptr<ID3D11BlendState> opaqueBlend;
		ID3D11DepthStencilState* currentWrite = nullptr;

		static bool Fail(std::string& error, const char* message)
		{
			error = message;
			return false;
		}
		static bool Status(HRESULT status, std::string& error, const char* operation)
		{
			if (SUCCEEDED(status)) return true;
			char message[192]{};
			std::snprintf(message, sizeof(message), "%s (HRESULT=0x%08lX)", operation, static_cast<unsigned long>(status));
			return Fail(error, message);
		}
		static uint32_t DepthBytes(DXGI_FORMAT texture, DXGI_FORMAT view) noexcept
		{
			switch (view) {
			case DXGI_FORMAT_D16_UNORM:
				return texture == DXGI_FORMAT_R16_TYPELESS || texture == view ? 2 : 0;
			case DXGI_FORMAT_D24_UNORM_S8_UINT:
				return texture == DXGI_FORMAT_R24G8_TYPELESS || texture == view ? 4 : 0;
			case DXGI_FORMAT_D32_FLOAT:
				return texture == DXGI_FORMAT_R32_TYPELESS || texture == view ? 4 : 0;
			case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
				return texture == DXGI_FORMAT_R32G8X24_TYPELESS || texture == view ? 8 : 0;
			default:
				return 0;
			}
		}
		static DXGI_FORMAT ResourceFormat(DXGI_FORMAT view) noexcept
		{
			switch (view) {
			case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_TYPELESS;
			case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24G8_TYPELESS;
			case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
			case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32G8X24_TYPELESS;
			default: return DXGI_FORMAT_UNKNOWN;
			}
		}
		static bool HasStencil(DXGI_FORMAT format) noexcept
		{
			return format == DXGI_FORMAT_D24_UNORM_S8_UINT || format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
		}
		static bool SingleSurface(const D3D11_TEXTURE2D_DESC& description) noexcept
		{
			return description.Width && description.Height &&
				description.Width <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION && description.Height <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
				description.MipLevels == 1 && description.ArraySize == 1 &&
				description.SampleDesc.Count == 1 && description.SampleDesc.Quality == 0;
		}
		static bool SameSurface(const Cache& cache, const D3D11_TEXTURE2D_DESC& description, DXGI_FORMAT view) noexcept
		{
			return cache.texture && cache.description.Width == description.Width && cache.description.Height == description.Height &&
				cache.sourceFormat == description.Format && cache.viewFormat == view &&
				cache.description.SampleDesc.Count == description.SampleDesc.Count && cache.description.SampleDesc.Quality == description.SampleDesc.Quality;
		}
		void Invalidate() noexcept
		{
			for (auto& cache : caches) cache.ready = false;
			currentWrite = nullptr;
		}

	public:
		DepthResources() = default;
		DepthResources(const DepthResources&) = delete;
		DepthResources& operator=(const DepthResources&) = delete;

		/** @brief All active and not-yet-polled retired texture charges plus owned state/query/view allowances. */
		uint64_t ResidentBytes() const noexcept
		{
			uint64_t bytes = opaqueBlend ? ObjectCharge : 0;
			for (const auto& state : writeStates) if (state) bytes += ObjectCharge;
			for (const auto& cache : caches) bytes += cache.bytes;
			for (const auto& cache : retired) bytes += cache.bytes;
			return bytes;
		}

		/**
		 * @brief Refresh one cache from the scene or the comparison's far clear value.
		 * @param maxOwnedBytes Maximum owned logical bytes, including old+new peak and retired resources.
		 * @return False leaves this mode's views and current states unpublished; never falls back to transparency.
		 */
		bool Begin(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11DepthStencilView* source,
			ID3D11RenderTargetView* target, bool includeScene, D3D11_COMPARISON_FUNC comparison,
			uint64_t maxOwnedBytes, std::string& error)
		{
			auto& cache = caches[includeScene ? 1 : 0];
			cache.ready = false;
			currentWrite = nullptr;
			error.clear();
			if (!device || !context || !source || !target) return Fail(error, "Mesh opaque depth requires device/context/source/target");
			if (comparison != D3D11_COMPARISON_LESS_EQUAL && comparison != D3D11_COMPARISON_GREATER_EQUAL)
				return Fail(error, "Mesh opaque depth supports only LESS_EQUAL/GREATER_EQUAL");
			if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return Fail(error, "Mesh opaque depth requires the immediate context");
			if (resourceDevice && (resourceDevice.get() != device || resourceContext.get() != context)) {
				Invalidate();
				return Fail(error, "Mesh opaque depth owner device/context changed; replace the retired enclosing runtime");
			}
			winrt::com_ptr<ID3D11Device> contextDevice, sourceDevice, targetDevice;
			context->GetDevice(contextDevice.put());
			source->GetDevice(sourceDevice.put());
			target->GetDevice(targetDevice.put());
			if (contextDevice.get() != device || sourceDevice.get() != device || targetDevice.get() != device) {
				Invalidate();
				return Fail(error, "Mesh opaque depth source/target/context device mismatch");
			}
			if (!Status(device->GetDeviceRemovedReason(), error, "Mesh opaque depth device removed")) { Invalidate(); return false; }

			D3D11_DEPTH_STENCIL_VIEW_DESC sourceView{};
			D3D11_RENDER_TARGET_VIEW_DESC targetView{};
			source->GetDesc(&sourceView);
			target->GetDesc(&targetView);
			if (sourceView.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D || sourceView.Texture2D.MipSlice != 0 ||
				targetView.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || targetView.Texture2D.MipSlice != 0)
				return Fail(error, "Mesh opaque depth requires base-mip non-array non-MSAA 2D views");
			winrt::com_ptr<ID3D11Resource> sourceResource, targetResource;
			source->GetResource(sourceResource.put());
			target->GetResource(targetResource.put());
			auto sourceTexture = sourceResource.try_as<ID3D11Texture2D>();
			auto targetTexture = targetResource.try_as<ID3D11Texture2D>();
			if (!sourceTexture || !targetTexture) return Fail(error, "Mesh opaque depth requires Texture2D resources");
			D3D11_TEXTURE2D_DESC sourceDescription{}, targetDescription{};
			sourceTexture->GetDesc(&sourceDescription);
			targetTexture->GetDesc(&targetDescription);
			if (!SingleSurface(sourceDescription) || !SingleSurface(targetDescription) ||
				sourceDescription.Width != targetDescription.Width || sourceDescription.Height != targetDescription.Height ||
				sourceDescription.SampleDesc.Count != targetDescription.SampleDesc.Count || sourceDescription.SampleDesc.Quality != targetDescription.SampleDesc.Quality)
				return Fail(error, "Mesh opaque depth source/target size mip array or sample layout unsupported");
			const uint32_t pixelBytes = DepthBytes(sourceDescription.Format, sourceView.Format);
			if (!pixelBytes || !(sourceDescription.BindFlags & D3D11_BIND_DEPTH_STENCIL) || !(targetDescription.BindFlags & D3D11_BIND_RENDER_TARGET))
				return Fail(error, "Mesh opaque depth format or resource bind contract unsupported");

			const bool replace = !SameSurface(cache, sourceDescription, sourceView.Format);
			const size_t stateIndex = comparison == D3D11_COMPARISON_GREATER_EQUAL ? 1 : 0;
			const uint64_t cacheBytes = uint64_t(sourceDescription.Width) * sourceDescription.Height * pixelBytes + 4 * ObjectCharge;
			const uint64_t additional = (replace ? cacheBytes : 0) + (!writeStates[stateIndex] ? ObjectCharge : 0) + (!opaqueBlend ? ObjectCharge : 0);
			const uint64_t resident = ResidentBytes();
			if (resident > maxOwnedBytes || additional > maxOwnedBytes - resident)
				return Fail(error, "Mesh opaque depth owned peak budget exceeded (active + candidate + retired)");

			try {
				// Reserve before any GPU submission; candidate creation remains transactional.
				if (replace && cache.texture) retired.reserve(retired.size() + 1);
				Cache candidate;
				winrt::com_ptr<ID3D11DepthStencilState> writeCandidate;
				winrt::com_ptr<ID3D11BlendState> blendCandidate;
				if (!writeStates[stateIndex]) {
					D3D11_DEPTH_STENCIL_DESC writeDescription{};
					writeDescription.DepthEnable = TRUE;
					writeDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
					writeDescription.DepthFunc = comparison;
					writeDescription.StencilEnable = FALSE;
					writeDescription.FrontFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS };
					writeDescription.BackFace = writeDescription.FrontFace;
					if (!Status(device->CreateDepthStencilState(&writeDescription, writeCandidate.put()), error, "Create Mesh opaque depth state")) return false;
					Util::SetResourceName(writeCandidate.get(), "GPUParticles::MeshOpaqueDepth %s Write State", stateIndex ? "GreaterEqual" : "LessEqual");
				}
				if (!opaqueBlend) {
					D3D11_BLEND_DESC blendDescription{};
					auto& channel = blendDescription.RenderTarget[0];
					channel.BlendEnable = FALSE;
					channel.SrcBlend = channel.SrcBlendAlpha = D3D11_BLEND_ONE;
					channel.DestBlend = channel.DestBlendAlpha = D3D11_BLEND_ZERO;
					channel.BlendOp = channel.BlendOpAlpha = D3D11_BLEND_OP_ADD;
					channel.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
					if (!Status(device->CreateBlendState(&blendDescription, blendCandidate.put()), error, "Create Mesh opaque blend state")) return false;
					Util::SetResourceName(blendCandidate.get(), "GPUParticles::MeshOpaqueDepth Blend State");
				}
				if (replace) {
					candidate.description = sourceDescription;
					candidate.description.Format = ResourceFormat(sourceView.Format);
					candidate.description.Usage = D3D11_USAGE_DEFAULT;
					candidate.description.BindFlags = D3D11_BIND_DEPTH_STENCIL;
					candidate.description.CPUAccessFlags = 0;
					candidate.description.MiscFlags = 0;
					candidate.sourceFormat = sourceDescription.Format;
					candidate.viewFormat = sourceView.Format;
					candidate.bytes = cacheBytes;
					if (!Status(device->CreateTexture2D(&candidate.description, nullptr, candidate.texture.put()), error, "Create Mesh opaque depth texture")) return false;
					Util::SetResourceName(candidate.texture.get(), "GPUParticles::MeshOpaqueDepth %s", includeScene ? "Scene" : "Independent");
					D3D11_DEPTH_STENCIL_VIEW_DESC privateView = sourceView;
					privateView.Flags = 0;
					if (!Status(device->CreateDepthStencilView(candidate.texture.get(), &privateView, candidate.writable.put()), error, "Create Mesh opaque writable DSV")) return false;
					Util::SetResourceName(candidate.writable.get(), "GPUParticles::MeshOpaqueDepth %s DSV", includeScene ? "Scene" : "Independent");
					privateView.Flags = D3D11_DSV_READ_ONLY_DEPTH | (HasStencil(sourceView.Format) ? D3D11_DSV_READ_ONLY_STENCIL : 0);
					if (!Status(device->CreateDepthStencilView(candidate.texture.get(), &privateView, candidate.readOnly.put()), error, "Create Mesh opaque read-only DSV")) return false;
					Util::SetResourceName(candidate.readOnly.get(), "GPUParticles::MeshOpaqueDepth %s ReadOnly DSV", includeScene ? "Scene" : "Independent");
					D3D11_QUERY_DESC queryDescription{ D3D11_QUERY_EVENT, 0 };
					if (!Status(device->CreateQuery(&queryDescription, candidate.completion.put()), error, "Create Mesh opaque retirement query")) return false;
					Util::SetResourceName(candidate.completion.get(), "GPUParticles::MeshOpaqueDepth %s Retirement", includeScene ? "Scene" : "Independent");
				}
				// No allocation or fallible creation after the old last-use marker.
				if (replace) {
					if (cache.texture) {
						context->End(cache.completion.get());
						retired.push_back(std::move(cache));
					}
					cache = std::move(candidate);
				}
				if (writeCandidate) writeStates[stateIndex] = std::move(writeCandidate);
				if (blendCandidate) opaqueBlend = std::move(blendCandidate);
				if (!resourceDevice) { resourceDevice.copy_from(device); resourceContext.copy_from(context); }
				if (includeScene) {
					context->CopyResource(cache.texture.get(), sourceTexture.get());
				} else {
					const UINT clearFlags = D3D11_CLEAR_DEPTH | (HasStencil(sourceView.Format) ? D3D11_CLEAR_STENCIL : 0);
					context->ClearDepthStencilView(cache.writable.get(), clearFlags, stateIndex ? 0.0f : 1.0f, 0);
				}
				if (!Status(device->GetDeviceRemovedReason(), error, "Mesh opaque depth submission device removed")) { Invalidate(); return false; }
				cache.ready = true;
				currentWrite = writeStates[stateIndex].get();
				return true;
			} catch (const std::exception& exception) {
				error = std::string("Mesh opaque depth preparation failed: ") + exception.what();
				return false;
			}
		}

		/** @brief Writable private view, or null until the corresponding Begin succeeds. */
		ID3D11DepthStencilView* View(bool includeScene) const noexcept { return caches[includeScene ? 1 : 0].ready ? caches[includeScene ? 1 : 0].writable.get() : nullptr; }
		/** @brief Read-only depth/stencil view for later transparent depth tests. */
		ID3D11DepthStencilView* ReadOnlyView(bool includeScene) const noexcept { return caches[includeScene ? 1 : 0].ready ? caches[includeScene ? 1 : 0].readOnly.get() : nullptr; }
		/** @brief Depth enabled, write ALL, stencil disabled; comparison from the last successful Begin. */
		ID3D11DepthStencilState* WriteState() const noexcept { return currentWrite; }
		/** @brief Blending disabled and all color writes enabled; null if the latest Begin failed. */
		ID3D11BlendState* BlendState() const noexcept { return currentWrite ? opaqueBlend.get() : nullptr; }

		/** @brief Reclaims only EVENT-complete retired resources; never waits, flushes, maps or changes bindings. */
		void Poll(ID3D11DeviceContext* context)
		{
			if (!resourceDevice || !context || resourceContext.get() != context) return;
			if (FAILED(resourceDevice->GetDeviceRemovedReason())) {
				Invalidate();
				caches = {};
				retired.clear();
				writeStates = {};
				opaqueBlend = nullptr;
				resourceContext = nullptr;
				resourceDevice = nullptr;
				return;
			}
			std::erase_if(retired, [&](const Cache& old) {
				BOOL completed = FALSE;
				return context->GetData(old.completion.get(), &completed, sizeof(completed), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && completed;
			});
		}
	};
}
