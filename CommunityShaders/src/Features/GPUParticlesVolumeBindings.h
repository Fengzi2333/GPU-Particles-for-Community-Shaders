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
		std::array<Ptr<ID3D11ShaderResourceView>, 8> resources;
		std::array<Ptr<ID3D11ShaderResourceView>, 9> pointResources;
		std::array<Ptr<ID3D11ShaderResourceView>, 4> vertexResources;
		Ptr<ID3D11Buffer> constant;
		Ptr<ID3D11Buffer> pointConstant;
		Ptr<ID3D11Buffer> vertexConstant;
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
			for (UINT i = 0; i < 8; ++i) c->PSGetShaderResources(i >= 6 ? i + 10 : i, 1, resources[i].GetAddressOf());
			c->PSGetShaderResources(60, 9, pointResources[0].GetAddressOf());
			for (UINT i = 0; i < 4; ++i) c->VSGetShaderResources(i, 1, vertexResources[i].GetAddressOf());
			c->PSGetConstantBuffers(2, 1, constant.GetAddressOf());
			c->PSGetConstantBuffers(7, 1, pointConstant.GetAddressOf());
			c->VSGetConstantBuffers(0, 1, vertexConstant.GetAddressOf());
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
			for (UINT i = 0; i < 8; ++i) {
				auto* resource = resources[i].Get();
				context->PSSetShaderResources(i >= 6 ? i + 10 : i, 1, &resource);
			}
			std::array<ID3D11ShaderResourceView*, 9> rawPoint{};
			for (size_t i = 0; i < 9; ++i) rawPoint[i] = pointResources[i].Get();
			context->PSSetShaderResources(60, 9, rawPoint.data());
			for (UINT i = 0; i < 4; ++i) {
				auto* resource = vertexResources[i].Get();
				context->VSSetShaderResources(i, 1, &resource);
			}
			auto* cb = constant.Get();
			context->PSSetConstantBuffers(2, 1, &cb);
			auto* pcb = pointConstant.Get();
			context->PSSetConstantBuffers(7, 1, &pcb);
			auto* vcb = vertexConstant.Get();
			context->VSSetConstantBuffers(0, 1, &vcb);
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

	/// Saves and restores Compute Shader state touched by the Froxel volume passes.
	class FroxelCSBindings
	{
		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;
		ID3D11DeviceContext* context;
		Ptr<ID3D11ComputeShader> compute;
		std::array<Ptr<ID3D11ClassInstance>, 256> computeInstances;
		UINT computeCount = 256;
		std::array<Ptr<ID3D11UnorderedAccessView>, 6> uavs;
		std::array<Ptr<ID3D11ShaderResourceView>, 128> srvs;
		std::array<Ptr<ID3D11Buffer>, 14> cbs;
		std::array<Ptr<ID3D11SamplerState>, 16> samplers;

	public:
		explicit FroxelCSBindings(ID3D11DeviceContext* c) : context(c)
		{
			ID3D11ClassInstance* instances[256]{};
			c->CSGetShader(compute.GetAddressOf(), instances, &computeCount);
			for (UINT i = 0; i < computeCount; ++i) computeInstances[i].Attach(instances[i]);
			c->CSGetUnorderedAccessViews(0, 6, uavs[0].GetAddressOf());
			c->CSGetShaderResources(0, 128, srvs[0].GetAddressOf());
			c->CSGetConstantBuffers(0, 14, cbs[0].GetAddressOf());
			c->CSGetSamplers(0, 16, samplers[0].GetAddressOf());
		}
		FroxelCSBindings(const FroxelCSBindings&) = delete;
		FroxelCSBindings& operator=(const FroxelCSBindings&) = delete;
		~FroxelCSBindings()
		{
			ID3D11UnorderedAccessView* nullUavs[6]{};
			context->CSSetUnorderedAccessViews(0, 6, nullUavs, nullptr);
			std::array<ID3D11ShaderResourceView*, 128> rawSrvs{};
			for (size_t i = 0; i < 128; ++i) rawSrvs[i] = srvs[i].Get();
			context->CSSetShaderResources(0, 128, rawSrvs.data());
			std::array<ID3D11Buffer*, 14> rawCbs{};
			for (size_t i = 0; i < 14; ++i) rawCbs[i] = cbs[i].Get();
			context->CSSetConstantBuffers(0, 14, rawCbs.data());
			std::array<ID3D11SamplerState*, 16> rawSamplers{};
			for (size_t i = 0; i < 16; ++i) rawSamplers[i] = samplers[i].Get();
			context->CSSetSamplers(0, 16, rawSamplers.data());
			std::array<ID3D11UnorderedAccessView*, 6> rawUavs{ uavs[0].Get(), uavs[1].Get(), uavs[2].Get(), uavs[3].Get(), uavs[4].Get(), uavs[5].Get() };
			context->CSSetUnorderedAccessViews(0, 6, rawUavs.data(), nullptr);
			std::array<ID3D11ClassInstance*, 256> rawInst{};
			for (UINT i = 0; i < computeCount; ++i) rawInst[i] = computeInstances[i].Get();
			context->CSSetShader(compute.Get(), rawInst.data(), computeCount);
		}

		static void MirrorPixelGlobalsToCompute(ID3D11DeviceContext* c)
		{
			ID3D11Buffer* psCBs[14]{};
			c->PSGetConstantBuffers(0, 14, psCBs);
			c->CSSetConstantBuffers(0, 14, psCBs);
			for (auto* b : psCBs)
				if (b) b->Release();

			ID3D11ShaderResourceView* psSRVs[118]{};
			c->PSGetShaderResources(10, 118, psSRVs);
			c->CSSetShaderResources(10, 118, psSRVs);
			for (auto* s : psSRVs)
				if (s) s->Release();

			ID3D11SamplerState* psSamplers[16]{};
			c->PSGetSamplers(0, 16, psSamplers);
			c->CSSetSamplers(0, 16, psSamplers);
			for (auto* s : psSamplers)
				if (s) s->Release();
		}
	};
}
