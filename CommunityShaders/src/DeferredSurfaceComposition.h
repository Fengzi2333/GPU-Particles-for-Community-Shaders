#pragma once

#include <d3d11.h>
#include <winrt/base.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "RE/R/RenderTargetData.h"

namespace Util
{
	void SetResourceName(ID3D11DeviceChild* resource, const char* format, ...);
}

namespace DeferredSurfaceComposition
{
	/**
	 * @brief Owns an opt-in upgrade of the existing Masks2 target, not an additional GBuffer.
	 * @details The original target remains available for allocation-free restoration. Both the
	 * replacement and every retired allocation count until an EVENT completes. Prepare/Release
	 * run only before scene geometry, with the target unbound; neither operation changes GPU state.
	 */
	class Resources
	{
		static constexpr uint64_t ObjectBytes = 4096;

		struct Views
		{
			winrt::com_ptr<ID3D11Texture2D> texture, textureCopy;
			winrt::com_ptr<ID3D11RenderTargetView> renderTarget;
			winrt::com_ptr<ID3D11ShaderResourceView> shaderResource, shaderResourceCopy;
			winrt::com_ptr<ID3D11UnorderedAccessView> unorderedAccess;

			void Retain(const RE::BSGraphics::RenderTargetData& source) noexcept
			{
				texture.copy_from(source.texture);
				textureCopy.copy_from(source.textureCopy);
				renderTarget.copy_from(source.RTV);
				shaderResource.copy_from(source.SRV);
				shaderResourceCopy.copy_from(source.SRVCopy);
				unorderedAccess.copy_from(source.UAV);
			}

			void Install(RE::BSGraphics::RenderTargetData& destination) const noexcept
			{
				RE::BSGraphics::RenderTargetData replacement{
					texture.get(), textureCopy.get(), renderTarget.get(), shaderResource.get(),
					shaderResourceCopy.get(), unorderedAccess.get()
				};
				// Give the engine table its own references before releasing its previous ownership.
				if (replacement.texture) replacement.texture->AddRef();
				if (replacement.textureCopy) replacement.textureCopy->AddRef();
				if (replacement.RTV) replacement.RTV->AddRef();
				if (replacement.SRV) replacement.SRV->AddRef();
				if (replacement.SRVCopy) replacement.SRVCopy->AddRef();
				if (replacement.UAV) replacement.UAV->AddRef();
				const auto previous = destination;
				destination = replacement;
				if (previous.texture) previous.texture->Release();
				if (previous.textureCopy) previous.textureCopy->Release();
				if (previous.RTV) previous.RTV->Release();
				if (previous.SRV) previous.SRV->Release();
				if (previous.SRVCopy) previous.SRVCopy->Release();
				if (previous.UAV) previous.UAV->Release();
			}
		};

		struct Allocation
		{
			Views original, extended;
			winrt::com_ptr<ID3D11Device> device;
			winrt::com_ptr<ID3D11DeviceContext> context;
			winrt::com_ptr<ID3D11Query> completion;
			uint64_t originalBytes = 0, extendedBytes = 0;
			bool submitted = false;

		};

		std::unique_ptr<Allocation> active;
		std::vector<std::unique_ptr<Allocation>> retired;
		uint64_t generation = 0;

		static bool Fail(std::string& error, const char* message)
		{
			error = message;
			return false;
		}

		static bool SameDevice(ID3D11DeviceChild* child, ID3D11Device* device)
		{
			if (!child) return false;
			winrt::com_ptr<ID3D11Device> owner;
			child->GetDevice(owner.put());
			return owner.get() == device;
		}

		static bool TargetUnbound(ID3D11DeviceContext* context, ID3D11Texture2D* target)
		{
			using GetViews = void(STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT, UINT, ID3D11ShaderResourceView**);
			constexpr std::array<GetViews, 6> getters{
				&ID3D11DeviceContext::VSGetShaderResources, &ID3D11DeviceContext::HSGetShaderResources,
				&ID3D11DeviceContext::DSGetShaderResources, &ID3D11DeviceContext::GSGetShaderResources,
				&ID3D11DeviceContext::PSGetShaderResources, &ID3D11DeviceContext::CSGetShaderResources
			};
			bool unbound = true;
			for (const auto getter : getters) {
				std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
				(context->*getter)(0, static_cast<UINT>(views.size()), views.data());
				for (auto* view : views) {
					if (!view) continue;
					winrt::com_ptr<ID3D11Resource> resource;
					view->GetResource(resource.put());
					unbound = unbound && resource.get() != target;
					view->Release();
				}
			}
			std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
			context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), nullptr);
			for (auto* view : targets) {
				if (!view) continue;
				winrt::com_ptr<ID3D11Resource> resource;
				view->GetResource(resource.put());
				unbound = unbound && resource.get() != target;
				view->Release();
			}
			return unbound;
		}

		void RetireActive() noexcept
		{
			active->context->End(active->completion.get());
			// Retirement owns only our replacement. The engine/driver owns queued native
			// uses; retaining its old rollback target here would prolong an unneeded backing.
			active->original = {};
			active->originalBytes = 0;
			active->submitted = true;
			retired.push_back(std::move(active)); // Capacity is reserved before any state transition.
		}

	public:
		Resources() = default;
		Resources(const Resources&) = delete;
		Resources& operator=(const Resources&) = delete;

		/** @brief Active or EVENT-retired backings, even after a foreign table replacement. */
		bool HasAllocations() const noexcept { return active || !retired.empty(); }

		/** @brief Reports the complete Mesh-introduced allocation charge, including retired backings. */
		uint64_t AllocatedBytes(const RE::BSGraphics::RenderTargetData& current) const noexcept
		{
			const auto* baseline = active && current.texture == active->extended.texture.get() ?
				active->original.texture.get() : current.texture;
			uint64_t bytes = active ? active->extendedBytes : 0;
			if (active && active->original.texture.get() != baseline) bytes += active->originalBytes;
			for (size_t index = 0; index < retired.size(); ++index) {
				const auto& allocation = retired[index];
				bytes += allocation->extendedBytes;
				const auto* original = allocation->original.texture.get();
				bool counted = original == baseline || (active && original == active->original.texture.get());
				for (size_t previous = 0; previous < index && !counted; ++previous)
					counted = original == retired[previous]->original.texture.get();
				if (!counted) bytes += allocation->originalBytes;
			}
			return bytes;
		}

		/** @brief Polls old owners without flushing or blocking; removed devices need no completion wait. */
		void Poll() noexcept
		{
			std::erase_if(retired, [](const auto& allocation) {
				if (FAILED(allocation->device->GetDeviceRemovedReason())) return true;
				BOOL complete = FALSE;
				return allocation->submitted && allocation->context->GetData(allocation->completion.get(),
					&complete, sizeof(complete), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && complete;
			});
		}

		/** @brief True only for this exact installed texture/view/device/context identity. */
		bool Ready(const RE::BSGraphics::RenderTargetData& current, ID3D11Device* device,
			ID3D11DeviceContext* context) const noexcept
		{
			return active && active->device.get() == device && active->context.get() == context &&
				current.texture == active->extended.texture.get() && current.RTV == active->extended.renderTarget.get() &&
				current.SRV == active->extended.shaderResource.get() && !current.textureCopy &&
				!current.SRVCopy && !current.UAV;
		}

		/**
		 * @brief Non-owning original R16 AO views, only for the exact currently installed lease.
		 * @details The caller must not release/install these raw references. A temporary table swap
		 *          needs its own AddRefs, and must restore the extended table before owner operations.
		 */
		RE::BSGraphics::RenderTargetData NativeAO(const RE::BSGraphics::RenderTargetData& current,
			ID3D11Device* device, ID3D11DeviceContext* context) const noexcept
		{
			if (!Ready(current, device, context)) return {};
			const auto& original = active->original;
			return { original.texture.get(), original.textureCopy.get(), original.renderTarget.get(),
				original.shaderResource.get(), original.shaderResourceCopy.get(), original.unorderedAccess.get() };
		}

		/** @brief Increases only when a fully prepared replacement is committed. Zero is never a valid lease. */
		uint64_t Generation() const noexcept { return generation; }

		/**
		 * @brief Transactionally upgrades an idle R16_UNORM Masks2 target to RGBA32_FLOAT.
		 * @param beforeGeometry Caller proof that no geometry has populated this frame's GBuffer yet.
		 * @param maximumOwnedBytes Cap for this owner, including all old/new and retirement overlap.
		 * @details The caller prepares the matching composite shaders first. No GPU command or table
		 * mutation occurs until all allocations, names, checks and retirement capacity are ready.
		 */
		bool Prepare(RE::BSGraphics::RenderTargetData& current, ID3D11Device* device,
			ID3D11DeviceContext* context, bool beforeGeometry, uint64_t maximumOwnedBytes, std::string& error) noexcept
		{
			try {
				error.clear();
				Poll();
				if (Ready(current, device, context)) {
					if (AllocatedBytes(current) > maximumOwnedBytes)
						return Fail(error, "Deferred surface target resident/retired charge exceeds the current budget");
					return true;
				}
				if (!beforeGeometry || !device || !context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
					return Fail(error, "Deferred surface target may change only before scene geometry on the immediate context");
				if (FAILED(device->GetDeviceRemovedReason()) || !SameDevice(context, device) ||
					!SameDevice(current.texture, device) || !SameDevice(current.RTV, device) || !SameDevice(current.SRV, device))
					return Fail(error, "Deferred surface target owner device/context is unavailable or mismatched");
				if (current.textureCopy || current.SRVCopy || current.UAV || !TargetUnbound(context, current.texture))
					return Fail(error, "Deferred surface target must be unbound and have no independent copy/UAV owner");
				D3D11_TEXTURE2D_DESC description{};
				current.texture->GetDesc(&description);
				D3D11_RENDER_TARGET_VIEW_DESC renderView{};
				D3D11_SHADER_RESOURCE_VIEW_DESC sampleView{};
				current.RTV->GetDesc(&renderView);
				current.SRV->GetDesc(&sampleView);
				if (description.Format != DXGI_FORMAT_R16_UNORM || !description.Width || !description.Height ||
					description.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || description.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
					description.MipLevels != 1 || description.ArraySize != 1 || description.SampleDesc.Count != 1 || description.SampleDesc.Quality != 0 ||
					description.Usage != D3D11_USAGE_DEFAULT || description.CPUAccessFlags != 0 || description.MiscFlags != 0 ||
					description.BindFlags != (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE) ||
					renderView.Format != DXGI_FORMAT_R16_UNORM || renderView.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || renderView.Texture2D.MipSlice != 0 ||
					sampleView.Format != DXGI_FORMAT_R16_UNORM || sampleView.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
					sampleView.Texture2D.MostDetailedMip != 0 ||
					(sampleView.Texture2D.MipLevels != 1 && sampleView.Texture2D.MipLevels != UINT(-1)))
					return Fail(error, "Deferred surface target format, bind flags, dimensions or views are unsupported");
				winrt::com_ptr<ID3D11Resource> renderResource, sampleResource;
				current.RTV->GetResource(renderResource.put());
				current.SRV->GetResource(sampleResource.put());
				if (renderResource.get() != current.texture || sampleResource.get() != current.texture)
					return Fail(error, "Deferred surface target views refer to different resources");
				if (generation == UINT64_MAX) return Fail(error, "Deferred surface target generation exhausted");
				const uint64_t pixels = uint64_t(description.Width) * description.Height;
				const uint64_t candidateBytes = pixels * 16 + 4 * ObjectBytes;
				const uint64_t resident = AllocatedBytes(current);
				if (resident > maximumOwnedBytes || candidateBytes > maximumOwnedBytes - resident)
					return Fail(error, "Deferred surface target peak budget exceeded (active + candidate + retired)");
				UINT support = 0;
				winrt::check_hresult(device->CheckFormatSupport(DXGI_FORMAT_R32G32B32A32_FLOAT, &support));
				constexpr UINT required = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_LOAD;
				if ((support & required) != required) return Fail(error, "Deferred surface target RGBA32 render/load support unavailable");
				if (active) retired.reserve(retired.size() + 1);
				auto candidate = std::make_unique<Allocation>();
				candidate->original.Retain(current);
				candidate->originalBytes = pixels * 2 + 3 * ObjectBytes;
				candidate->extendedBytes = candidateBytes;
				candidate->device.copy_from(device);
				candidate->context.copy_from(context);
				description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
				renderView.Format = sampleView.Format = description.Format;
				winrt::check_hresult(device->CreateTexture2D(&description, nullptr, candidate->extended.texture.put()));
				Util::SetResourceName(candidate->extended.texture.get(), "Deferred::SurfaceComposition Masks2");
				winrt::check_hresult(device->CreateRenderTargetView(candidate->extended.texture.get(), &renderView, candidate->extended.renderTarget.put()));
				Util::SetResourceName(candidate->extended.renderTarget.get(), "Deferred::SurfaceComposition Masks2 RTV");
				winrt::check_hresult(device->CreateShaderResourceView(candidate->extended.texture.get(), &sampleView, candidate->extended.shaderResource.put()));
				Util::SetResourceName(candidate->extended.shaderResource.get(), "Deferred::SurfaceComposition Masks2 SRV");
				const D3D11_QUERY_DESC queryDescription{ D3D11_QUERY_EVENT, 0 };
				winrt::check_hresult(device->CreateQuery(&queryDescription, candidate->completion.put()));
				Util::SetResourceName(candidate->completion.get(), "Deferred::SurfaceComposition Retirement");
				if (active) RetireActive();
				candidate->extended.Install(current);
				active = std::move(candidate);
				++generation;
				return true;
			} catch (const std::exception& failure) { error = failure.what(); }
			catch (...) { error = "Deferred surface target preparation failed"; }
			return false;
		}

		/** @brief Restores the original table allocation before geometry; retires only after all queued uses. */
		bool Release(RE::BSGraphics::RenderTargetData& current, bool beforeGeometry, std::string& error) noexcept
		{
			try {
				error.clear();
				Poll();
				if (!active) return true;
				if (!beforeGeometry) return Fail(error, "Deferred surface target release requires the pre-geometry window");
				if (current.texture == active->extended.texture.get() && !TargetUnbound(active->context.get(), current.texture))
					return Fail(error, "Deferred surface target is still bound");
				retired.reserve(retired.size() + 1);
				if (current.texture == active->extended.texture.get()) active->original.Install(current);
				RetireActive();
				return true;
			} catch (const std::exception& failure) { error = failure.what(); }
			catch (...) { error = "Deferred surface target release failed; previous owner retained"; }
			return false;
		}
	};
}
