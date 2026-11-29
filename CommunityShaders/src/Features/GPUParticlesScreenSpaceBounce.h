#pragma once

namespace GPUParticlesScreenSpaceBounce
{
	// Bound the total worst-case number of shared gather taps, not just dispatch
	// dimensions. A population above budget keeps baseline lighting for the frame.
	inline constexpr uint64_t kMaxTaps = 16ull * 1024 * 1024;

	struct alignas(16) Parameters
	{
		uint32_t count, hasDirect, frame, padding = 0;
	};
	static_assert(sizeof(Parameters) == 16);

	/** Saves only the compute state touched by the T5 dispatch. */
	struct ComputeBindings
	{
		ID3D11DeviceContext* context;
		ID3D11ComputeShader* shader{};
		ID3D11ClassInstance* instances[256]{};
		UINT instanceCount = 256;
		ID3D11Buffer* constants[3]{};
		ID3D11ShaderResourceView* views[9]{};
		ID3D11UnorderedAccessView* output{};
		ID3D11SamplerState* samplers[2]{};

		explicit ComputeBindings(ID3D11DeviceContext* a_context) : context(a_context)
		{
			context->CSGetShader(&shader, instances, &instanceCount);
			context->CSGetConstantBuffers(0, 2, constants);
			context->CSGetConstantBuffers(12, 1, constants + 2);
			context->CSGetShaderResources(0, 4, views);
			context->CSGetShaderResources(8, 5, views + 4);
			context->CSGetUnorderedAccessViews(5, 1, &output);
			context->CSGetSamplers(0, 2, samplers);
		}

		~ComputeBindings()
		{
			ID3D11ShaderResourceView* empty[5]{};
			ID3D11UnorderedAccessView* noOutput{};
			context->CSSetShaderResources(0, 4, empty);
			context->CSSetShaderResources(8, 5, empty);
			context->CSSetUnorderedAccessViews(5, 1, &noOutput, nullptr);
			context->CSSetShader(shader, instances, instanceCount);
			context->CSSetConstantBuffers(0, 2, constants);
			context->CSSetConstantBuffers(12, 1, constants + 2);
			context->CSSetUnorderedAccessViews(5, 1, &output, nullptr);
			context->CSSetShaderResources(0, 4, views);
			context->CSSetShaderResources(8, 5, views + 4);
			context->CSSetSamplers(0, 2, samplers);
			if (shader) shader->Release();
			if (output) output->Release();
			for (auto* s : samplers) if (s) s->Release();
			for (auto* value : constants) if (value) value->Release();
			for (auto* value : views) if (value) value->Release();
			for (UINT i = 0; i < instanceCount; ++i) if (instances[i]) instances[i]->Release();
		}
		ComputeBindings(const ComputeBindings&) = delete;
		ComputeBindings& operator=(const ComputeBindings&) = delete;
	};

	/**
	 * The existing draw plans (including mixed Mesh/Ribbon groups) transport
	 * endpoint irradiance via t9 and an epoch, independent of how it was evaluated.
	 * Select T5's compatible result during draw preparation/submission only; do not
	 * write the point buffer or leave a T5 result in the point producer's state.
	 */
	struct ScopedRibbonIrradiance
	{
		std::unique_ptr<Buffer>& bound;
		std::unique_ptr<Buffer>& combined;
		bool& ready;
		bool wasReady;

		ScopedRibbonIrradiance(std::unique_ptr<Buffer>& a_bound, std::unique_ptr<Buffer>& a_combined, bool& a_ready) noexcept :
			bound(a_bound), combined(a_combined), ready(a_ready), wasReady(a_ready)
		{
			bound.swap(combined);
			ready = true;
		}

		~ScopedRibbonIrradiance()
		{
			bound.swap(combined);
			ready = wasReady;
		}
		ScopedRibbonIrradiance(const ScopedRibbonIrradiance&) = delete;
		ScopedRibbonIrradiance& operator=(const ScopedRibbonIrradiance&) = delete;
	};
}

GPUParticles::ScreenSpaceBounceTransport GPUParticles::EvaluateScreenSpaceBounce(const ID3D11Texture2D* mainTarget, ID3D11ShaderResourceView* directCenters)
{
	using namespace GPUParticlesScreenSpaceBounce;
	const auto* state = globals::state;
	const auto* inputs = globals::features::screenSpaceGI.GetDiffuseGatherInputs(state->frameCount);
	if (!inputs || inputs->mainTarget != mainTarget || !inputs->pointClamp || !inputs->linearClamp || !emitterRenderDataBuffer || !emitterRenderDataBuffer->SRV())
		return {};

	const uint32_t legacyCount = LegacyPointSlotCount(); // the validated non-Mesh pool prefix
	if (legacyCount == UINT32_MAX)
		return {};
	const uint32_t centerCount = MeshWantsPointLighting() ? bufferCapacity : legacyCount;
	RibbonFrameState ribbonFrame;
	const bool ribbonReady = ribbonConsumer.available && ribbonRuntime.endpoints && ribbonRuntime.emitters &&
		QueryRibbonFrameState(inputs->frame, ribbonFrame) && ribbonFrame.resourceGeneration == ribbonConsumer.generation;
	const uint32_t endpointCount = ribbonReady ? ribbonConsumer.pointCount : 0;
	if ((uint64_t(centerCount) + endpointCount) * inputs->tapsPerCenter > kMaxTaps)
		return {};

	auto* device = globals::d3d::device;
	auto* context = globals::d3d::context;
	const auto evaluate = [&](bool ribbon, uint32_t count, ID3D11ShaderResourceView* positions,
		                          ID3D11ShaderResourceView* direct, ID3D11ShaderResourceView* ribbonEmitters) -> ID3D11ShaderResourceView* {
		if (!count || !positions || !device || !context)
			return nullptr;
		const size_t plane = ribbon ? 1 : 0;
		const size_t variant = plane * 3 + inputs->resolutionMode;
		auto& shader = screenSpaceBounce.shaders[variant];
		auto& result = ribbon ? screenSpaceBounce.endpoints : screenSpaceBounce.centers;
		try {
			if (!shader && !screenSpaceBounce.attempted[variant]) {
				screenSpaceBounce.attempted[variant] = true;
				std::vector<std::pair<const char*, const char*>> defines{ { "GI", "1" } };
				if (inputs->resolutionMode == 1) defines.emplace_back("HALF_RES", "1");
				if (inputs->resolutionMode == 2) defines.emplace_back("QUARTER_RES", "1");
				if (ribbon) defines.emplace_back("GPUPARTICLES_BOUNCE_RIBBON", "1");
				shader.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
					L"Data\\Shaders\\GPUParticles\\ParticleScreenSpaceBounceCS.hlsl", defines, "cs_5_0", "GatherParticleScreenSpaceBounce")));
				if (!shader)
					logger::warn("[GPU Particles] Screen-space bounce shader unavailable (mode {}, Ribbon {}); keeping baseline lighting", inputs->resolutionMode, ribbon);
				else
					Util::SetResourceName(shader.get(), "GPUParticles::GatherScreenSpaceBounce");
			}
			if (!shader || screenSpaceBounce.failedCapacity[plane] == count)
				return nullptr;
			if (!screenSpaceBounce.constants)
				screenSpaceBounce.constants = std::make_unique<ConstantBuffer>(ConstantBufferDesc<Parameters>(), "GPUParticles::ScreenSpaceBounceCB");
			if (!result || screenSpaceBounce.capacity[plane] != count) {
				result = ParticlePointDetail::MakeBuffer(count, sizeof(float4), true,
					ribbon ? "GPUParticles::ScreenSpaceBounceEndpoints" : "GPUParticles::ScreenSpaceBounceCenters");
				screenSpaceBounce.capacity[plane] = count;
			}
			screenSpaceBounce.constants->Update(Parameters{ count, direct ? 1u : 0u, inputs->frame, (settings.EnableScreenSpaceBounce && settings.DebugVisualizeBounce) ? 1u : 0u });

			ComputeBindings restore(context);
			ID3D11Buffer* constants[]{ screenSpaceBounce.constants->CB(), inputs->constants };
			ID3D11ShaderResourceView* scene[]{ inputs->workingDepth, nullptr, inputs->radiance, nullptr };
			ID3D11ShaderResourceView* particles[]{ inputs->normals, positions, direct, emitterRenderDataBuffer->SRV(), ribbonEmitters };
			ID3D11SamplerState* samplers[]{ inputs->pointClamp, inputs->linearClamp };
			auto* output = result->uav.get();
			context->CSSetConstantBuffers(0, 2, constants);
			context->CSSetConstantBuffers(12, 1, &inputs->camera);
			context->CSSetShaderResources(0, 4, scene);
			context->CSSetShaderResources(8, 5, particles);
			context->CSSetSamplers(0, 2, samplers);
			context->CSSetUnorderedAccessViews(5, 1, &output, nullptr);
			context->CSSetShader(shader.get(), nullptr, 0);
			const auto dispatch = ParticleLightState::PointDispatch(count);
			context->Dispatch(dispatch.x, dispatch.y, 1);
			DX::ThrowIfFailed(device->GetDeviceRemovedReason());
			return result->srv.get();
		} catch (...) {
			screenSpaceBounce.failedCapacity[plane] = count;
			logger::warn("[GPU Particles] Screen-space bounce failed (mode {}, Ribbon {}); keeping baseline lighting", inputs->resolutionMode, ribbon);
			return nullptr;
		}
	};

	ScreenSpaceBounceTransport transport;
	transport.centers = evaluate(false, centerCount, particleBuffer ? particleBuffer->srv.get() : nullptr, directCenters, nullptr);
	if (endpointCount)
		transport.endpoints = evaluate(true, endpointCount, ribbonRuntime.endpoints->srv.get(),
			ribbonConsumer.pointReady && ribbonConsumer.points ? ribbonConsumer.points->srv.get() : nullptr, ribbonRuntime.emitters->srv.get()) != nullptr;
	return transport;
}
