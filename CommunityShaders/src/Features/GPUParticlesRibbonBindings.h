#pragma once

#include "../Utils/D3D11ScopedBindings.h"

namespace GPUParticlesRibbon
{
	/** @brief Saves producer CS slots and all-stage SRV/OM UAV aliases before optional outputs bind. */
	class ProducerBindings
	{
		static constexpr UINT outputCount = D3D11_PS_CS_UAV_REGISTER_COUNT;
		ID3D11DeviceContext* context;
		Util::D3D11Bindings::SavedComputeBindings<5, 12, outputCount> compute;
		std::array<Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>, outputCount> pixelAliases;
		Util::D3D11Bindings::SavedShaderResourceSlots views;

	public:
		/** @brief Captures the regular Ribbon producer window and the supplied output aliases. */
		ProducerBindings(ID3D11DeviceContext* c, const std::array<ID3D11Resource*, 9>& resources) :
			ProducerBindings(c, resources, 0)
		{}

		/** @brief Captures the same producer window for a different list of writable resources. */
		template <std::size_t N>
		ProducerBindings(ID3D11DeviceContext* c, const std::array<ID3D11Resource*, N>& resources, int = 0) :
			context(c), compute(c)
		{
			std::array<ID3D11UnorderedAccessView*, outputCount> pixelViews{};
			c->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, outputCount, pixelViews.data());
			for (UINT slot = 0; slot < outputCount; ++slot) {
				Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> view;
				view.Attach(pixelViews[slot]);
				if (Util::D3D11Bindings::AliasesResource(view.Get(), resources)) {
					pixelAliases[slot] = std::move(view);
					ID3D11UnorderedAccessView* empty = nullptr;
					c->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, slot, 1, &empty, nullptr);
				}
			}
			compute.UnbindOutputs(c);
			views.Capture(c, resources, Util::D3D11Bindings::ShaderResourceCapture::Unbind);
		}

		ProducerBindings(const ProducerBindings&) = delete;
		ProducerBindings& operator=(const ProducerBindings&) = delete;

		/** @brief Releases producer reads before restoring CS, then OM aliases, then all-stage SRVs. */
		~ProducerBindings()
		{
			compute.UnbindInputs(context);
			compute.UnbindOutputs(context);
			compute.Restore(context);
			for (UINT slot = 0; slot < outputCount; ++slot) {
				if (auto* view = pixelAliases[slot].Get()) {
					context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, slot, 1, &view, Util::D3D11Bindings::keepUnorderedAccessCounters.data());
					pixelAliases[slot].Reset();
				}
			}
			views.Restore(context);
		}
	};
}
