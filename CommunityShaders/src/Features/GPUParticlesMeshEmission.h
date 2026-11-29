#pragma once

#include "GPUParticlesMeshAsset.h"
#include "Utils/D3D.h"
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <d3d11.h>
#include <memory>
#include <vector>
#include <winrt/base.h>

namespace GPUParticlesMeshEmission
{
	static constexpr uint32_t kMaxTriangles = 65536u;
	static constexpr uint32_t kBlockSize = 256u;
	static constexpr uint32_t kMaxBlocks = (kMaxTriangles + kBlockSize - 1u) / kBlockSize;
	static constexpr uint32_t kSmoothHashBuckets = 32768u;

	struct alignas(16) ScanCB
	{
		uint32_t triangleCount = 0;
		uint32_t blockCount = 0;
		float smoothCellSize = 0.0f;
		uint32_t pad1 = 0;
	};
	static_assert(sizeof(ScanCB) == 16);

	struct alignas(16) EmitCB
	{
		uint32_t triangleCount = 0;
		uint32_t flags = 0; // bit0=active, bit1=useSurfaceNormal, bit2=applyTransform
		float normalSmooth = 1.0f;
		float normalSmoothRadius = 8.0f;
		DirectX::XMFLOAT4X4 transform{};
	};
	static_assert(sizeof(EmitCB) == 80);

	struct Surface
	{
		winrt::com_ptr<ID3D11Buffer> verticesBuf;
		winrt::com_ptr<ID3D11Buffer> cdfBuf;
		winrt::com_ptr<ID3D11Buffer> smoothHashKeysBuf;
		winrt::com_ptr<ID3D11Buffer> smoothHashAccumBuf;
		winrt::com_ptr<ID3D11ShaderResourceView> verticesSRV;
		winrt::com_ptr<ID3D11ShaderResourceView> cdfSRV;
		winrt::com_ptr<ID3D11UnorderedAccessView> cdfUAV;
		winrt::com_ptr<ID3D11ShaderResourceView> smoothHashKeysSRV;
		winrt::com_ptr<ID3D11UnorderedAccessView> smoothHashKeysUAV;
		winrt::com_ptr<ID3D11ShaderResourceView> smoothHashAccumSRV;
		winrt::com_ptr<ID3D11UnorderedAccessView> smoothHashAccumUAV;
		uint32_t triangleCount = 0;
		uint64_t generation = 0;
		float builtSmoothRadius = 0.0f;
		bool hasSmoothField = false;
		std::array<winrt::com_ptr<ID3D11Buffer>, 2> areaStagingBuf;
		std::array<bool, 2> areaStagingPending{ false, false };
		uint32_t areaStagingWriteIdx = 0;
		float cachedTotalArea = 0.0f;
		bool hasCachedArea = false;
	};

	class Runtime
	{
	public:
		bool EnsureShaders()
		{
			if (areaCS && scanBlocksCS && addOffsetsCS && smoothAccumCS)
				return true;
			if (compilationAttempted)
				return false;
			compilationAttempted = true;
			areaCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
				L"Data\\Shaders\\GPUParticles\\MeshEmissionAreaCS.hlsl", {}, "cs_5_0", "main")));
			scanBlocksCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
				L"Data\\Shaders\\GPUParticles\\MeshEmissionScanCS.hlsl", {}, "cs_5_0", "ScanBlocks")));
			addOffsetsCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
				L"Data\\Shaders\\GPUParticles\\MeshEmissionScanCS.hlsl", {}, "cs_5_0", "AddBlockOffsets")));
			smoothAccumCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
				L"Data\\Shaders\\GPUParticles\\MeshEmissionSmoothCS.hlsl", {}, "cs_5_0", "AccumulateNormals")));
			if (areaCS) Util::SetResourceName(areaCS.get(), "GPUParticles::MeshEmissionAreaCS");
			if (scanBlocksCS) Util::SetResourceName(scanBlocksCS.get(), "GPUParticles::MeshEmissionScanBlocksCS");
			if (addOffsetsCS) Util::SetResourceName(addOffsetsCS.get(), "GPUParticles::MeshEmissionAddOffsetsCS");
			if (smoothAccumCS) Util::SetResourceName(smoothAccumCS.get(), "GPUParticles::MeshEmissionSmoothAccumCS");
			if (!areaCS || !scanBlocksCS || !addOffsetsCS || !smoothAccumCS) {
				logger::warn("[GPU Particles] Mesh emission area/scan/smooth shaders unavailable");
				return false;
			}
			return true;
		}

		static constexpr uint32_t CaptureVariantIndex(bool skinned, bool msn, bool vc)
		{
			return skinned ? (1u + (msn ? 2u : 0u) + (vc ? 1u : 0u)) : 0u;
		}

		bool EnsureCaptureShaders(ID3D11Device* device)
		{
			if (captureVS[0] && captureSO[0] && captureVS[1] && captureSO[1] &&
				captureVS[2] && captureSO[2] && captureVS[3] && captureSO[3] &&
				captureVS[4] && captureSO[4])
				return true;
			if (captureCompilationAttempted || !device)
				return false;
			captureCompilationAttempted = true;

			const D3D11_SO_DECLARATION_ENTRY soDecl{ 0, "POSITION", 0, 0, 3, 0 };
			const UINT stride = 12u;
			struct VariantSpec
			{
				const char* vsName;
				const char* soName;
				std::vector<std::pair<const char*, const char*>> defines;
			};
			const VariantSpec specs[5]{
				{ "GPUParticles::MeshEmissionCaptureVS", "GPUParticles::MeshEmissionCaptureSO", {} },
				{ "GPUParticles::MeshEmissionCaptureSkinnedVS", "GPUParticles::MeshEmissionCaptureSkinnedSO", { { "SKINNED", "1" } } },
				{ "GPUParticles::MeshEmissionCaptureSkinnedVCVS", "GPUParticles::MeshEmissionCaptureSkinnedVCSO", { { "SKINNED", "1" }, { "VC", "1" } } },
				{ "GPUParticles::MeshEmissionCaptureSkinnedMSNVS", "GPUParticles::MeshEmissionCaptureSkinnedMSNSO", { { "SKINNED", "1" }, { "MODELSPACENORMALS", "1" } } },
				{ "GPUParticles::MeshEmissionCaptureSkinnedMSNVCVS", "GPUParticles::MeshEmissionCaptureSkinnedMSNVCSO", { { "SKINNED", "1" }, { "MODELSPACENORMALS", "1" }, { "VC", "1" } } }
			};

			for (size_t i = 0; i < 5; ++i) {
				std::vector<uint8_t> bytes;
				captureVS[i].attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(
					L"Data\\Shaders\\GPUParticles\\MeshEmissionCaptureVS.hlsl", specs[i].defines, "vs_5_0", "main", nullptr, &bytes)));
				if (!captureVS[i] || bytes.empty() ||
					FAILED(device->CreateGeometryShaderWithStreamOutput(
						bytes.data(), bytes.size(), &soDecl, 1, &stride, 1,
						D3D11_SO_NO_RASTERIZED_STREAM, nullptr, captureSO[i].put()))) {
					for (auto& vs : captureVS) vs = nullptr;
					for (auto& so : captureSO) so = nullptr;
					logger::warn("[GPU Particles] Mesh emission SO capture shader variant {} unavailable", i);
					return false;
				}
				Util::SetResourceName(captureVS[i].get(), specs[i].vsName);
				Util::SetResourceName(captureSO[i].get(), specs[i].soName);
			}
			return true;
		}

		ID3D11VertexShader* CaptureVS(uint32_t variant) const { return variant < captureVS.size() ? captureVS[variant].get() : nullptr; }
		ID3D11GeometryShader* CaptureSO(uint32_t variant) const { return variant < captureSO.size() ? captureSO[variant].get() : nullptr; }

		bool EnsureComputeResources(ID3D11Device* device)
		{
			if (!device)
				return false;
			if (!scanCB) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = sizeof(ScanCB);
				desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				desc.Usage = D3D11_USAGE_DYNAMIC;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				if (FAILED(device->CreateBuffer(&desc, nullptr, scanCB.put())))
					return false;
				Util::SetResourceName(scanCB.get(), "GPUParticles::MeshEmissionScanCB");
			}
			if (!emitCB) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = sizeof(EmitCB);
				desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				desc.Usage = D3D11_USAGE_DYNAMIC;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				if (FAILED(device->CreateBuffer(&desc, nullptr, emitCB.put())))
					return false;
				Util::SetResourceName(emitCB.get(), "GPUParticles::MeshEmissionEmitCB");
			}
			if (!captureOriginCB) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = sizeof(DirectX::XMFLOAT4);
				desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				desc.Usage = D3D11_USAGE_DYNAMIC;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				if (FAILED(device->CreateBuffer(&desc, nullptr, captureOriginCB.put())))
					return false;
				Util::SetResourceName(captureOriginCB.get(), "GPUParticles::MeshEmissionCaptureOriginCB");
			}
			if (!blockSumsBuf || !blockSumsUAV) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = kMaxBlocks * sizeof(float);
				desc.StructureByteStride = sizeof(float);
				desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
				desc.Usage = D3D11_USAGE_DEFAULT;
				if (FAILED(device->CreateBuffer(&desc, nullptr, blockSumsBuf.put())))
					return false;
				if (FAILED(device->CreateUnorderedAccessView(blockSumsBuf.get(), nullptr, blockSumsUAV.put())))
					return false;
				Util::SetResourceName(blockSumsBuf.get(), "GPUParticles::MeshEmissionBlockSums");
				Util::SetResourceName(blockSumsUAV.get(), "GPUParticles::MeshEmissionBlockSumsUAV");
			}
			return true;
		}

		void PollTotalArea(ID3D11DeviceContext* context, Surface& surface)
		{
			if (!context)
				return;
			for (uint32_t step = 0u; step < 2u; ++step) {
				const uint32_t slot = (surface.areaStagingWriteIdx + step) & 1u;
				if (!surface.areaStagingPending[slot] || !surface.areaStagingBuf[slot])
					continue;
				D3D11_MAPPED_SUBRESOURCE mapped{};
				const HRESULT hr = context->Map(surface.areaStagingBuf[slot].get(), 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
				if (SUCCEEDED(hr)) {
					const float area = *static_cast<const float*>(mapped.pData);
					context->Unmap(surface.areaStagingBuf[slot].get(), 0u);
					surface.areaStagingPending[slot] = false;
					if (std::isfinite(area) && area >= 0.0f) {
						surface.cachedTotalArea = area;
						surface.hasCachedArea = true;
					}
				}
			}
		}

		bool ComputeAreaCdf(ID3D11Device* device, ID3D11DeviceContext* context, Surface& surface, bool queueAreaReadback = true)
		{
			if (!device || !context || surface.triangleCount == 0 || surface.triangleCount > kMaxTriangles)
				return false;
			if (!EnsureShaders() || !EnsureComputeResources(device))
				return false;

			const uint32_t blockCount = (surface.triangleCount + kBlockSize - 1u) / kBlockSize;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(context->Map(scanCB.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
				return false;
			*static_cast<ScanCB*>(mapped.pData) = ScanCB{ surface.triangleCount, blockCount, 0.0f, 0u };
			context->Unmap(scanCB.get(), 0);

			{
				struct ScopedCS
				{
					ID3D11DeviceContext* ctx;
					ID3D11ComputeShader* cs = nullptr;
					ID3D11ClassInstance* inst[256]{};
					UINT instCount = 256;
					ID3D11Buffer* cb = nullptr;
					ID3D11ShaderResourceView* srv = nullptr;
					ID3D11UnorderedAccessView* uavs[2]{};
					explicit ScopedCS(ID3D11DeviceContext* c) : ctx(c)
					{
						ctx->CSGetShader(&cs, inst, &instCount);
						ctx->CSGetConstantBuffers(0, 1, &cb);
						ctx->CSGetShaderResources(0, 1, &srv);
						ctx->CSGetUnorderedAccessViews(0, 2, uavs);
					}
					~ScopedCS()
					{
						ID3D11UnorderedAccessView* nullUav[2]{};
						ID3D11ShaderResourceView* nullSrv = nullptr;
						ctx->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
						ctx->CSSetShaderResources(0, 1, &nullSrv);
						ctx->CSSetShader(cs, inst, instCount);
						ctx->CSSetConstantBuffers(0, 1, &cb);
						ctx->CSSetShaderResources(0, 1, &srv);
						ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
						if (cs) cs->Release();
						if (cb) cb->Release();
						if (srv) srv->Release();
						for (auto* u : uavs) if (u) u->Release();
						for (UINT i = 0; i < instCount; ++i) if (inst[i]) inst[i]->Release();
					}
				} restore(context);

				ID3D11UnorderedAccessView* clearUavs[2]{};
				context->CSSetUnorderedAccessViews(0, 2, clearUavs, nullptr);
				auto* cbPtr = scanCB.get();
				auto* vSrv = surface.verticesSRV.get();
				ID3D11UnorderedAccessView* scanUavs[]{ surface.cdfUAV.get(), blockSumsUAV.get() };
				context->CSSetConstantBuffers(0, 1, &cbPtr);
				context->CSSetShaderResources(0, 1, &vSrv);
				context->CSSetUnorderedAccessViews(0, 2, scanUavs, nullptr);

				context->CSSetShader(areaCS.get(), nullptr, 0);
				context->Dispatch(blockCount, 1, 1);

				ID3D11ShaderResourceView* nullSrv = nullptr;
				context->CSSetShaderResources(0, 1, &nullSrv);

				if (blockCount > 1u) {
					context->CSSetShader(scanBlocksCS.get(), nullptr, 0);
					context->Dispatch(1, 1, 1);
					context->CSSetShader(addOffsetsCS.get(), nullptr, 0);
					context->Dispatch(blockCount, 1, 1);
				}
			}

			if (queueAreaReadback && surface.cdfBuf) {
				const uint32_t slot = surface.areaStagingWriteIdx & 1u;
				if (!surface.areaStagingBuf[slot]) {
					D3D11_BUFFER_DESC sDesc{};
					sDesc.ByteWidth = 16u;
					sDesc.Usage = D3D11_USAGE_STAGING;
					sDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
					if (SUCCEEDED(device->CreateBuffer(&sDesc, nullptr, surface.areaStagingBuf[slot].put()))) {
						Util::SetResourceName(surface.areaStagingBuf[slot].get(),
							slot == 0u ? "GPUParticles::MeshEmitAreaStaging0" : "GPUParticles::MeshEmitAreaStaging1");
					}
				}
				if (surface.areaStagingBuf[slot]) {
					const D3D11_BOX srcBox{ (surface.triangleCount - 1u) * 4u, 0u, 0u, surface.triangleCount * 4u, 1u, 1u };
					context->CopySubresourceRegion(surface.areaStagingBuf[slot].get(), 0u, 0u, 0u, 0u, surface.cdfBuf.get(), 0u, &srcBox);
					surface.areaStagingPending[slot] = true;
					surface.areaStagingWriteIdx = slot ^ 1u;
				}
			}

			surface.hasSmoothField = false;
			return true;
		}

		bool ComputeSmoothNormals(ID3D11Device* device, ID3D11DeviceContext* context, Surface& surface, float smoothRadius)
		{
			if (!device || !context || !surface.verticesSRV || surface.triangleCount == 0 || surface.triangleCount > kMaxTriangles)
				return false;
			if (!EnsureShaders() || !EnsureComputeResources(device))
				return false;

			const float clampedRadius = std::clamp(smoothRadius, 0.5f, 128.0f);
			const float cellSize = clampedRadius * (2.0f / 3.0f);

			if (!surface.smoothHashKeysBuf || !surface.smoothHashKeysSRV || !surface.smoothHashKeysUAV) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = kSmoothHashBuckets * sizeof(uint32_t);
				desc.StructureByteStride = sizeof(uint32_t);
				desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
				desc.Usage = D3D11_USAGE_DEFAULT;
				if (FAILED(device->CreateBuffer(&desc, nullptr, surface.smoothHashKeysBuf.put())) ||
					FAILED(device->CreateShaderResourceView(surface.smoothHashKeysBuf.get(), nullptr, surface.smoothHashKeysSRV.put())) ||
					FAILED(device->CreateUnorderedAccessView(surface.smoothHashKeysBuf.get(), nullptr, surface.smoothHashKeysUAV.put()))) {
					logger::warn("[GPU Particles] Mesh emission smooth hash-keys buffer creation failed");
					return false;
				}
				Util::SetResourceName(surface.smoothHashKeysBuf.get(), "GPUParticles::MeshEmitSmoothHashKeys");
				Util::SetResourceName(surface.smoothHashKeysSRV.get(), "GPUParticles::MeshEmitSmoothHashKeysSRV");
				Util::SetResourceName(surface.smoothHashKeysUAV.get(), "GPUParticles::MeshEmitSmoothHashKeysUAV");
			}
			if (!surface.smoothHashAccumBuf || !surface.smoothHashAccumSRV || !surface.smoothHashAccumUAV) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = kSmoothHashBuckets * 3u * sizeof(int32_t);
				desc.StructureByteStride = sizeof(int32_t);
				desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
				desc.Usage = D3D11_USAGE_DEFAULT;
				if (FAILED(device->CreateBuffer(&desc, nullptr, surface.smoothHashAccumBuf.put())) ||
					FAILED(device->CreateShaderResourceView(surface.smoothHashAccumBuf.get(), nullptr, surface.smoothHashAccumSRV.put())) ||
					FAILED(device->CreateUnorderedAccessView(surface.smoothHashAccumBuf.get(), nullptr, surface.smoothHashAccumUAV.put()))) {
					logger::warn("[GPU Particles] Mesh emission smooth hash-accum buffer creation failed");
					return false;
				}
				Util::SetResourceName(surface.smoothHashAccumBuf.get(), "GPUParticles::MeshEmitSmoothHashAccum");
				Util::SetResourceName(surface.smoothHashAccumSRV.get(), "GPUParticles::MeshEmitSmoothHashAccumSRV");
				Util::SetResourceName(surface.smoothHashAccumUAV.get(), "GPUParticles::MeshEmitSmoothHashAccumUAV");
			}

			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(context->Map(scanCB.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
				return false;
			*static_cast<ScanCB*>(mapped.pData) = ScanCB{ surface.triangleCount, 0u, cellSize, 0u };
			context->Unmap(scanCB.get(), 0);

			struct ScopedCS
			{
				ID3D11DeviceContext* ctx;
				ID3D11ComputeShader* cs = nullptr;
				ID3D11ClassInstance* inst[256]{};
				UINT instCount = 256;
				ID3D11Buffer* cb = nullptr;
				ID3D11ShaderResourceView* srv = nullptr;
				ID3D11UnorderedAccessView* uavs[2]{};
				explicit ScopedCS(ID3D11DeviceContext* c) : ctx(c)
				{
					ctx->CSGetShader(&cs, inst, &instCount);
					ctx->CSGetConstantBuffers(0, 1, &cb);
					ctx->CSGetShaderResources(0, 1, &srv);
					ctx->CSGetUnorderedAccessViews(0, 2, uavs);
				}
				~ScopedCS()
				{
					ID3D11UnorderedAccessView* nullUav[2]{};
					ID3D11ShaderResourceView* nullSrv = nullptr;
					ctx->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
					ctx->CSSetShaderResources(0, 1, &nullSrv);
					ctx->CSSetShader(cs, inst, instCount);
					ctx->CSSetConstantBuffers(0, 1, &cb);
					ctx->CSSetShaderResources(0, 1, &srv);
					ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
					if (cs) cs->Release();
					if (cb) cb->Release();
					if (srv) srv->Release();
					for (auto* u : uavs) if (u) u->Release();
					for (UINT i = 0; i < instCount; ++i) if (inst[i]) inst[i]->Release();
				}
			} restore(context);

			ID3D11UnorderedAccessView* clearUavs[2]{};
			context->CSSetUnorderedAccessViews(0, 2, clearUavs, nullptr);
			const UINT zeros[4]{ 0u, 0u, 0u, 0u };
			context->ClearUnorderedAccessViewUint(surface.smoothHashKeysUAV.get(), zeros);
			context->ClearUnorderedAccessViewUint(surface.smoothHashAccumUAV.get(), zeros);

			auto* cbPtr = scanCB.get();
			auto* vSrv = surface.verticesSRV.get();
			ID3D11UnorderedAccessView* accumUavs[]{ surface.smoothHashKeysUAV.get(), surface.smoothHashAccumUAV.get() };
			context->CSSetConstantBuffers(0, 1, &cbPtr);
			context->CSSetShaderResources(0, 1, &vSrv);
			context->CSSetUnorderedAccessViews(0, 2, accumUavs, nullptr);
			context->CSSetShader(smoothAccumCS.get(), nullptr, 0);
			context->Dispatch((surface.triangleCount + 63u) / 64u, 1, 1);

			surface.hasSmoothField = true;
			surface.builtSmoothRadius = clampedRadius;
			return true;
		}

		std::shared_ptr<Surface> CreateSceneSurface(ID3D11Device* device, uint32_t maxTriangles)
		{
			if (!device)
				return nullptr;
			const uint32_t clampedMax = std::clamp(maxTriangles, 1u, kMaxTriangles);
			auto surf = std::make_shared<Surface>();
			surf->triangleCount = 0u;
			surf->generation = 0u;

			const UINT vertexBytes = clampedMax * 36u;
			D3D11_BUFFER_DESC vDesc{};
			vDesc.ByteWidth = vertexBytes;
			vDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
			vDesc.BindFlags = D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_SHADER_RESOURCE;
			vDesc.Usage = D3D11_USAGE_DEFAULT;

			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
			srvDesc.BufferEx.FirstElement = 0;
			srvDesc.BufferEx.NumElements = vertexBytes / 4u;
			srvDesc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;

			if (FAILED(device->CreateBuffer(&vDesc, nullptr, surf->verticesBuf.put())) ||
				FAILED(device->CreateShaderResourceView(surf->verticesBuf.get(), &srvDesc, surf->verticesSRV.put()))) {
				logger::warn("[GPU Particles] Mesh emission scene SO vertex buffer creation failed (tris={})", clampedMax);
				return nullptr;
			}
			Util::SetResourceName(surf->verticesBuf.get(), "GPUParticles::MeshEmitSceneVertices");
			Util::SetResourceName(surf->verticesSRV.get(), "GPUParticles::MeshEmitSceneVerticesSRV");

			D3D11_BUFFER_DESC cDesc{};
			cDesc.ByteWidth = clampedMax * static_cast<UINT>(sizeof(float));
			cDesc.StructureByteStride = sizeof(float);
			cDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			cDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			cDesc.Usage = D3D11_USAGE_DEFAULT;
			if (FAILED(device->CreateBuffer(&cDesc, nullptr, surf->cdfBuf.put())) ||
				FAILED(device->CreateShaderResourceView(surf->cdfBuf.get(), nullptr, surf->cdfSRV.put())) ||
				FAILED(device->CreateUnorderedAccessView(surf->cdfBuf.get(), nullptr, surf->cdfUAV.put()))) {
				logger::warn("[GPU Particles] Mesh emission scene CDF buffer creation failed (tris={})", clampedMax);
				return nullptr;
			}
			Util::SetResourceName(surf->cdfBuf.get(), "GPUParticles::MeshEmitSceneAreaCdf");
			Util::SetResourceName(surf->cdfSRV.get(), "GPUParticles::MeshEmitSceneAreaCdfSRV");
			Util::SetResourceName(surf->cdfUAV.get(), "GPUParticles::MeshEmitSceneAreaCdfUAV");
			return surf;
		}

		std::shared_ptr<Surface> BuildFromAsset(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			const GPUParticlesMesh::Asset::Data& asset,
			uint32_t maxTriangles,
			uint64_t generation)
		{
			if (!device || !context || asset.indices.size() < 3 || asset.vertices.empty())
				return nullptr;
			const uint32_t clampedMax = std::clamp(maxTriangles, 1u, kMaxTriangles);
			const uint32_t totalTris = static_cast<uint32_t>(asset.indices.size() / 3);
			const uint32_t triCount = std::min(totalTris, clampedMax);
			if (triCount < totalTris) {
				logger::warn("[GPU Particles] Mesh emission asset '{}' truncated from {} to {} triangles",
					asset.source.path, totalTris, triCount);
			}

			std::vector<DirectX::XMFLOAT3> expanded(static_cast<size_t>(triCount) * 3u);
			double totalArea = 0.0;
			for (uint32_t t = 0; t < triCount; ++t) {
				const size_t base = static_cast<size_t>(t) * 3u;
				for (uint32_t c = 0; c < 3u; ++c) {
					const uint32_t vi = asset.indices[base + c];
					const auto& p = asset.vertices[vi].position;
					expanded[base + c] = { p[0], p[1], p[2] };
				}
				const auto& v0 = expanded[base + 0u];
				const auto& v1 = expanded[base + 1u];
				const auto& v2 = expanded[base + 2u];
				const double e0x = double(v1.x) - double(v0.x), e0y = double(v1.y) - double(v0.y), e0z = double(v1.z) - double(v0.z);
				const double e1x = double(v2.x) - double(v0.x), e1y = double(v2.y) - double(v0.y), e1z = double(v2.z) - double(v0.z);
				const double cx = e0y * e1z - e0z * e1y;
				const double cy = e0z * e1x - e0x * e1z;
				const double cz = e0x * e1y - e0y * e1x;
				const double area = 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
				if (std::isfinite(area) && area > 1e-8)
					totalArea += area;
			}

			auto surf = std::make_shared<Surface>();
			surf->triangleCount = triCount;
			surf->generation = generation;
			surf->cachedTotalArea = static_cast<float>(totalArea);
			surf->hasCachedArea = true;

			const UINT vertexBytes = static_cast<UINT>(expanded.size() * sizeof(DirectX::XMFLOAT3));
			D3D11_BUFFER_DESC vDesc{};
			vDesc.ByteWidth = vertexBytes;
			vDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
			vDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			vDesc.Usage = D3D11_USAGE_IMMUTABLE;
			D3D11_SUBRESOURCE_DATA vInit{ expanded.data(), 0, 0 };

			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
			srvDesc.BufferEx.FirstElement = 0;
			srvDesc.BufferEx.NumElements = vertexBytes / 4u;
			srvDesc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;

			if (FAILED(device->CreateBuffer(&vDesc, &vInit, surf->verticesBuf.put())) ||
				FAILED(device->CreateShaderResourceView(surf->verticesBuf.get(), &srvDesc, surf->verticesSRV.put()))) {
				logger::warn("[GPU Particles] Mesh emission vertex buffer creation failed (path='{}', tris={})",
					asset.source.path, triCount);
				return nullptr;
			}
			Util::SetResourceName(surf->verticesBuf.get(), "GPUParticles::MeshEmitVertices");
			Util::SetResourceName(surf->verticesSRV.get(), "GPUParticles::MeshEmitVerticesSRV");

			D3D11_BUFFER_DESC cDesc{};
			cDesc.ByteWidth = triCount * sizeof(float);
			cDesc.StructureByteStride = sizeof(float);
			cDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			cDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			cDesc.Usage = D3D11_USAGE_DEFAULT;
			if (FAILED(device->CreateBuffer(&cDesc, nullptr, surf->cdfBuf.put())) ||
				FAILED(device->CreateShaderResourceView(surf->cdfBuf.get(), nullptr, surf->cdfSRV.put())) ||
				FAILED(device->CreateUnorderedAccessView(surf->cdfBuf.get(), nullptr, surf->cdfUAV.put()))) {
				logger::warn("[GPU Particles] Mesh emission CDF buffer creation failed (path='{}', tris={})",
					asset.source.path, triCount);
				return nullptr;
			}
			Util::SetResourceName(surf->cdfBuf.get(), "GPUParticles::MeshEmitAreaCdf");
			Util::SetResourceName(surf->cdfSRV.get(), "GPUParticles::MeshEmitAreaCdfSRV");
			Util::SetResourceName(surf->cdfUAV.get(), "GPUParticles::MeshEmitAreaCdfUAV");

			if (!ComputeAreaCdf(device, context, *surf, false))
				return nullptr;
			return surf;
		}

		bool BindForEmit(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			const Surface& surface,
			const DirectX::XMFLOAT4X4& transform,
			bool useSurfaceNormal,
			bool applyTransform,
			float normalSmooth = 1.0f,
			float normalSmoothRadius = 8.0f)
		{
			if (!device || !context || !surface.verticesSRV || !surface.cdfSRV || surface.triangleCount == 0)
				return false;
			if (!EnsureComputeResources(device))
				return false;

			float effectiveSmooth = std::clamp(normalSmooth, 0.0f, 1.0f);
			if (effectiveSmooth > 0.0f && (!surface.hasSmoothField || !surface.smoothHashKeysSRV || !surface.smoothHashAccumSRV))
				effectiveSmooth = 0.0f;

			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(context->Map(emitCB.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
				return false;
			EmitCB cb{};
			cb.triangleCount = surface.triangleCount;
			cb.flags = 1u | (useSurfaceNormal ? 2u : 0u) | (applyTransform ? 4u : 0u);
			cb.normalSmooth = effectiveSmooth;
			cb.normalSmoothRadius = std::clamp(normalSmoothRadius, 0.5f, 128.0f);
			cb.transform = transform;
			*static_cast<EmitCB*>(mapped.pData) = cb;
			context->Unmap(emitCB.get(), 0);

			auto* cbPtr = emitCB.get();
			ID3D11ShaderResourceView* srvs[]{
				surface.verticesSRV.get(),
				surface.cdfSRV.get(),
				effectiveSmooth > 0.0f ? surface.smoothHashKeysSRV.get() : nullptr,
				effectiveSmooth > 0.0f ? surface.smoothHashAccumSRV.get() : nullptr
			};
			context->CSSetConstantBuffers(5, 1, &cbPtr);
			context->CSSetShaderResources(1, 4, srvs);
			return true;
		}

		void UnbindForEmit(ID3D11DeviceContext* context)
		{
			if (!context)
				return;
			ID3D11Buffer* nullCB = nullptr;
			ID3D11ShaderResourceView* nullSrvs[4]{};
			context->CSSetConstantBuffers(5, 1, &nullCB);
			context->CSSetShaderResources(1, 4, nullSrvs);
		}

		ID3D11Buffer* UpdateCaptureOriginCB(ID3D11Device* device, ID3D11DeviceContext* context, const DirectX::XMFLOAT4& eyeOverride)
		{
			if (!device || !context || !EnsureComputeResources(device) || !captureOriginCB)
				return nullptr;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(context->Map(captureOriginCB.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
				return nullptr;
			*static_cast<DirectX::XMFLOAT4*>(mapped.pData) = eyeOverride;
			context->Unmap(captureOriginCB.get(), 0);
			return captureOriginCB.get();
		}

		void Reset()
		{
			areaCS = nullptr;
			scanBlocksCS = nullptr;
			addOffsetsCS = nullptr;
			smoothAccumCS = nullptr;
			for (auto& vs : captureVS) vs = nullptr;
			for (auto& so : captureSO) so = nullptr;
			scanCB = nullptr;
			emitCB = nullptr;
			captureOriginCB = nullptr;
			blockSumsBuf = nullptr;
			blockSumsUAV = nullptr;
			compilationAttempted = false;
			captureCompilationAttempted = false;
		}

	private:
		winrt::com_ptr<ID3D11ComputeShader> areaCS, scanBlocksCS, addOffsetsCS, smoothAccumCS;
		std::array<winrt::com_ptr<ID3D11VertexShader>, 5> captureVS;
		std::array<winrt::com_ptr<ID3D11GeometryShader>, 5> captureSO;
		winrt::com_ptr<ID3D11Buffer> scanCB, emitCB, captureOriginCB, blockSumsBuf;
		winrt::com_ptr<ID3D11UnorderedAccessView> blockSumsUAV;
		bool compilationAttempted = false;
		bool captureCompilationAttempted = false;
	};
}
