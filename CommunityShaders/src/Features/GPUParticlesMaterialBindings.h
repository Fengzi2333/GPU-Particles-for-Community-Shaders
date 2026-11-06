#pragma once
#include <d3d11.h>

namespace GPUParticlesMaterial
{
	/** @brief Owns all four material PS slots for one draw scope, including null fallback pools. */
	class PixelBindings
	{
	public:
		static constexpr UINT FirstSlot = 20;
		static constexpr UINT SlotCount = 4;
		PixelBindings(ID3D11DeviceContext* context, ID3D11ShaderResourceView* const* views) : context(context)
		{
			context->PSGetShaderResources(FirstSlot, SlotCount, saved);
			context->PSSetShaderResources(FirstSlot, SlotCount, views);
		}
		~PixelBindings()
		{
			context->PSSetShaderResources(FirstSlot, SlotCount, saved);
			for (auto* view : saved)
				if (view)
					view->Release();
		}
		PixelBindings(const PixelBindings&) = delete;
		PixelBindings& operator=(const PixelBindings&) = delete;

	private:
		ID3D11DeviceContext* context;
		ID3D11ShaderResourceView* saved[SlotCount]{};
	};
}
