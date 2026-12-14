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
		static constexpr uint32_t MaximumSurfaceLayers = 32;
		static constexpr uint32_t SurfaceWrapU = 2u;
		using RibbonConstants = std::array<DirectX::XMUINT4, 2>;
		static_assert(sizeof(RibbonConstants) == 32);
		std::array<Ptr<ID3D11VertexShader>, 4> surfaceVertex;
		Ptr<ID3D11GeometryShader> surfaceGeometry;
		Ptr<ID3D11PixelShader> surfacePixel;
		Ptr<ID3D11Buffer> surfaceEmitterBuffer, surfaceControlsBuffer, crossGeometryBuffer, ribbonGeometryBuffer;
		Ptr<ID3D11SamplerState> surfaceWrapSampler;
		std::array<bool, 4> surfaceVertexAttempted{}, surfaceGeometryFailed{};
		bool prefixCompilationAttempted = false, surfaceCompilationAttempted = false, surfaceResourceFailed = false;
		struct PreparedSurface
		{
			const SurfaceDraw* draw;
			ID3D11ShaderResourceView* opticalDepth;
		};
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
			if (scratch || prefix) capture.InvalidateTextures();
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
			if (count && (!rangeBuffer || rangeCapacity != count)) {
				rangeView.Reset();
				rangeBuffer.Reset();
				rangeCapacity = 0;
				if (count > UINT32_MAX / sizeof(Range))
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
			CompilePrefix();
			if (vertex)
				Util::SetResourceName(vertex.Get(), "GPUParticles::TransmittanceDeltaVS");
			if (geometry)
				Util::SetResourceName(geometry.Get(), "GPUParticles::TransmittanceDeltaGS");
			if (pixel)
				Util::SetResourceName(pixel.Get(), "GPUParticles::TransmittanceDeltaPS");
		}
		void CompilePrefix()
		{
			if (prefixCompilationAttempted)
				return;
			prefixCompilationAttempted = true;
			compute.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittancePrefixCS.hlsl", {}, "cs_5_0", "main", &compiledDXBC[3])));
			if (compute)
				Util::SetResourceName(compute.Get(), "GPUParticles::TransmittancePrefixCS");
		}
		bool CompileSurfaceShaders()
		{
			if (!surfaceCompilationAttempted) {
				surfaceCompilationAttempted = true;
				surfaceGeometry.Attach(static_cast<ID3D11GeometryShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceSurfaceGS.hlsl", {}, "gs_5_0", "main")));
				if (surfaceGeometry)
					Util::SetResourceName(surfaceGeometry.Get(), "GPUParticles::TransmittanceSurfaceGS");
				surfacePixel.Attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceSurfacePS.hlsl", {}, "ps_5_0", "main")));
				if (surfacePixel)
					Util::SetResourceName(surfacePixel.Get(), "GPUParticles::TransmittanceSurfacePS");
			}
			return surfaceGeometry && surfacePixel;
		}
		bool CompileSurfaceVertex(SurfaceKind kind)
		{
			const auto index = static_cast<size_t>(kind);
			auto& shader = surfaceVertex[index];
			if (!surfaceVertexAttempted[index]) {
				surfaceVertexAttempted[index] = true;
				constexpr std::array<const char*, 4> defines{ nullptr, "GPUPARTICLES_CROSS_BILLBOARD", "GPUPARTICLES_RIBBON_RENDER", "GPUPARTICLES_L4_MESH" };
				constexpr std::array<const char*, 4> names{ "Billboard", "Cross", "Ribbon", "Mesh" };
				try {
					std::vector<std::pair<const char*, const char*>> variant;
					if (defines[index])
						variant.emplace_back(defines[index], "1");
					shader.Attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceSurfaceVS.hlsl", variant, "vs_5_0", "main")));
					if (shader)
						Util::SetResourceName(shader.Get(), "GPUParticles::TransmittanceSurfaceVS(%s)", names[index]);
				} catch (...) {
					shader.Reset();
				}
			}
			return shader != nullptr;
		}

		static UINT StructuredElements(ID3D11ShaderResourceView* view)
		{
			if (!view)
				return 0;
			D3D11_SHADER_RESOURCE_VIEW_DESC description{};
			view->GetDesc(&description);
			if (description.Format != DXGI_FORMAT_UNKNOWN)
				return 0;
			if (description.ViewDimension == D3D11_SRV_DIMENSION_BUFFER)
				return description.Buffer.NumElements;
			if (description.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX && !description.BufferEx.Flags)
				return description.BufferEx.NumElements;
			return 0;
		}
		const char* SurfacePassInputFailure(ID3D11DeviceContext* context, const Configuration& configuration) const
		{
			if (configuration.layers > MaximumSurfaceLayers)
				return "surface unavailable: exceeds 32 layers per cascade";
			if (surfaceResourceFailed)
				return "surface shared resource/upload failure latched";
			// The pass does not take over engine predication or stream-output state.
			Ptr<ID3D11Predicate> predicate;
			BOOL comparison = FALSE;
			context->GetPredication(&predicate, &comparison);
			if (predicate)
				return "surface unavailable under inherited predication";
			std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> targets{};
			context->SOGetTargets(static_cast<UINT>(targets.size()), targets.data());
			bool streamOutput = false;
			for (auto* target : targets)
				if (target) {
					streamOutput = true;
					target->Release();
				}
			return streamOutput ? "surface unavailable under inherited stream output" : nullptr;
		}
		static void PrepareSurfaceBuffer(ID3D11Device* device, Ptr<ID3D11Buffer>& buffer, UINT bytes, const char* name)
		{
			if (buffer)
				return;
			D3D11_BUFFER_DESC description{};
			description.ByteWidth = bytes;
			description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			description.Usage = D3D11_USAGE_DYNAMIC;
			description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			Check(device->CreateBuffer(&description, nullptr, &buffer));
			Util::SetResourceName(buffer.Get(), name);
		}
		const char* SurfacePacketInputFailure(const SurfaceDraw& draw, const Identity& identity, UINT materials, ID3D11ShaderResourceView* opticalDepth) const
		{
			const auto& control = draw.constants.control;
			// WrapU is the only valid flag. The former opaque bit (1) is invalid even with WrapU set.
			if (static_cast<size_t>(draw.kind) >= surfaceVertex.size() || control.x >= std::min(identity.emitters, materials) ||
				(control.y & ~SurfaceWrapU) != 0 || !control.z || control.w)
				return "surface packet skipped: invalid controls or material SRV";
			const auto& v = draw.views;
			if ((draw.kind != SurfaceKind::Ribbon && !identity.slots) ||
				((draw.kind != SurfaceKind::Ribbon || v[0]) && StructuredElements(v[0]) < std::max(1u, identity.slots)))
				return "surface packet skipped: particle SRV unavailable";
			if ((draw.kind == SurfaceKind::Cross && (!StructuredElements(v[4]) || !StructuredElements(v[5]))) ||
				(draw.kind == SurfaceKind::Ribbon && (!StructuredElements(v[6]) || !StructuredElements(v[7]) || !StructuredElements(v[8]))) ||
				(draw.kind == SurfaceKind::Mesh && std::any_of(v.begin() + 11, v.end(), [](auto* view) { return !StructuredElements(view); })))
				return "surface packet skipped: geometry SRV unavailable";
			if (opticalDepth) {
				D3D11_SHADER_RESOURCE_VIEW_DESC description{};
				opticalDepth->GetDesc(&description);
				const std::array<ID3D11Resource*, 2> outputs{ scratch.Get(), prefix.Get() };
				if (description.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY || Util::D3D11Bindings::AliasesResource(opticalDepth, outputs))
					return "surface packet skipped: optical depth SRV unavailable or aliases output";
			}
			return nullptr;
		}
		bool PrepareSurfaceGeometry(ID3D11Device* device, const SurfaceDraw& draw)
		{
			auto& failed = surfaceGeometryFailed[static_cast<size_t>(draw.kind)];
			if (failed)
				return false;
			try {
				if (draw.kind == SurfaceKind::Cross)
					PrepareSurfaceBuffer(device, crossGeometryBuffer, sizeof(draw.geometry), "GPUParticles::TransmittanceCrossGeometry");
				if (draw.kind == SurfaceKind::Ribbon)
					PrepareSurfaceBuffer(device, ribbonGeometryBuffer, sizeof(RibbonConstants), "GPUParticles::TransmittanceRibbonGeometry");
			} catch (...) {
				failed = true;
			}
			return !failed;
		}
		void PrepareSurfacePackets(ID3D11Device* device, const Input& input, std::vector<PreparedSurface>& packets, const char*& failure)
		{
			const UINT materials = StructuredElements(input.identity.views[1]);
			packets.reserve(input.surfaces.size());
			for (const auto& draw : input.surfaces) {
				auto* opticalDepth = draw.opticalDepthOverride ? draw.opticalDepthOverride : input.identity.views[7];
				if (const auto* issue = SurfacePacketInputFailure(draw, input.identity, materials, opticalDepth)) {
					failure = issue;
					continue;
				}
				if (!CompileSurfaceVertex(draw.kind)) {
					failure = "surface packet skipped: VS failure latched";
					continue;
				}
				if (!PrepareSurfaceGeometry(device, draw)) {
					failure = "surface packet skipped: geometry resource failure latched";
					continue;
				}
				packets.push_back({ &draw, opticalDepth });
			}
		}
		void PrepareSurfaceResources(ID3D11Device* device)
		{
			PrepareSurfaceBuffer(device, surfaceEmitterBuffer, sizeof(SurfaceDraw::emitter), "GPUParticles::TransmittanceSurfaceEmitter");
			PrepareSurfaceBuffer(device, surfaceControlsBuffer, sizeof(SurfaceConstants), "GPUParticles::TransmittanceSurfaceControls");
			if (!surfaceWrapSampler) {
				D3D11_SAMPLER_DESC description{};
				sampler->GetDesc(&description);
				description.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
				Check(device->CreateSamplerState(&description, &surfaceWrapSampler));
				Util::SetResourceName(surfaceWrapSampler.Get(), "GPUParticles::TransmittanceSurfaceWrapU");
			}
		}
		bool UploadSurfacePacket(ID3D11DeviceContext* context, const SurfaceDraw& draw, const DirectX::XMFLOAT3& travel)
		{
			try {
				Upload(context, surfaceEmitterBuffer.Get(), draw.emitter.data(), draw.emitter.size());
				auto controls = draw.constants;
				controls.direction = { travel.x, travel.y, travel.z, 0.f };
				Upload(context, surfaceControlsBuffer.Get(), &controls, sizeof(controls));
				if (draw.kind == SurfaceKind::Cross) {
					Upload(context, crossGeometryBuffer.Get(), &draw.geometry, sizeof(draw.geometry));
				} else if (draw.kind == SurfaceKind::Ribbon) {
					const RibbonConstants ribbon{ draw.geometry, draw.ribbonPublication };
					Upload(context, ribbonGeometryBuffer.Get(), ribbon.data(), sizeof(ribbon));
				}
			} catch (...) {
				return false;
			}
			return true;
		}
		bool DrawSurfaces(ID3D11DeviceContext* context, const Identity& identity, const std::vector<PreparedSurface>& packets,
			const Constants& frame, const DirectX::XMFLOAT3& travel, const char*& failure)
		{
			// Shared upload precedes any surface write; the per-packet uploads below cannot escape.
			Upload(context, frameBuffer.Get(), &frame, sizeof(frame));
			auto* cb = frameBuffer.Get();
			context->GSSetConstantBuffers(3, 1, &cb);
			context->PSSetConstantBuffers(3, 1, &cb);
			context->CSSetConstantBuffers(3, 1, &cb);
			cb = surfaceEmitterBuffer.Get();
			context->VSSetConstantBuffers(0, 1, &cb);
			cb = surfaceControlsBuffer.Get();
			context->VSSetConstantBuffers(4, 1, &cb);
			context->PSSetConstantBuffers(4, 1, &cb);
			context->PSSetShaderResources(1, 1, &identity.views[1]);
			ID3D11SamplerState* sampling[]{ sampler.Get(), surfaceWrapSampler.Get() };
			context->PSSetSamplers(1, 2, sampling);
			context->GSSetShader(surfaceGeometry.Get(), nullptr, 0);
			context->PSSetShader(surfacePixel.Get(), nullptr, 0);
			const float zero[4]{};
			context->ClearRenderTargetView(scratchTarget.Get(), zero);
			auto* target = scratchTarget.Get();
			context->OMSetRenderTargets(1, &target, nullptr);
			bool drew = false;
			for (const auto& packet : packets) {
				const auto& draw = *packet.draw;
				// A failed Map never reaches DrawInstanced; previously drawn packets remain in scratch.
				if (!UploadSurfacePacket(context, draw, travel)) {
					failure = "surface packet skipped: upload failure";
					continue;
				}
				context->PSSetShaderResources(22, 1, &packet.opticalDepth);
				const auto& v = draw.views;
				context->VSSetShaderResources(0, 1, &v[0]);
				context->VSSetShaderResources(19, 1, &draw.instancePoses);
				if (draw.kind == SurfaceKind::Cross) {
					cb = crossGeometryBuffer.Get();
					context->VSSetConstantBuffers(2, 1, &cb);
					context->VSSetShaderResources(4, 2, &v[4]);
				} else if (draw.kind == SurfaceKind::Ribbon) {
					cb = ribbonGeometryBuffer.Get();
					context->VSSetConstantBuffers(3, 1, &cb);
					context->VSSetShaderResources(6, 3, &v[6]);
				} else if (draw.kind == SurfaceKind::Mesh) {
					context->VSSetShaderResources(11, 5, &v[11]);
				}
				const bool mesh = draw.kind == SurfaceKind::Mesh;
				context->IASetPrimitiveTopology(mesh ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
				context->VSSetShader(surfaceVertex[static_cast<size_t>(draw.kind)].Get(), nullptr, 0);
				context->DrawInstanced(mesh ? 3u : 4u, draw.constants.control.z, 0, 0);
				drew = true;
			}
			context->OMSetRenderTargets(0, nullptr, nullptr);
			return drew;
		}
		void AccumulatePrefix(ID3D11DeviceContext* context, const Configuration& configuration)
		{
			auto* delta = scratchView.Get();
			auto* output = prefixOutput.Get();
			context->CSSetShaderResources(0, 1, &delta);
			context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
			context->CSSetShader(compute.Get(), nullptr, 0);
			context->Dispatch((configuration.width + 7) / 8, (configuration.height + 7) / 8, 2);
			ID3D11ShaderResourceView* empty = nullptr;
			context->CSSetShaderResources(0, 1, &empty);
			Bindings::UnbindOutputs(context);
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
			for (auto& shader : surfaceVertex)
				shader.Reset();
			surfaceGeometry.Reset();
			surfacePixel.Reset();
			surfaceVertexAttempted.fill(false);
			surfaceGeometryFailed.fill(false);
			compilationAttempted = prefixCompilationAttempted = surfaceCompilationAttempted = false;
			allocationFailed = surfaceResourceFailed = false;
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
			surfaceEmitterBuffer.Reset();
			surfaceControlsBuffer.Reset();
			crossGeometryBuffer.Reset();
			ribbonGeometryBuffer.Reset();
			surfaceWrapSampler.Reset();
			rangeCapacity = 0;
			ClearShaders();
		}
		/** @brief Last submission reason; may report skipped surface packets even if a field was published. */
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
		/** @brief Submits Volume batches, then one prefix scan for all successfully submitted surface packets. */
		template <class Current>
		bool Produce(ID3D11Device* device, ID3D11DeviceContext* context, const Input& input, const Configuration& configuration, Current&& current)
		{
			Invalidate();
			reason = "invalid inputs";
			std::vector<Range> ranges;
			DirectX::XMFLOAT4 orientation;
			DirectX::XMFLOAT3 travel;
			const bool wantsSurface = !input.surfaces.empty();
			const auto& identity = input.identity;
			if (!device || !context || identity.frame != input.light.frame || identity.slots > MaximumSlots ||
				!identity.views[1] || !ValidateLight(input.light, orientation, wantsSurface ? &travel : nullptr))
				return false;
			const bool volume = BuildRanges(input, ranges);
			if (!volume) {
				// A genuinely empty/disabled Volume set permits surface-only production.
				// Malformed enabled Volume inputs retain the old fail-closed contract.
				if (!wantsSurface || std::any_of(input.metadata.begin(), input.metadata.end(),
						[&](const auto& m) { return !VolumeEmitterDisabled(input, m.slots.z); }))
					return false;
			} else if (!identity.views[0] || !identity.views[2] || !identity.views[3]) {
				return false;
			}
			if (!current())
				return false;
			if (wantsSurface)
				capture.Begin(device, context, input, configuration, ranges, generation, prefixView.Get(), compiledDXBC);
			const char* surfaceFailure = wantsSurface ? SurfacePassInputFailure(context, configuration) : nullptr;
			std::vector<PreparedSurface> surfacePackets;
			if (!volume && surfaceFailure) {
				reason = surfaceFailure;
				return false;
			}
			if (allocationFailed) {
				reason = "resource failure latched";
				return false;
			}
			try {
				if (volume)
					Compile();
				else
					CompilePrefix();
			} catch (...) {
				reason = "shader failure latched";
				return false;
			}
			if (!compute || (volume && (!vertex || !geometry || !pixel))) {
				reason = "shader failure latched";
				return false;
			}
			if (wantsSurface && !surfaceFailure) {
				try {
					if (!CompileSurfaceShaders())
						surfaceFailure = "surface shared GS/PS failure latched";
				} catch (...) {
					surfaceFailure = "surface shared GS/PS failure latched";
				}
				if (!surfaceFailure) {
					try {
						// Check borrowed inputs before a resize could release an aliased old output.
						PrepareSurfacePackets(device, input, surfacePackets, surfaceFailure);
					} catch (...) {
						surfacePackets.clear();
						surfaceFailure = "surface packet preparation failed";
					}
				}
				if (!volume && surfacePackets.empty()) {
					reason = surfaceFailure ? surfaceFailure : "no drawable surface packets";
					return false;
				}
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
			if (!surfacePackets.empty()) {
				try {
					PrepareSurfaceResources(device);
				} catch (...) {
					surfacePackets.clear();
					surfaceResourceFailed = true;
					surfaceFailure = "surface shared resource/upload failure latched";
					if (!volume) {
						reason = surfaceFailure;
						return false;
					}
				}
			}
			if (!wantsSurface)
				capture.Begin(device, context, input, configuration, ranges, generation, prefixView.Get(), compiledDXBC);
			try {
				Bindings saved(context, { scratch.Get(), prefix.Get() }, !surfacePackets.empty());
				if (volume)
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
				const uint32_t volumeSlots = volume ? ranges.back().end : 0;
				for (uint32_t start = 0; start < volumeSlots; start += BatchSlots) {
					if (!current()) {
						reason = "inputs changed during batches";
						capture.AbortProduction(input.identity.frame, reason);
						return false;
					}
					const uint32_t count = std::min(BatchSlots, volumeSlots - start);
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
					AccumulatePrefix(context, configuration);
				}
				if (!surfacePackets.empty()) {
					if (!current()) {
						reason = "inputs changed before surface batch";
						return false;
					}
					Constants surfaceFrame = constants;
					surfaceFrame.batch = { 0, 0, identity.textureColor ? 1u : 0u, identity.slots };
					bool drewSurface = false;
					try {
						drewSurface = DrawSurfaces(context, identity, surfacePackets, surfaceFrame, travel, surfaceFailure);
					} catch (...) {
						// Only the shared frame upload can fail outside the packet boundary; it precedes all draws.
						surfaceResourceFailed = true;
						surfaceFailure = "surface shared resource/upload failure latched";
					}
					if (!current()) {
						reason = "inputs changed during surface batch";
						return false;
					}
					if (drewSurface) {
						AccumulatePrefix(context, configuration);
						constants = surfaceFrame;
					} else if (!volume) {
						reason = surfaceFailure ? surfaceFailure : "no drawable surface packets";
						return false;
					}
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
			reason = surfaceFailure ? surfaceFailure : "submitted";
			return true;
		}
	};
}
