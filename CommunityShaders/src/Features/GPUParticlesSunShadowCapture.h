#pragma once

#include "GPUParticlesSunShadowDraw.h"
#include "Utils/D3D.h"
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <d3d11_1.h>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>

namespace GPUParticlesSunShadow
{
	/** @brief One-shot non-blocking GPU diagnostic for native Mesh sun depth writes and Utility consumption. */
	class Capture
	{
		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;

	public:
		enum class Status
		{
			Idle,
			Pending,
			NotReady,
			Timeout,
			Invalidated,
			Error,
			ProducerNotExecuted,
			ExecutedZeroDelta,
			ExecutedNonzeroDelta
		};

		static constexpr uint32_t TimeoutFrames = 180;
		static constexpr uint32_t Mode0Marker = 0x4D535030u;
		static constexpr uint32_t Mode1Marker = 0x4D535031u;
		static constexpr uint32_t Mode2Marker = 0x4D535032u;

		struct ProbeParams
		{
			DirectX::XMUINT4 config{};
			DirectX::XMUINT4 flags{};
			DirectX::XMFLOAT4 anchorWorld{};
			DirectX::XMFLOAT4 misc{};
		};
		static_assert(sizeof(ProbeParams) == 64);

		struct ProbeOutput
		{
			DirectX::XMUINT4 markers{};
			DirectX::XMUINT4 counts0{};
			DirectX::XMUINT4 counts1{};
			DirectX::XMUINT4 counts2{};
			DirectX::XMUINT4 counts3{};
			DirectX::XMUINT4 counts4{};
			DirectX::XMUINT4 pxBounds{};
			DirectX::XMFLOAT4 worldMin{};
			DirectX::XMFLOAT4 worldMax{};
			DirectX::XMFLOAT4 uvzMin{};
			DirectX::XMFLOAT4 uvzMax{};
			DirectX::XMFLOAT4 clipMin{};
			DirectX::XMFLOAT4 clipMax{};
			DirectX::XMFLOAT4 sampleCenterWS{};
			DirectX::XMFLOAT4 sampleDescUVZ{};
			DirectX::XMFLOAT4 sampleB12AbsClip{};
			DirectX::XMFLOAT4 sampleB12RelClip{};
			DirectX::XMFLOAT4 sampleB12Camera{};
			DirectX::XMUINT4 receiverInfo{};
			DirectX::XMUINT4 receiverCascade{};
			DirectX::XMFLOAT4 receiverDepths{};
			DirectX::XMFLOAT4 receiverOfficialLS{};
			DirectX::XMFLOAT4 receiverDescriptorLS{};
			DirectX::XMFLOAT4 receiverMaskEval{};
			DirectX::XMFLOAT4 anchorOfficialLS{};
			DirectX::XMFLOAT4 anchorStored{};
			DirectX::XMFLOAT4 actualMaskSample{};
			DirectX::XMFLOAT4 actualAnchorMask{};
		};
		static_assert(sizeof(ProbeOutput) == 448);

		struct ProducerSnapshot
		{
			uint32_t cascade = UINT32_MAX;
			uint32_t width = 0, height = 0, mip = 0, slice = 0;
			uint32_t srcSubresource = 0;
			uint32_t draws = 0;
			bool nearClamp = false;
			bool b12Captured = false;
			D3D11_VIEWPORT viewport{};
			D3D11_DEPTH_STENCIL_DESC depthDesc{};
			D3D11_RASTERIZER_DESC nativeRaster{};
			D3D11_RASTERIZER_DESC twoSidedRaster{};
			Projection projection{};
			Packet firstPacket{};
			Views views{};
			Ptr<ID3D11Resource> depthResource;
			DXGI_FORMAT textureFormat = DXGI_FORMAT_UNKNOWN;
			DXGI_FORMAT srvFormat = DXGI_FORMAT_UNKNOWN;
			bool postShadowChecked = false;
			bool postShadowMatched = false;
			float postShadowMaxDiff = 0.0f;
		};

		struct UtilitySnapshot
		{
			bool beforeExecuted = false;
			bool afterExecuted = false;
			bool srvMatchedTarget = false;
			bool copyBeforeUtility = false;
			bool maskCaptured = false;
			uint32_t srvBindPoint = 0;
			uint32_t srvFirstSlice = 0;
			uint32_t srvArraySize = 0;
			uint32_t srvMostDetailedMip = 0;
			uint32_t maskWidth = 0;
			uint32_t maskHeight = 0;
			DXGI_FORMAT maskFormat = DXGI_FORMAT_UNKNOWN;
			std::string skipReason = "NotObserved";
		};

	private:
		class ComputeStateGuard
		{
			ID3D11DeviceContext* context;
			Ptr<ID3D11Predicate> predicate;
			BOOL predValue = FALSE;
			Ptr<ID3D11ComputeShader> shader;
			ID3D11ClassInstance* instances[256]{};
			UINT instanceCount = 256;
			static constexpr std::array<UINT, 6> cbSlots{ 0, 1, 2, 4, 5, 12 };
			std::array<ID3D11Buffer*, cbSlots.size()> cbs{};
			static constexpr std::array<UINT, 9> srvSlots{ 0, 1, 2, 3, 11, 12, 13, 14, 15 };
			std::array<ID3D11ShaderResourceView*, srvSlots.size()> srvs{};
			ID3D11UnorderedAccessView* uav = nullptr;
			std::array<ID3D11SamplerState*, 2> samplers{};

		public:
			explicit ComputeStateGuard(ID3D11DeviceContext* c) : context(c)
			{
				c->GetPredication(&predicate, &predValue);
				c->CSGetShader(&shader, instances, &instanceCount);
				for (size_t i = 0; i < cbSlots.size(); ++i)
					c->CSGetConstantBuffers(cbSlots[i], 1, &cbs[i]);
				for (size_t i = 0; i < srvSlots.size(); ++i)
					c->CSGetShaderResources(srvSlots[i], 1, &srvs[i]);
				c->CSGetUnorderedAccessViews(0, 1, &uav);
				c->CSGetSamplers(0, 2, samplers.data());
				c->SetPredication(nullptr, FALSE);
			}
			~ComputeStateGuard()
			{
				ID3D11ShaderResourceView* emptySrvs[9]{};
				ID3D11UnorderedAccessView* noUav = nullptr;
				for (size_t i = 0; i < srvSlots.size(); ++i)
					context->CSSetShaderResources(srvSlots[i], 1, &emptySrvs[i]);
				context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
				const UINT preserve = UINT(-1);
				context->CSSetUnorderedAccessViews(0, 1, &uav, &preserve);
				for (size_t i = 0; i < srvSlots.size(); ++i)
					context->CSSetShaderResources(srvSlots[i], 1, &srvs[i]);
				for (size_t i = 0; i < cbSlots.size(); ++i)
					context->CSSetConstantBuffers(cbSlots[i], 1, &cbs[i]);
				context->CSSetSamplers(0, 2, samplers.data());
				context->CSSetShader(shader.Get(), instances, instanceCount);
				for (auto* p : cbs) if (p) p->Release();
				for (auto* p : srvs) if (p) p->Release();
				for (UINT i = 0; i < instanceCount; ++i) if (instances[i]) instances[i]->Release();
				if (uav) uav->Release();
				for (auto* s : samplers) if (s) s->Release();
				context->SetPredication(predicate.Get(), predValue);
			}
			ComputeStateGuard(const ComputeStateGuard&) = delete;
			ComputeStateGuard& operator=(const ComputeStateGuard&) = delete;
		};

		Status status = Status::Idle;
		std::string detail;
		HRESULT lastResult = S_OK;
		uint32_t token = 0;
		uint32_t requestedFrame = 0;
		uint32_t captureFrame = 0;
		uint32_t lastPollFrame = UINT32_MAX;
		bool producerCaptured = false;
		bool earlyFinished = false;
		bool lateFinished = false;
		bool submittedForReadback = false;
		bool outputReady = false;
		bool queriesReady = false;
		bool b12Ready = false;
		bool compiled = false;

		ProducerSnapshot producer{};
		UtilitySnapshot utility{};
		ProbeOutput output{};
		D3D11_QUERY_DATA_PIPELINE_STATISTICS pipelineStats{};
		UINT64 occlusionPixels = 0;
		DirectX::XMFLOAT4X4 b12ViewProj{};
		DirectX::XMFLOAT4 b12CameraAdjust{};

		Ptr<ID3D11ComputeShader> mode0CS, mode1CS, mode2CS;
		Ptr<ID3D11Buffer> paramsCB, emitterCB, projCB, drawCB, b12Copy, b12Staging, outputBuf, outputStaging;
		Ptr<ID3D11UnorderedAccessView> outputUAV;
		Ptr<ID3D11SamplerState> linearSampler;
		Ptr<ID3D11Texture2D> depthSnapshot, maskSnapshot;
		Ptr<ID3D11ShaderResourceView> depthSnapshotSRV, maskSnapshotSRV;
		Ptr<ID3D11Query> pipelineQuery, occlusionQuery;

		static DXGI_FORMAT ResolveDepthSRVFormat(DXGI_FORMAT texFmt, DXGI_FORMAT preferred) noexcept
		{
			if (preferred != DXGI_FORMAT_UNKNOWN) return preferred;
			switch (texFmt) {
			case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
			case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
			case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
			case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM;
			default: return texFmt;
			}
		}

		void Check(HRESULT hr, const char* op)
		{
			lastResult = hr;
			if (FAILED(hr)) throw std::runtime_error(op);
		}

		void Fail(const char* op, HRESULT hr = E_FAIL) noexcept
		{
			status = Status::Error;
			detail = op ? op : "unknown error";
			lastResult = hr;
		}

		bool EnsureResources(ID3D11Device* device)
		{
			if (compiled && mode0CS && mode1CS && mode2CS && outputBuf && outputStaging && outputUAV && paramsCB &&
				emitterCB && projCB && drawCB && b12Copy && b12Staging && linearSampler && pipelineQuery && occlusionQuery)
				return true;
			if (compiled) return false;
			compiled = true;
			try {
				const auto compileMode = [](const char* modeStr) -> Ptr<ID3D11ComputeShader> {
					Ptr<ID3D11ComputeShader> cs;
					cs.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
						L"Data\\Shaders\\GPUParticles\\MeshSunShadowProbeCS.hlsl",
						{ { "GPUPARTICLES_MESH_SUN_PROBE_MODE", modeStr } }, "cs_5_0")));
					return cs;
				};
				mode0CS = compileMode("0");
				mode1CS = compileMode("1");
				mode2CS = compileMode("2");
				if (!mode0CS || !mode1CS || !mode2CS) { Fail("MeshSunShadowProbeCS compilation failed"); return false; }
				Util::SetResourceName(mode0CS.Get(), "GPUParticles::MeshSunProbeMode0CS");
				Util::SetResourceName(mode1CS.Get(), "GPUParticles::MeshSunProbeMode1CS");
				Util::SetResourceName(mode2CS.Get(), "GPUParticles::MeshSunProbeMode2CS");

				const auto makeCB = [&](Ptr<ID3D11Buffer>& buf, UINT bytes, D3D11_USAGE usage, UINT cpu, const char* name) {
					D3D11_BUFFER_DESC d{};
					d.ByteWidth = bytes; d.Usage = usage; d.BindFlags = D3D11_BIND_CONSTANT_BUFFER; d.CPUAccessFlags = cpu;
					Check(device->CreateBuffer(&d, nullptr, &buf), name);
					Util::SetResourceName(buf.Get(), "%s", name);
				};
				makeCB(paramsCB, sizeof(ProbeParams), D3D11_USAGE_DEFAULT, 0, "GPUParticles::MeshSunProbeParams");
				makeCB(emitterCB, sizeof(Packet::emitter), D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, "GPUParticles::MeshSunProbeEmitter");
				makeCB(projCB, sizeof(Projection), D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, "GPUParticles::MeshSunProbeProj");
				makeCB(drawCB, sizeof(DrawControl), D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, "GPUParticles::MeshSunProbeDraw");
				makeCB(b12Copy, 720, D3D11_USAGE_DEFAULT, 0, "GPUParticles::MeshSunProbeB12Copy");

				D3D11_BUFFER_DESC sd{};
				sd.ByteWidth = 720; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				Check(device->CreateBuffer(&sd, nullptr, &b12Staging), "create b12 staging");
				Util::SetResourceName(b12Staging.Get(), "GPUParticles::MeshSunProbeB12Staging");

				D3D11_BUFFER_DESC od{};
				od.ByteWidth = sizeof(ProbeOutput); od.Usage = D3D11_USAGE_DEFAULT;
				od.BindFlags = D3D11_BIND_UNORDERED_ACCESS; od.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				od.StructureByteStride = sizeof(ProbeOutput);
				ProbeOutput zero{};
				D3D11_SUBRESOURCE_DATA init{ &zero, 0, 0 };
				Check(device->CreateBuffer(&od, &init, &outputBuf), "create probe output");
				Util::SetResourceName(outputBuf.Get(), "GPUParticles::MeshSunProbeOutput");
				D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
				uavd.Format = DXGI_FORMAT_UNKNOWN; uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; uavd.Buffer.NumElements = 1;
				Check(device->CreateUnorderedAccessView(outputBuf.Get(), &uavd, &outputUAV), "create probe UAV");
				Util::SetResourceName(outputUAV.Get(), "GPUParticles::MeshSunProbeOutputUAV");

				sd.ByteWidth = sizeof(ProbeOutput);
				Check(device->CreateBuffer(&sd, nullptr, &outputStaging), "create probe staging");
				Util::SetResourceName(outputStaging.Get(), "GPUParticles::MeshSunProbeStaging");

				D3D11_SAMPLER_DESC samp{};
				samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
				samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
				samp.MaxLOD = D3D11_FLOAT32_MAX;
				Check(device->CreateSamplerState(&samp, &linearSampler), "create probe sampler");
				Util::SetResourceName(linearSampler.Get(), "GPUParticles::MeshSunProbeSampler");

				D3D11_QUERY_DESC pq{ D3D11_QUERY_PIPELINE_STATISTICS, 0 };
				Check(device->CreateQuery(&pq, &pipelineQuery), "create pipeline query");
				D3D11_QUERY_DESC oq{ D3D11_QUERY_OCCLUSION, 0 };
				Check(device->CreateQuery(&oq, &occlusionQuery), "create occlusion query");
				return true;
			} catch (const std::exception& e) {
				Fail(e.what(), FAILED(lastResult) ? lastResult : E_FAIL);
				return false;
			} catch (...) {
				Fail("probe resource exception");
				return false;
			}
		}

		bool EnsureDepthSnapshot(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT texFmt, DXGI_FORMAT srvFmt)
		{
			const DXGI_FORMAT resolvedSrv = ResolveDepthSRVFormat(texFmt, srvFmt);
			if (depthSnapshot && depthSnapshotSRV && producer.width == width && producer.height == height &&
				producer.textureFormat == texFmt && producer.srvFormat == resolvedSrv)
				return true;
			depthSnapshotSRV.Reset();
			depthSnapshot.Reset();
			D3D11_TEXTURE2D_DESC d{};
			d.Width = width; d.Height = height; d.MipLevels = 1; d.ArraySize = 3;
			d.Format = texFmt; d.SampleDesc = { 1, 0 }; d.Usage = D3D11_USAGE_DEFAULT;
			d.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
			Check(device->CreateTexture2D(&d, nullptr, &depthSnapshot), "create depth snapshot");
			Util::SetResourceName(depthSnapshot.Get(), "GPUParticles::MeshSunDiagSnapshot");
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = resolvedSrv; srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
			srv.Texture2DArray = { 0, 1, 0, 3 };
			Check(device->CreateShaderResourceView(depthSnapshot.Get(), &srv, &depthSnapshotSRV), "create depth snapshot SRV");
			Util::SetResourceName(depthSnapshotSRV.Get(), "GPUParticles::MeshSunDiagSnapshotSRV");
			return true;
		}

		bool EnsureMaskSnapshot(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT fmt)
		{
			if (maskSnapshot && maskSnapshotSRV && utility.maskWidth == width && utility.maskHeight == height &&
				utility.maskFormat == fmt)
				return true;
			maskSnapshotSRV.Reset();
			maskSnapshot.Reset();
			D3D11_TEXTURE2D_DESC d{};
			d.Width = width; d.Height = height; d.MipLevels = 1; d.ArraySize = 1;
			d.Format = fmt; d.SampleDesc = { 1, 0 }; d.Usage = D3D11_USAGE_DEFAULT;
			d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			Check(device->CreateTexture2D(&d, nullptr, &maskSnapshot), "create mask snapshot");
			Util::SetResourceName(maskSnapshot.Get(), "GPUParticles::MeshSunMaskSnapshot");
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = fmt; srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srv.Texture2D = { 0, 1 };
			Check(device->CreateShaderResourceView(maskSnapshot.Get(), &srv, &maskSnapshotSRV), "create mask snapshot SRV");
			Util::SetResourceName(maskSnapshotSRV.Get(), "GPUParticles::MeshSunMaskSnapshotSRV");
			return true;
		}

	public:
		bool InFlight() const noexcept { return status == Status::Pending || status == Status::NotReady; }
		Status GetStatus() const noexcept { return status; }
		uint32_t CaptureFrame() const noexcept { return captureFrame; }
		const ProbeOutput& Output() const noexcept { return output; }
		const ProducerSnapshot& Producer() const noexcept { return producer; }
		const UtilitySnapshot& Utility() const noexcept { return utility; }
		const D3D11_QUERY_DATA_PIPELINE_STATISTICS& PipelineStats() const noexcept { return pipelineStats; }
		UINT64 OcclusionPixels() const noexcept { return occlusionPixels; }

		bool Request(uint32_t frame) noexcept
		{
			if (InFlight()) return false;
			const uint32_t next = (token + 1u) ? (token + 1u) : 1u;
			// Preserve compiled shaders/buffers across one-shot requests.
			status = Status::Pending;
			detail.clear();
			lastResult = S_OK;
			token = next;
			requestedFrame = frame;
			captureFrame = 0;
			lastPollFrame = UINT32_MAX;
			producerCaptured = false;
			earlyFinished = false;
			lateFinished = false;
			submittedForReadback = false;
			outputReady = false;
			queriesReady = false;
			b12Ready = false;
			producer = {};
			utility = {};
			output = {};
			pipelineStats = {};
			occlusionPixels = 0;
			b12ViewProj = {};
			b12CameraAdjust = {};
			return true;
		}

		void Invalidate(const char* why) noexcept
		{
			if (status != Status::Idle) {
				status = Status::Invalidated;
				detail = why ? why : "invalidated";
			}
		}

		bool ShouldCaptureCascade(uint32_t frame, uint32_t cascade) const noexcept
		{
			return status == Status::Pending && !producerCaptured && (captureFrame == 0 || captureFrame == frame) && cascade < 2;
		}

		void BeginProducerCascade(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t frame, uint32_t cascade,
			ID3D11Resource* depthResource, UINT srcSubresource, UINT width, UINT height, UINT mip, UINT slice,
			DXGI_FORMAT texFmt, DXGI_FORMAT srvFmt, const D3D11_VIEWPORT& viewport, bool nearClamp,
			const Projection& projection, const Packet& firstPacket, const Views& views,
			ID3D11RasterizerState* nativeRaster, ID3D11RasterizerState* twoSidedRaster) noexcept
		{
			if (!ShouldCaptureCascade(frame, cascade) || !device || !context || !depthResource) return;
			try {
				if (!EnsureResources(device)) return;
				if (!EnsureDepthSnapshot(device, width, height, texFmt, srvFmt)) return;
				captureFrame = frame;
				status = Status::NotReady;
				producer.cascade = cascade;
				producer.width = width;
				producer.height = height;
				producer.mip = mip;
				producer.slice = slice;
				producer.srcSubresource = srcSubresource;
				producer.nearClamp = nearClamp;
				producer.viewport = viewport;
				producer.projection = projection;
				producer.firstPacket = firstPacket;
				producer.views = views;
				producer.depthResource = depthResource;
				producer.textureFormat = texFmt;
				producer.srvFormat = ResolveDepthSRVFormat(texFmt, srvFmt);
				if (nativeRaster) nativeRaster->GetDesc(&producer.nativeRaster);
				if (twoSidedRaster) twoSidedRaster->GetDesc(&producer.twoSidedRaster);

				Ptr<ID3D11DepthStencilState> dsState;
				UINT dsRef = 0;
				context->OMGetDepthStencilState(&dsState, &dsRef);
				if (dsState) dsState->GetDesc(&producer.depthDesc);

				// Whole-subresource copy into slice 0 (beforeDraw) on D3D11_BIND_DEPTH_STENCIL texture.
				context->CopySubresourceRegion(depthSnapshot.Get(), D3D11CalcSubresource(0, 0, 1), 0, 0, 0,
					depthResource, srcSubresource, nullptr);

				Ptr<ID3D11Buffer> vsB12;
				context->VSGetConstantBuffers(12, 1, &vsB12);
				if (vsB12) {
					D3D11_BUFFER_DESC bd{};
					vsB12->GetDesc(&bd);
					if (bd.ByteWidth >= 720) {
						const D3D11_BOX box{ 0, 0, 0, 720, 1, 1 };
						context->CopySubresourceRegion(b12Copy.Get(), 0, 0, 0, 0, vsB12.Get(), 0, &box);
						producer.b12Captured = true;
					}
				}

				context->Begin(pipelineQuery.Get());
				context->Begin(occlusionQuery.Get());
			} catch (const std::exception& e) {
				Fail(e.what(), FAILED(lastResult) ? lastResult : E_FAIL);
			} catch (...) {
				Fail("BeginProducerCascade exception");
			}
		}

		void EndProducerCascade(ID3D11DeviceContext* context, uint32_t draws) noexcept
		{
			if (!InFlight() || producerCaptured || producer.cascade == UINT32_MAX || !context) return;
			try {
				context->End(occlusionQuery.Get());
				context->End(pipelineQuery.Get());
				producer.draws = draws;
				if (draws > 0 && depthSnapshot && producer.depthResource) {
					context->CopySubresourceRegion(depthSnapshot.Get(), D3D11CalcSubresource(0, 1, 1), 0, 0, 0,
						producer.depthResource.Get(), producer.srcSubresource, nullptr);
				}
				producerCaptured = true;
			} catch (...) {
				Fail("EndProducerCascade exception");
			}
		}

		void RunProducerAudit(ID3D11DeviceContext* context, uint32_t frame, const DirectX::XMFLOAT4X4* postShadowProj) noexcept
		{
			if (!InFlight() || earlyFinished || !producerCaptured || frame != captureFrame || !context || !mode0CS) return;
			earlyFinished = true;
			try {
				if (postShadowProj) {
					producer.postShadowChecked = true;
					const float* a = &producer.projection.fromWorld._11;
					const float* b = &postShadowProj->_11;
					float maxDiff = 0.0f;
					for (int i = 0; i < 16; ++i)
						maxDiff = std::max(maxDiff, std::abs(a[i] - b[i]));
					producer.postShadowMaxDiff = maxDiff;
					producer.postShadowMatched = maxDiff <= 1e-6f;
				}
				if (std::any_of(producer.views.begin(), producer.views.end(), [](auto* v) { return !v; })) {
					Fail("producer SRV view missing at audit");
					return;
				}
				ProbeParams params{};
				params.config = { token, producer.width, producer.height, producer.cascade };
				params.flags = { 4096u, 0u, 0u, 0u };
				params.misc = { 0.0f, producer.b12Captured ? 1.0f : 0.0f, 0.0f, 0.0f };
				context->UpdateSubresource(paramsCB.Get(), 0, nullptr, &params, 0, 0);
				if (!Upload(context, emitterCB.Get(), producer.firstPacket.emitter.data(), producer.firstPacket.emitter.size()) ||
					!Upload(context, projCB.Get(), &producer.projection, sizeof(producer.projection)) ||
					!Upload(context, drawCB.Get(), &producer.firstPacket.draw, sizeof(producer.firstPacket.draw))) {
					Fail("upload producer audit CBs failed");
					return;
				}

				ComputeStateGuard guard(context);
				ID3D11Buffer* cbs[]{ emitterCB.Get(), projCB.Get(), drawCB.Get(), paramsCB.Get(), b12Copy.Get() };
				context->CSSetConstantBuffers(0, 1, &cbs[0]);
				context->CSSetConstantBuffers(1, 1, &cbs[1]);
				context->CSSetConstantBuffers(4, 1, &cbs[2]);
				context->CSSetConstantBuffers(5, 1, &cbs[3]);
				if (producer.b12Captured) context->CSSetConstantBuffers(12, 1, &cbs[4]);
				context->CSSetShaderResources(0, 1, &producer.views[0]);
				ID3D11ShaderResourceView* snapSrv = depthSnapshotSRV.Get();
				context->CSSetShaderResources(1, 1, &snapSrv);
				context->CSSetShaderResources(11, 5, producer.views.data() + 1);
				ID3D11UnorderedAccessView* uav = outputUAV.Get();
				context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
				context->CSSetShader(mode0CS.Get(), nullptr, 0);
				context->Dispatch(1, 1, 1);
			} catch (const std::exception& e) {
				Fail(e.what());
			} catch (...) {
				Fail("RunProducerAudit exception");
			}
		}

		void BeforeUtilityDraw(ID3D11DeviceContext* context, uint32_t frame, uint32_t srvSlot,
			ID3D11ShaderResourceView* mainShadowSRV, ID3D11ShaderResourceView* sceneDepthSRV,
			ID3D11Buffer* b0, ID3D11Buffer* b2, ID3D11Buffer* b12,
			bool anchorEnabled, const DirectX::XMFLOAT3& anchorWorld,
			uint32_t expectedMaskWidth, uint32_t expectedMaskHeight) noexcept
		{
			if (!InFlight() || !earlyFinished || utility.beforeExecuted || frame != captureFrame || !context || !mode1CS) return;
			utility.srvBindPoint = srvSlot;
			if (!mainShadowSRV || !sceneDepthSRV || !b0 || !b2 || !b12) {
				utility.skipReason = "MissingUtilityBindings";
				return;
			}
			try {
				D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
				mainShadowSRV->GetDesc(&srvDesc);
				if (srvDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY) {
					utility.skipReason = "UtilitySRVNotArray";
					return;
				}
				utility.srvFirstSlice = srvDesc.Texture2DArray.FirstArraySlice;
				utility.srvArraySize = srvDesc.Texture2DArray.ArraySize;
				utility.srvMostDetailedMip = srvDesc.Texture2DArray.MostDetailedMip;

				Ptr<ID3D11Resource> srvRes;
				mainShadowSRV->GetResource(&srvRes);
				utility.srvMatchedTarget = (srvRes.Get() == producer.depthResource.Get()) &&
					(utility.srvMostDetailedMip == producer.mip) &&
					(producer.cascade < utility.srvArraySize) &&
					(utility.srvFirstSlice + producer.cascade == producer.slice);

				Ptr<ID3D11Texture2D> srvTex;
				if (SUCCEEDED(srvRes.As(&srvTex))) {
					D3D11_TEXTURE2D_DESC td{};
					srvTex->GetDesc(&td);
					const UINT sw = std::max(1u, td.Width >> utility.srvMostDetailedMip);
					const UINT sh = std::max(1u, td.Height >> utility.srvMostDetailedMip);
					const UINT targetSlice = utility.srvFirstSlice + producer.cascade;
					if (sw == producer.width && sh == producer.height && targetSlice < td.ArraySize && td.SampleDesc.Count == 1) {
						const UINT srcSub = D3D11CalcSubresource(utility.srvMostDetailedMip, targetSlice, td.MipLevels);
						context->CopySubresourceRegion(depthSnapshot.Get(), D3D11CalcSubresource(0, 2, 1), 0, 0, 0,
							srvRes.Get(), srcSub, nullptr);
						utility.copyBeforeUtility = true;
					}
				}
				if (!utility.copyBeforeUtility) {
					utility.skipReason = "UtilitySRVMismatchSizeOrFormat";
					return;
				}

				ProbeParams params{};
				params.config = { token, producer.width, producer.height, producer.cascade };
				params.flags = { 4096u, anchorEnabled ? 1u : 0u, expectedMaskWidth, expectedMaskHeight };
				params.anchorWorld = { anchorWorld.x, anchorWorld.y, anchorWorld.z, 1.0f };
				params.misc = { 0.0f, 1.0f, 0.0f, 0.0f };
				context->UpdateSubresource(paramsCB.Get(), 0, nullptr, &params, 0, 0);
				if (!Upload(context, projCB.Get(), &producer.projection, sizeof(producer.projection))) {
					Fail("upload Utility audit projCB failed");
					return;
				}

				ComputeStateGuard guard(context);
				ID3D11Buffer* cbs[]{ b0, projCB.Get(), b2, paramsCB.Get(), b12 };
				context->CSSetConstantBuffers(0, 1, &cbs[0]);
				context->CSSetConstantBuffers(1, 1, &cbs[1]);
				context->CSSetConstantBuffers(2, 1, &cbs[2]);
				context->CSSetConstantBuffers(5, 1, &cbs[3]);
				context->CSSetConstantBuffers(12, 1, &cbs[4]);
				ID3D11ShaderResourceView* snapSrv = depthSnapshotSRV.Get();
				context->CSSetShaderResources(1, 1, &snapSrv);
				context->CSSetShaderResources(2, 1, &sceneDepthSRV);
				ID3D11SamplerState* samp = linearSampler.Get();
				context->CSSetSamplers(0, 1, &samp);
				ID3D11UnorderedAccessView* uav = outputUAV.Get();
				context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
				context->CSSetShader(mode1CS.Get(), nullptr, 0);
				context->Dispatch(1, 1, 1);

				utility.beforeExecuted = true;
				utility.skipReason = "Observed";
			} catch (const std::exception& e) {
				Fail(e.what());
			} catch (...) {
				Fail("BeforeUtilityDraw exception");
			}
		}

		void AfterUtilityDraw(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t frame) noexcept
		{
			if (!InFlight() || !utility.beforeExecuted || utility.afterExecuted || frame != captureFrame || !device || !context) return;
			utility.afterExecuted = true;
			try {
				Ptr<ID3D11RenderTargetView> rtv0;
				context->OMGetRenderTargets(1, &rtv0, nullptr);
				if (!rtv0) return;
				Ptr<ID3D11Resource> res;
				rtv0->GetResource(&res);
				Ptr<ID3D11Texture2D> tex;
				if (FAILED(res.As(&tex))) return;
				D3D11_TEXTURE2D_DESC td{};
				tex->GetDesc(&td);
				if (td.SampleDesc.Count != 1 || td.ArraySize != 1) return;
				if (!EnsureMaskSnapshot(device, td.Width, td.Height, td.Format)) return;
				utility.maskWidth = td.Width;
				utility.maskHeight = td.Height;
				utility.maskFormat = td.Format;
				context->CopyResource(maskSnapshot.Get(), tex.Get());
				utility.maskCaptured = true;
			} catch (...) {
				utility.maskCaptured = false;
			}
		}

		void FinishLateAndSubmitReadback(ID3D11DeviceContext* context, uint32_t frame) noexcept
		{
			if (!InFlight() || submittedForReadback || lateFinished || frame != captureFrame || !context) return;
			lateFinished = true;
			try {
				if (!earlyFinished) {
					// Producer never executed this frame; still mark complete if it was requested earlier?
					// Wait: if producerCaptured is false, nothing ran yet — wait until timeout or a valid frame!
					if (!producerCaptured) {
						lateFinished = false;
						return;
					}
				}
				if (utility.maskCaptured && mode2CS && maskSnapshotSRV) {
					ProbeParams params{};
					params.config = { token, producer.width, producer.height, producer.cascade };
					params.flags = { 4096u, 0u, utility.maskWidth, utility.maskHeight };
					params.misc = { 1.0f, 0.0f, 0.0f, 0.0f };
					context->UpdateSubresource(paramsCB.Get(), 0, nullptr, &params, 0, 0);
					ComputeStateGuard guard(context);
					ID3D11Buffer* cb = paramsCB.Get();
					context->CSSetConstantBuffers(5, 1, &cb);
					ID3D11ShaderResourceView* ms = maskSnapshotSRV.Get();
					context->CSSetShaderResources(3, 1, &ms);
					ID3D11UnorderedAccessView* uav = outputUAV.Get();
					context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
					context->CSSetShader(mode2CS.Get(), nullptr, 0);
					context->Dispatch(1, 1, 1);
				}
				context->CopyResource(outputStaging.Get(), outputBuf.Get());
				if (producer.b12Captured) context->CopyResource(b12Staging.Get(), b12Copy.Get());
				submittedForReadback = true;
			} catch (...) {
				Fail("FinishLateAndSubmitReadback exception");
			}
		}

		void Poll(ID3D11DeviceContext* context, uint32_t frame) noexcept
		{
			if (!InFlight() || frame == lastPollFrame) return;
			lastPollFrame = frame;
			if (uint32_t(frame - requestedFrame) > TimeoutFrames) {
				status = Status::Timeout;
				detail = "finite frame poll limit reached";
				return;
			}
			if (!context || !submittedForReadback || frame == captureFrame) return;
			try {
				if (!queriesReady) {
					const HRESULT hp = context->GetData(pipelineQuery.Get(), &pipelineStats, sizeof(pipelineStats), D3D11_ASYNC_GETDATA_DONOTFLUSH);
					if (hp == S_FALSE) return;
					if (FAILED(hp)) { Fail("pipeline query GetData failed", hp); return; }
					const HRESULT ho = context->GetData(occlusionQuery.Get(), &occlusionPixels, sizeof(occlusionPixels), D3D11_ASYNC_GETDATA_DONOTFLUSH);
					if (ho == S_FALSE) return;
					if (FAILED(ho)) { Fail("occlusion query GetData failed", ho); return; }
					queriesReady = true;
				}
				if (!outputReady) {
					D3D11_MAPPED_SUBRESOURCE mapped{};
					const HRESULT hr = context->Map(outputStaging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
					if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
					if (FAILED(hr)) { Fail("output staging Map failed", hr); return; }
					std::memcpy(&output, mapped.pData, sizeof(output));
					context->Unmap(outputStaging.Get(), 0);
					outputReady = true;
				}
				if (producer.b12Captured && !b12Ready) {
					D3D11_MAPPED_SUBRESOURCE mapped{};
					const HRESULT hr = context->Map(b12Staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
					if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
					if (FAILED(hr)) { Fail("b12 staging Map failed", hr); return; }
					const auto* bytes = static_cast<const std::byte*>(mapped.pData);
					std::memcpy(&b12ViewProj, bytes + 128, sizeof(b12ViewProj));
					std::memcpy(&b12CameraAdjust, bytes + 640, sizeof(b12CameraAdjust));
					context->Unmap(b12Staging.Get(), 0);
					b12Ready = true;
				}

				if (output.markers.x != Mode0Marker || output.markers.w != token) {
					status = Status::ProducerNotExecuted;
					detail = "mode0 completion marker missing";
					return;
				}
				status = output.counts3.x > 0 ? Status::ExecutedNonzeroDelta : Status::ExecutedZeroDelta;
			} catch (const std::exception& e) {
				Fail(e.what());
			} catch (...) {
				Fail("Poll exception");
			}
		}

		static const char* StatusName(Status s) noexcept
		{
			switch (s) {
			case Status::Idle: return "Idle";
			case Status::Pending: return "Pending";
			case Status::NotReady: return "NotReady";
			case Status::Timeout: return "Timeout";
			case Status::Invalidated: return "Invalidated";
			case Status::Error: return "Error";
			case Status::ProducerNotExecuted: return "ProducerNotExecuted";
			case Status::ExecutedZeroDelta: return "ExecutedZeroDelta";
			case Status::ExecutedNonzeroDelta: return "ExecutedNonzeroDelta";
			}
			return "Unknown";
		}

		std::string Report() const
		{
			std::ostringstream out;
			out << std::fixed << std::setprecision(6);
			out << "GPUParticles 1-25-2 MESH-SUN-PROBE\n";
			out << "status=" << StatusName(status) << " token=" << token << " requestedFrame=" << requestedFrame
				<< " captureFrame=" << captureFrame << " HRESULT=0x" << std::hex << uint32_t(lastResult) << std::dec
				<< " detail=" << (detail.empty() ? "none" : detail) << "\n";
			if (status == Status::Idle || status == Status::Pending) return out.str();

			out << "producerCaptured=" << (producerCaptured ? 1 : 0)
				<< " earlyFinished=" << (earlyFinished ? 1 : 0)
				<< " lateFinished=" << (lateFinished ? 1 : 0)
				<< " cascade=" << producer.cascade
				<< " target=" << producer.width << "x" << producer.height << " mip=" << producer.mip << " slice=" << producer.slice
				<< " draws=" << producer.draws << " instances=" << producer.firstPacket.draw.control.x
				<< " nearClamp=" << (producer.nearClamp ? 1 : 0) << "\n";
			out << "pipelineQuery VSInvocations=" << pipelineStats.VSInvocations
				<< " IAPrimitives=" << pipelineStats.IAPrimitives
				<< " CInvocations=" << pipelineStats.CInvocations
				<< " CPrimitives=" << pipelineStats.CPrimitives
				<< " PSInvocations=" << pipelineStats.PSInvocations
				<< " occlusionPixels=" << occlusionPixels << "\n";
			out << "depthState DepthEnable=" << producer.depthDesc.DepthEnable
				<< " WriteMask=" << producer.depthDesc.DepthWriteMask
				<< " DepthFunc=" << producer.depthDesc.DepthFunc
				<< " StencilEnable=" << producer.depthDesc.StencilEnable << "\n";
			out << "raster native(Cull=" << producer.nativeRaster.CullMode << ",Bias=" << producer.nativeRaster.DepthBias
				<< ",Slope=" << producer.nativeRaster.SlopeScaledDepthBias << ",Clip=" << producer.nativeRaster.DepthClipEnable
				<< ") twoSided(Cull=" << producer.twoSidedRaster.CullMode << ",Scissor=" << producer.twoSidedRaster.ScissorEnable << ")\n";
			out << "viewport=(" << producer.viewport.TopLeftX << "," << producer.viewport.TopLeftY << ","
				<< producer.viewport.Width << "," << producer.viewport.Height << ") depth=["
				<< producer.viewport.MinDepth << "," << producer.viewport.MaxDepth << "]\n";
			out << "postShadowChecked=" << (producer.postShadowChecked ? 1 : 0)
				<< " postShadowMatched=" << (producer.postShadowMatched ? 1 : 0)
				<< " postShadowMaxDiff=" << producer.postShadowMaxDiff << "\n";

			if (output.markers.x == Mode0Marker) {
				out << "mode0 markers=0x" << std::hex << output.markers.x << "/0x" << output.markers.y << "/0x" << output.markers.z << std::dec
					<< " alive=" << output.counts0.x << " validPub=" << output.counts0.y
					<< " validState=" << output.counts0.z << " validTri=" << output.counts0.w
					<< " truncated=" << output.counts2.y << "\n";
				out << "clip survived=" << output.counts1.x << " rejected=" << output.counts1.y
					<< " rejXY=" << output.counts1.z << " rejNear=" << output.counts1.w << " rejFar=" << output.counts2.x << "\n";
				out << "worldAABB=(" << output.worldMin.x << "," << output.worldMin.y << "," << output.worldMin.z << ")..("
					<< output.worldMax.x << "," << output.worldMax.y << "," << output.worldMax.z << ") winZ=["
					<< output.worldMin.w << "," << output.worldMax.w << "]\n";
				out << "clipAABB=(" << output.clipMin.x << "," << output.clipMin.y << "," << output.clipMin.z << ")..("
					<< output.clipMax.x << "," << output.clipMax.y << "," << output.clipMax.z << ")\n";
				out << "pxBounds=(" << output.pxBounds.x << "," << output.pxBounds.y << ")..("
					<< output.pxBounds.z << "," << output.pxBounds.w << ")\n";
				out << "depthDelta aabbVisited=" << output.counts2.z << " aabbChanged=" << output.counts2.w
					<< " aabbCloser=" << output.counts3.x << " aabbBlockedByNative=" << output.counts3.y
					<< " minBefore=" << output.uvzMin.w << " minAfter=" << output.uvzMax.w
					<< " maxDrop=" << output.clipMin.w
					<< " witness=(" << output.counts4.y << "," << output.counts4.z << " "
					<< output.clipMax.w << "->" << output.sampleCenterWS.w << ")\n";
				out << "mapStrided sampled=" << output.counts3.z << " changed=" << output.counts3.w
					<< " closer=" << output.counts4.x << "\n";
				out << "sampleCenterWS=(" << output.sampleCenterWS.x << "," << output.sampleCenterWS.y << "," << output.sampleCenterWS.z << ")"
					<< " descUVZ=(" << output.sampleDescUVZ.x << "," << output.sampleDescUVZ.y << "," << output.sampleDescUVZ.z << ") valid=" << output.sampleDescUVZ.w << "\n";
				if (producer.b12Captured) {
					out << "b12Camera=(" << output.sampleB12Camera.x << "," << output.sampleB12Camera.y << "," << output.sampleB12Camera.z << ")"
						<< " b12AbsClip=(" << output.sampleB12AbsClip.x << "," << output.sampleB12AbsClip.y << "," << output.sampleB12AbsClip.z << "," << output.sampleB12AbsClip.w << ")"
						<< " b12RelClip=(" << output.sampleB12RelClip.x << "," << output.sampleB12RelClip.y << "," << output.sampleB12RelClip.z << "," << output.sampleB12RelClip.w << ")\n";
				}
			} else {
				out << "mode0=NotExecuted\n";
			}

			out << "utilityStage=" << (utility.beforeExecuted ? "Executed" : "NotExecuted")
				<< " skipReason=" << utility.skipReason
				<< " srvSlot=" << utility.srvBindPoint << " srvMatched=" << (utility.srvMatchedTarget ? 1 : 0)
				<< " firstSlice=" << utility.srvFirstSlice << " arraySize=" << utility.srvArraySize << " mip=" << utility.srvMostDetailedMip
				<< " maskCaptured=" << (utility.maskCaptured ? 1 : 0) << " maskSize=" << utility.maskWidth << "x" << utility.maskHeight << "\n";
			if (output.markers.y == Mode1Marker) {
				out << "utilityAudit overwrittenBeforeUtility=" << output.counts4.w
					<< " witnessAtUtility=" << output.receiverMaskEval.w << "\n";
				out << "screenReceiver found=" << output.receiverInfo.x << " inWrittenFootprint=" << output.receiverInfo.y
					<< " px=(" << output.receiverInfo.z << "," << output.receiverInfo.w << ") cascade=" << output.receiverCascade.x
					<< " sceneDepth=" << output.receiverDepths.x
					<< " stored(bef/aft/utl)=" << output.receiverDepths.y << "/" << output.receiverDepths.z << "/" << output.receiverDepths.w << "\n";
				out << "receiverLS official=(" << output.receiverOfficialLS.x << "," << output.receiverOfficialLS.y << "," << output.receiverOfficialLS.z
					<< ") bias=" << output.receiverOfficialLS.w << " cmpVal=" << output.receiverDescriptorLS.w
					<< " desc=(" << output.receiverDescriptorLS.x << "," << output.receiverDescriptorLS.y << "," << output.receiverDescriptorLS.z << ")\n";
				out << "receiverEval cmpVis=" << output.receiverMaskEval.x << " fade=" << output.receiverMaskEval.y
					<< " expectedMask=" << output.receiverMaskEval.z
					<< " actualMask=(" << output.actualMaskSample.x << "," << output.actualMaskSample.y << ","
					<< output.actualMaskSample.z << "," << output.actualMaskSample.w << ") mode2="
					<< (output.markers.z == Mode2Marker ? 1 : 0) << "\n";
			}
			return out.str();
		}
	};
}
