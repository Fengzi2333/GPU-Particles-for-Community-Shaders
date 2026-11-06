#pragma once
#include "GPUParticlesVolumeBindings.h"
#include "GPUParticlesVolumeAssets.h"
#include "GPUParticlesVolumeDiagnostics.h"
#include "Utils/D3D.h"
#include <DirectXMath.h>

namespace GPUParticlesVolume
{
	/// Independent fullscreen renderer using the shared Assets owner. No readback,
	/// eviction, downsampling or sprite fallback. Density uses one R16F mip.
	class Renderer
	{
		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;
		Ptr<ID3D11ShaderResourceView> metadataView;
		Ptr<ID3D11Buffer> metadataBuffer, frameBuffer;
		Ptr<ID3D11BlendState> blend;
		Ptr<ID3D11DepthStencilState> depth;
		Ptr<ID3D11RasterizerState> raster;
		uint32_t capacity = 0;
		bool depthReported = false;
		static void Check(HRESULT result)
		{
			if (FAILED(result))
				throw std::runtime_error("volume D3D11 resource/upload failure");
		}

	public:
		Ptr<ID3D11VertexShader> vertexShader;
		Ptr<ID3D11PixelShader> pixelShader;
		bool compilationAttempted = false;
		DrawResult lastDrawResult = DrawResult::NotReached;
		Assets assets;
		using Request = Assets::Request;
		/// Drop old assets BEFORE an explicit reload builds the next atlas. Capacity-only
		/// changes deliberately do not call this, so no asset is re-read or re-uploaded.
		void ResetAssets()
		{
			assets.Invalidate();
			metadataBuffer.Reset();
			metadataView.Reset();
			capacity = 0;
			depthReported = false;
		}
		/// A cache clear retries compilation once, without disturbing immutable assets.
		void ClearShaders()
		{
			vertexShader.Reset();
			pixelShader.Reset();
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
		void Draw(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<Request>& requests, Frame frame, ID3D11RenderTargetView* target, ID3D11ShaderResourceView* sceneDepth, ID3D11ShaderResourceView* particles, ID3D11ShaderResourceView* renderData, ID3D11ShaderResourceView* pointLighting, ID3D11ShaderResourceView* preparedTextures, ID3D11SamplerState* sampler)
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
				frame.control.x = static_cast<uint32_t>(metadata.size());
				frame.control.y = sceneDepth ? 1u : 0u;
				D3D11_MAPPED_SUBRESOURCE mapped{};
				Check(context->Map(metadataBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
				std::memcpy(mapped.pData, metadata.data(), metadata.size() * sizeof(Metadata));
				context->Unmap(metadataBuffer.Get(), 0);
				Check(context->Map(frameBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
				std::memcpy(mapped.pData, &frame, sizeof(frame));
				context->Unmap(frameBuffer.Get(), 0);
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
					desc.CullMode = D3D11_CULL_NONE;
					desc.DepthClipEnable = TRUE;
					Check(device->CreateRasterizerState(&desc, raster.GetAddressOf()));
					Util::SetResourceName(raster.Get(), "GPUParticles::VolumeRasterizer");
				}
				Bindings backup(context);
				// Explicitly detach DSV FIRST, otherwise D3D11 silently nulls t17.
				context->OMSetRenderTargets(1, &target, nullptr);
				ID3D11ShaderResourceView* resources[] = { particles, renderData, metadataView.Get(), shared.density.Get(), pointLighting };
				context->PSSetShaderResources(0, 5, resources);
				context->PSSetShaderResources(16, 1, &preparedTextures);
				context->PSSetShaderResources(17, 1, &sceneDepth);
				auto* cb = frameBuffer.Get();
				context->PSSetConstantBuffers(2, 1, &cb);
				context->PSSetSamplers(1, 1, &sampler);
				context->OMSetBlendState(blend.Get(), nullptr, ~0u);
				context->OMSetDepthStencilState(depth.Get(), 0);
				context->RSSetState(raster.Get());
				context->IASetInputLayout(nullptr);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				context->GSSetShader(nullptr, nullptr, 0);
				context->HSSetShader(nullptr, nullptr, 0);
				context->DSSetShader(nullptr, nullptr, 0);
				context->VSSetShader(vertexShader.Get(), nullptr, 0);
				context->PSSetShader(pixelShader.Get(), nullptr, 0);
				context->Draw(3, 0);
				lastDrawResult = DrawResult::Submitted;
			} catch (const std::exception& error) {
				lastDrawResult = DrawResult::UploadFailed;
				logger::warn("[GPU Particles] Volume upload/draw failed: {}; only volume skipped", error.what());
			}
		}
	};
}
