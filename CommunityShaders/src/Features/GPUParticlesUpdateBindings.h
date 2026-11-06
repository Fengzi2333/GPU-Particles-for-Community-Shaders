#pragma once

#include <d3d11.h>
#include <array>

namespace GPUParticlesFrame
{
	/// Restores exactly the update slots and any read views auto-unbound by its UAVs.
	/// Captured UAV counters are preserved with UINT(-1), never reset on restoration.
	class UpdateBindings
	{
		using GetViews = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT, UINT, ID3D11ShaderResourceView**);
		using SetViews = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT, UINT, ID3D11ShaderResourceView* const*);
		static constexpr std::array<GetViews, 6> getters{
			&ID3D11DeviceContext::VSGetShaderResources, &ID3D11DeviceContext::HSGetShaderResources,
			&ID3D11DeviceContext::DSGetShaderResources, &ID3D11DeviceContext::GSGetShaderResources,
			&ID3D11DeviceContext::PSGetShaderResources, &ID3D11DeviceContext::CSGetShaderResources };
		static constexpr std::array<SetViews, 6> setters{
			&ID3D11DeviceContext::VSSetShaderResources, &ID3D11DeviceContext::HSSetShaderResources,
			&ID3D11DeviceContext::DSSetShaderResources, &ID3D11DeviceContext::GSSetShaderResources,
			&ID3D11DeviceContext::PSSetShaderResources, &ID3D11DeviceContext::CSSetShaderResources };
		struct Alias { ID3D11ShaderResourceView* view = nullptr; UINT stage = 0, slot = 0; };

	public:
		/** @brief Render-thread scope: captures CS slots and all-stage SRVs aliasing the three outputs. */
		UpdateBindings(ID3D11DeviceContext* context, const std::array<ID3D11Resource*, 3>& outputs) : context(context)
		{
			context->CSGetShader(&shader, instances.data(), &instanceCount);
			context->CSGetConstantBuffers(0, 2, buffers.data());
			context->CSGetShaderResources(0, 1, &input);
			context->CSGetUnorderedAccessViews(0, 3, uavs.data());
			for (UINT stage = 0; stage < getters.size(); ++stage) {
				std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
				(context->*getters[stage])(0, static_cast<UINT>(views.size()), views.data());
				for (UINT slot = 0; slot < views.size(); ++slot) {
					if (!views[slot]) continue;
					ID3D11Resource* resource = nullptr;
					views[slot]->GetResource(&resource);
					bool alias = false;
					for (auto* output : outputs) alias |= output && resource == output;
					resource->Release();
					if (alias) aliases[aliasCount++] = { views[slot], stage, slot };
					else views[slot]->Release();
				}
			}
		}
		/** @brief Binding ownership is unique to one render-thread scope. */
		UpdateBindings(const UpdateBindings&) = delete;
		/** @brief Binding ownership cannot be reassigned. */
		UpdateBindings& operator=(const UpdateBindings&) = delete;
		/** @brief Unbinds update outputs, restores original bindings/counters, and releases captured refs. */
		~UpdateBindings()
		{
			ID3D11UnorderedAccessView* nullOutputs[3]{};
			ID3D11ShaderResourceView* nullInput = nullptr;
			context->CSSetUnorderedAccessViews(0, 3, nullOutputs, nullptr);
			context->CSSetShaderResources(0, 1, &nullInput);
			const UINT preserve[3]{ UINT(-1), UINT(-1), UINT(-1) };
			context->CSSetUnorderedAccessViews(0, 3, uavs.data(), preserve);
			context->CSSetConstantBuffers(0, 2, buffers.data());
			context->CSSetShaderResources(0, 1, &input);
			context->CSSetShader(shader, instances.data(), instanceCount);
			for (UINT i = 0; i < aliasCount; ++i) {
				auto& alias = aliases[i];
				(context->*setters[alias.stage])(alias.slot, 1, &alias.view);
				alias.view->Release();
			}
			if (shader) shader->Release();
			if (input) input->Release();
			for (auto* value : buffers) if (value) value->Release();
			for (auto* value : uavs) if (value) value->Release();
			for (UINT i = 0; i < instanceCount; ++i) if (instances[i]) instances[i]->Release();
		}

	private:
		ID3D11DeviceContext* context;
		ID3D11ComputeShader* shader = nullptr;
		ID3D11ShaderResourceView* input = nullptr;
		std::array<ID3D11Buffer*, 2> buffers{};
		std::array<ID3D11UnorderedAccessView*, 3> uavs{};
		std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES> instances{};
		UINT instanceCount = D3D11_SHADER_MAX_INTERFACES;
		std::array<Alias, 6 * D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> aliases{};
		UINT aliasCount = 0;
	};
}
