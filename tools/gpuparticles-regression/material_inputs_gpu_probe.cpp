#define NOMINMAX
#include "GPUParticlesMaterialBindings.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <d3d11.h>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
static void HR(HRESULT hr)
{
	if (FAILED(hr))
		throw std::runtime_error("D3D11 call failed");
}
struct V
{
	float x, y, z, w;
};
struct Parameters
{
	V base, emission, depth;
	unsigned indices[4];
	V light, controls, emitterColor, prepared;
};
int main(int argc, char** argv)
try {
	if (argc != 2)
		return 2;
	std::ifstream stream(argv[1], std::ios::binary);
	std::vector<char> bin((std::istreambuf_iterator<char>(stream)), {});
	ComPtr<ID3D11Device> d;
	ComPtr<ID3D11DeviceContext> c;
	HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c));
	ComPtr<ID3D11ComputeShader> shader;
	HR(d->CreateComputeShader(bin.data(), bin.size(), nullptr, &shader));
	D3D11_BUFFER_DESC bd{};
	bd.ByteWidth = sizeof(Parameters);
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ComPtr<ID3D11Buffer> cb;
	HR(d->CreateBuffer(&bd, nullptr, &cb));
	bd.ByteWidth = sizeof(V) * 5;
	bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bd.StructureByteStride = sizeof(V);
	ComPtr<ID3D11Buffer> out;
	HR(d->CreateBuffer(&bd, nullptr, &out));
	ComPtr<ID3D11UnorderedAccessView> uav;
	HR(d->CreateUnorderedAccessView(out.Get(), nullptr, &uav));
	bd.Usage = D3D11_USAGE_STAGING;
	bd.BindFlags = 0;
	bd.MiscFlags = 0;
	bd.StructureByteStride = 0;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ComPtr<ID3D11Buffer> read;
	HR(d->CreateBuffer(&bd, nullptr, &read));
	// Four independent usage pools; each has two slices to expose emitter index aliasing.
	std::array<ComPtr<ID3D11ShaderResourceView>, 4> views;
	const std::array<std::array<V, 2>, 4> pixels = { { { V{ .5f, .25f, .75f, 0 }, V{ 1, 0, 0, 1 } }, { V{ .5f, .9f, .1f, 0 }, V{ 0, 1, 1, 1 } }, { V{ .2f, .9f, .9f, 0 }, V{ 0, .8f, .6f, 1 } }, { V{ .1f, .2f, .3f, 0 }, V{ 0, 0, 1, 1 } } } };
	for (unsigned i = 0; i < 4; ++i) {
		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = td.MipLevels = 1;
		td.ArraySize = 2;
		td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA data[2] = { { &pixels[i][0], sizeof(V), 0 }, { &pixels[i][1], sizeof(V), 0 } };
		ComPtr<ID3D11Texture2D> tex;
		HR(d->CreateTexture2D(&td, data, &tex));
		HR(d->CreateShaderResourceView(tex.Get(), nullptr, &views[i]));
	}
	D3D11_SAMPLER_DESC sd{};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> sampler;
	HR(d->CreateSamplerState(&sd, &sampler));
	auto* rawSampler = sampler.Get();
	c->CSSetSamplers(1, 1, &rawSampler);
	ID3D11ShaderResourceView* resources[4];
	for (int i = 0; i < 4; ++i) resources[i] = views[i].Get();
	c->CSSetShaderResources(20, 4, resources);
	c->CSSetShader(shader.Get(), nullptr, 0);
	auto* rawCB = cb.Get();
	c->CSSetConstantBuffers(0, 1, &rawCB);
	auto* rawUav = uav.Get();
	c->CSSetUnorderedAccessViews(0, 1, &rawUav, nullptr);
	int checks = 0, failed = 0;
	auto check = [&](bool ok, const char* name) {++checks;if(!ok){++failed;std::printf("FAIL %s\n",name);} };
	c->PSSetShaderResources(20, 4, resources);
	ID3D11ShaderResourceView* nullResources[4]{};
	{
		GPUParticlesMaterial::PixelBindings bindings(c.Get(), nullResources);
		ID3D11ShaderResourceView* actual[4]{};
		c->PSGetShaderResources(20, 4, actual);
		for (auto* view : actual) {
			check(view == nullptr, "material slots accept absent pools");
			if (view)
				view->Release();
		}
	}
	ID3D11ShaderResourceView* restored[4]{};
	c->PSGetShaderResources(20, 4, restored);
	for (int i = 0; i < 4; ++i) {
		check(restored[i] == resources[i], "material PS slots restore original resource identity");
		if (restored[i])
			restored[i]->Release();
	}
	auto close = [](float a, float b) { return std::isfinite(a) && std::abs(a - b) < 2e-5f * std::max(1.f, std::abs(b)); };
	auto execute = [&](Parameters p) {
		c->UpdateSubresource(cb.Get(), 0, nullptr, &p, 0, 0);
		c->Dispatch(1, 1, 1);
		c->CopyResource(read.Get(), out.Get());
		D3D11_MAPPED_SUBRESOURCE map{};
		HR(c->Map(read.Get(), 0, D3D11_MAP_READ, 0, &map));
		std::array<V, 5> r;
		std::memcpy(r.data(), map.pData, sizeof(r));
		c->Unmap(read.Get(), 0);
		return r;
	};
	Parameters p{ { .2f, .4f, .6f, .3f }, { 0, 0, 1, .3f }, { 7, 2, 0, 0 }, { ~0u, ~0u, ~0u, ~0u }, { 2, 1, .5f, .5f }, { 1, .2f, 0, 0 }, { .7f, .2f, .9f, 1 }, {} };
	auto r = execute(p);
	check(close(r[0].x, .06f) && close(r[0].y, .06f) && close(r[0].z, .09f) && close(r[0].w, .15f), "handwritten independent formula (.06,.06,.09,.15)");
	check(close(r[2].w, 7) && close(r[3].w, .03f) && close(r[4].x, 3.5f), "base and live optical depth independent of display fade");
	for (float displayFade : { 0.f, .1f, .5f, 1.f }) {
		p.controls.y = displayFade;
		r = execute(p);
		check(close(r[2].w, 7) && close(r[4].x, 3.5f), "soft/near/fog factors never enter base or live tau");
	}
	p.controls.y = .2f;
	for (unsigned slice : { 0u, 1u })
		for (unsigned source : { 0u, 1u, 2u, 4u, 6u }) {
			p.depth.y = static_cast<float>(source);
			for (auto& index : p.indices) index = slice;
			for (float lit : { 0.f, .35f, 1.f })
				for (float life : { 0.f, .5f, 1.f })
					for (float oldSwitch : { 0.f, 1.f }) {
						p.light.w = life;
						p.controls.x = lit;
						p.controls.z = oldSwitch;
						p.controls.w = 100;
						r = execute(p);
						float coverage = pixels[1][slice].x * life;
						const float* base = &p.base.x;
						const float* color = &pixels[0][slice].x;
						const float* light = &p.light.x;
						const float* emission = &p.emission.x;
						const float* es = &pixels[3][slice].x;
						const float* actual = &r[0].x;
						const float* selectedBase = oldSwitch != 0 ? color : ((source & 1) ? &p.emitterColor.x : base);
						const float* selectedEmission = (source & 4) ? es : ((source & 2) ? emission : selectedBase);
						for (int channel = 0; channel < 3; ++channel) check(close(actual[channel], (selectedBase[channel] * (1 + (light[channel] - 1) * lit) + selectedEmission[channel] * .3f) * coverage), "texture-or-fallback / independent emission source / coverage once");
						check(close(r[0].w, coverage) && close(r[2].w, pixels[2][slice].x), "opacity and tau direct R, not constant times R");
					}
		}
	p.base.w = .9f;
	r = execute(p);
	check(close(r[0].w, 0) && close(r[2].w, 0), "valid zero opacity and tau samples never fall back");
	p.base.w = 0;
	p.indices[1] = 0;
	r = execute(p);
	check(close(r[0].w, .5f), "zero fallback does not disable valid opacity texture");
	p.indices[1] = ~0u;
	r = execute(p);
	check(close(r[0].x, 0) && close(r[0].z, 0) && close(r[0].w, 0), "zero opacity fallback suppresses emission when unbound");
	p.depth.y = 2;
	p.controls.z = 0;
	for (auto& index : p.indices) index = ~0u;
	p.base = { 1, 1, 1, 1 };
	p.emission = { 1, 1, 1, 3.402823466e38f };
	p.light = { 3.402823466e38f, 3.402823466e38f, 3.402823466e38f, 1 };
	p.controls.x = 1;
	p.depth.x = 3.402823466e38f;
	r = execute(p);
	check(std::isfinite(r[2].w) && std::isfinite(r[4].x) && r[4].x > 1e38f, "maximum finite reference and live tau retained");
	check(std::isfinite(r[0].x) && r[0].x > 1e38f, "finite inputs do not overflow combined HDR output");
	p.light = { 1, 1, 1, 2 };
	p.emission.w = 0;
	r = execute(p);
	check(close(r[0].w, 1) && std::isfinite(r[4].x) && r[4].x == r[2].w, "life alpha saturated above one for display and tau");
	p.light.w = -1;
	r = execute(p);
	check(close(r[0].w, 0) && close(r[4].x, 0) && r[2].w > 1e38f, "life alpha saturated below zero; reference tau unchanged");
	std::printf("MATERIAL_INPUTS_WARP checks=%d failed=%d\n", checks, failed);
	return failed ? 1 : 0;
} catch (const std::exception& e) {
	std::printf("ERROR %s\n", e.what());
	return 2;
}
