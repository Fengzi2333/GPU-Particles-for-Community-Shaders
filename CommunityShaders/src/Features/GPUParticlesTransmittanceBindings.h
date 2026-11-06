#pragma once
#include <array>
#include <d3d11.h>
#include <vector>
#include <wrl/client.h>

namespace GPUParticlesTransmittance
{
	/** @brief Narrow L4 state guard, including auto-unbound all-stage output aliases and UAV counters. */
	class Bindings
	{
		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;
		using GetViews = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT, UINT, ID3D11ShaderResourceView**);
		using SetViews = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT, UINT, ID3D11ShaderResourceView* const*);
		static constexpr std::array<GetViews, 6> getters{ &ID3D11DeviceContext::VSGetShaderResources, &ID3D11DeviceContext::HSGetShaderResources,
			&ID3D11DeviceContext::DSGetShaderResources, &ID3D11DeviceContext::GSGetShaderResources, &ID3D11DeviceContext::PSGetShaderResources, &ID3D11DeviceContext::CSGetShaderResources };
		static constexpr std::array<SetViews, 6> setters{ &ID3D11DeviceContext::VSSetShaderResources, &ID3D11DeviceContext::HSSetShaderResources,
			&ID3D11DeviceContext::DSSetShaderResources, &ID3D11DeviceContext::GSSetShaderResources, &ID3D11DeviceContext::PSSetShaderResources, &ID3D11DeviceContext::CSSetShaderResources };
		struct SavedView
		{
			UINT stage, slot;
			Ptr<ID3D11ShaderResourceView> view;
		};
		ID3D11DeviceContext* context;
		std::vector<SavedView> views;
#define GPUPARTICLES_SAVE_SHADER_MEMBERS(name, type)         \
	Ptr<type> name;                                          \
	std::array<ID3D11ClassInstance*, 256> name##Instances{}; \
	UINT name##Count = 256;
		GPUPARTICLES_SAVE_SHADER_MEMBERS(vertex, ID3D11VertexShader)
		GPUPARTICLES_SAVE_SHADER_MEMBERS(hull, ID3D11HullShader)
		GPUPARTICLES_SAVE_SHADER_MEMBERS(domain, ID3D11DomainShader)
		GPUPARTICLES_SAVE_SHADER_MEMBERS(geometry, ID3D11GeometryShader)
		GPUPARTICLES_SAVE_SHADER_MEMBERS(pixel, ID3D11PixelShader)
		GPUPARTICLES_SAVE_SHADER_MEMBERS(compute, ID3D11ComputeShader)
#undef GPUPARTICLES_SAVE_SHADER_MEMBERS
		std::array<Ptr<ID3D11Buffer>, 3> constants;
		Ptr<ID3D11Buffer> diagnosticConstants;
		Ptr<ID3D11SamplerState> sampler;
		std::array<Ptr<ID3D11RenderTargetView>, 8> targets;
		std::array<Ptr<ID3D11UnorderedAccessView>, 8> graphicsOutputs, computeOutputs;
		Ptr<ID3D11DepthStencilView> depthView;
		Ptr<ID3D11InputLayout> layout;
		D3D11_PRIMITIVE_TOPOLOGY topology{};
		Ptr<ID3D11RasterizerState> raster;
		Ptr<ID3D11BlendState> blend;
		FLOAT blendFactor[4]{};
		UINT mask = 0, stencil = 0, viewportCount = 16;
		Ptr<ID3D11DepthStencilState> depth;
		std::array<D3D11_VIEWPORT, 16> viewports{};
		static bool Touches(UINT stage, UINT slot)
		{
			return (stage == 0 && (slot == 0 || slot == 1 || slot == 4)) ||
			       (stage == 4 && (slot <= 3 || slot == 16 || (slot >= 20 && slot <= 23))) || (stage == 5 && slot == 0);
		}
		template <class T, size_t N>
		static std::array<T*, N> Raw(const std::array<Ptr<T>, N>& source)
		{
			std::array<T*, N> raw{};
			for (size_t i = 0; i < N; ++i) raw[i] = source[i].Get();
			return raw;
		}

	public:
		/** @brief Captures touched slots and aliases before L4 binds either owned texture for writing. */
		Bindings(ID3D11DeviceContext* c, const std::array<ID3D11Resource*, 2>& outputs) : context(c)
		{
			// Reserve before acquiring non-RAII class-instance arrays.
			views.reserve(6 * 128);
			for (UINT stage = 0; stage < 6; ++stage) {
				std::array<ID3D11ShaderResourceView*, 128> raw{};
				(c->*getters[stage])(0, 128, raw.data());
				for (UINT slot = 0; slot < 128; ++slot) {
					Ptr<ID3D11ShaderResourceView> view;
					view.Attach(raw[slot]);
					bool alias = false;
					if (view) {
						Ptr<ID3D11Resource> resource;
						view->GetResource(&resource);
						for (auto* output : outputs) alias |= output && resource.Get() == output;
					}
					if (Touches(stage, slot) || alias)
						views.push_back({ stage, slot, std::move(view) });
				}
			}
#define GPUPARTICLES_GET_SHADER(stage, name) c->stage##GetShader(name.GetAddressOf(), name##Instances.data(), &name##Count);
			GPUPARTICLES_GET_SHADER(VS, vertex)
			GPUPARTICLES_GET_SHADER(HS, hull) GPUPARTICLES_GET_SHADER(DS, domain)
				GPUPARTICLES_GET_SHADER(GS, geometry) GPUPARTICLES_GET_SHADER(PS, pixel) GPUPARTICLES_GET_SHADER(CS, compute)
#undef GPUPARTICLES_GET_SHADER
					c->VSGetConstantBuffers(3, 1, &constants[0]);
			c->PSGetConstantBuffers(3, 1, &constants[1]);
			c->PSGetConstantBuffers(4, 1, &diagnosticConstants);
			c->CSGetConstantBuffers(3, 1, &constants[2]);
			c->PSGetSamplers(1, 1, &sampler);
			c->IAGetInputLayout(&layout);
			c->IAGetPrimitiveTopology(&topology);
			c->RSGetState(&raster);
			c->RSGetViewports(&viewportCount, viewports.data());
			c->OMGetBlendState(&blend, blendFactor, &mask);
			c->OMGetDepthStencilState(&depth, &stencil);
			ID3D11RenderTargetView* rt[8]{};
			c->OMGetRenderTargets(8, rt, &depthView);
			for (UINT i = 0; i < 8; ++i) targets[i].Attach(rt[i]);
			ID3D11UnorderedAccessView* uav[8]{};
			c->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 8, uav);
			for (UINT i = 0; i < 8; ++i) graphicsOutputs[i].Attach(uav[i]);
			c->CSGetUnorderedAccessViews(0, 8, uav);
			for (UINT i = 0; i < 8; ++i) computeOutputs[i].Attach(uav[i]);
			UnbindOutputs(c);
			ID3D11ShaderResourceView* empty = nullptr;
			for (auto& saved : views) (c->*setters[saved.stage])(saved.slot, 1, &empty);
		}
		/** @brief No shared guard ownership. */
		Bindings(const Bindings&) = delete;
		/** @brief No shared guard ownership. */
		Bindings& operator=(const Bindings&) = delete;
		/** @brief Restores bindings without resetting old append/consume hidden counters. */
		~Bindings()
		{
			UnbindOutputs(context);
			ID3D11ShaderResourceView* empty = nullptr;
			for (auto& saved : views) (context->*setters[saved.stage])(saved.slot, 1, &empty);
			const UINT preserve[8]{ UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1) };
			auto rt = Raw(targets);
			auto graphics = Raw(graphicsOutputs);
			auto outputs = Raw(computeOutputs);
			UINT count = 0;
			for (UINT i = 0; i < 8; ++i)
				if (rt[i])
					count = i + 1;
			context->OMSetRenderTargetsAndUnorderedAccessViews(count, rt.data(), depthView.Get(), count, 8 - count, graphics.data() + count, preserve);
			context->CSSetUnorderedAccessViews(0, 8, outputs.data(), preserve);
			for (auto& saved : views) {
				auto* raw = saved.view.Get();
				(context->*setters[saved.stage])(saved.slot, 1, &raw);
			}
			auto* cb = constants[0].Get();
			context->VSSetConstantBuffers(3, 1, &cb);
			cb = constants[1].Get();
			context->PSSetConstantBuffers(3, 1, &cb);
			cb = diagnosticConstants.Get();
			context->PSSetConstantBuffers(4, 1, &cb);
			cb = constants[2].Get();
			context->CSSetConstantBuffers(3, 1, &cb);
			auto* sm = sampler.Get();
			context->PSSetSamplers(1, 1, &sm);
#define GPUPARTICLES_RESTORE_SHADER(stage, name)                                \
	context->stage##SetShader(name.Get(), name##Instances.data(), name##Count); \
	for (UINT i = 0; i < name##Count; ++i) name##Instances[i]->Release();
			GPUPARTICLES_RESTORE_SHADER(VS, vertex)
			GPUPARTICLES_RESTORE_SHADER(HS, hull) GPUPARTICLES_RESTORE_SHADER(DS, domain)
				GPUPARTICLES_RESTORE_SHADER(GS, geometry) GPUPARTICLES_RESTORE_SHADER(PS, pixel) GPUPARTICLES_RESTORE_SHADER(CS, compute)
#undef GPUPARTICLES_RESTORE_SHADER
					context->IASetInputLayout(layout.Get());
			context->IASetPrimitiveTopology(topology);
			context->RSSetState(raster.Get());
			context->RSSetViewports(viewportCount, viewports.data());
			context->OMSetBlendState(blend.Get(), blendFactor, mask);
			context->OMSetDepthStencilState(depth.Get(), stencil);
		}
		/** @brief Clears write targets only; does not alter hidden counters. */
		static void UnbindOutputs(ID3D11DeviceContext* c)
		{
			ID3D11UnorderedAccessView* empty[8]{};
			c->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 8, empty, nullptr);
			c->CSSetUnorderedAccessViews(0, 8, empty, nullptr);
		}
		/** @brief Reallocation-only: ends context references to old owned views before releasing textures. */
		static void Detach(ID3D11DeviceContext* c, const std::array<ID3D11Resource*, 2>& outputs)
		{
			// Reallocation occurs outside a guard. Remove old owned write-view aliases
			// too, preserving all unrelated outputs and their hidden counters.
			auto aliases = [&](ID3D11View* view) {
				if (!view)
					return false;
				Ptr<ID3D11Resource> resource;
				view->GetResource(&resource);
				return (outputs[0] && resource.Get() == outputs[0]) || (outputs[1] && resource.Get() == outputs[1]);
			};
			ID3D11UnorderedAccessView* rawOutputs[8]{};
			c->CSGetUnorderedAccessViews(0, 8, rawOutputs);
			for (UINT slot = 0; slot < 8; ++slot)
				if (rawOutputs[slot]) {
					if (aliases(rawOutputs[slot])) {
						ID3D11UnorderedAccessView* empty = nullptr;
						c->CSSetUnorderedAccessViews(slot, 1, &empty, nullptr);
					}
					rawOutputs[slot]->Release();
				}
			ID3D11RenderTargetView* targets[8]{};
			ID3D11DepthStencilView* depth = nullptr;
			c->OMGetRenderTargets(8, targets, &depth);
			c->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 8, rawOutputs);
			UINT targetCount = 0;
			bool changed = false;
			for (UINT slot = 0; slot < 8; ++slot) {
				if (aliases(targets[slot])) {
					targets[slot]->Release();
					targets[slot] = nullptr;
					changed = true;
				}
				if (aliases(rawOutputs[slot])) {
					rawOutputs[slot]->Release();
					rawOutputs[slot] = nullptr;
					changed = true;
				}
				if (targets[slot])
					targetCount = slot + 1;
			}
			if (changed) {
				const UINT preserve[8]{ UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1) };
				c->OMSetRenderTargetsAndUnorderedAccessViews(targetCount, targets, depth, targetCount, 8 - targetCount, rawOutputs + targetCount, preserve);
			}
			for (auto* view : targets)
				if (view)
					view->Release();
			for (auto* view : rawOutputs)
				if (view)
					view->Release();
			if (depth)
				depth->Release();
			// Scan borrowed SRVs in all stages so diagnostic references cannot retain old textures.
			for (UINT stage = 0; stage < 6; ++stage) {
				ID3D11ShaderResourceView* raw[128]{};
				(c->*getters[stage])(0, 128, raw);
				for (UINT slot = 0; slot < 128; ++slot)
					if (raw[slot]) {
						Ptr<ID3D11Resource> resource;
						raw[slot]->GetResource(&resource);
						bool alias = false;
						for (auto* output : outputs) alias |= output && resource.Get() == output;
						if (alias) {
							ID3D11ShaderResourceView* empty = nullptr;
							(c->*setters[stage])(slot, 1, &empty);
						}
						raw[slot]->Release();
					}
			}
		}
	};
}
