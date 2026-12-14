#pragma once

#include "Effects11/D3D11StateBackup.h"

#include <d3d11.h>

namespace GPUParticlesUtil
{
	/**
	 * @brief Scope guard for the pipeline slots the particle pass binds that
	 *        Effects11Util::D3D11ScopedPostFxBackup does not reach.
	 * @details The shared backup covers the pixel stage's t0..t15 and b0..b1, the
	 *          compute stage's t0..t1 and u0, the vertex shader object, the
	 *          rasterizer's viewports and the output merger. This one covers the
	 *          rest the particle pass actually touches: the vertex stage's b0/b1
	 *          and t0..t2, the pixel stage's b12 and t16/t17, the compute stage's
	 *          t2/t3 and u1..u3, and the output merger's eight UAV slots - a plain
	 *          OMSetRenderTargets clears those on its own. The output merger's
	 *          render targets are not saved twice: they come from the shared
	 *          backup, which this guard owns for the whole pass.
	 *
	 *          The guard owns the whole exit sequence: the particle's own bindings
	 *          are released, the shared backup is restored, the remaining slots are
	 *          restored and the shared backup is released. The explicit call and
	 *          the destructor run the same sequence, so an early exit cannot leave
	 *          the engine's state half replaced.
	 */
	class ScopedParticleStateBackup
	{
	public:
		// Vertex stage: b0 is the emitter block, b1 the per frame block; t0 is the
		// particle buffer, t1 the sorted list, t2 the emitter render data, t3 T5 bounce centers.
		// b9 / t16..t19 hold the shared LightProxy / VertexDirect Seg C / InstancePoses slots.
		static constexpr UINT kVertexConstantBufferCount = 2;
		static constexpr UINT kVertexShaderResourceCount = 4;
		static constexpr UINT kVertexProxyConstantBufferIndex = 9;
		static constexpr UINT kVertexProxyShaderResourceFirst = 16;
		static constexpr UINT kVertexProxyShaderResourceCount = 4;

		// Pixel stage: b12 is the engine's per frame block, whose DynamicResolution
		// parameters the temporal AA shader reads for its UVs; t16 and t17 sit past
		// the shared backup's sixteen slots and carry the depth variants, and binding
		// the main depth view unbinds a view of that texture in either of them.
		// b9 / t24..t27 carry the dual-bucket 3D light proxy inputs, and t47..t49 carry LocalLightAtlas3D for RenderPS/MeshRenderPS.
		static constexpr UINT kPixelConstantBufferIndex = 12;
		static constexpr UINT kPixelShaderResourceFirst = 16;
		static constexpr UINT kPixelShaderResourceCount = 2;
		static constexpr UINT kPixelProxyConstantBufferIndex = 9;
		static constexpr UINT kPixelProxyShaderResourceFirst = 24;
		static constexpr UINT kPixelProxyShaderResourceCount = 4;
		static constexpr UINT kPixelLocalAtlasShaderResourceFirst = 47;
		static constexpr UINT kPixelLocalAtlasShaderResourceCount = 3;

		// Compute stage: the shared backup covers t0..t1 and u0.
		static constexpr UINT kComputeShaderResourceFirst = 2;
		static constexpr UINT kComputeShaderResourceCount = 2;
		static constexpr UINT kComputeUnorderedAccessFirst = 1;
		static constexpr UINT kComputeUnorderedAccessCount = 3;

		// Output merger: the eight slots that hold either a render target or an
		// unordered access view.
		static constexpr UINT kOutputMergerSlotCount = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;

		/**
		 * @brief Reads the slots above out of the context and takes over the shared
		 *        backup's exit sequence.
		 */
		ScopedParticleStateBackup(ID3D11DeviceContext* a_context, Effects11Util::D3D11ScopedPostFxBackup& a_sharedBackup) :
			sharedBackup(&a_sharedBackup)
		{
			Save(a_context);
		}

		~ScopedParticleStateBackup()
		{
			RestoreAll();
			Release();
		}

		ScopedParticleStateBackup(ScopedParticleStateBackup const&) = delete;
		ScopedParticleStateBackup& operator=(ScopedParticleStateBackup const&) = delete;

		/**
		 * @brief Runs the whole exit sequence: the particle's own bindings go
		 *        first, then the engine's bindings go back.
		 */
		void RestoreAll()
		{
			if (!context || restored)
				return;
			restored = true;

			ReleaseParticleBindings();
			sharedBackup->Restore(context);
			RestoreSlots();
			RestoreOutputMerger(sharedBackup->omRTVs, sharedBackup->omDSV);
			sharedBackup->Release();
		}

	private:
		/**
		 * @brief Lets go of everything the particle pass still holds.
		 * @details A resource bound as an unordered access view cannot be read
		 *          through a shader resource view, and a view of the particle's own
		 *          render target cannot survive the output merger's restore, so the
		 *          particle's bindings go before the engine's go back.
		 */
		void ReleaseParticleBindings()
		{
			ID3D11ShaderResourceView* nullViews[4] = {};
			ID3D11Buffer* nullBuffers[2] = { nullptr, nullptr };
			ID3D11UnorderedAccessView* nullUavs[kOutputMergerSlotCount] = {};

			context->VSSetShaderResources(0, kVertexShaderResourceCount, nullViews);
			context->VSSetShaderResources(kVertexProxyShaderResourceFirst, kVertexProxyShaderResourceCount, nullViews);
			context->VSSetConstantBuffers(0, 2, nullBuffers);
			ID3D11Buffer* nullVertexProxyCB[1] = { nullptr };
			context->VSSetConstantBuffers(kVertexProxyConstantBufferIndex, 1, nullVertexProxyCB);

			context->PSSetShaderResources(0, 2, nullViews);
			context->PSSetShaderResources(kPixelShaderResourceFirst, kPixelShaderResourceCount, nullViews);
			context->PSSetShaderResources(kPixelProxyShaderResourceFirst, kPixelProxyShaderResourceCount, nullViews);
			context->PSSetShaderResources(kPixelLocalAtlasShaderResourceFirst, kPixelLocalAtlasShaderResourceCount, nullViews);
			context->PSSetConstantBuffers(0, 2, nullBuffers);
			ID3D11Buffer* nullPixelBuffer[1] = { nullptr };
			context->PSSetConstantBuffers(kPixelConstantBufferIndex, 1, nullPixelBuffer);
			context->PSSetConstantBuffers(kPixelProxyConstantBufferIndex, 1, nullPixelBuffer);

			context->CSSetShaderResources(0, 4, nullViews);
			context->CSSetConstantBuffers(0, 2, nullBuffers);
			context->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);

			// The output merger: the particle's own render target and the UAV slots
			// go together, because a slot holds one or the other, never both.
			context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, kOutputMergerSlotCount, nullUavs, nullptr);
		}

		/**
		 * @brief Puts the vertex, pixel and compute stage slots back.
		 */
		void RestoreSlots()
		{
			context->VSSetConstantBuffers(0, kVertexConstantBufferCount, vertexConstantBuffers);
			context->VSSetConstantBuffers(kVertexProxyConstantBufferIndex, 1, &vertexProxyConstantBuffer);
			context->VSSetShaderResources(0, kVertexShaderResourceCount, vertexShaderResources);
			context->VSSetShaderResources(kVertexProxyShaderResourceFirst, kVertexProxyShaderResourceCount, vertexProxyShaderResources);

			context->PSSetConstantBuffers(kPixelConstantBufferIndex, 1, &pixelConstantBuffer);
			context->PSSetConstantBuffers(kPixelProxyConstantBufferIndex, 1, &pixelProxyConstantBuffer);
			context->PSSetShaderResources(kPixelShaderResourceFirst, kPixelShaderResourceCount, pixelShaderResources);
			context->PSSetShaderResources(kPixelProxyShaderResourceFirst, kPixelProxyShaderResourceCount, pixelProxyShaderResources);
			context->PSSetShaderResources(kPixelLocalAtlasShaderResourceFirst, kPixelLocalAtlasShaderResourceCount, pixelLocalAtlasShaderResources);

			// The compute stage's UAVs first: a view that aliases one of them must
			// not be bound while the UAV is.
			const UINT computeInitialCounts[kComputeUnorderedAccessCount] = { UINT(-1), UINT(-1), UINT(-1) };
			context->CSSetUnorderedAccessViews(kComputeUnorderedAccessFirst, kComputeUnorderedAccessCount, computeUnorderedAccessViews, computeInitialCounts);
			context->CSSetShaderResources(kComputeShaderResourceFirst, kComputeShaderResourceCount, computeShaderResources);
		}

		/**
		 * @brief Puts the output merger's render targets and UAV slots back.
		 * @details A slot holds either a render target or an unordered access view,
		 *          so the render targets take the first slots and the UAVs the rest.
		 */
		void RestoreOutputMerger(ID3D11RenderTargetView* const* a_renderTargets, ID3D11DepthStencilView* a_depthStencil)
		{
			UINT renderTargetCount = 0;
			if (a_renderTargets) {
				for (UINT i = 0; i < kOutputMergerSlotCount; ++i) {
					if (a_renderTargets[i])
						renderTargetCount = i + 1;
				}
			}

			const UINT uavCount = kOutputMergerSlotCount - renderTargetCount;
			if (uavCount == 0) {
				// Every slot is a render target, so there is no slot left for a UAV
				// and the plain call is the legal one.
				context->OMSetRenderTargets(kOutputMergerSlotCount, a_renderTargets, a_depthStencil);
				return;
			}

			// -1 keeps the counters: the pass changed which view sits in the slot,
			// not how far the counter of that view has run.
			const UINT initialCounts[kOutputMergerSlotCount] = { UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1), UINT(-1) };
			context->OMSetRenderTargetsAndUnorderedAccessViews(renderTargetCount, a_renderTargets, a_depthStencil,
				renderTargetCount, uavCount, outputMergerUnorderedAccessViews + renderTargetCount, initialCounts);
		}

		/**
		 * @brief Reads the slots above out of the context.
		 */
		void Save(ID3D11DeviceContext* a_context)
		{
			if (!a_context)
				return;

			context = a_context;

			context->VSGetConstantBuffers(0, kVertexConstantBufferCount, vertexConstantBuffers);
			context->VSGetConstantBuffers(kVertexProxyConstantBufferIndex, 1, &vertexProxyConstantBuffer);
			context->VSGetShaderResources(0, kVertexShaderResourceCount, vertexShaderResources);
			context->VSGetShaderResources(kVertexProxyShaderResourceFirst, kVertexProxyShaderResourceCount, vertexProxyShaderResources);

			context->PSGetConstantBuffers(kPixelConstantBufferIndex, 1, &pixelConstantBuffer);
			context->PSGetConstantBuffers(kPixelProxyConstantBufferIndex, 1, &pixelProxyConstantBuffer);
			context->PSGetShaderResources(kPixelShaderResourceFirst, kPixelShaderResourceCount, pixelShaderResources);
			context->PSGetShaderResources(kPixelProxyShaderResourceFirst, kPixelProxyShaderResourceCount, pixelProxyShaderResources);
			context->PSGetShaderResources(kPixelLocalAtlasShaderResourceFirst, kPixelLocalAtlasShaderResourceCount, pixelLocalAtlasShaderResources);

			context->CSGetShaderResources(kComputeShaderResourceFirst, kComputeShaderResourceCount, computeShaderResources);
			context->CSGetUnorderedAccessViews(kComputeUnorderedAccessFirst, kComputeUnorderedAccessCount, computeUnorderedAccessViews);

			context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, kOutputMergerSlotCount, outputMergerUnorderedAccessViews);
		}

		/**
		 * @brief Gives the saved views back to the runtime.
		 */
		void Release()
		{
			Effects11Util::SafeReleaseArray(vertexConstantBuffers);
			Effects11Util::SafeRelease(vertexProxyConstantBuffer);
			Effects11Util::SafeReleaseArray(vertexShaderResources);
			Effects11Util::SafeReleaseArray(vertexProxyShaderResources);
			Effects11Util::SafeRelease(pixelConstantBuffer);
			Effects11Util::SafeRelease(pixelProxyConstantBuffer);
			Effects11Util::SafeReleaseArray(pixelShaderResources);
			Effects11Util::SafeReleaseArray(pixelProxyShaderResources);
			Effects11Util::SafeReleaseArray(pixelLocalAtlasShaderResources);
			Effects11Util::SafeReleaseArray(computeShaderResources);
			Effects11Util::SafeReleaseArray(computeUnorderedAccessViews);
			Effects11Util::SafeReleaseArray(outputMergerUnorderedAccessViews);
		}

		Effects11Util::D3D11ScopedPostFxBackup* sharedBackup = nullptr;
		ID3D11DeviceContext* context = nullptr;
		bool restored = false;

		ID3D11Buffer* vertexConstantBuffers[kVertexConstantBufferCount] = {};
		ID3D11Buffer* vertexProxyConstantBuffer = nullptr;
		ID3D11ShaderResourceView* vertexShaderResources[kVertexShaderResourceCount] = {};
		ID3D11ShaderResourceView* vertexProxyShaderResources[kVertexProxyShaderResourceCount] = {};
		ID3D11Buffer* pixelConstantBuffer = nullptr;
		ID3D11Buffer* pixelProxyConstantBuffer = nullptr;
		ID3D11ShaderResourceView* pixelShaderResources[kPixelShaderResourceCount] = {};
		ID3D11ShaderResourceView* pixelProxyShaderResources[kPixelProxyShaderResourceCount] = {};
		ID3D11ShaderResourceView* pixelLocalAtlasShaderResources[kPixelLocalAtlasShaderResourceCount] = {};
		ID3D11ShaderResourceView* computeShaderResources[kComputeShaderResourceCount] = {};
		ID3D11UnorderedAccessView* computeUnorderedAccessViews[kComputeUnorderedAccessCount] = {};
		ID3D11UnorderedAccessView* outputMergerUnorderedAccessViews[kOutputMergerSlotCount] = {};
	};
}
