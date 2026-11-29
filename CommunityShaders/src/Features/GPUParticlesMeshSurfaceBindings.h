#pragma once

#include "../Utils/D3D11ScopedBindings.h"
#include "Effects11/D3D11StateBackup.h"
#include "GPUParticlesCrossBindings.h"

namespace GPUParticlesMesh::NativeSurface
{
	/**
	 * @brief Allocation-free binding window for the native Lighting pixel shader and eight MRTs.
	 * @details The non-null context must outlive this guard. The caller supplies every native
	 *          VS/PS input; this guard neither invents lighting inputs nor changes draw policy.
	 *          Shared Effects11 owns VS/PS/CS shaders (including dynamic linkage), IA slot 0,
	 *          topology, rasterizer/viewports, blend/depth and RTV/DSV state. Cross owns the
	 *          optional GS/HS/DS shaders and their dynamic-linkage instances. Only missing
	 *          VS/PS/CS b0..13, PS/CS s0..15, all six stages' t0..127 and the device-supported
	 *          CS/OM UAV table (8 slots on FL11.0, 64 on FL11.1+) are added here. The CS extension
	 *          includes scene-depth-dependent shadow/fog refreshes; shared still owns CS b0..1.
	 *          All SRVs are necessary: binding a writable output can evict an alias in ANY stage.
	 *          Index buffers, IA slots beyond 0, stream output, scissors and HS/DS/GS CBs/samplers
	 *          are outside this draw window and must not be changed.
	 */
	class Bindings
	{
		static constexpr UINT constantCount = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
		static constexpr UINT samplerCount = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
		static constexpr UINT outputCapacity = D3D11_1_UAV_SLOT_COUNT;

		ID3D11DeviceContext* context;
		Effects11Util::D3D11ScopedPostFxBackup shared;
		GPUParticlesCross::DrawBindings optionalStages;
		Util::D3D11Bindings::SavedShaderResourceTable resources;
		ID3D11Buffer* vertexConstants[constantCount]{};
		ID3D11Buffer* pixelConstants[constantCount - Effects11Util::D3D11ScopedPostFxBackup::kPSCBs]{};
		ID3D11Buffer* computeConstants[constantCount - Effects11Util::D3D11ScopedPostFxBackup::kCSCBs]{};
		ID3D11SamplerState* pixelSamplers[samplerCount - 1]{};
		ID3D11SamplerState* computeSamplers[samplerCount]{};
		ID3D11UnorderedAccessView* computeOutputs[outputCapacity - 1]{};
		ID3D11UnorderedAccessView* pixelOutputs[outputCapacity]{};
		UINT outputCount = D3D11_PS_CS_UAV_REGISTER_COUNT;
		bool restored = false;

		void ClearReadWriteBindings() noexcept
		{
			resources.UnbindAll(context);
			ID3D11UnorderedAccessView* emptyOutputs[outputCapacity]{};
			context->CSSetUnorderedAccessViews(0, outputCount, emptyOutputs, nullptr);
			context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, outputCount, emptyOutputs, nullptr);
		}

	public:
		/** @brief Captures AddRef-owned state, then removes read/write aliases before native outputs bind. */
		explicit Bindings(ID3D11DeviceContext* a_context) noexcept :
			context(a_context), optionalStages(a_context)
		{
			ID3D11Device* device = nullptr;
			context->GetDevice(&device);
			outputCount = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? outputCapacity : D3D11_PS_CS_UAV_REGISTER_COUNT;
			device->Release();
			shared.Save(context);
			context->VSGetConstantBuffers(0, constantCount, vertexConstants);
			context->PSGetConstantBuffers(shared.kPSCBs, constantCount - shared.kPSCBs, pixelConstants);
			context->CSGetConstantBuffers(shared.kCSCBs, constantCount - shared.kCSCBs, computeConstants);
			context->PSGetSamplers(1, samplerCount - 1, pixelSamplers);
			context->CSGetSamplers(0, samplerCount, computeSamplers);
			context->CSGetUnorderedAccessViews(1, outputCount - 1, computeOutputs);
			context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, outputCount, pixelOutputs);
			resources.Capture(context, { 0, 0, 0, 0, shared.kPSSRVs, shared.kCSSRVs });
			ClearReadWriteBindings();
		}

		Bindings(const Bindings&) = delete;
		Bindings& operator=(const Bindings&) = delete;
		Bindings(Bindings&&) = delete;
		Bindings& operator=(Bindings&&) = delete;

		/** @brief Restores exactly once, including during exception unwinding. */
		~Bindings() noexcept
		{
			Restore();
			shared.Release();
			Effects11Util::SafeReleaseArray(vertexConstants);
			Effects11Util::SafeReleaseArray(pixelConstants);
			Effects11Util::SafeReleaseArray(computeConstants);
			Effects11Util::SafeReleaseArray(pixelSamplers);
			Effects11Util::SafeReleaseArray(computeSamplers);
			Effects11Util::SafeReleaseArray(computeOutputs);
			Effects11Util::SafeReleaseArray(pixelOutputs);
		}

		/** @brief Clears current reads/outputs, restores original outputs with preserved counters, then reads. */
		void Restore() noexcept
		{
			if (restored)
				return;
			restored = true;
			ClearReadWriteBindings();

			// Transfer these owned references, not a second shader/OM implementation. The shared
			// backup ordinarily restores reads before OM; defer just those reads until all outputs
			// (including the UAV slots it does not cover) have been restored without alias hazards.
			resources.SwapPrefix(Util::D3D11Bindings::ShaderStage::Pixel, shared.psSRVs);
			resources.SwapPrefix(Util::D3D11Bindings::ShaderStage::Compute, shared.csSRVs);
			shared.Restore(context);

			// The shared backup uses an eight-RTV call. A mixed RTV/UAV window must instead end
			// at the last non-null RTV (retaining interior holes), not KEEP an eight-slot prefix.
			UINT renderTargetCount = 0;
			for (UINT slot = 0; slot < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++slot)
				if (shared.omRTVs[slot])
					renderTargetCount = slot + 1;
			const auto* preserve = Util::D3D11Bindings::keepUnorderedAccessCounters.data();
			if (renderTargetCount < outputCount)
				context->OMSetRenderTargetsAndUnorderedAccessViews(renderTargetCount, shared.omRTVs, shared.omDSV,
					renderTargetCount, outputCount - renderTargetCount, pixelOutputs + renderTargetCount, preserve);
			context->CSSetUnorderedAccessViews(1, outputCount - 1, computeOutputs, preserve);

			context->VSSetConstantBuffers(0, constantCount, vertexConstants);
			context->PSSetConstantBuffers(shared.kPSCBs, constantCount - shared.kPSCBs, pixelConstants);
			context->CSSetConstantBuffers(shared.kCSCBs, constantCount - shared.kCSCBs, computeConstants);
			context->PSSetSamplers(1, samplerCount - 1, pixelSamplers);
			context->CSSetSamplers(0, samplerCount, computeSamplers);
			optionalStages.Restore();
			resources.Restore(context);
		}
	};
}
