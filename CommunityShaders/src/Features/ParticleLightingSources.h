#pragma once
#include "ParticleLightingFrame.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <array>

namespace ParticleLighting
{
	/** @brief Strong references scoped to pixel consumption, not a persistent snapshot. */
	struct PixelInputs
	{
		// b5 shared, b6 feature, b12 engine frame.
		// t11/12: compatibility-only background GI (weight zero); t18: formal
		// VolumetricShadows publication; t50: Skylighting probe array;
		// t76/77: IBL producer-approved diffuse SH; t98: directional cascade data.
		inline static constexpr std::array<UINT, 3> constantSlots{ 5, 6, 12 };
		inline static constexpr std::array<UINT, 7> resourceSlots{ 11, 12, 18, 50, 76, 77, 98 };
		std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 3> constants;
		std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 7> resources;
	};

	/** @brief Read the formal t18 publication; also used to identify diagnostic input. */
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> CaptureDirectionalShadowMap(ID3D11DeviceContext* context);
	/** @brief Capture producer-approved resources only at the real PS consumption window. */
	PixelInputs CapturePixelInputs(ID3D11DeviceContext* context, Frame& frame);
	/** @brief Diagnostic queries use the same directional source verdict, never a second rule. */
	TermState CaptureDirectionalShadowState(uint32_t frame, ID3D11ShaderResourceView* publishedMap);

	/** @brief Bind every owned slot including null, restoring it on normal/exception exit. */
	class PixelBindings
	{
	public:
		PixelBindings(ID3D11DeviceContext* context, const PixelInputs& inputs) : context_(context)
		{
			for (size_t i = 0; i < inputs.constants.size(); ++i) {
				context_->PSGetConstantBuffers(inputs.constantSlots[i], 1, saved_.constants[i].GetAddressOf());
			}
			for (size_t i = 0; i < inputs.resources.size(); ++i) {
				context_->PSGetShaderResources(inputs.resourceSlots[i], 1, saved_.resources[i].GetAddressOf());
			}
			Bind(inputs);
		}
		~PixelBindings() { Bind(saved_); }
		PixelBindings(const PixelBindings&) = delete;
		PixelBindings& operator=(const PixelBindings&) = delete;
	private:
		void Bind(const PixelInputs& inputs) noexcept
		{
			for (size_t i = 0; i < inputs.constants.size(); ++i) {
				auto* buffer = inputs.constants[i].Get();
				context_->PSSetConstantBuffers(inputs.constantSlots[i], 1, &buffer);
			}
			for (size_t i = 0; i < inputs.resources.size(); ++i) {
				auto* view = inputs.resources[i].Get();
				context_->PSSetShaderResources(inputs.resourceSlots[i], 1, &view);
			}
		}
		ID3D11DeviceContext* context_;
		PixelInputs saved_;
	};
}
