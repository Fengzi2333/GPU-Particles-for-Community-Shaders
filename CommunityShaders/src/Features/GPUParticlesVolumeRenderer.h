#pragma once
#include "GPUParticlesVolumeBindings.h"
#include "GPUParticlesVolumeAssets.h"
#include "GPUParticlesVolumeDiagnostics.h"
#include "GPUParticlesSceneMotion.h"
#include "Utils/D3D.h"
#include <DirectXMath.h>

namespace GPUParticlesVolume
{
	/// Independent instanced-box volume renderer using the shared Assets owner.
	class Renderer
	{
		struct BoxInstance
		{
			DirectX::XMFLOAT4X4 uvwToNormalizedWorld{};
			DirectX::XMUINT4 info{};
		};
		struct BoxConstants
		{
			DirectX::XMFLOAT4X4 viewProj{};
			DirectX::XMFLOAT4 eye{};
			DirectX::XMUINT4 control{};
		};
		struct ShadingParams
		{
			DirectX::XMFLOAT4 lightingParams{}; // shadowStrength, scatteringG, ambientOcclusion, maxSteps
			DirectX::XMFLOAT4 extraParams{};
		};
		struct FroxelCB
		{
			DirectX::XMFLOAT4X4 inverseClip{};
			DirectX::XMFLOAT4X4 viewProj{};
			DirectX::XMFLOAT4 eye{};
			DirectX::XMFLOAT4 viewport{};
			DirectX::XMFLOAT4 depthRange{}; // minDepth, maxDepth, tNear, tFar
			DirectX::XMUINT4 control{};     // instanceCount, validDepth, useTextureColor, frameCount
			DirectX::XMUINT4 flags{};       // x = receiveParticleLights (1=All, 2=Off)
		};
		static_assert(sizeof(BoxInstance) == 80 && sizeof(BoxConstants) == 96 && sizeof(ShadingParams) == 32 && sizeof(FroxelCB) == 208);

		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;
		struct FroxelVolumeTex
		{
			Ptr<ID3D11Texture3D> tex;
			Ptr<ID3D11ShaderResourceView> srv;
			Ptr<ID3D11UnorderedAccessView> uav;
			void Reset()
			{
				uav.Reset();
				srv.Reset();
				tex.Reset();
			}
		};
		static constexpr uint32_t kFroxelDimX = 160u;
		static constexpr uint32_t kFroxelDimY = 90u;
		static constexpr uint32_t kFroxelDimZ = 64u;
		Ptr<ID3D11ShaderResourceView> metadataView, boxInstanceView, shadingView, froxelInstanceView;
		Ptr<ID3D11Buffer> metadataBuffer, frameBuffer, boxInstanceBuffer, boxConstantBuffer, shadingBuffer, froxelCB, froxelInstanceBuffer, froxelBounceCB;
		FroxelVolumeTex froxelAlbedoSigma, froxelEmission, froxelParams, froxelLit, froxelVelocity, froxelMotion, froxelBounce, froxelScale;
		Ptr<ID3D11BlendState> blend;
		Ptr<ID3D11DepthStencilState> depth;
		Ptr<ID3D11RasterizerState> raster, froxelRaster;
		uint32_t capacity = 0, boxInstanceCapacity = 0, shadingCapacity = 0, froxelInstanceCapacity = 0;
		bool depthReported = false;
		bool froxelTexturesReady = false;
		bool froxelTexturesFailed = false;
		bool froxelMotionReady = false;
		bool froxelMotionFailed = false;
		bool froxelBounceReady = false;
		bool froxelBounceFailed = false;
		static void Check(HRESULT result)
		{
			if (FAILED(result))
				throw std::runtime_error("volume D3D11 resource/upload failure");
		}
		static void CreateFroxelTex3D(ID3D11Device* device, DXGI_FORMAT format, const char* name, FroxelVolumeTex& out)
		{
			D3D11_TEXTURE3D_DESC desc{};
			desc.Width = kFroxelDimX;
			desc.Height = kFroxelDimY;
			desc.Depth = kFroxelDimZ;
			desc.MipLevels = 1;
			desc.Format = format;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			Check(device->CreateTexture3D(&desc, nullptr, out.tex.GetAddressOf()));
			Check(device->CreateShaderResourceView(out.tex.Get(), nullptr, out.srv.GetAddressOf()));
			Check(device->CreateUnorderedAccessView(out.tex.Get(), nullptr, out.uav.GetAddressOf()));
			Util::SetResourceName(out.tex.Get(), name);
		}
		bool EnsureFroxelResources(ID3D11Device* device)
		{
			if (froxelTexturesReady)
				return true;
			if (froxelTexturesFailed)
				return false;
			try {
				CreateFroxelTex3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, "GPUParticles::FroxelAlbedoSigma", froxelAlbedoSigma);
				CreateFroxelTex3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, "GPUParticles::FroxelEmissionIntegrated", froxelEmission);
				CreateFroxelTex3D(device, DXGI_FORMAT_R8G8B8A8_UNORM, "GPUParticles::FroxelParams", froxelParams);
				CreateFroxelTex3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, "GPUParticles::FroxelLit", froxelLit);
				CreateFroxelTex3D(device, DXGI_FORMAT_R16_FLOAT, "GPUParticles::FroxelScale", froxelScale);
				D3D11_BUFFER_DESC cbDesc{};
				cbDesc.ByteWidth = sizeof(FroxelCB);
				cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				cbDesc.Usage = D3D11_USAGE_DYNAMIC;
				cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				Check(device->CreateBuffer(&cbDesc, nullptr, froxelCB.GetAddressOf()));
				Util::SetResourceName(froxelCB.Get(), "GPUParticles::FroxelCB");
				froxelTexturesReady = true;
				return true;
			} catch (const std::exception& error) {
				froxelTexturesFailed = true;
				froxelAlbedoSigma.Reset();
				froxelEmission.Reset();
				froxelParams.Reset();
				froxelLit.Reset();
				froxelScale.Reset();
				froxelCB.Reset();
				logger::warn("[GPU Particles] Froxel 3D resource allocation failed ({}); falling back to OBB raymarch", error.what());
				return false;
			}
		}
		bool EnsureFroxelMotionResources(ID3D11Device* device)
		{
			if (froxelMotionReady)
				return true;
			if (froxelMotionFailed)
				return false;
			try {
				CreateFroxelTex3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, "GPUParticles::FroxelVelocity", froxelVelocity);
				CreateFroxelTex3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, "GPUParticles::FroxelMotion", froxelMotion);
				froxelMotionReady = true;
				return true;
			} catch (const std::exception& error) {
				froxelMotionFailed = true;
				froxelVelocity.Reset();
				froxelMotion.Reset();
				logger::warn("[GPU Particles] Froxel motion 3D allocation failed ({}); volume T2 motion disabled", error.what());
				return false;
			}
		}
		bool EnsureFroxelBounceResources(ID3D11Device* device)
		{
			if (froxelBounceReady)
				return true;
			if (froxelBounceFailed)
				return false;
			try {
				CreateFroxelTex3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, "GPUParticles::FroxelBounce", froxelBounce);
				D3D11_BUFFER_DESC cbDesc{};
				cbDesc.ByteWidth = sizeof(DirectX::XMUINT4);
				cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				cbDesc.Usage = D3D11_USAGE_DYNAMIC;
				cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				Check(device->CreateBuffer(&cbDesc, nullptr, froxelBounceCB.GetAddressOf()));
				Util::SetResourceName(froxelBounceCB.Get(), "GPUParticles::FroxelBounceCB");
				froxelBounceReady = true;
				return true;
			} catch (const std::exception& error) {
				froxelBounceFailed = true;
				froxelBounce.Reset();
				froxelBounceCB.Reset();
				logger::warn("[GPU Particles] Froxel bounce 3D allocation failed ({}); volume T5 disabled", error.what());
				return false;
			}
		}

	public:
		Ptr<ID3D11VertexShader> vertexShader, froxelApplyVS;
		Ptr<ID3D11PixelShader> pixelShader, froxelApplyPS;
		Ptr<ID3D11ComputeShader> froxelInjectCS, froxelLightCS, froxelIntegrateCS;
		std::array<Ptr<ID3D11ComputeShader>, 3> froxelBounceCS;
		std::array<bool, 3> froxelBounceAttempted{};
		bool compilationAttempted = false;
		DrawResult lastDrawResult = DrawResult::NotReached;
		Assets assets;
		using Request = Assets::Request;
		struct BounceInputs
		{
			ID3D11Buffer* constants = nullptr;
			ID3D11Buffer* camera = nullptr;
			ID3D11ShaderResourceView* workingDepth = nullptr;
			ID3D11ShaderResourceView* radiance = nullptr;
			ID3D11ShaderResourceView* noise = nullptr;
			ID3D11ShaderResourceView* normals = nullptr;
			ID3D11SamplerState* pointClamp = nullptr;
			ID3D11SamplerState* linearClamp = nullptr;
			uint32_t frame = 0;
			uint32_t resolutionMode = 0;
			bool debugIsolate = false;
		};
		struct PointLightInputs
		{
			ID3D11Buffer* constants = nullptr;
			ID3D11ShaderResourceView* lights = nullptr;
			ID3D11ShaderResourceView* list = nullptr;
			ID3D11ShaderResourceView* grid = nullptr;
			ID3D11ShaderResourceView* shadows = nullptr;
			ID3D11ShaderResourceView* rooms = nullptr;
			ID3D11ShaderResourceView* shadowMap = nullptr;
			ID3D11ShaderResourceView* extraLights = nullptr;
			ID3D11ShaderResourceView* totalCount = nullptr;
			ID3D11ShaderResourceView* owners = nullptr;
		};
		/// Drop old assets BEFORE an explicit reload builds the next atlas. Capacity-only
		/// changes deliberately do not call this, so no asset is re-read or re-uploaded.
		void ResetAssets()
		{
			assets.Invalidate();
			metadataBuffer.Reset();
			metadataView.Reset();
			boxInstanceBuffer.Reset();
			boxInstanceView.Reset();
			boxConstantBuffer.Reset();
			shadingBuffer.Reset();
			shadingView.Reset();
			froxelInstanceView.Reset();
			froxelInstanceBuffer.Reset();
			froxelCB.Reset();
			froxelAlbedoSigma.Reset();
			froxelEmission.Reset();
			froxelParams.Reset();
			froxelLit.Reset();
			froxelScale.Reset();
			froxelVelocity.Reset();
			froxelMotion.Reset();
			froxelBounce.Reset();
			froxelBounceCB.Reset();
			capacity = 0;
			boxInstanceCapacity = 0;
			shadingCapacity = 0;
			froxelInstanceCapacity = 0;
			depthReported = false;
			froxelTexturesReady = false;
			froxelTexturesFailed = false;
			froxelMotionReady = false;
			froxelMotionFailed = false;
			froxelBounceReady = false;
			froxelBounceFailed = false;
		}
		/// A cache clear retries compilation once, without disturbing immutable assets.
		void ClearShaders()
		{
			vertexShader.Reset();
			pixelShader.Reset();
			froxelApplyVS.Reset();
			froxelApplyPS.Reset();
			froxelInjectCS.Reset();
			froxelLightCS.Reset();
			froxelIntegrateCS.Reset();
			froxelBounceCS = {};
			froxelBounceAttempted = {};
			compilationAttempted = false;
		}
		/// Strict Data-relative author path -> canonical path relative to Data/Volumes.
		static std::string AssetKey(std::string path)
		{
			return Assets::AssetKey(std::move(path));
		}
		/// Create one padded atlas in deterministic emitter order, rejecting only a new
		/// asset that would push actual dimensions/holes/padding beyond 128 MiB.
		void LoadAssets(ID3D11Device* device, const std::vector<Request>& requests)
		{
			assets.LoadAssets(device, requests);
		}
		/// Upload current emitter ranges to DYNAMIC CPU-write storage and draw once.
		/// The caller supplies the current camera snapshot and outer material/light guards.
		void Draw(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<Request>& requests, Frame frame, const DirectX::XMFLOAT4X4& viewProj, ID3D11RenderTargetView* target, ID3D11ShaderResourceView* sceneDepth, ID3D11ShaderResourceView* particles, ID3D11ShaderResourceView* renderData, ID3D11ShaderResourceView* pointLighting, ID3D11ShaderResourceView* preparedTextures, ID3D11SamplerState* sampler,
			ID3D11RenderTargetView* motionTarget = nullptr, GPUParticlesSceneMotion::BlendVariants* motionBlends = nullptr, const PointLightInputs& pointInputs = {}, const BounceInputs& bounceInputs = {})
		{
			lastDrawResult = DrawResult::MissingInputs;
			if (!vertexShader || !pixelShader || !particles || !renderData || !target)
				return;
			lastDrawResult = DrawResult::NoAcceptedAssets;
			const auto shared = assets.View();
			if (!shared.density)
				return;
			auto metadata = assets.Describe(requests);
			if (metadata.empty())
				return;
			if (sceneDepth) {
				D3D11_SHADER_RESOURCE_VIEW_DESC description{};
				sceneDepth->GetDesc(&description);
				// The production PS consumes one resolved scalar Texture2D. Do not
				// let an MSAA/array or integer view silently turn wall depth into sky.
				if (description.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
					(description.Format != DXGI_FORMAT_R32_FLOAT && description.Format != DXGI_FORMAT_R16_UNORM &&
						description.Format != DXGI_FORMAT_R24_UNORM_X8_TYPELESS && description.Format != DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS))
					sceneDepth = nullptr;
			}
			if (!sceneDepth && !depthReported) {
				depthReported = true;
				logger::warn("[GPU Particles] Volume depth unavailable: depth-tested volume emitters skipped (DepthTest=Off remains visible)");
			}
			try {
				if (!metadataBuffer || capacity != metadata.size()) {
					metadataView.Reset();
					metadataBuffer.Reset();
					capacity = static_cast<uint32_t>(metadata.size());
					D3D11_BUFFER_DESC desc{};
					desc.ByteWidth = sizeof(Metadata) * capacity;
					desc.StructureByteStride = sizeof(Metadata);
					desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
					desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
					desc.Usage = D3D11_USAGE_DYNAMIC;
					desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
					Check(device->CreateBuffer(&desc, nullptr, metadataBuffer.GetAddressOf()));
					Check(device->CreateShaderResourceView(metadataBuffer.Get(), nullptr, metadataView.GetAddressOf()));
					Util::SetResourceName(metadataBuffer.Get(), "GPUParticles::VolumeMetadata");
					Util::SetResourceName(metadataView.Get(), "GPUParticles::VolumeMetadataSRV");
				}
				if (!frameBuffer) {
					D3D11_BUFFER_DESC desc{};
					desc.ByteWidth = sizeof(Frame);
					desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
					desc.Usage = D3D11_USAGE_DYNAMIC;
					desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
					Check(device->CreateBuffer(&desc, nullptr, frameBuffer.GetAddressOf()));
					Util::SetResourceName(frameBuffer.Get(), "GPUParticles::VolumeFrame");
				}
				if (!boxConstantBuffer) {
					D3D11_BUFFER_DESC desc{};
					desc.ByteWidth = sizeof(BoxConstants);
					desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
					desc.Usage = D3D11_USAGE_DYNAMIC;
					desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
					Check(device->CreateBuffer(&desc, nullptr, boxConstantBuffer.GetAddressOf()));
					Util::SetResourceName(boxConstantBuffer.Get(), "GPUParticles::VolumeBoxCB");
				}
				std::vector<BoxInstance> instances;
				std::vector<ShadingParams> shadingParams;
				shadingParams.reserve(metadata.size());
				for (uint32_t metaIdx = 0; metaIdx < static_cast<uint32_t>(metadata.size()); ++metaIdx) {
					const auto& m = metadata[metaIdx];
					ShadingParams sp{};
					if (metaIdx < requests.size()) {
						sp.lightingParams = {
							requests[metaIdx].shadowStrength,
							requests[metaIdx].scatteringG,
							requests[metaIdx].ambientOcclusion,
							static_cast<float>(requests[metaIdx].maxSteps)
						};
						sp.extraParams = { requests[metaIdx].multiScatter, 0.0f, 0.0f, 0.0f };
					} else {
						sp.lightingParams = { 1.0f, 0.45f, 1.0f, 48.0f };
						sp.extraParams = { 0.25f, 0.0f, 0.0f, 0.0f };
					}
					shadingParams.push_back(sp);
					DirectX::XMVECTOR det{};
					const auto inv = DirectX::XMMatrixInverse(&det, DirectX::XMLoadFloat4x4(&m.normalizedWorldToUVW));
					const float detVal = DirectX::XMVectorGetX(det);
					if (!std::isfinite(detVal) || detVal == 0.0f)
						continue;
					DirectX::XMFLOAT4X4 uvwToWorld{};
					DirectX::XMStoreFloat4x4(&uvwToWorld, inv);
					const uint32_t flipWinding = detVal < 0.0f ? 1u : 0u;
					for (uint32_t s = 0; s < m.slots.y; ++s) {
						BoxInstance inst{};
						inst.uvwToNormalizedWorld = uvwToWorld;
						inst.info = { metaIdx, m.slots.x + s, flipWinding, 0u };
						instances.push_back(inst);
					}
				}
				if (instances.empty())
					return;
				if (!shadingBuffer || shadingCapacity < shadingParams.size()) {
					shadingView.Reset();
					shadingBuffer.Reset();
					shadingCapacity = static_cast<uint32_t>(shadingParams.size());
					D3D11_BUFFER_DESC desc{};
					desc.ByteWidth = sizeof(ShadingParams) * shadingCapacity;
					desc.StructureByteStride = sizeof(ShadingParams);
					desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
					desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
					desc.Usage = D3D11_USAGE_DYNAMIC;
					desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
					Check(device->CreateBuffer(&desc, nullptr, shadingBuffer.GetAddressOf()));
					Check(device->CreateShaderResourceView(shadingBuffer.Get(), nullptr, shadingView.GetAddressOf()));
					Util::SetResourceName(shadingBuffer.Get(), "GPUParticles::VolumeShading");
					Util::SetResourceName(shadingView.Get(), "GPUParticles::VolumeShadingSRV");
				}
				if (!boxInstanceBuffer || boxInstanceCapacity < instances.size()) {
					boxInstanceView.Reset();
					boxInstanceBuffer.Reset();
					boxInstanceCapacity = static_cast<uint32_t>(instances.size());
					D3D11_BUFFER_DESC desc{};
					desc.ByteWidth = sizeof(BoxInstance) * boxInstanceCapacity;
					desc.StructureByteStride = sizeof(BoxInstance);
					desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
					desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
					desc.Usage = D3D11_USAGE_DYNAMIC;
					desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
					Check(device->CreateBuffer(&desc, nullptr, boxInstanceBuffer.GetAddressOf()));
					Check(device->CreateShaderResourceView(boxInstanceBuffer.Get(), nullptr, boxInstanceView.GetAddressOf()));
					Util::SetResourceName(boxInstanceBuffer.Get(), "GPUParticles::VolumeBoxInstances");
					Util::SetResourceName(boxInstanceView.Get(), "GPUParticles::VolumeBoxInstancesSRV");
				}
				frame.control.x = static_cast<uint32_t>(metadata.size());
				frame.control.y = sceneDepth ? 1u : 0u;
				D3D11_MAPPED_SUBRESOURCE mapped{};
				Check(context->Map(metadataBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
				std::memcpy(mapped.pData, metadata.data(), metadata.size() * sizeof(Metadata));
				context->Unmap(metadataBuffer.Get(), 0);
				Check(context->Map(frameBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
				std::memcpy(mapped.pData, &frame, sizeof(frame));
				context->Unmap(frameBuffer.Get(), 0);
				Check(context->Map(boxInstanceBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
				std::memcpy(mapped.pData, instances.data(), instances.size() * sizeof(BoxInstance));
				context->Unmap(boxInstanceBuffer.Get(), 0);
				BoxConstants boxCB{};
				boxCB.viewProj = viewProj;
				boxCB.eye = frame.eye;
				boxCB.control = { static_cast<uint32_t>(instances.size()), 0u, 0u, 0u };
				Check(context->Map(boxConstantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
				std::memcpy(mapped.pData, &boxCB, sizeof(boxCB));
				context->Unmap(boxConstantBuffer.Get(), 0);
				Check(context->Map(shadingBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
				std::memcpy(mapped.pData, shadingParams.data(), shadingParams.size() * sizeof(ShadingParams));
				context->Unmap(shadingBuffer.Get(), 0);
				if (!blend) {
					D3D11_BLEND_DESC desc{};
					auto& rt = desc.RenderTarget[0];
					rt.BlendEnable = TRUE;
					rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
					rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
					rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
					rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
					Check(device->CreateBlendState(&desc, blend.GetAddressOf()));
					Util::SetResourceName(blend.Get(), "GPUParticles::VolumeBlend");
				}
				if (!depth) {
					D3D11_DEPTH_STENCIL_DESC desc{};
					desc.DepthEnable = FALSE;
					desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
					desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
					Check(device->CreateDepthStencilState(&desc, depth.GetAddressOf()));
					Util::SetResourceName(depth.Get(), "GPUParticles::VolumeDepth");
				}
				if (!raster) {
					D3D11_RASTERIZER_DESC desc{};
					desc.FillMode = D3D11_FILL_SOLID;
					desc.CullMode = D3D11_CULL_FRONT;
					desc.DepthClipEnable = FALSE;
					Check(device->CreateRasterizerState(&desc, raster.GetAddressOf()));
					Util::SetResourceName(raster.Get(), "GPUParticles::VolumeRasterizer");
				}
				auto* motionBlend = motionTarget && motionBlends ? motionBlends->Get(device, blend.Get(), 2) : nullptr;
				const bool useFroxel = froxelInjectCS && froxelLightCS && froxelIntegrateCS && froxelApplyVS && froxelApplyPS && EnsureFroxelResources(device);
				if (useFroxel) {
					std::vector<DirectX::XMUINT4> froxelInstances;
					froxelInstances.reserve(instances.size());
					for (const auto& inst : instances)
						froxelInstances.push_back(inst.info);
					if (!froxelInstanceBuffer || froxelInstanceCapacity < froxelInstances.size()) {
						froxelInstanceView.Reset();
						froxelInstanceBuffer.Reset();
						froxelInstanceCapacity = static_cast<uint32_t>(froxelInstances.size());
						D3D11_BUFFER_DESC desc{};
						desc.ByteWidth = sizeof(DirectX::XMUINT4) * froxelInstanceCapacity;
						desc.StructureByteStride = sizeof(DirectX::XMUINT4);
						desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
						desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
						desc.Usage = D3D11_USAGE_DYNAMIC;
						desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
						Check(device->CreateBuffer(&desc, nullptr, froxelInstanceBuffer.GetAddressOf()));
						Check(device->CreateShaderResourceView(froxelInstanceBuffer.Get(), nullptr, froxelInstanceView.GetAddressOf()));
						Util::SetResourceName(froxelInstanceBuffer.Get(), "GPUParticles::FroxelInstances");
						Util::SetResourceName(froxelInstanceView.Get(), "GPUParticles::FroxelInstancesSRV");
					}
					Check(context->Map(froxelInstanceBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
					std::memcpy(mapped.pData, froxelInstances.data(), froxelInstances.size() * sizeof(DirectX::XMUINT4));
					context->Unmap(froxelInstanceBuffer.Get(), 0);
					FroxelCB fcb{};
					fcb.inverseClip = frame.inverseClip;
					fcb.viewProj = viewProj;
					fcb.eye = frame.eye;
					fcb.eye.w = bounceInputs.debugIsolate ? 1.0f : 0.0f;
					fcb.viewport = frame.viewport;
					fcb.depthRange = { frame.depthRange.x, frame.depthRange.y, 16.0f, 8192.0f };
					fcb.control = { static_cast<uint32_t>(froxelInstances.size()), frame.control.y, frame.control.z, frame.control.w };
					uint32_t froxelReceivePolicy = 2u;
					uint32_t froxelReceiveMask = 0u;
					for (const auto& req : requests) {
						froxelReceiveMask |= (req.receiveLightMask & 0xFFu);
						if (req.receiveParticleLights != 2u) {
							froxelReceivePolicy = 1u;
						}
					}
					fcb.flags = { static_cast<uint32_t>((froxelReceivePolicy & 3u) | ((froxelReceiveMask & 0xFFu) << 8u) | (1u << 16u)), 0u, 0u, 0u };
					Check(context->Map(froxelCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
					std::memcpy(mapped.pData, &fcb, sizeof(fcb));
					context->Unmap(froxelCB.Get(), 0);
					if (!froxelRaster) {
						D3D11_RASTERIZER_DESC desc{};
						desc.FillMode = D3D11_FILL_SOLID;
						desc.CullMode = D3D11_CULL_NONE;
						desc.DepthClipEnable = FALSE;
						Check(device->CreateRasterizerState(&desc, froxelRaster.GetAddressOf()));
						Util::SetResourceName(froxelRaster.Get(), "GPUParticles::FroxelRasterizer");
					}

					Bindings backup(context);
					FroxelCSBindings csBackup(context);
					// Detach DSV FIRST so t17 / CS SRVs never conflict with an active DSV.
					ID3D11RenderTargetView* targets[]{ target, motionBlend ? motionTarget : nullptr };
					context->OMSetRenderTargets(motionBlend ? 2u : 1u, targets, nullptr);

					FroxelCSBindings::MirrorPixelGlobalsToCompute(context);
					auto* fcbPtr = froxelCB.Get();
					context->CSSetConstantBuffers(2, 1, &fcbPtr);
					context->CSSetSamplers(1, 1, &sampler);

					constexpr UINT gx = (kFroxelDimX + 7u) / 8u;
					constexpr UINT gy = (kFroxelDimY + 7u) / 8u;
					constexpr UINT gz = (kFroxelDimZ + 3u) / 4u;
					ID3D11UnorderedAccessView* nullUavs[5]{};
					ID3D11ShaderResourceView* nullSrvs[9]{};
					const bool froxelMotionActive = motionBlend != nullptr && EnsureFroxelMotionResources(device);

					// Pass 1: Inject all volume particles into shared 3D froxel grid.
					ID3D11ShaderResourceView* injectSrvs[] = { particles, renderData, metadataView.Get(), shared.density.Get(), froxelInstanceView.Get(), shadingView.Get() };
					context->CSSetShaderResources(0, 6, injectSrvs);
					context->CSSetShaderResources(16, 1, &preparedTextures);
					ID3D11UnorderedAccessView* injectUavs[] = { froxelAlbedoSigma.uav.Get(), froxelEmission.uav.Get(), froxelParams.uav.Get(), froxelMotionActive ? froxelVelocity.uav.Get() : nullptr, froxelScale.uav.Get() };
					context->CSSetUnorderedAccessViews(0, 5, injectUavs, nullptr);
					context->CSSetShader(froxelInjectCS.Get(), nullptr, 0);
					context->Dispatch(gx, gy, gz);
					context->CSSetUnorderedAccessViews(0, 5, nullUavs, nullptr);
					context->CSSetShaderResources(0, 6, nullSrvs);

					// Pass 1.5 (optional T5): Evaluate SSGI screen-space bounce at non-empty froxels.
					const uint32_t bounceMode = std::min(bounceInputs.resolutionMode, 2u);
					auto* bounceShader = froxelBounceCS[bounceMode].Get();
					const bool froxelBounceActive = bounceShader && bounceInputs.constants && bounceInputs.camera &&
						bounceInputs.workingDepth && bounceInputs.radiance &&
						bounceInputs.normals && bounceInputs.pointClamp && bounceInputs.linearClamp && EnsureFroxelBounceResources(device);
					if (froxelBounceActive) {
						const DirectX::XMUINT4 bounceParams{ 0u, 0u, bounceInputs.frame, 0u };
						Check(context->Map(froxelBounceCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
						std::memcpy(mapped.pData, &bounceParams, sizeof(bounceParams));
						context->Unmap(froxelBounceCB.Get(), 0);
						ID3D11Buffer* bCBs[]{ froxelBounceCB.Get(), bounceInputs.constants };
						context->CSSetConstantBuffers(0, 2, bCBs);
						context->CSSetConstantBuffers(12, 1, &bounceInputs.camera);
						ID3D11ShaderResourceView* bScene[]{ bounceInputs.workingDepth, nullptr, bounceInputs.radiance, nullptr };
						context->CSSetShaderResources(0, 4, bScene);
						ID3D11ShaderResourceView* bInputs[]{ bounceInputs.normals, froxelAlbedoSigma.srv.Get() };
						context->CSSetShaderResources(8, 2, bInputs);
						ID3D11SamplerState* bSamplers[]{ bounceInputs.pointClamp, bounceInputs.linearClamp };
						context->CSSetSamplers(0, 2, bSamplers);
						auto* bUav = froxelBounce.uav.Get();
						context->CSSetUnorderedAccessViews(5, 1, &bUav, nullptr);
						context->CSSetShader(bounceShader, nullptr, 0);
						context->Dispatch(gx, gy, gz);
						ID3D11UnorderedAccessView* nullUav5 = nullptr;
						context->CSSetUnorderedAccessViews(5, 1, &nullUav5, nullptr);
						ID3D11ShaderResourceView* nullBounceSrvs[4]{};
						context->CSSetShaderResources(0, 4, nullBounceSrvs);
						context->CSSetShaderResources(8, 2, nullBounceSrvs);
						FroxelCSBindings::MirrorPixelGlobalsToCompute(context);
						context->CSSetConstantBuffers(2, 1, &fcbPtr);
						context->CSSetSamplers(1, 1, &sampler);
					}

					// Pass 2: Evaluate lighting + cross-cloud froxel self-shadowing, Volume AO, and real 3D point shadows.
					ID3D11ShaderResourceView* lightSrvs[] = { froxelAlbedoSigma.srv.Get(), froxelEmission.srv.Get(), froxelParams.srv.Get(), froxelBounceActive ? froxelBounce.srv.Get() : nullptr, froxelScale.srv.Get() };
					context->CSSetShaderResources(0, 5, lightSrvs);
					ID3D11ShaderResourceView* pointSrvs[] = {
						pointInputs.lights, pointInputs.list, pointInputs.grid, pointInputs.shadows, pointInputs.rooms,
						pointInputs.shadowMap, pointInputs.extraLights, pointInputs.totalCount, pointInputs.owners
					};
					context->CSSetShaderResources(60, 9, pointSrvs);
					if (pointInputs.constants)
						context->CSSetConstantBuffers(7, 1, &pointInputs.constants);
					ID3D11UnorderedAccessView* lightUavs[] = { froxelLit.uav.Get() };
					context->CSSetUnorderedAccessViews(0, 1, lightUavs, nullptr);
					context->CSSetShader(froxelLightCS.Get(), nullptr, 0);
					context->Dispatch(gx, gy, gz);
					context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
					context->CSSetShaderResources(0, 5, nullSrvs);
					context->CSSetShaderResources(60, 9, nullSrvs);

					// Pass 3: Front-to-back Beer-Lambert integration (reuses froxelEmission as integrated output).
					ID3D11ShaderResourceView* intSrvs[] = { froxelLit.srv.Get(), froxelMotionActive ? froxelVelocity.srv.Get() : nullptr };
					context->CSSetShaderResources(0, froxelMotionActive ? 2u : 1u, intSrvs);
					ID3D11UnorderedAccessView* intUavs[] = { froxelEmission.uav.Get(), froxelMotionActive ? froxelMotion.uav.Get() : nullptr };
					context->CSSetUnorderedAccessViews(0, froxelMotionActive ? 2u : 1u, intUavs, nullptr);
					context->CSSetShader(froxelIntegrateCS.Get(), nullptr, 0);
					context->Dispatch(gx, gy, 1u);
					context->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
					context->CSSetShaderResources(0, 2, nullSrvs);

					// Pass 4: Composite integrated froxel grid with scene depth occlusion.
					ID3D11ShaderResourceView* applySrvs[] = { froxelEmission.srv.Get(), froxelMotionActive ? froxelMotion.srv.Get() : nullptr };
					context->PSSetShaderResources(0, froxelMotionActive ? 2u : 1u, applySrvs);
					context->PSSetShaderResources(17, 1, &sceneDepth);
					context->PSSetConstantBuffers(2, 1, &fcbPtr);
					context->PSSetSamplers(1, 1, &sampler);
					context->OMSetBlendState(motionBlend ? motionBlend : blend.Get(), nullptr, ~0u);
					context->OMSetDepthStencilState(depth.Get(), 0);
					context->RSSetState(froxelRaster.Get());
					context->IASetInputLayout(nullptr);
					context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
					context->GSSetShader(nullptr, nullptr, 0);
					context->HSSetShader(nullptr, nullptr, 0);
					context->DSSetShader(nullptr, nullptr, 0);
					context->VSSetShader(froxelApplyVS.Get(), nullptr, 0);
					context->PSSetShader(froxelApplyPS.Get(), nullptr, 0);
					context->Draw(3, 0);
					lastDrawResult = DrawResult::Submitted;
					return;
				}
				Bindings backup(context);
				// Explicitly detach DSV FIRST, otherwise D3D11 silently nulls t17.
				ID3D11RenderTargetView* targets[]{ target, motionBlend ? motionTarget : nullptr };
				context->OMSetRenderTargets(motionBlend ? 2u : 1u, targets, nullptr);
				ID3D11ShaderResourceView* vsResources[] = { particles, renderData, metadataView.Get(), boxInstanceView.Get() };
				context->VSSetShaderResources(0, 4, vsResources);
				auto* vcb = boxConstantBuffer.Get();
				context->VSSetConstantBuffers(0, 1, &vcb);
				ID3D11ShaderResourceView* resources[] = { particles, renderData, metadataView.Get(), shared.density.Get(), pointLighting, shadingView.Get() };
				context->PSSetShaderResources(0, 6, resources);
				context->PSSetShaderResources(16, 1, &preparedTextures);
				context->PSSetShaderResources(17, 1, &sceneDepth);
				ID3D11ShaderResourceView* obbPointSrvs[] = {
					pointInputs.lights, pointInputs.list, pointInputs.grid, pointInputs.shadows, pointInputs.rooms,
					pointInputs.shadowMap, pointInputs.extraLights, pointInputs.totalCount, pointInputs.owners
				};
				context->PSSetShaderResources(60, 9, obbPointSrvs);
				auto* cb = frameBuffer.Get();
				context->PSSetConstantBuffers(2, 1, &cb);
				context->PSSetConstantBuffers(7, 1, &pointInputs.constants);
				context->PSSetSamplers(1, 1, &sampler);
				context->OMSetBlendState(motionBlend ? motionBlend : blend.Get(), nullptr, ~0u);
				context->OMSetDepthStencilState(depth.Get(), 0);
				context->RSSetState(raster.Get());
				context->IASetInputLayout(nullptr);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				context->GSSetShader(nullptr, nullptr, 0);
				context->HSSetShader(nullptr, nullptr, 0);
				context->DSSetShader(nullptr, nullptr, 0);
				context->VSSetShader(vertexShader.Get(), nullptr, 0);
				context->PSSetShader(pixelShader.Get(), nullptr, 0);
				context->DrawInstanced(36, static_cast<UINT>(instances.size()), 0, 0);
				lastDrawResult = DrawResult::Submitted;
			} catch (const std::exception& error) {
				lastDrawResult = DrawResult::UploadFailed;
				logger::warn("[GPU Particles] Volume upload/draw failed: {}; only volume skipped", error.what());
			}
		}
	};
}
