#pragma once
#include <array>
#include <d3d11.h>
#include <wrl/client.h>

namespace GPUParticlesCross
{
	/// Narrow additions to the existing particle backup. Destruction precedes its UAV restore.
	class DrawBindings
	{
		template <class T>
		using Ptr = Microsoft::WRL::ComPtr<T>;
		ID3D11DeviceContext* context;
		bool restored = false;
		Ptr<ID3D11Buffer> constant;
		std::array<Ptr<ID3D11ShaderResourceView>, 2> resources;
		Ptr<ID3D11GeometryShader> geometry;
		Ptr<ID3D11HullShader> hull;
		Ptr<ID3D11DomainShader> domain;
		std::array<Ptr<ID3D11ClassInstance>, 256> geometryInstances, hullInstances, domainInstances;
		UINT geometryCount = 256, hullCount = 256, domainCount = 256;
		template <class T>
		static std::array<T*, 256> Raw(std::array<Ptr<T>, 256>& values)
		{
			std::array<T*, 256> result{};
			for (size_t i = 0; i < 256; ++i) result[i] = values[i].Get();
			return result;
		}

	public:
		/// Captures objects and actual dynamic-linkage instances before clearing optional stages.
		explicit DrawBindings(ID3D11DeviceContext* c) : context(c)
		{
			c->VSGetConstantBuffers(2, 1, constant.GetAddressOf());
			for (UINT i = 0; i < 2; ++i) c->VSGetShaderResources(4 + i, 1, resources[i].GetAddressOf());
			ID3D11ClassInstance* instances[256]{};
			c->GSGetShader(geometry.GetAddressOf(), instances, &geometryCount);
			for (UINT i = 0; i < geometryCount; ++i) geometryInstances[i].Attach(instances[i]);
			c->HSGetShader(hull.GetAddressOf(), instances, &hullCount);
			for (UINT i = 0; i < hullCount; ++i) hullInstances[i].Attach(instances[i]);
			c->DSGetShader(domain.GetAddressOf(), instances, &domainCount);
			for (UINT i = 0; i < domainCount; ++i) domainInstances[i].Attach(instances[i]);
			c->GSSetShader(nullptr, nullptr, 0);
			c->HSSetShader(nullptr, nullptr, 0);
			c->DSSetShader(nullptr, nullptr, 0);
		}
		DrawBindings(const DrawBindings&) = delete;
		DrawBindings& operator=(const DrawBindings&) = delete;
		/// Releases our SRVs before the outer scope restores aliased UAVs, then restores all narrow slots.
		~DrawBindings()
		{
			Restore();
		}
		/// Restores once; also used before the outer backup's explicit restore.
		void Restore()
		{
			if (restored)
				return;
			restored = true;
			ID3D11ShaderResourceView* empty[2]{};
			context->VSSetShaderResources(4, 2, empty);
			auto* cb = constant.Get();
			context->VSSetConstantBuffers(2, 1, &cb);
			for (UINT i = 0; i < 2; ++i) {
				auto* view = resources[i].Get();
				context->VSSetShaderResources(4 + i, 1, &view);
			}
			auto g = Raw(geometryInstances), h = Raw(hullInstances), d = Raw(domainInstances);
			context->GSSetShader(geometry.Get(), g.data(), geometryCount);
			context->HSSetShader(hull.Get(), h.data(), hullCount);
			context->DSSetShader(domain.Get(), d.data(), domainCount);
		}
	};
}
