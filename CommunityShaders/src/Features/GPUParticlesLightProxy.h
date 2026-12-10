#pragma once
#include "GPUParticlesBufferHelpers.h"

#include <d3d11.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace GPUParticlesLightProxy
{
	inline constexpr uint32_t kFlagSceneProxyValid = 1u << 0u;
	inline constexpr uint32_t kFlagParticleProxyValid = 1u << 1u;
	inline constexpr uint32_t kFlagInverseSquareLighting = 1u << 2u;
	inline constexpr uint32_t kFlagHasParticleLights = 1u << 3u;
	inline constexpr uint32_t kFlagLocalAtlasValid = 1u << 4u;
	inline constexpr uint32_t kProxyDebugModeShift = 8u;
	inline constexpr uint32_t kProxyDebugModeMask = 7u;

	inline constexpr uint32_t kMaxLocalAtlasSlots = 64u;
	inline constexpr uint32_t kLocalAtlasDim = 64u;
	inline constexpr uint32_t kLocalAtlasBrickDim = 16u;
	inline constexpr uint32_t kLocalAtlasBoundsUintsPerSlot = 6u;

	struct alignas(16) SampleParams
	{
		float4x4 view{};
		float4x4 projection{};
		float4 camera{};
		float4 depth{};      // x=near, y=far, z=(thirdPerson ? 1 : 0), w=0
		float4 uvScale{};    // xyz = float3(activeDims) / float3(allocDims), w=0
		float4 halfTexel{};  // xyz = 0.5 / float3(allocDims), w=0
		uint32_t info[4]{};  // x=clusteredCount, y=maxGpuClustered, z=ownerCapacity, w=proxyFlags
	};
	static_assert(sizeof(SampleParams) == 208);

	struct alignas(16) BakeParams
	{
		float4x4 invViewProj{};
		uint32_t voxelDims[4]{};  // x=activeW, y=activeH, z=activeD, w=flags (bit0=temporalValid; for LocalAtlas: x=slotCount)
		float4x4 prevView{};
		float4x4 prevProjection{};
		float4 prevCamera{};
		float4 prevDepth{};       // x=near, y=far, z=thirdPerson, w=temporalWeight
		float4 prevUvScale{};     // xyz=prevActive/alloc, w=0
		float4 prevHalfTexel{};   // xyz=0.5/alloc, w=0
	};
	static_assert(sizeof(BakeParams) == 272);

	struct alignas(16) LocalAtlasSlotInput
	{
		float fallbackCenterRadius[4]{}; // xyz=centerWS, w=conservativeRadius
		uint32_t config[4]{};            // x=emitterIndex, y=receivePolicy, z=receiveChannelMask, w=flags
	};
	static_assert(sizeof(LocalAtlasSlotInput) == 32);

	struct alignas(16) LocalAtlasResolvedBounds
	{
		float aabbMin[4]{}; // xyz=world min, w=validFlag
		float aabbMax[4]{}; // xyz=world max, w=voxelSize
	};
	static_assert(sizeof(LocalAtlasResolvedBounds) == 32);

	struct BakeInput
	{
		uint32_t frame = UINT32_MAX;
		float4x4 view{}, projection{}, invViewProj{};
		float4 camera{}, depth{};
		uint32_t clusterSize[3]{};
		uint32_t clusteredCount = 0;
		uint32_t maxGpuClustered = 0;
		uint32_t ownerCapacity = 0;
		uint32_t enableLinearLighting = 0;
		float lightGamma = 1.0f;
		float pointLightMult = 1.0f;
		float sceneTemporalWeight = 0.75f;
		uint32_t debugMode = 0u;
		ID3D11Buffer* pointConstants = nullptr;
		ID3D11Buffer* clusterCamera = nullptr;
		std::array<ID3D11ShaderResourceView*, 9> srvs{};
		ID3D11SamplerState* sampler = nullptr;
	};

	struct BakeResult
	{
		bool sceneValid = false;
		bool particleValid = false;
		bool localAtlasValid = false;
		bool sampleReady = false;
	};

	struct ComputeGuard
	{
		ID3D11DeviceContext* context = nullptr;
		ID3D11ComputeShader* shader = nullptr;
		ID3D11ClassInstance* instances[256]{};
		UINT instanceCount = 256;
		ID3D11Buffer* cbLow[2]{};
		ID3D11Buffer* cbShared[2]{};
		ID3D11Buffer* cbCam = nullptr;
		ID3D11ShaderResourceView* srvs[11]{};
		ID3D11UnorderedAccessView* uavs[3]{};
		ID3D11SamplerState* sampler = nullptr;

		explicit ComputeGuard(ID3D11DeviceContext* a_context) : context(a_context)
		{
			if (!context) return;
			context->CSGetShader(&shader, instances, &instanceCount);
			context->CSGetConstantBuffers(0, 2, cbLow);
			context->CSGetConstantBuffers(5, 2, cbShared);
			context->CSGetConstantBuffers(12, 1, &cbCam);
			context->CSGetShaderResources(1, 11, srvs);
			context->CSGetUnorderedAccessViews(0, 3, uavs);
			context->CSGetSamplers(0, 1, &sampler);
		}

		~ComputeGuard()
		{
			if (!context) return;
			ID3D11ShaderResourceView* nullSrvs[11]{};
			ID3D11UnorderedAccessView* nullUavs[3]{};
			ID3D11Buffer* nullLow[2]{};
			ID3D11Buffer* nullShared[2]{};
			ID3D11Buffer* nullCam = nullptr;
			ID3D11SamplerState* nullSampler = nullptr;
			context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
			context->CSSetShaderResources(1, 11, nullSrvs);
			context->CSSetConstantBuffers(0, 2, nullLow);
			context->CSSetConstantBuffers(5, 2, nullShared);
			context->CSSetConstantBuffers(12, 1, &nullCam);
			context->CSSetSamplers(0, 1, &nullSampler);

			context->CSSetShader(shader, instances, instanceCount);
			context->CSSetConstantBuffers(0, 2, cbLow);
			context->CSSetConstantBuffers(5, 2, cbShared);
			context->CSSetConstantBuffers(12, 1, &cbCam);
			context->CSSetShaderResources(1, 11, srvs);
			const UINT keepCounts[3]{ UINT(-1), UINT(-1), UINT(-1) };
			context->CSSetUnorderedAccessViews(0, 3, uavs, keepCounts);
			context->CSSetSamplers(0, 1, &sampler);

			if (shader) shader->Release();
			for (auto* b : cbLow) if (b) b->Release();
			for (auto* b : cbShared) if (b) b->Release();
			if (cbCam) cbCam->Release();
			for (auto* v : srvs) if (v) v->Release();
			for (auto* u : uavs) if (u) u->Release();
			if (sampler) sampler->Release();
			for (UINT i = 0; i < instanceCount; ++i) if (instances[i]) instances[i]->Release();
		}

		ComputeGuard(const ComputeGuard&) = delete;
		ComputeGuard& operator=(const ComputeGuard&) = delete;
	};

	struct ProxyVolumePair
	{
		winrt::com_ptr<ID3D11Texture3D> irradianceTex;
		winrt::com_ptr<ID3D11ShaderResourceView> irradianceSRV;
		winrt::com_ptr<ID3D11UnorderedAccessView> irradianceUAV;
		winrt::com_ptr<ID3D11Texture3D> directionTex;
		winrt::com_ptr<ID3D11ShaderResourceView> directionSRV;
		winrt::com_ptr<ID3D11UnorderedAccessView> directionUAV;
		bool valid() const noexcept { return irradianceSRV && irradianceUAV && directionSRV && directionUAV; }
		void Reset() noexcept
		{
			irradianceUAV = nullptr;
			irradianceSRV = nullptr;
			irradianceTex = nullptr;
			directionUAV = nullptr;
			directionSRV = nullptr;
			directionTex = nullptr;
		}
	};

	struct PrevSceneHistory
	{
		bool valid = false;
		uint32_t frame = UINT32_MAX;
		bool thirdPerson = false;
		float4x4 view{};
		float4x4 projection{};
		float4 camera{};
		float4 depth{};
		float4 uvScale{};
		float4 halfTexel{};
	};

	class Manager
	{
	public:
		ProxyVolumePair sceneProxy[2]{};
		uint32_t sceneCurrentIndex = 0u;
		PrevSceneHistory prevScene{};
		ProxyVolumePair particleProxy;
		ProxyVolumePair localAtlas;
		std::unique_ptr<Buffer> localAtlasBoundsU32;
		std::unique_ptr<Buffer> localAtlasInstanceMap;
		uint32_t localAtlasInstanceMapCap = 0u;
		std::unique_ptr<Buffer> localAtlasSlotInputs;
		uint32_t localAtlasSlotInputsCap = 0u;
		std::unique_ptr<Buffer> localAtlasResolvedBounds;
		uint32_t allocDims[3]{};
		uint32_t activeDims[3]{};
		std::unique_ptr<ConstantBuffer> bakeCB;
		std::unique_ptr<ConstantBuffer> sampleCB;
		winrt::com_ptr<ID3D11ComputeShader> bakeSceneCS;
		winrt::com_ptr<ID3D11ComputeShader> bakeParticleCS;
		winrt::com_ptr<ID3D11ComputeShader> bakeLocalAtlasCS;
		bool inverseSquareState = false;
		bool bakeSceneAttempted = false;
		bool bakeParticleAttempted = false;
		bool bakeLocalAtlasAttempted = false;
		uint32_t bakedSceneFrame = UINT32_MAX;
		uint32_t bakedParticleFrame = UINT32_MAX;
		uint32_t bakedLocalAtlasFrame = UINT32_MAX;
		bool lastSceneValid = false;
		bool lastSceneTemporalUsed = false;
		bool lastParticleValid = false;
		uint32_t lastLocalAtlasSlots = 0u;

		void ClearShaders() noexcept
		{
			bakeSceneCS = nullptr;
			bakeParticleCS = nullptr;
			bakeLocalAtlasCS = nullptr;
			bakeSceneAttempted = false;
			bakeParticleAttempted = false;
			bakeLocalAtlasAttempted = false;
		}

		void Reset() noexcept
		{
			ClearShaders();
			sceneProxy[0].Reset();
			sceneProxy[1].Reset();
			sceneCurrentIndex = 0u;
			prevScene = {};
			particleProxy.Reset();
			localAtlas.Reset();
			localAtlasBoundsU32.reset();
			localAtlasInstanceMap.reset();
			localAtlasInstanceMapCap = 0u;
			localAtlasSlotInputs.reset();
			localAtlasSlotInputsCap = 0u;
			localAtlasResolvedBounds.reset();
			std::fill(std::begin(allocDims), std::end(allocDims), 0u);
			std::fill(std::begin(activeDims), std::end(activeDims), 0u);
			bakeCB.reset();
			sampleCB.reset();
			bakedSceneFrame = UINT32_MAX;
			bakedParticleFrame = UINT32_MAX;
			bakedLocalAtlasFrame = UINT32_MAX;
			lastSceneValid = false;
			lastSceneTemporalUsed = false;
			lastParticleValid = false;
			lastLocalAtlasSlots = 0u;
		}

		ID3D11Buffer* SampleConstantsCB() const noexcept { return sampleCB ? sampleCB->CB() : nullptr; }

		std::array<ID3D11ShaderResourceView*, 4> ProxySRVs() const noexcept
		{
			const auto& curScene = sceneProxy[sceneCurrentIndex];
			return {
				curScene.irradianceSRV.get(),
				curScene.directionSRV.get(),
				particleProxy.irradianceSRV.get(),
				particleProxy.directionSRV.get()
			};
		}

		std::array<ID3D11ShaderResourceView*, 3> LocalAtlasSRVs() const noexcept
		{
			return {
				localAtlas.irradianceSRV.get(),
				localAtlas.directionSRV.get(),
				localAtlasResolvedBounds ? localAtlasResolvedBounds->srv.get() : nullptr
			};
		}

		ID3D11UnorderedAccessView* LocalAtlasReductionUAV() const noexcept
		{
			return localAtlasBoundsU32 ? localAtlasBoundsU32->uav.get() : nullptr;
		}

		ID3D11ShaderResourceView* LocalAtlasInstanceMapSRV() const noexcept
		{
			return localAtlasInstanceMap ? localAtlasInstanceMap->srv.get() : nullptr;
		}

		bool EnsureLocalAtlasResources(ID3D11Device* device)
		{
			if (!device)
				return false;
			auto supportsFormat = [&](DXGI_FORMAT fmt) -> bool {
				UINT s1 = 0;
				D3D11_FEATURE_DATA_FORMAT_SUPPORT2 s2{ fmt, 0 };
				if (FAILED(device->CheckFormatSupport(fmt, &s1))) return false;
				if ((s1 & (D3D11_FORMAT_SUPPORT_TEXTURE3D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) !=
					(D3D11_FORMAT_SUPPORT_TEXTURE3D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE))
					return false;
				if (FAILED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &s2, sizeof(s2)))) return false;
				return (s2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
			};
			if (!localAtlas.valid()) {
				const DXGI_FORMAT irrFmt = supportsFormat(DXGI_FORMAT_R11G11B10_FLOAT) ?
					DXGI_FORMAT_R11G11B10_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
				const DXGI_FORMAT dirFmt = supportsFormat(DXGI_FORMAT_R8G8B8A8_SNORM) ?
					DXGI_FORMAT_R8G8B8A8_SNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
				ProxyVolumePair candidate;
				auto makeTex = [&](DXGI_FORMAT fmt, const char* name, winrt::com_ptr<ID3D11Texture3D>& outTex,
					winrt::com_ptr<ID3D11ShaderResourceView>& outSRV, winrt::com_ptr<ID3D11UnorderedAccessView>& outUAV) {
					D3D11_TEXTURE3D_DESC desc{};
					desc.Width = kLocalAtlasDim;
					desc.Height = kLocalAtlasDim;
					desc.Depth = kLocalAtlasDim;
					desc.MipLevels = 1;
					desc.Format = fmt;
					desc.Usage = D3D11_USAGE_DEFAULT;
					desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
					DX::ThrowIfFailed(device->CreateTexture3D(&desc, nullptr, outTex.put()));
					Util::SetResourceName(outTex.get(), name);

					D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
					srvDesc.Format = fmt;
					srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
					srvDesc.Texture3D.MipLevels = 1;
					DX::ThrowIfFailed(device->CreateShaderResourceView(outTex.get(), &srvDesc, outSRV.put()));

					D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
					uavDesc.Format = fmt;
					uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
					uavDesc.Texture3D.WSize = kLocalAtlasDim;
					DX::ThrowIfFailed(device->CreateUnorderedAccessView(outTex.get(), &uavDesc, outUAV.put()));
				};
				try {
					makeTex(irrFmt, "GPUParticles::LocalAtlasIrradiance", candidate.irradianceTex, candidate.irradianceSRV, candidate.irradianceUAV);
					makeTex(dirFmt, "GPUParticles::LocalAtlasDirection", candidate.directionTex, candidate.directionSRV, candidate.directionUAV);
					localAtlas = std::move(candidate);
				} catch (...) {
					return false;
				}
			}
			try {
				if (!localAtlasBoundsU32) {
					constexpr uint32_t kTotalBoundsUints = kMaxLocalAtlasSlots * kLocalAtlasBoundsUintsPerSlot;
					D3D11_BUFFER_DESC desc = StructuredBufferDesc<uint32_t>(kTotalBoundsUints, true, false);
					auto buf = std::make_unique<Buffer>(desc, nullptr, "GPUParticles::LocalAtlasBoundsU32");
					D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
					srv.Format = DXGI_FORMAT_UNKNOWN;
					srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
					srv.Buffer.NumElements = kTotalBoundsUints;
					buf->CreateSRV(srv);
					D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
					uav.Format = DXGI_FORMAT_UNKNOWN;
					uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
					uav.Buffer.NumElements = kTotalBoundsUints;
					buf->CreateUAV(uav);
					localAtlasBoundsU32 = std::move(buf);
				}
				if (!localAtlasResolvedBounds) {
					D3D11_BUFFER_DESC desc = StructuredBufferDesc<LocalAtlasResolvedBounds>(kMaxLocalAtlasSlots, true, false);
					auto buf = std::make_unique<Buffer>(desc, nullptr, "GPUParticles::LocalAtlasResolvedBounds");
					D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
					srv.Format = DXGI_FORMAT_UNKNOWN;
					srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
					srv.Buffer.NumElements = kMaxLocalAtlasSlots;
					buf->CreateSRV(srv);
					D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
					uav.Format = DXGI_FORMAT_UNKNOWN;
					uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
					uav.Buffer.NumElements = kMaxLocalAtlasSlots;
					buf->CreateUAV(uav);
					localAtlasResolvedBounds = std::move(buf);
				}
			} catch (...) {
				return false;
			}
			return localAtlas.valid() && localAtlasBoundsU32 && localAtlasBoundsU32->srv && localAtlasBoundsU32->uav &&
				localAtlasResolvedBounds && localAtlasResolvedBounds->srv && localAtlasResolvedBounds->uav;
		}

		bool PrepareLocalAtlasReduction(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			std::span<const uint32_t> instanceSlotMap,
			bool clearBounds)
		{
			if (!device || !context || instanceSlotMap.empty())
				return false;
			if (!EnsureLocalAtlasResources(device))
				return false;
			if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<uint32_t>(
					localAtlasInstanceMap, localAtlasInstanceMapCap,
					static_cast<uint32_t>(instanceSlotMap.size()),
					"GPUParticles::LocalAtlasInstanceMap")) {
				return false;
			}
			if (!GPUParticlesBatch::UploadDynamicStructuredBuffer<uint32_t>(
					*localAtlasInstanceMap, instanceSlotMap, GPUParticlesBatch::DynamicTailPolicy::ZeroUnused)) {
				return false;
			}
			if (clearBounds) {
				std::array<uint32_t, kMaxLocalAtlasSlots * kLocalAtlasBoundsUintsPerSlot> sentinel{};
				sentinel.fill(0xFFFFFFFFu);
				context->UpdateSubresource(localAtlasBoundsU32->resource.get(), 0, nullptr, sentinel.data(), 0, 0);
			}
			return true;
		}

		bool EnsureResources(ID3D11Device* device, const uint32_t desiredActive[3], bool allocScene, bool allocParticle)
		{
			if (!device || !desiredActive[0] || !desiredActive[1] || !desiredActive[2])
				return false;

			uint32_t targetAlloc[3]{
				std::max(allocDims[0], desiredActive[0]),
				std::max(allocDims[1], desiredActive[1]),
				std::max(allocDims[2], desiredActive[2])
			};
			// Clamp against D3D11 Texture3D limits cleanly.
			targetAlloc[0] = std::min<uint32_t>(targetAlloc[0], 256u);
			targetAlloc[1] = std::min<uint32_t>(targetAlloc[1], 256u);
			targetAlloc[2] = std::min<uint32_t>(targetAlloc[2], 256u);

			const bool dimsGrown = targetAlloc[0] != allocDims[0] || targetAlloc[1] != allocDims[1] || targetAlloc[2] != allocDims[2];
			if (dimsGrown) {
				sceneProxy[0].Reset();
				sceneProxy[1].Reset();
				sceneCurrentIndex = 0u;
				prevScene = {};
				particleProxy.Reset();
				std::copy_n(targetAlloc, 3, allocDims);
			}
			activeDims[0] = std::min(desiredActive[0], allocDims[0]);
			activeDims[1] = std::min(desiredActive[1], allocDims[1]);
			activeDims[2] = std::min(desiredActive[2], allocDims[2]);

			if (!bakeCB) bakeCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<BakeParams>(), "GPUParticles::LightProxyBakeCB");
			if (!sampleCB) sampleCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<SampleParams>(), "GPUParticles::LightProxySampleCB");

			auto supportsFormat = [&](DXGI_FORMAT fmt) -> bool {
				UINT s1 = 0;
				D3D11_FEATURE_DATA_FORMAT_SUPPORT2 s2{ fmt, 0 };
				if (FAILED(device->CheckFormatSupport(fmt, &s1))) return false;
				if ((s1 & (D3D11_FORMAT_SUPPORT_TEXTURE3D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) !=
					(D3D11_FORMAT_SUPPORT_TEXTURE3D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE))
					return false;
				if (FAILED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &s2, sizeof(s2)))) return false;
				return (s2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
			};

			const DXGI_FORMAT irrFmt = supportsFormat(DXGI_FORMAT_R11G11B10_FLOAT) ?
				DXGI_FORMAT_R11G11B10_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
			const DXGI_FORMAT dirFmt = supportsFormat(DXGI_FORMAT_R8G8B8A8_SNORM) ?
				DXGI_FORMAT_R8G8B8A8_SNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;

			auto createPair = [&](ProxyVolumePair& pair, const char* irrName, const char* dirName) -> bool {
				if (pair.valid()) return true;
				ProxyVolumePair candidate;
				auto makeTex = [&](DXGI_FORMAT fmt, const char* name, winrt::com_ptr<ID3D11Texture3D>& outTex,
					winrt::com_ptr<ID3D11ShaderResourceView>& outSRV, winrt::com_ptr<ID3D11UnorderedAccessView>& outUAV) {
					D3D11_TEXTURE3D_DESC desc{};
					desc.Width = allocDims[0];
					desc.Height = allocDims[1];
					desc.Depth = allocDims[2];
					desc.MipLevels = 1;
					desc.Format = fmt;
					desc.Usage = D3D11_USAGE_DEFAULT;
					desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
					DX::ThrowIfFailed(device->CreateTexture3D(&desc, nullptr, outTex.put()));
					Util::SetResourceName(outTex.get(), name);

					D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
					srvDesc.Format = fmt;
					srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
					srvDesc.Texture3D.MipLevels = 1;
					DX::ThrowIfFailed(device->CreateShaderResourceView(outTex.get(), &srvDesc, outSRV.put()));

					D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
					uavDesc.Format = fmt;
					uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
					uavDesc.Texture3D.WSize = allocDims[2];
					DX::ThrowIfFailed(device->CreateUnorderedAccessView(outTex.get(), &uavDesc, outUAV.put()));
				};
				try {
					makeTex(irrFmt, irrName, candidate.irradianceTex, candidate.irradianceSRV, candidate.irradianceUAV);
					makeTex(dirFmt, dirName, candidate.directionTex, candidate.directionSRV, candidate.directionUAV);
					pair = std::move(candidate);
					return true;
				} catch (...) {
					return false;
				}
			};

			bool ok = true;
			if (allocScene) {
				ok = createPair(sceneProxy[0], "GPUParticles::SceneProxyIrradiance0", "GPUParticles::SceneProxyDirection0") && ok;
				ok = createPair(sceneProxy[1], "GPUParticles::SceneProxyIrradiance1", "GPUParticles::SceneProxyDirection1") && ok;
			}
			if (allocParticle && !particleProxy.valid())
				ok = createPair(particleProxy, "GPUParticles::ParticleProxyIrradiance", "GPUParticles::ParticleProxyDirection") && ok;
			return ok;
		}

		bool EnsureShaders(bool islLoaded, bool needScene, bool needParticle, bool needLocalAtlas = false)
		{
			if (inverseSquareState != islLoaded) {
				ClearShaders();
				inverseSquareState = islLoaded;
			}
			if (needScene && !bakeSceneCS && !bakeSceneAttempted) {
				bakeSceneAttempted = true;
				std::vector<std::pair<const char*, const char*>> defines{ { "GPUPARTICLES_PROXY_BAKE_SCENE", "1" } };
				if (islLoaded) defines.emplace_back("INVERSE_SQUARE_LIGHTING", nullptr);
				bakeSceneCS.attach(static_cast<ID3D11ComputeShader*>(
					Util::CompileShader(L"Data\\Shaders\\GPUParticles\\LightProxyBakeCS.hlsl", defines, "cs_5_0")));
				if (bakeSceneCS) Util::SetResourceName(bakeSceneCS.get(), "GPUParticles::LightProxyBakeSceneCS");
			}
			if (needParticle && !bakeParticleCS && !bakeParticleAttempted) {
				bakeParticleAttempted = true;
				std::vector<std::pair<const char*, const char*>> defines{ { "GPUPARTICLES_PROXY_BAKE_PARTICLE", "1" } };
				if (islLoaded) defines.emplace_back("INVERSE_SQUARE_LIGHTING", nullptr);
				bakeParticleCS.attach(static_cast<ID3D11ComputeShader*>(
					Util::CompileShader(L"Data\\Shaders\\GPUParticles\\LightProxyBakeCS.hlsl", defines, "cs_5_0")));
				if (bakeParticleCS) Util::SetResourceName(bakeParticleCS.get(), "GPUParticles::LightProxyBakeParticleCS");
			}
			if (needLocalAtlas && !bakeLocalAtlasCS && !bakeLocalAtlasAttempted) {
				bakeLocalAtlasAttempted = true;
				std::vector<std::pair<const char*, const char*>> defines{ { "GPUPARTICLES_PROXY_BAKE_LOCAL_ATLAS", "1" } };
				if (islLoaded) defines.emplace_back("INVERSE_SQUARE_LIGHTING", nullptr);
				bakeLocalAtlasCS.attach(static_cast<ID3D11ComputeShader*>(
					Util::CompileShader(L"Data\\Shaders\\GPUParticles\\LightProxyBakeCS.hlsl", defines, "cs_5_0")));
				if (bakeLocalAtlasCS) Util::SetResourceName(bakeLocalAtlasCS.get(), "GPUParticles::LightProxyBakeLocalAtlasCS");
			}
			return (!needScene || bakeSceneCS != nullptr) &&
				(!needParticle || bakeParticleCS != nullptr) &&
				(!needLocalAtlas || bakeLocalAtlasCS != nullptr);
		}

		BakeResult Bake(ID3D11Device* device, ID3D11DeviceContext* context, const BakeInput& input,
			bool wantsScene, bool wantsParticle, bool islLoaded, bool hasActiveParticleLights,
			std::span<const LocalAtlasSlotInput> localAtlasSlots = {})
		{
			BakeResult result{};
			if (!device || !context) return result;

			const bool canProxyGrid = input.clusterSize[0] > 0 && input.clusterSize[1] > 0 && input.clusterSize[2] > 0;
			const uint32_t desiredActive[3]{
				canProxyGrid ? std::min<uint32_t>(input.clusterSize[0] * 2u, 256u) : 0u,
				canProxyGrid ? std::min<uint32_t>(input.clusterSize[1] * 2u, 256u) : 0u,
				canProxyGrid ? std::min<uint32_t>(input.clusterSize[2] * 2u, 256u) : 0u
			};

			const bool bakeSceneNow = wantsScene && canProxyGrid;
			const bool bakeParticleNow = wantsParticle && canProxyGrid && hasActiveParticleLights;
			const uint32_t localSlotCount = static_cast<uint32_t>(std::min<size_t>(localAtlasSlots.size(), kMaxLocalAtlasSlots));
			bool bakeLocalAtlasNow = localSlotCount > 0u;

			if (canProxyGrid && (bakeSceneNow || bakeParticleNow || wantsScene || wantsParticle)) {
				EnsureResources(device, desiredActive, bakeSceneNow, bakeParticleNow);
			}
			if (bakeLocalAtlasNow) {
				bakeLocalAtlasNow = EnsureLocalAtlasResources(device) &&
					GPUParticlesBatch::EnsureDynamicStructuredBuffer<LocalAtlasSlotInput>(
						localAtlasSlotInputs, localAtlasSlotInputsCap, localSlotCount, "GPUParticles::LocalAtlasSlotInputs") &&
					GPUParticlesBatch::UploadDynamicStructuredBuffer<LocalAtlasSlotInput>(
						*localAtlasSlotInputs, localAtlasSlots.first(localSlotCount), GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);
			}
			if (!bakeCB)
				bakeCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<BakeParams>(), "GPUParticles::LightProxyBakeCB");
			if (!sampleCB)
				sampleCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<SampleParams>(), "GPUParticles::LightProxySampleCB");

			if (!bakeSceneNow) {
				prevScene.valid = false;
			}
			lastSceneTemporalUsed = false;

			const bool wantFrustumBake = (bakeSceneNow || bakeParticleNow) && activeDims[0] > 0 && activeDims[1] > 0 && activeDims[2] > 0;
			if (wantFrustumBake || bakeLocalAtlasNow) {
				EnsureShaders(islLoaded, bakeSceneNow, bakeParticleNow, bakeLocalAtlasNow);

				const uint32_t writeSceneIndex = 1u - sceneCurrentIndex;
				const auto& prevSceneVol = sceneProxy[sceneCurrentIndex];
				const auto& writeSceneVol = sceneProxy[writeSceneIndex];
				const bool readyScene = wantFrustumBake && bakeSceneNow && bakeSceneCS && writeSceneVol.valid() && input.pointConstants;
				const bool readyParticle = wantFrustumBake && bakeParticleNow && bakeParticleCS && particleProxy.valid() && input.pointConstants;
				const bool readyLocalAtlas = bakeLocalAtlasNow && bakeLocalAtlasCS && localAtlas.valid() && input.pointConstants &&
					localAtlasSlotInputs && localAtlasSlotInputs->srv && localAtlasBoundsU32 && localAtlasBoundsU32->srv &&
					localAtlasResolvedBounds && localAtlasResolvedBounds->uav;

				if ((readyScene || readyParticle || readyLocalAtlas) && globals::state && globals::state->sharedDataCB && globals::state->featureDataCB) {
					ComputeGuard guard(context);
					ID3D11Buffer* lowCBs[]{ input.pointConstants, bakeCB->CB() };
					ID3D11Buffer* sharedCBs[]{ globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
					context->CSSetConstantBuffers(0, 2, lowCBs);
					context->CSSetConstantBuffers(5, 2, sharedCBs);
					context->CSSetConstantBuffers(12, 1, &input.clusterCamera);
					context->CSSetShaderResources(1, 9, input.srvs.data());
					context->CSSetSamplers(0, 1, &input.sampler);

					if (readyScene || readyParticle) {
						const uint32_t gx = (activeDims[0] + 7u) / 8u;
						const uint32_t gy = (activeDims[1] + 7u) / 8u;
						const uint32_t gz = activeDims[2];

						const float clampedTemporalWeight = std::clamp(input.sceneTemporalWeight, 0.0f, 0.90f);
						const bool currentThirdPerson = input.depth.z != 0.0f;
						const float dx = input.camera.x - prevScene.camera.x;
						const float dy = input.camera.y - prevScene.camera.y;
						const float dz = input.camera.z - prevScene.camera.z;
						const float camJumpSq = dx * dx + dy * dy + dz * dz;
						const bool canTemporal = readyScene && prevScene.valid && clampedTemporalWeight > 1e-4f &&
							input.frame == prevScene.frame + 1u &&
							prevScene.thirdPerson == currentThirdPerson &&
							prevSceneVol.valid() &&
							std::isfinite(camJumpSq) && camJumpSq < (1024.0f * 1024.0f);

						BakeParams bp{};
						bp.invViewProj = input.invViewProj;
						bp.voxelDims[0] = activeDims[0];
						bp.voxelDims[1] = activeDims[1];
						bp.voxelDims[2] = activeDims[2];
						bp.voxelDims[3] = (canTemporal ? 1u : 0u) | (input.debugMode == 3u ? 2u : 0u);
						lastSceneTemporalUsed = canTemporal;
						if (canTemporal) {
							bp.prevView = prevScene.view;
							bp.prevProjection = prevScene.projection;
							bp.prevCamera = prevScene.camera;
							bp.prevDepth = prevScene.depth;
							bp.prevDepth.w = clampedTemporalWeight;
							bp.prevUvScale = prevScene.uvScale;
							bp.prevHalfTexel = prevScene.halfTexel;
						}
						bakeCB->Update(bp);

						if (readyScene) {
							ID3D11ShaderResourceView* histSrvs[2]{
								canTemporal ? prevSceneVol.irradianceSRV.get() : nullptr,
								canTemporal ? prevSceneVol.directionSRV.get() : nullptr
							};
							context->CSSetShaderResources(10, 2, histSrvs);
							ID3D11UnorderedAccessView* uavs[3]{ writeSceneVol.irradianceUAV.get(), writeSceneVol.directionUAV.get(), nullptr };
							context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
							context->CSSetShader(bakeSceneCS.get(), nullptr, 0);
							context->Dispatch(gx, gy, gz);

							sceneCurrentIndex = writeSceneIndex;
							result.sceneValid = true;
							bakedSceneFrame = input.frame;
							prevScene.valid = true;
							prevScene.frame = input.frame;
							prevScene.thirdPerson = currentThirdPerson;
							prevScene.view = input.view;
							prevScene.projection = input.projection;
							prevScene.camera = input.camera;
							prevScene.depth = input.depth;
							prevScene.uvScale = {
								float(activeDims[0]) / float(allocDims[0]),
								float(activeDims[1]) / float(allocDims[1]),
								float(activeDims[2]) / float(allocDims[2]),
								0.0f
							};
							prevScene.halfTexel = {
								0.5f / float(allocDims[0]),
								0.5f / float(allocDims[1]),
								0.5f / float(allocDims[2]),
								0.0f
							};
						}
						if (readyParticle) {
							ID3D11ShaderResourceView* nullHist[2]{};
							context->CSSetShaderResources(10, 2, nullHist);
							ID3D11UnorderedAccessView* uavs[3]{ particleProxy.irradianceUAV.get(), particleProxy.directionUAV.get(), nullptr };
							context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
							context->CSSetShader(bakeParticleCS.get(), nullptr, 0);
							context->Dispatch(gx, gy, gz);
							result.particleValid = true;
							bakedParticleFrame = input.frame;
						}
					}

					if (readyLocalAtlas) {
						BakeParams atlasBp{};
						atlasBp.invViewProj = input.invViewProj;
						atlasBp.voxelDims[0] = localSlotCount;
						bakeCB->Update(atlasBp);

						ID3D11ShaderResourceView* atlasSrvs[2]{ localAtlasSlotInputs->srv.get(), localAtlasBoundsU32->srv.get() };
						context->CSSetShaderResources(10, 2, atlasSrvs);
						ID3D11UnorderedAccessView* atlasUavs[3]{ localAtlas.irradianceUAV.get(), localAtlas.directionUAV.get(), localAtlasResolvedBounds->uav.get() };
						context->CSSetUnorderedAccessViews(0, 3, atlasUavs, nullptr);
						context->CSSetShader(bakeLocalAtlasCS.get(), nullptr, 0);
						context->Dispatch(2u, 2u, 2u * localSlotCount);
						result.localAtlasValid = true;
						bakedLocalAtlasFrame = input.frame;
					}
				}
			}

			SampleParams sp{};
			sp.view = input.view;
			sp.projection = input.projection;
			sp.camera = input.camera;
			sp.depth = input.depth;
			sp.depth.w = input.enableLinearLighting ? 1.0f : 0.0f;
			if (allocDims[0] > 0 && allocDims[1] > 0 && allocDims[2] > 0) {
				sp.uvScale = {
					float(activeDims[0]) / float(allocDims[0]),
					float(activeDims[1]) / float(allocDims[1]),
					float(activeDims[2]) / float(allocDims[2]),
					input.lightGamma
				};
				sp.halfTexel = {
					0.5f / float(allocDims[0]),
					0.5f / float(allocDims[1]),
					0.5f / float(allocDims[2]),
					input.pointLightMult
				};
			} else {
				sp.uvScale = { 0.0f, 0.0f, 0.0f, input.lightGamma };
				sp.halfTexel = { 0.0f, 0.0f, 0.0f, input.pointLightMult };
			}
			sp.info[0] = input.clusteredCount;
			sp.info[1] = input.maxGpuClustered;
			sp.info[2] = input.ownerCapacity;
			uint32_t flags = 0u;
			if (result.sceneValid) flags |= kFlagSceneProxyValid;
			if (result.particleValid) flags |= kFlagParticleProxyValid;
			if (islLoaded) flags |= kFlagInverseSquareLighting;
			if (hasActiveParticleLights) flags |= kFlagHasParticleLights;
			if (result.localAtlasValid) flags |= kFlagLocalAtlasValid;
			flags |= (input.debugMode & kProxyDebugModeMask) << kProxyDebugModeShift;
			sp.info[3] = flags;
			sampleCB->Update(sp);
			lastSceneValid = result.sceneValid;
			lastParticleValid = result.particleValid;
			lastLocalAtlasSlots = result.localAtlasValid ? localSlotCount : 0u;
			result.sampleReady = true;
			return result;
		}
	};
}
