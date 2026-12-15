#pragma once

#include "../Utils/D3D11ScopedBindings.h"

namespace GPUParticlesFrame
{
	/** @brief Restores exactly the update slots and any read views auto-unbound by its UAVs. */
	class UpdateBindings
	{
		ID3D11DeviceContext* context;
		Util::D3D11Bindings::SavedComputeBindings<8, 6, 5> compute;
		Util::D3D11Bindings::SavedShaderResourceSlots views;

	public:
		/** @brief Captures CS slots and aliases without proactively unbinding the reads. */
		UpdateBindings(ID3D11DeviceContext* a_context, const std::array<ID3D11Resource*, 4>& outputs) :
			context(a_context), compute(a_context)
		{
			views.Capture(context, outputs);
			ID3D11Buffer* empty[2] = { nullptr, nullptr };
			context->CSSetConstantBuffers(6, 2, empty);
		}

		UpdateBindings(const UpdateBindings&) = delete;
		UpdateBindings& operator=(const UpdateBindings&) = delete;

		/** @brief Clears update writes first, then restores CS slots and the six-stage aliases. */
		~UpdateBindings()
		{
			compute.UnbindOutputs(context);
			compute.UnbindInputs(context);
			compute.Restore(context);
			views.Restore(context);
		}
	};
}
