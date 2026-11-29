#pragma once

#include "../Utils/D3D11ScopedBindings.h"
#include <winrt/base.h>

namespace Util
{
	void SetResourceName(ID3D11DeviceChild*, const char*, ...);
}

namespace GPUParticlesSceneMotion
{
	inline constexpr UINT DrawFlag = 1u << 28u;
	/** @brief Mirrors the color blend and independently blends native motion XY by particle coverage. */
	inline D3D11_BLEND_DESC WithMotionBlend(D3D11_BLEND_DESC description) noexcept
	{
		description.IndependentBlendEnable = TRUE;
		auto& motion = description.RenderTarget[1];
		motion.BlendEnable = TRUE;
		motion.SrcBlend = D3D11_BLEND_SRC_ALPHA;
		motion.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		motion.BlendOp = D3D11_BLEND_OP_ADD;
		motion.SrcBlendAlpha = D3D11_BLEND_ONE;
		motion.DestBlendAlpha = D3D11_BLEND_ZERO;
		motion.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		motion.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
		return description;
	}

	/** @brief Returns a compatible pair of existing scene color/motion targets, or no motion output. */
	inline bool CompatibleTargets(ID3D11Device* device, ID3D11RenderTargetView* color, ID3D11Texture2D* colorTexture,
		ID3D11RenderTargetView* motion, ID3D11Texture2D* motionTexture) noexcept
	{
		if (!device || !color || !colorTexture || !motion || !motionTexture || colorTexture == motionTexture)
			return false;
		D3D11_RENDER_TARGET_VIEW_DESC colorView{}, motionView{};
		color->GetDesc(&colorView);
		motion->GetDesc(&motionView);
		if (colorView.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || motionView.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D ||
			colorView.Texture2D.MipSlice != 0 || motionView.Texture2D.MipSlice != 0)
			return false;
		// These are the signed, unencoded formats consumed by the native motion path.
		if (motionView.Format != DXGI_FORMAT_R16G16_FLOAT && motionView.Format != DXGI_FORMAT_R32G32_FLOAT &&
			motionView.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && motionView.Format != DXGI_FORMAT_R32G32B32A32_FLOAT)
			return false;
		D3D11_TEXTURE2D_DESC colorDesc{}, motionDesc{};
		colorTexture->GetDesc(&colorDesc);
		motionTexture->GetDesc(&motionDesc);
		if (colorDesc.Width != motionDesc.Width || colorDesc.Height != motionDesc.Height ||
			colorDesc.SampleDesc.Count != 1 || motionDesc.SampleDesc.Count != 1 || colorDesc.ArraySize != 1 || motionDesc.ArraySize != 1)
			return false;
		winrt::com_ptr<ID3D11Resource> colorResource, motionResource;
		color->GetResource(colorResource.put());
		motion->GetResource(motionResource.put());
		winrt::com_ptr<ID3D11Device> colorDevice, motionDevice;
		color->GetDevice(colorDevice.put());
		motion->GetDevice(motionDevice.put());
		UINT support = 0;
		return colorResource.get() == colorTexture && motionResource.get() == motionTexture &&
			colorDevice.get() == device && motionDevice.get() == device &&
			SUCCEEDED(device->CheckFormatSupport(motionView.Format, &support)) && (support & D3D11_FORMAT_SUPPORT_BLENDABLE);
	}

	/** @brief A small, device-scoped cache of the independent-blend variants of actual particle states. */
	class BlendVariants
	{
		struct Entry
		{
			winrt::com_ptr<ID3D11BlendState> base;
			winrt::com_ptr<ID3D11BlendState> motion;
		};
		std::array<Entry, 3> entries{};
		winrt::com_ptr<ID3D11Device> device;

	public:
		/** @brief Failure is sticky until device/base change or explicit SetupResources. */
		ID3D11BlendState* Get(ID3D11Device* current, ID3D11BlendState* base, size_t index)
		{
			if (!current || !base || index >= entries.size())
				return nullptr;
			if (device.get() != current) {
				entries = {};
				device.copy_from(current);
			}
			auto& entry = entries[index];
			if (entry.base.get() != base) {
				entry.motion = nullptr;
				entry.base.copy_from(base);
				D3D11_BLEND_DESC description{};
				base->GetDesc(&description);
				description = WithMotionBlend(description);
				if (SUCCEEDED(current->CreateBlendState(&description, entry.motion.put())))
					Util::SetResourceName(entry.motion.get(), "GPUParticles::MotionBlend%u", static_cast<unsigned>(index));
			}
			return entry.motion.get();
		}
	};

	/** @brief Owns only SRV aliases which would be unbound by writing the native velocity RTV. */
	class ReadAliasScope
	{
		ID3D11DeviceContext* context;
		Util::D3D11Bindings::SavedShaderResourceSlots views;

	public:
		/** @brief Caller has the existing OM backup; this guard runs before its restore. */
		ReadAliasScope(ID3D11DeviceContext* current, ID3D11Resource* motionTexture) noexcept : context(current)
		{
			ID3D11Resource* outputs[]{ motionTexture };
			views.Capture(context, outputs, Util::D3D11Bindings::ShaderResourceCapture::Unbind);
		}
		ReadAliasScope(const ReadAliasScope&) = delete;
		ReadAliasScope& operator=(const ReadAliasScope&) = delete;
		~ReadAliasScope()
		{
			context->OMSetRenderTargets(0, nullptr, nullptr);
			views.Restore(context);
		}
	};
}
