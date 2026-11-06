#pragma once
#include <array>
#include <d3d11.h>
#include <wrl/client.h>

namespace GPUParticlesVolume
{
	/// Restores every state changed by the fullscreen volume pass, including slots
	/// outside the engine's small post-FX backup. Material/light slots have outer guards.
	class Bindings
	{
		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;
		ID3D11DeviceContext* context;
		std::array<Ptr<ID3D11ShaderResourceView>, 7> resources;
		Ptr<ID3D11Buffer> constant;
		Ptr<ID3D11SamplerState> sampler;
		Ptr<ID3D11VertexShader> vertex;
		Ptr<ID3D11PixelShader> pixel;
		Ptr<ID3D11GeometryShader> geometry;
		Ptr<ID3D11HullShader> hull;
		Ptr<ID3D11DomainShader> domain;
		std::array<Ptr<ID3D11ClassInstance>, 256> vertexInstances, pixelInstances, geometryInstances, hullInstances, domainInstances;
		UINT vertexCount = 256, pixelCount = 256, geometryCount = 256, hullCount = 256, domainCount = 256;
		Ptr<ID3D11InputLayout> layout;
		D3D11_PRIMITIVE_TOPOLOGY topology{};
		Ptr<ID3D11RasterizerState> raster;
		Ptr<ID3D11BlendState> blend;
		FLOAT blendFactor[4]{};
		UINT mask = 0;
		Ptr<ID3D11DepthStencilState> depth;
		UINT stencil = 0;
		std::array<Ptr<ID3D11RenderTargetView>, 8> targets;
		Ptr<ID3D11DepthStencilView> depthView;
		template <class T>
		static std::array<T*, 256> Raw(std::array<Ptr<T>, 256>& instances)
		{
			std::array<T*, 256> result{};
			for (size_t i = 0; i < 256; ++i) result[i] = instances[i].Get();
			return result;
		}

	public:
		explicit Bindings(ID3D11DeviceContext* c) : context(c)
		{
			for (UINT i = 0; i < 7; ++i) c->PSGetShaderResources(i >= 5 ? i + 11 : i, 1, resources[i].GetAddressOf());
			c->PSGetConstantBuffers(2, 1, constant.GetAddressOf());
			c->PSGetSamplers(1, 1, sampler.GetAddressOf());
			ID3D11ClassInstance* instances[256]{};
			c->VSGetShader(vertex.GetAddressOf(), instances, &vertexCount);
			for (UINT i = 0; i < vertexCount; ++i) vertexInstances[i].Attach(instances[i]);
			c->PSGetShader(pixel.GetAddressOf(), instances, &pixelCount);
			for (UINT i = 0; i < pixelCount; ++i) pixelInstances[i].Attach(instances[i]);
			c->GSGetShader(geometry.GetAddressOf(), instances, &geometryCount);
			for (UINT i = 0; i < geometryCount; ++i) geometryInstances[i].Attach(instances[i]);
			c->HSGetShader(hull.GetAddressOf(), instances, &hullCount);
			for (UINT i = 0; i < hullCount; ++i) hullInstances[i].Attach(instances[i]);
			c->DSGetShader(domain.GetAddressOf(), instances, &domainCount);
			for (UINT i = 0; i < domainCount; ++i) domainInstances[i].Attach(instances[i]);
			c->IAGetInputLayout(layout.GetAddressOf());
			c->IAGetPrimitiveTopology(&topology);
			c->RSGetState(raster.GetAddressOf());
			c->OMGetBlendState(blend.GetAddressOf(), blendFactor, &mask);
			c->OMGetDepthStencilState(depth.GetAddressOf(), &stencil);
			ID3D11RenderTargetView* rt[8]{};
			c->OMGetRenderTargets(8, rt, depthView.GetAddressOf());
			for (UINT i = 0; i < 8; ++i) targets[i].Attach(rt[i]);
		}
		Bindings(const Bindings&) = delete;
		Bindings& operator=(const Bindings&) = delete;
		~Bindings()
		{
			// Remove the scene-depth SRV before restoring a potentially conflicting DSV.
			ID3D11ShaderResourceView* empty = nullptr;
			context->PSSetShaderResources(17, 1, &empty);
			ID3D11RenderTargetView* rt[8]{};
			for (UINT i = 0; i < 8; ++i) rt[i] = targets[i].Get();
			context->OMSetRenderTargets(8, rt, depthView.Get());
			for (UINT i = 0; i < 7; ++i) {
				auto* resource = resources[i].Get();
				context->PSSetShaderResources(i >= 5 ? i + 11 : i, 1, &resource);
			}
			auto* cb = constant.Get();
			context->PSSetConstantBuffers(2, 1, &cb);
			auto* sm = sampler.Get();
			context->PSSetSamplers(1, 1, &sm);
			auto vi = Raw(vertexInstances), pi = Raw(pixelInstances), gi = Raw(geometryInstances), hi = Raw(hullInstances), di = Raw(domainInstances);
			context->VSSetShader(vertex.Get(), vi.data(), vertexCount);
			context->PSSetShader(pixel.Get(), pi.data(), pixelCount);
			context->GSSetShader(geometry.Get(), gi.data(), geometryCount);
			context->HSSetShader(hull.Get(), hi.data(), hullCount);
			context->DSSetShader(domain.Get(), di.data(), domainCount);
			context->IASetInputLayout(layout.Get());
			context->IASetPrimitiveTopology(topology);
			context->RSSetState(raster.Get());
			context->OMSetBlendState(blend.Get(), blendFactor, mask);
			context->OMSetDepthStencilState(depth.Get(), stencil);
		}
	};
}
