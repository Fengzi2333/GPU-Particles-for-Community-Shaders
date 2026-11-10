#pragma once
#include "GPUParticlesTransmittanceBindings.h"
#include "GPUParticlesTransmittanceData.h"
#include "GPUParticlesTransmittanceCapture.h"
#include "Utils/D3D.h"
#include <cstring>
#include <stdexcept>
#include <optional>

namespace GPUParticlesTransmittance
{
	/** @brief Render-thread-only scaled layered optical-depth producer. Owns no particle/density state. */
	class Producer
	{
		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;
		Ptr<ID3D11Texture2D> scratch, prefix;
		Ptr<ID3D11RenderTargetView> scratchTarget;
		Ptr<ID3D11ShaderResourceView> scratchView, prefixView, rangeView;
		Ptr<ID3D11UnorderedAccessView> prefixOutput;
		Ptr<ID3D11Buffer> frameBuffer, rangeBuffer;
		Ptr<ID3D11VertexShader> vertex;
		Ptr<ID3D11GeometryShader> geometry;
		Ptr<ID3D11PixelShader> pixel;
		Ptr<ID3D11ComputeShader> compute;
		Ptr<ID3D11BlendState> blend;
		Ptr<ID3D11DepthStencilState> depth;
		Ptr<ID3D11RasterizerState> raster;
		Ptr<ID3D11SamplerState> sampler;
		Configuration allocated;
		Identity publishedIdentity;
		Light publishedLight;
		Constants publishedConstants;
		uint64_t generation = 0;
		std::array<uint64_t, 4> compiledDXBC{};
		uint32_t rangeCapacity = 0;
		bool published = false, compilationAttempted = false, allocationFailed = false;
		const char* reason = "off";
		static void Check(HRESULT value)
		{
			if (FAILED(value))
				throw std::runtime_error("L4 resource or upload failure");
		}
		static void Upload(ID3D11DeviceContext* c, ID3D11Buffer* buffer, const void* data, size_t bytes)
		{
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(c->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
			std::memcpy(mapped.pData, data, bytes);
			c->Unmap(buffer, 0);
		}
		void ReleaseTextures(ID3D11DeviceContext* context)
		{
			Invalidate();
			if (scratch || prefix) capture.Invalidate("production textures released/replaced");
			if (context)
				Bindings::Detach(context, { scratch.Get(), prefix.Get() });
			scratchTarget.Reset();
			scratchView.Reset();
			prefixView.Reset();
			prefixOutput.Reset();
			scratch.Reset();
			prefix.Reset();
		}
		void Allocate(ID3D11Device* device, ID3D11DeviceContext* context, const Configuration& configuration)
		{
			if (prefix && allocated == configuration)
				return;
			ReleaseTextures(context);  // release BEFORE create: no transactional double allocation
			if (!configuration.Bytes())
				throw std::runtime_error("L4 configuration exceeds 32 MiB");
			UINT support = 0;
			Check(device->CheckFormatSupport(DXGI_FORMAT_R32_FLOAT, &support));
			constexpr UINT required = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_LOAD | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE |
			                          D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_BLENDABLE | D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW;
			if ((support & required) != required)
				throw std::runtime_error("L4 R32 float unsupported");
			D3D11_FEATURE_DATA_FORMAT_SUPPORT2 typed{ DXGI_FORMAT_R32_FLOAT, 0 };
			Check(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &typed, sizeof(typed)));
			constexpr UINT requiredTyped = D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE;
			if ((typed.OutFormatSupport2 & requiredTyped) != requiredTyped)
				throw std::runtime_error("L4 typed UAV load/store unsupported");
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = configuration.width;
			desc.Height = configuration.height;
			desc.MipLevels = 1;
			desc.ArraySize = 2 * configuration.layers;
			desc.Format = DXGI_FORMAT_R32_FLOAT;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			Check(device->CreateTexture2D(&desc, nullptr, &scratch));
			Util::SetResourceName(scratch.Get(), "GPUParticles::TransmittanceBatchDelta");
			Check(device->CreateRenderTargetView(scratch.Get(), nullptr, &scratchTarget));
			Check(device->CreateShaderResourceView(scratch.Get(), nullptr, &scratchView));
			Util::SetResourceName(scratchTarget.Get(), "GPUParticles::TransmittanceBatchDeltaRTV");
			Util::SetResourceName(scratchView.Get(), "GPUParticles::TransmittanceBatchDeltaSRV");
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			Check(device->CreateTexture2D(&desc, nullptr, &prefix));
			Util::SetResourceName(prefix.Get(), "GPUParticles::TransmittanceGlobalPrefix");
			Check(device->CreateShaderResourceView(prefix.Get(), nullptr, &prefixView));
			Check(device->CreateUnorderedAccessView(prefix.Get(), nullptr, &prefixOutput));
			Util::SetResourceName(prefixView.Get(), "GPUParticles::TransmittanceGlobalPrefixSRV");
			Util::SetResourceName(prefixOutput.Get(), "GPUParticles::TransmittanceGlobalPrefixUAV");
			allocated = configuration;
			++generation;
		}
		void Prepare(ID3D11Device* device, uint32_t count)
		{
			if (!frameBuffer) {
				D3D11_BUFFER_DESC d{};
				d.ByteWidth = sizeof(Constants);
				d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				d.Usage = D3D11_USAGE_DYNAMIC;
				d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				Check(device->CreateBuffer(&d, nullptr, &frameBuffer));
				Util::SetResourceName(frameBuffer.Get(), "GPUParticles::TransmittanceFrame");
			}
			if (!rangeBuffer || rangeCapacity != count) {
				rangeView.Reset();
				rangeBuffer.Reset();
				rangeCapacity = 0;
				if (!count || count > UINT32_MAX / sizeof(Range))
					throw std::runtime_error("L4 ranges overflow");
				D3D11_BUFFER_DESC d{};
				d.ByteWidth = count * sizeof(Range);
				d.StructureByteStride = sizeof(Range);
				d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				d.Usage = D3D11_USAGE_DYNAMIC;
				d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				Check(device->CreateBuffer(&d, nullptr, &rangeBuffer));
				Check(device->CreateShaderResourceView(rangeBuffer.Get(), nullptr, &rangeView));
				rangeCapacity = count;
				Util::SetResourceName(rangeBuffer.Get(), "GPUParticles::TransmittanceRanges");
				Util::SetResourceName(rangeView.Get(), "GPUParticles::TransmittanceRangesSRV");
			}
			if (!blend) {
				const auto d = AdditiveBlendDescription();
				Check(device->CreateBlendState(&d, &blend));
				Util::SetResourceName(blend.Get(), "GPUParticles::TransmittanceAdd");
			}
			if (!depth) {
				D3D11_DEPTH_STENCIL_DESC d{};
				d.DepthFunc = D3D11_COMPARISON_ALWAYS;
				Check(device->CreateDepthStencilState(&d, &depth));
				Util::SetResourceName(depth.Get(), "GPUParticles::TransmittanceNoDepth");
			}
			if (!raster) {
				D3D11_RASTERIZER_DESC d{};
				d.FillMode = D3D11_FILL_SOLID;
				d.CullMode = D3D11_CULL_NONE;
				d.DepthClipEnable = TRUE;
				Check(device->CreateRasterizerState(&d, &raster));
				Util::SetResourceName(raster.Get(), "GPUParticles::TransmittanceRaster");
			}
			if (!sampler) {
				D3D11_SAMPLER_DESC d{};
				d.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
				d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
				d.MaxLOD = D3D11_FLOAT32_MAX;
				Check(device->CreateSamplerState(&d, &sampler));
				Util::SetResourceName(sampler.Get(), "GPUParticles::TransmittanceDensitySampler");
			}
		}
		void Compile()
		{
			if (compilationAttempted)
				return;
			compilationAttempted = true;
			vertex.Attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceDeltaVS.hlsl", {}, "vs_5_0", "main", &compiledDXBC[0])));
			geometry.Attach(static_cast<ID3D11GeometryShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceDeltaGS.hlsl", {}, "gs_5_0", "main", &compiledDXBC[1])));
			pixel.Attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceDeltaPS.hlsl", {}, "ps_5_0", "main", &compiledDXBC[2])));
			compute.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittancePrefixCS.hlsl", {}, "cs_5_0", "main", &compiledDXBC[3])));
			if (vertex)
				Util::SetResourceName(vertex.Get(), "GPUParticles::TransmittanceDeltaVS");
			if (geometry)
				Util::SetResourceName(geometry.Get(), "GPUParticles::TransmittanceDeltaGS");
			if (pixel)
				Util::SetResourceName(pixel.Get(), "GPUParticles::TransmittanceDeltaPS");
			if (compute)
				Util::SetResourceName(compute.Get(), "GPUParticles::TransmittancePrefixCS");
		}

	public:
		/** @brief Session-only manual evidence; inactive path submits no diagnostic commands. */
		Capture capture;
		/** @brief Revokes publication without retrying a latched resource or shader failure. */
		void Invalidate()
		{
			published = false;
			publishedIdentity = {};
			publishedLight = {};
			reason = "invalidated";
		}
		/** @brief Explicit shader-cache recovery; no per-frame retry loop. */
		void ClearShaders()
		{
			capture.Invalidate("explicit shader cache clear");
			Invalidate();
			vertex.Reset();
			geometry.Reset();
			pixel.Reset();
			compute.Reset();
			compilationAttempted = false;
			allocationFailed = false;
		}
		/** @brief Explicit device/resource rebuild. Caller ends all borrowed passes before calling. */
		void Reset(ID3D11DeviceContext* context)
		{
			ReleaseTextures(context);
			frameBuffer.Reset();
			rangeBuffer.Reset();
			rangeView.Reset();
			blend.Reset();
			depth.Reset();
			raster.Reset();
			sampler.Reset();
			rangeCapacity = 0;
			ClearShaders();
		}
		/** @brief Last submission reason, not a relaxed stale-field query. */
		const char* Reason() const { return reason; }
		/** @brief Logical live API texture bytes, including cached Off-mode allocation; not residency/readiness. */
		uint64_t AllocatedBytes() const { return scratch && prefix ? allocated.Bytes() : 0; }
		/** @brief Actual complete cached texture-pair shape, including Off; no allocation returns nullopt, never a requested/default shape. */
		std::optional<Configuration> AllocatedConfiguration() const
		{
			if (!scratch || !prefix) return std::nullopt;
			return allocated;
		}
		/** @brief Returns only a same-thread borrowed SRV after actual caller identities are revalidated. */
		Field Query(const Identity& current, const Light& light) const
		{
			if (!published || !(current == publishedIdentity) || !SameLight(light, publishedLight))
				return {};
			return { prefixView.Get(), allocated, publishedConstants, publishedIdentity, generation, publishedLight.generation };
		}
		/** @brief Executes all real density batches, then publishes only after final current-input validation. */
		template <class Current>
		bool Produce(ID3D11Device* device, ID3D11DeviceContext* context, const Input& input, const Configuration& configuration, Current&& current)
		{
			Invalidate();
			reason = "invalid inputs";
			std::vector<Range> ranges;
			DirectX::XMFLOAT4 orientation;
			if (!device || !context || input.identity.frame != input.light.frame || !input.identity.views[0] || !input.identity.views[1] || !input.identity.views[2] || !input.identity.views[3] || !ValidateLight(input.light, orientation) || !BuildRanges(input, ranges) || !current())
				return false;
			if (allocationFailed) {
				reason = "resource failure latched";
				return false;
			}
			try {
				Compile();
			} catch (...) {
				reason = "shader failure latched";
				return false;
			}
			if (!vertex || !geometry || !pixel || !compute) {
				reason = "shader failure latched";
				return false;
			}
			try {
				Allocate(device, context, configuration);
				Prepare(device, static_cast<uint32_t>(ranges.size()));
			} catch (...) {
				ReleaseTextures(context);
				allocationFailed = true;
				reason = "resource failure latched";
				return false;
			}
			capture.Begin(device, context, input, configuration, ranges, generation, prefixView.Get(), compiledDXBC);
			try {
				Bindings saved(context, { scratch.Get(), prefix.Get() });
				Upload(context, rangeBuffer.Get(), ranges.data(), ranges.size() * sizeof(Range));
				Constants constants{};
				std::memcpy(constants.projection, input.light.projection, sizeof(constants.projection));
				std::memcpy(constants.inverse, input.light.inverse, sizeof(constants.inverse));
				constants.configuration = { configuration.width, configuration.height, configuration.layers, static_cast<uint32_t>(ranges.size()) };
				constants.sourceDepth = orientation;
				const float zero[4]{};
				context->ClearUnorderedAccessViewFloat(prefixOutput.Get(), zero);
				D3D11_VIEWPORT viewport{ 0, 0, float(configuration.width), float(configuration.height), 0, 1 };
				context->RSSetViewports(1, &viewport);
				context->RSSetState(raster.Get());
				context->IASetInputLayout(nullptr);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
				context->HSSetShader(nullptr, nullptr, 0);
				context->DSSetShader(nullptr, nullptr, 0);
				context->OMSetBlendState(blend.Get(), zero, UINT(-1));
				context->OMSetDepthStencilState(depth.Get(), 0);
				for (uint32_t start = 0; start < ranges.back().end; start += BatchSlots) {
					if (!current()) {
						reason = "inputs changed during batches";
						capture.AbortProduction(input.identity.frame, reason);
						return false;
					}
					const uint32_t count = std::min(BatchSlots, ranges.back().end - start);
					constants.batch = { start, count, input.identity.textureColor ? 1u : 0u, input.identity.slots };
					Upload(context, frameBuffer.Get(), &constants, sizeof(constants));
					auto* cb = frameBuffer.Get();
					context->VSSetConstantBuffers(3, 1, &cb);
					context->PSSetConstantBuffers(3, 1, &cb);
					context->CSSetConstantBuffers(3, 1, &cb);
					ID3D11ShaderResourceView* empty = nullptr;
					context->CSSetShaderResources(0, 1, &empty);
					Bindings::UnbindOutputs(context);
					context->ClearRenderTargetView(scratchTarget.Get(), zero);
					auto* rt = scratchTarget.Get();
					context->OMSetRenderTargets(1, &rt, nullptr);
					context->VSSetShader(vertex.Get(), nullptr, 0);
					context->GSSetShader(geometry.Get(), nullptr, 0);
					context->PSSetShader(pixel.Get(), nullptr, 0);
					const auto& v = input.identity.views;
					ID3D11ShaderResourceView* inputs[]{ v[0], v[1], v[2], v[3] };
					context->VSSetShaderResources(0, 2, inputs);
					auto* rv = rangeView.Get();
					context->VSSetShaderResources(4, 1, &rv);
					context->PSSetShaderResources(0, 4, inputs);
					context->PSSetShaderResources(16, 1, &v[4]);
					context->PSSetShaderResources(20, 4, &v[5]);
					auto* sm = sampler.Get();
					context->PSSetSamplers(1, 1, &sm);
					capture.BeforeDraw(device, context, input, ranges, rangeView.Get(), frameBuffer.Get(), constants, start / BatchSlots, vertex.Get(), geometry.Get(), pixel.Get());
					context->DrawInstanced(1, count * configuration.layers * 2, 0, 0);
					capture.AfterDraw(context, start / BatchSlots);
					context->OMSetRenderTargets(0, nullptr, nullptr);
					capture.Delta(context, scratchView.Get(), start / BatchSlots);
					auto* delta = scratchView.Get();
					auto* output = prefixOutput.Get();
					context->CSSetShaderResources(0, 1, &delta);
					context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
					context->CSSetShader(compute.Get(), nullptr, 0);
					context->Dispatch((configuration.width + 7) / 8, (configuration.height + 7) / 8, 2);
					context->CSSetShaderResources(0, 1, &empty);
					Bindings::UnbindOutputs(context);
				}
				capture.Finish(context, prefixView.Get());
				capture.Calibrate(device, context, scratchView.Get());
				publishedConstants = constants;
			} catch (...) {
				reason = "upload/submission failure";
				capture.AbortProduction(input.identity.frame, reason);
				return false;
			}
			if (!current()) {
				reason = "inputs changed before publication";
				capture.AbortProduction(input.identity.frame, reason);
				return false;
			}
			publishedIdentity = input.identity;
			publishedLight = input.light;
			published = true;
			reason = "submitted";
			return true;
		}
	};
}
