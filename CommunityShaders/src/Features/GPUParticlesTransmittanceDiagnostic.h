#pragma once
#include "GPUParticlesTransmittanceBindings.h"
#include "GPUParticlesTransmittanceData.h"
#include "GPUParticlesTransmittanceCapture.h"
#include "Utils/D3D.h"
#include <cstddef>
#include <stdexcept>

namespace GPUParticlesTransmittance
{
	struct DiagnosticParameters
	{
		DirectX::XMFLOAT4 viewport{};
		DirectX::XMUINT4 selection{}; // mode, cascade, layer, reserved
		DirectX::XMFLOAT4 receiver{}; // normalized LIGHT TRAVEL depth
	};
	static_assert(sizeof(DiagnosticParameters) == 48);
	static_assert(offsetof(DiagnosticParameters, viewport) == 0 && offsetof(DiagnosticParameters, selection) == 16 && offsetof(DiagnosticParameters, receiver) == 32);

	/** @brief Stateless-field late renderer. Owns two small buffers, never a preview texture or historical field. */
	class Diagnostic
	{
		template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
		Ptr<ID3D11VertexShader> vertex;
		Ptr<ID3D11PixelShader> pixel;
		Ptr<ID3D11Buffer> frameBuffer, parametersBuffer;
		Ptr<ID3D11RasterizerState> raster;
		Ptr<ID3D11DepthStencilState> depth;
		bool attempted = false, failed = false;
		static void Check(HRESULT result) { if (FAILED(result)) throw std::runtime_error("L4 diagnostic resource/upload failure"); }
		static void Upload(ID3D11DeviceContext* context, ID3D11Buffer* buffer, const void* source, size_t bytes)
		{
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
			std::memcpy(mapped.pData, source, bytes);
			context->Unmap(buffer, 0);
		}
		void Prepare(ID3D11Device* device)
		{
			if (attempted) return;
			attempted = true;
			vertex.Attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeVS.hlsl", {}, "vs_5_0")));
			pixel.Attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceDiagnosticPS.hlsl", {}, "ps_5_0")));
			if (!vertex || !pixel) throw std::runtime_error("L4 diagnostic shader unavailable");
			Util::SetResourceName(vertex.Get(), "GPUParticles::TransmittanceDiagnosticVS");
			Util::SetResourceName(pixel.Get(), "GPUParticles::TransmittanceDiagnosticPS");
			D3D11_BUFFER_DESC buffer{};
			buffer.ByteWidth = sizeof(Constants);
			buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			buffer.Usage = D3D11_USAGE_DYNAMIC;
			buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			Check(device->CreateBuffer(&buffer, nullptr, &frameBuffer));
			Util::SetResourceName(frameBuffer.Get(), "GPUParticles::TransmittanceDiagnosticField");
			buffer.ByteWidth = sizeof(DiagnosticParameters);
			Check(device->CreateBuffer(&buffer, nullptr, &parametersBuffer));
			Util::SetResourceName(parametersBuffer.Get(), "GPUParticles::TransmittanceDiagnosticParameters");
			D3D11_RASTERIZER_DESC rasterDescription{};
			rasterDescription.FillMode = D3D11_FILL_SOLID;
			rasterDescription.CullMode = D3D11_CULL_NONE;
			rasterDescription.DepthClipEnable = TRUE;
			Check(device->CreateRasterizerState(&rasterDescription, &raster));
			Util::SetResourceName(raster.Get(), "GPUParticles::TransmittanceDiagnosticRaster");
			D3D11_DEPTH_STENCIL_DESC depthDescription{};
			depthDescription.DepthFunc = D3D11_COMPARISON_ALWAYS;
			Check(device->CreateDepthStencilState(&depthDescription, &depth));
			Util::SetResourceName(depth.Get(), "GPUParticles::TransmittanceDiagnosticDepth");
		}
	public:
		/** @brief Explicit cache/resource recovery. No per-frame automatic shader or Map retry. */
		void Reset()
		{
			vertex.Reset(); pixel.Reset(); frameBuffer.Reset(); parametersBuffer.Reset(); raster.Reset(); depth.Reset();
			attempted = failed = false;
		}
		/** @brief Failure status only, independent of the producer's current publication. */
		bool Failed() const { return failed; }
		/** @brief Draws an already strictly queried current field into the existing main target, restoring all touched state. */
		bool Draw(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
			const Field& field, Mode mode, uint32_t cascade, uint32_t layer, float travelDepth, const D3D11_VIEWPORT& viewport, Capture* capture = nullptr)
		{
			if (!device || !context || !target || !field || mode == Mode::Off || uint32_t(mode) > uint32_t(Mode::Transmittance) ||
				!field.configuration.Bytes() || cascade >= 2 || layer >= field.configuration.layers ||
				!std::isfinite(travelDepth) || travelDepth < 0 || travelDepth > 1 ||
				!std::isfinite(viewport.TopLeftX) || !std::isfinite(viewport.TopLeftY) ||
				!std::isfinite(viewport.Width) || !std::isfinite(viewport.Height) || viewport.Width <= 0 || viewport.Height <= 0 || failed) return false;
			try {
				Prepare(device);
				Ptr<ID3D11Resource> targetResource;
				target->GetResource(&targetResource);
				Bindings saved(context, { targetResource.Get(), nullptr });
				DiagnosticParameters parameters{ { viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height },
					{ uint32_t(mode), cascade, layer, 0 }, { travelDepth, 0, 0, 0 } };
				Upload(context, frameBuffer.Get(), &field.constants, sizeof(Constants));
				Upload(context, parametersBuffer.Get(), &parameters, sizeof(parameters));
				auto* frame = frameBuffer.Get(); auto* controls = parametersBuffer.Get();
				context->PSSetConstantBuffers(3, 1, &frame);
				context->PSSetConstantBuffers(4, 1, &controls);
				auto* view = field.prefix;
				context->PSSetShaderResources(0, 1, &view);
				context->OMSetRenderTargets(1, &target, nullptr);
				context->OMSetBlendState(nullptr, nullptr, UINT(-1));
				context->OMSetDepthStencilState(depth.Get(), 0);
				context->RSSetState(raster.Get());
				context->RSSetViewports(1, &viewport);
				context->IASetInputLayout(nullptr);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				context->VSSetShader(vertex.Get(), nullptr, 0);
				context->HSSetShader(nullptr, nullptr, 0);
				context->DSSetShader(nullptr, nullptr, 0);
				context->GSSetShader(nullptr, nullptr, 0);
				context->PSSetShader(pixel.Get(), nullptr, 0);
				if (capture) capture->ObserveDiagnostic(context, field, mode, cascade, layer, travelDepth);
				context->Draw(3, 0);
				return true;
			} catch (...) { failed = true; return false; }
		}
	};
}
