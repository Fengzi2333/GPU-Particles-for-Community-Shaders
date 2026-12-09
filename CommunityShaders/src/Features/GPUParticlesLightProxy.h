#pragma once
#include <d3d11.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace GPUParticlesLightProxy
{
	inline constexpr uint32_t kFlagSceneProxyValid = 1u << 0u;
	inline constexpr uint32_t kFlagParticleProxyValid = 1u << 1u;
	inline constexpr uint32_t kFlagInverseSquareLighting = 1u << 2u;
	inline constexpr uint32_t kFlagHasParticleLights = 1u << 3u;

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
		uint32_t voxelDims[4]{};  // x=activeW, y=activeH, z=activeD, w=flags
	};
	static_assert(sizeof(BakeParams) == 80);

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
		ID3D11Buffer* pointConstants = nullptr;
		ID3D11Buffer* clusterCamera = nullptr;
		std::array<ID3D11ShaderResourceView*, 9> srvs{};
		ID3D11SamplerState* sampler = nullptr;
	};

	struct BakeResult
	{
		bool sceneValid = false;
		bool particleValid = false;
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
		ID3D11ShaderResourceView* srvs[9]{};
		ID3D11UnorderedAccessView* uavs[2]{};
		ID3D11SamplerState* sampler = nullptr;

		explicit ComputeGuard(ID3D11DeviceContext* a_context) : context(a_context)
		{
			if (!context) return;
			context->CSGetShader(&shader, instances, &instanceCount);
			context->CSGetConstantBuffers(0, 2, cbLow);
			context->CSGetConstantBuffers(5, 2, cbShared);
			context->CSGetConstantBuffers(12, 1, &cbCam);
			context->CSGetShaderResources(1, 9, srvs);
			context->CSGetUnorderedAccessViews(0, 2, uavs);
			context->CSGetSamplers(0, 1, &sampler);
		}

		~ComputeGuard()
		{
			if (!context) return;
			ID3D11ShaderResourceView* nullSrvs[9]{};
			ID3D11UnorderedAccessView* nullUavs[2]{};
			ID3D11Buffer* nullLow[2]{};
			ID3D11Buffer* nullShared[2]{};
			ID3D11Buffer* nullCam = nullptr;
			ID3D11SamplerState* nullSampler = nullptr;
			context->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
			context->CSSetShaderResources(1, 9, nullSrvs);
			context->CSSetConstantBuffers(0, 2, nullLow);
			context->CSSetConstantBuffers(5, 2, nullShared);
			context->CSSetConstantBuffers(12, 1, &nullCam);
			context->CSSetSamplers(0, 1, &nullSampler);

			context->CSSetShader(shader, instances, instanceCount);
			context->CSSetConstantBuffers(0, 2, cbLow);
			context->CSSetConstantBuffers(5, 2, cbShared);
			context->CSSetConstantBuffers(12, 1, &cbCam);
			context->CSSetShaderResources(1, 9, srvs);
			const UINT keepCounts[2]{ UINT(-1), UINT(-1) };
			context->CSSetUnorderedAccessViews(0, 2, uavs, keepCounts);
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

	class Manager
	{
	public:
		ProxyVolumePair sceneProxy;
		ProxyVolumePair particleProxy;
		uint32_t allocDims[3]{};
		uint32_t activeDims[3]{};
		std::unique_ptr<ConstantBuffer> bakeCB;
		std::unique_ptr<ConstantBuffer> sampleCB;
		winrt::com_ptr<ID3D11ComputeShader> bakeSceneCS;
		winrt::com_ptr<ID3D11ComputeShader> bakeParticleCS;
		bool inverseSquareState = false;
		bool bakeSceneAttempted = false;
		bool bakeParticleAttempted = false;
		uint32_t bakedSceneFrame = UINT32_MAX;
		uint32_t bakedParticleFrame = UINT32_MAX;

		void ClearShaders() noexcept
		{
			bakeSceneCS = nullptr;
			bakeParticleCS = nullptr;
			bakeSceneAttempted = false;
			bakeParticleAttempted = false;
		}

		void Reset() noexcept
		{
			ClearShaders();
			sceneProxy.Reset();
			particleProxy.Reset();
			std::fill(std::begin(allocDims), std::end(allocDims), 0u);
			std::fill(std::begin(activeDims), std::end(activeDims), 0u);
			bakeCB.reset();
			sampleCB.reset();
			bakedSceneFrame = UINT32_MAX;
			bakedParticleFrame = UINT32_MAX;
		}

		ID3D11Buffer* SampleConstantsCB() const noexcept { return sampleCB ? sampleCB->CB() : nullptr; }

		std::array<ID3D11ShaderResourceView*, 4> ProxySRVs() const noexcept
		{
			return {
				sceneProxy.irradianceSRV.get(),
				sceneProxy.directionSRV.get(),
				particleProxy.irradianceSRV.get(),
				particleProxy.directionSRV.get()
			};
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
				sceneProxy.Reset();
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
			if (allocScene && !sceneProxy.valid())
				ok = createPair(sceneProxy, "GPUParticles::SceneProxyIrradiance", "GPUParticles::SceneProxyDirection") && ok;
			if (allocParticle && !particleProxy.valid())
				ok = createPair(particleProxy, "GPUParticles::ParticleProxyIrradiance", "GPUParticles::ParticleProxyDirection") && ok;
			return ok;
		}

		bool EnsureShaders(bool islLoaded, bool needScene, bool needParticle)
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
			return (!needScene || bakeSceneCS != nullptr) && (!needParticle || bakeParticleCS != nullptr);
		}

		BakeResult Bake(ID3D11Device* device, ID3D11DeviceContext* context, const BakeInput& input,
			bool wantsScene, bool wantsParticle, bool islLoaded, bool hasActiveParticleLights)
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

			if (canProxyGrid && (bakeSceneNow || bakeParticleNow || wantsScene || wantsParticle)) {
				EnsureResources(device, desiredActive, bakeSceneNow, bakeParticleNow);
			}
			if (!sampleCB)
				sampleCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<SampleParams>(), "GPUParticles::LightProxySampleCB");

			if ((bakeSceneNow || bakeParticleNow) && activeDims[0] > 0 && activeDims[1] > 0 && activeDims[2] > 0) {
				EnsureShaders(islLoaded, bakeSceneNow, bakeParticleNow);

				const bool readyScene = bakeSceneNow && bakeSceneCS && sceneProxy.valid() && input.pointConstants;
				const bool readyParticle = bakeParticleNow && bakeParticleCS && particleProxy.valid() && input.pointConstants;

				if ((readyScene || readyParticle) && globals::state && globals::state->sharedDataCB && globals::state->featureDataCB) {
					BakeParams bp{};
					bp.invViewProj = input.invViewProj;
					bp.voxelDims[0] = activeDims[0];
					bp.voxelDims[1] = activeDims[1];
					bp.voxelDims[2] = activeDims[2];
					bp.voxelDims[3] = 0u;
					bakeCB->Update(bp);

					ComputeGuard guard(context);
					ID3D11Buffer* lowCBs[]{ input.pointConstants, bakeCB->CB() };
					ID3D11Buffer* sharedCBs[]{ globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
					context->CSSetConstantBuffers(0, 2, lowCBs);
					context->CSSetConstantBuffers(5, 2, sharedCBs);
					context->CSSetConstantBuffers(12, 1, &input.clusterCamera);
					context->CSSetShaderResources(1, 9, input.srvs.data());
					context->CSSetSamplers(0, 1, &input.sampler);

					const uint32_t gx = (activeDims[0] + 7u) / 8u;
					const uint32_t gy = (activeDims[1] + 7u) / 8u;
					const uint32_t gz = activeDims[2];

					if (readyScene) {
						ID3D11UnorderedAccessView* uavs[]{ sceneProxy.irradianceUAV.get(), sceneProxy.directionUAV.get() };
						context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
						context->CSSetShader(bakeSceneCS.get(), nullptr, 0);
						context->Dispatch(gx, gy, gz);
						result.sceneValid = true;
						bakedSceneFrame = input.frame;
					}
					if (readyParticle) {
						ID3D11UnorderedAccessView* uavs[]{ particleProxy.irradianceUAV.get(), particleProxy.directionUAV.get() };
						context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
						context->CSSetShader(bakeParticleCS.get(), nullptr, 0);
						context->Dispatch(gx, gy, gz);
						result.particleValid = true;
						bakedParticleFrame = input.frame;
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
			sp.info[3] = flags;
			sampleCB->Update(sp);
			result.sampleReady = true;
			return result;
		}
	};
}
