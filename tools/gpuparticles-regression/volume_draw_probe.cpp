#define NOMINMAX
#include "GPUParticlesVolumeBindings.h"
#include "GPUParticlesVolumeData.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
struct V
{
	float x, y, z, w;
};
struct U
{
	unsigned x, y, z, w;
};
struct Particle
{
	V positionLife, velocityMaxLife, sizeColor;
	U indexPadding;
};
struct Render
{
	V size[4], color[4], position, soft;
	U slots;
	V uv, light, base, emission, material;
	U textures;
};
struct Metadata
{
	float matrix[16];
	V atlasOffset, atlasScale, dimensions;
	U slots;
};
struct Frame
{
	float inverse[16];
	V eye, viewport, depth;
	U control;
};
static_assert(sizeof(Particle) == 64 && sizeof(Render) == 272 &&
			  sizeof(Metadata) == 128 && sizeof(Frame) == 128);
static void HR(HRESULT h)
{
	if (FAILED(h))
		throw std::runtime_error("D3D failure");
}
static std::vector<char> Read(const char* path)
{
	std::ifstream f(path, std::ios::binary);
	return { (std::istreambuf_iterator<char>(f)), {} };
}
int main(int argc, char** argv)
try {
	if (argc != 4)
		return 2;
	int checks = 0, failed = 0;
	auto check = [&](bool ok, const char* name) {
		++checks;
		if (!ok) {
			++failed;
			std::printf("FAIL %s\n", name);
		}
	};
	auto vcode = Read(argv[1]), pcode = Read(argv[2]);
	ComPtr<ID3D11ShaderReflection> reflection;
	HR(D3DReflect(pcode.data(), pcode.size(), IID_PPV_ARGS(&reflection)));
	for (auto binding : std::array<std::pair<const char*, unsigned>, 9>{
			 { { "volumeParticles", 0 },
				 { "emitterRenderData", 1 },
				 { "volumeMetadata", 2 },
				 { "volumeDensity", 3 },
				 { "volumePreparedTextures", 16 },
				 { "volumeDepth", 17 },
				 { "VolumeFrame", 2 },
				 { "materialOpticalDepthTextures", 22 },
				 { "GPUParticles_MaterialSampler", 1 } } }) {
		D3D11_SHADER_INPUT_BIND_DESC desc{};
		HR(reflection->GetResourceBindingDescByName(binding.first, &desc));
		check(desc.BindPoint == binding.second, binding.first);
	}
	D3D11_SHADER_DESC shaderDescription{};
	HR(reflection->GetDesc(&shaderDescription));
	bool noUAV = true;
	for (UINT i = 0; i < shaderDescription.BoundResources; ++i) {
		D3D11_SHADER_INPUT_BIND_DESC binding{};
		HR(reflection->GetResourceBindingDesc(i, &binding));
		noUAV = noUAV && (binding.Type == D3D_SIT_CBUFFER || binding.Type == D3D_SIT_TEXTURE || binding.Type == D3D_SIT_SAMPLER || binding.Type == D3D_SIT_STRUCTURED);
	}
	check(noUAV, "shipping production PS has no UAV diagnostics");
	const auto atlasDimensions = GPUParticlesVolume::ProposedAtlasDimensions({ 0, 0, 0 }, { 238, 435, 160 });
	check(atlasDimensions == std::array<uint32_t, 3>{ 240, 437, 162 }, "production atlas includes both zero borders");
	check(GPUParticlesVolumeAsset::EstimateGpuBytes(atlasDimensions) == 33981120, "production sample actual padded bytes");
	bool rejected = false;
	try {
		(void)GPUParticlesVolume::ProposedAtlasDimensions(atlasDimensions, { 1024, 1024, 16 });
	} catch (const std::exception&) {
		rejected = true;
	}
	check(rejected, "atlas enlargement/holes reject new asset beyond 128 MiB");
	check(GPUParticlesVolumeAsset::EstimateGpuBytes(atlasDimensions) == 33981120, "rejection preserves accepted atlas dimensions");
	auto layoutCode = Read(argv[3]);
	ComPtr<ID3D11ShaderReflection> layoutReflection;
	HR(D3DReflect(layoutCode.data(), layoutCode.size(),
		IID_PPV_ARGS(&layoutReflection)));
	auto* reflectedMetadata =
		layoutReflection->GetConstantBufferByName("VolumeLayoutProof")
			->GetVariableByName("metadata");
	D3D11_SHADER_VARIABLE_DESC metadataDescription{};
	HR(reflectedMetadata->GetDesc(&metadataDescription));
	check(metadataDescription.Size == sizeof(GPUParticlesVolume::Metadata),
		"metadata production stride");
	for (auto member : std::array<std::pair<const char*, unsigned>, 5>{
			 { { "normalizedWorldToUVW", 0 },
				 { "atlasOffset", 64 },
				 { "atlasScale", 80 },
				 { "dimensions", 96 },
				 { "slots", 112 } } }) {
		D3D11_SHADER_TYPE_DESC desc{};
		HR(reflectedMetadata->GetType()
				->GetMemberTypeByName(member.first)
				->GetDesc(&desc));
		check(desc.Offset == member.second, member.first);
	}
	D3D11_SHADER_VARIABLE_DESC variable{};
	HR(reflection->GetConstantBufferByName("VolumeFrame")
			->GetVariableByName("volumeControl")
			->GetDesc(&variable));
	check(variable.StartOffset == 112, "frame layout");
	ComPtr<ID3D11Device> d;
	ComPtr<ID3D11DeviceContext> c;
	HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, &d, nullptr, &c));
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	HR(d->CreateVertexShader(vcode.data(), vcode.size(), nullptr, &vs));
	HR(d->CreatePixelShader(pcode.data(), pcode.size(), nullptr, &ps));
	auto buffer = [&](UINT bytes, UINT stride, const void* data) {
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = bytes;
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags =
			stride ? D3D11_BIND_SHADER_RESOURCE : D3D11_BIND_CONSTANT_BUFFER;
		if (stride) {
			bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			bd.StructureByteStride = stride;
		}
		D3D11_SUBRESOURCE_DATA init{ data, 0, 0 };
		ComPtr<ID3D11Buffer> b;
		HR(d->CreateBuffer(&bd, data ? &init : nullptr, &b));
		return b;
	};
	auto view = [&](ID3D11Buffer* b) {
		ComPtr<ID3D11ShaderResourceView> v;
		HR(d->CreateShaderResourceView(b, nullptr, &v));
		return v;
	};
	std::array<Particle, 2> particles{};
	std::array<Render, 2> render{};
	std::array<Metadata, 2> metadata{};
	for (unsigned i = 0; i < 2; ++i) {
		particles[i].positionLife = { 0, 0, 1, 0 };
		particles[i].velocityMaxLife.w = 1;
		particles[i].sizeColor = { 1, 1, 1, 1 };
		particles[i].indexPadding.x = i;
		for (unsigned k = 0; k < 4; ++k) {
			render[i].size[k].x = 2;
			render[i].color[k] = { 1, 1, 1, 1 };
		}
		render[i].base = { 1, 0, 0, 1 };
		render[i].material.x = std::log(2.f);
		render[i].textures = { ~0u, ~0u, ~0u, ~0u };
		metadata[i].matrix[0] = metadata[i].matrix[5] = metadata[i].matrix[10] =
			metadata[i].matrix[15] = 1;
		metadata[i].matrix[12] = metadata[i].matrix[13] = metadata[i].matrix[14] =
			.5f;
		metadata[i].atlasOffset = { 0, 0, 0, 0 };
		metadata[i].atlasScale = { 1, 1, 1, 0 };
		metadata[i].dimensions = { 1, 1, 1, 0 };
		metadata[i].slots = { i, 1, i, 0 };
	}
	Frame frame{};
	frame.inverse[0] = frame.inverse[5] = frame.inverse[15] = 1;
	frame.inverse[10] = 10;
	frame.inverse[14] = -1;
	frame.eye = { 0, 0, -2, 0 };
	frame.viewport = { 1, 1, 1, 1 };
	frame.depth = { .2f, .8f, 0, 0 };
	frame.control = { 1, 0, 0, 0 };
	auto pb = buffer(sizeof(particles), sizeof(Particle), particles.data()),
		 rb = buffer(sizeof(render), sizeof(Render), render.data()),
		 mb = buffer(sizeof(metadata), sizeof(Metadata), metadata.data()),
		 fb = buffer(sizeof(frame), 0, &frame);
	auto pv = view(pb.Get()), rv = view(rb.Get()), mv = view(mb.Get());
	ID3D11ShaderResourceView* srvs[] = { pv.Get(), rv.Get(), mv.Get() };
	c->PSSetShaderResources(0, 3, srvs);
	auto* f = fb.Get();
	c->PSSetConstantBuffers(2, 1, &f);
	std::vector<unsigned> zeros(16384);
	auto zero = buffer(65536, 0, zeros.data());
	auto* z = zero.Get();
	for (UINT slot : { 5u, 6u, 12u })
		c->PSSetConstantBuffers(slot, 1, &z);
	D3D11_TEXTURE3D_DESC td{};
	td.Width = td.Height = td.Depth = td.MipLevels = 1;
	td.Format = DXGI_FORMAT_R16_FLOAT;
	td.Usage = D3D11_USAGE_IMMUTABLE;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	unsigned short one = 0x3c00;
	D3D11_SUBRESOURCE_DATA densityData{ &one, 2, 2 };
	ComPtr<ID3D11Texture3D> density;
	ComPtr<ID3D11ShaderResourceView> dv;
	HR(d->CreateTexture3D(&td, &densityData, &density));
	HR(d->CreateShaderResourceView(density.Get(), nullptr, &dv));
	auto* densityView = dv.Get();
	c->PSSetShaderResources(3, 1, &densityView);
	D3D11_TEXTURE2D_DESC rt{};
	rt.Width = rt.Height = 3;
	rt.MipLevels = rt.ArraySize = rt.SampleDesc.Count = 1;
	rt.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	rt.BindFlags = D3D11_BIND_RENDER_TARGET;
	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> targetView;
	HR(d->CreateTexture2D(&rt, nullptr, &target));
	HR(d->CreateRenderTargetView(target.Get(), nullptr, &targetView));
	rt.BindFlags = 0;
	rt.Usage = D3D11_USAGE_STAGING;
	rt.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	HR(d->CreateTexture2D(&rt, nullptr, &staging));
	rt.Format = DXGI_FORMAT_R32_FLOAT;
	rt.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	rt.Usage = D3D11_USAGE_DEFAULT;
	rt.CPUAccessFlags = 0;
	std::array<float, 9> depthPixels;
	depthPixels.fill(.8f);
	D3D11_SUBRESOURCE_DATA depths{ depthPixels.data(), 12, 0 };
	ComPtr<ID3D11Texture2D> depth;
	ComPtr<ID3D11ShaderResourceView> depthView;
	HR(d->CreateTexture2D(&rt, &depths, &depth));
	HR(d->CreateShaderResourceView(depth.Get(), nullptr, &depthView));
	auto* ds = depthView.Get();
	c->PSSetShaderResources(17, 1, &ds);
	D3D11_SAMPLER_DESC sd{};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> sampler;
	HR(d->CreateSamplerState(&sd, &sampler));
	auto* sm = sampler.Get();
	c->PSSetSamplers(1, 1, &sm);
	D3D11_RASTERIZER_DESC rd{};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	ComPtr<ID3D11RasterizerState> raster;
	HR(d->CreateRasterizerState(&rd, &raster));
	c->RSSetState(raster.Get());
	D3D11_VIEWPORT vp{ 1, 1, 1, 1, .2f, .8f };
	c->RSSetViewports(1, &vp);
	auto* t = targetView.Get();
	c->OMSetRenderTargets(1, &t, nullptr);
	c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	c->VSSetShader(vs.Get(), nullptr, 0);
	c->PSSetShader(ps.Get(), nullptr, 0);
	auto draw = [&](V expected, const char* name) {
		c->UpdateSubresource(pb.Get(), 0, nullptr, particles.data(), 0, 0);
		c->UpdateSubresource(rb.Get(), 0, nullptr, render.data(), 0, 0);
		c->UpdateSubresource(mb.Get(), 0, nullptr, metadata.data(), 0, 0);
		c->UpdateSubresource(fb.Get(), 0, nullptr, &frame, 0, 0);
		const float clear[4] = { -9, -9, -9, -9 };
		c->ClearRenderTargetView(t, clear);
		c->Draw(3, 0);
		c->CopyResource(staging.Get(), target.Get());
		D3D11_MAPPED_SUBRESOURCE map{};
		HR(c->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
		auto got = *reinterpret_cast<const V*>(
			static_cast<const char*>(map.pData) + map.RowPitch + sizeof(V));
		c->Unmap(staging.Get(), 0);
		for (unsigned k = 0; k < 4; ++k) {
			float a = (&got.x)[k], b = (&expected.x)[k];
			check(std::isfinite(a) && std::abs(a - b) < .0002f, name);
			if (std::abs(a - b) >= .0002f)
				std::printf(" channel=%u got=%g expected=%g\n", k, a, b);
		}
	};
	draw({ .5f, 0, 0, .5f }, "ln2 Beer Lambert offset viewport");
	render[0].material.x = std::log(4.f);
	draw({ .75f, 0, 0, .75f }, "ln4 Beer Lambert");
	render[0].material.x = std::log(2.f);
	frame.control.x = 2;
	render[1].base = { 0, 0, 1, 1 };
	draw({ .375f, 0, .375f, .75f }, "joint overlap");
	std::swap(render[0].base, render[1].base);
	draw({ .375f, 0, .375f, .75f }, "joint overlap reverse");
	std::swap(render[0].base, render[1].base);
	frame.control.x = 1;
	frame.eye.z = 1;
	frame.inverse[14] = 0;
	draw({ 1 - std::sqrt(.5f), 0, 0, 1 - std::sqrt(.5f) }, "camera inside");
	frame.eye.z = -2;
	frame.inverse[14] = -1;
	metadata[0].slots.w = 1;
	frame.control.y = 1;
	depthPixels.fill(.44f);
	c->UpdateSubresource(depth.Get(), 0, nullptr, depthPixels.data(), 12, 0);
	draw({ 1 - std::sqrt(.5f), 0, 0, 1 - std::sqrt(.5f) },
		"depth clipping distance viewport mapping");
	frame.control.y = 0;
	draw({ 0, 0, 0, 0 }, "missing depth fail closed");
	metadata[0].slots.w = 0;
	render[0].base.w = 0;
	draw({ 0, 0, 0, 0 }, "opacity zero neutral");
	render[0].base = { 0, 0, 0, 1 };
	draw({ 0, 0, 0, .5f }, "black material extinction");
	render[0].material.x = 0;
	draw({ 0, 0, 0, 0 }, "zero emission and tau");
	render[0].emission = { 0, 1, 0, 1 };
	render[0].material.y = 2;
	draw({ 0, 1, 0, 0 }, "zero tau density emission");
	render[0].base.w = 0;
	draw({ 0, 0, 0, 0 }, "opacity zero also neutralizes emission");
	render[0].base.w = 1;
	D3D11_TEXTURE2D_DESC preparedDescription{};
	preparedDescription.Width = preparedDescription.Height = preparedDescription.MipLevels = preparedDescription.ArraySize = preparedDescription.SampleDesc.Count = 1;
	preparedDescription.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	preparedDescription.Usage = D3D11_USAGE_IMMUTABLE;
	preparedDescription.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	const V preparedPixel{ .25f, .125f, 0, .5f };
	D3D11_SUBRESOURCE_DATA preparedInitial{ &preparedPixel, sizeof(V), 0 };
	ComPtr<ID3D11Texture2D> preparedTexture;
	ComPtr<ID3D11ShaderResourceView> preparedView;
	HR(d->CreateTexture2D(&preparedDescription, &preparedInitial, &preparedTexture));
	D3D11_SHADER_RESOURCE_VIEW_DESC preparedViewDescription{};
	preparedViewDescription.Format = preparedDescription.Format;
	preparedViewDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	preparedViewDescription.Texture2DArray.MipLevels = preparedViewDescription.Texture2DArray.ArraySize = 1;
	HR(d->CreateShaderResourceView(preparedTexture.Get(), &preparedViewDescription, &preparedView));
	auto* prepared = preparedView.Get();
	c->PSSetShaderResources(16, 1, &prepared);
	render[0].material = { std::log(2.f), 24, 0, 0 };
	render[0].emission = { 0, 0, 0, 0 };
	render[0].uv = { 1, 1, 0, 0 };
	frame.control.z = 1;
	const float preparedAlpha = 1 - std::sqrt(.5f);
	draw({ preparedAlpha * .5f, preparedAlpha * .25f, 0, preparedAlpha }, "shared prepared material source rules");
	frame.control.z = 0;
	render[0].base = { 1, 0, 0, 1 };
	render[0].emission = { 0, 0, 0, 0 };
	render[0].material = { std::log(2.f), 0, 0, 0 };
	frame.inverse[14] = 3;
	draw({ 1 - std::sqrt(.5f), 0, 0, 1 - std::sqrt(.5f) },
		"near plane cuts medium");
	frame.inverse[14] = -1;
	frame.inverse[10] = -10;
	frame.inverse[14] = 9;
	metadata[0].slots.w = 1;
	frame.control.y = 1;
	depthPixels.fill(.2f);
	c->UpdateSubresource(depth.Get(), 0, nullptr, depthPixels.data(), 12, 0);
	draw({ .5f, 0, 0, .5f }, "reversed Z sky");
	depthPixels.fill(.56f);
	c->UpdateSubresource(depth.Get(), 0, nullptr, depthPixels.data(), 12, 0);
	draw({ 1 - std::sqrt(.5f), 0, 0, 1 - std::sqrt(.5f) }, "reversed Z depth cut");
	frame.inverse[10] = 10;
	frame.inverse[14] = -1;
	frame.control.y = 0;
	metadata[0].slots.w = 0;
	// A real perspective ray away from screen center: view Z is NOT ray distance.
	const Frame savedFrame = frame;
	const auto perspective = DirectX::XMMatrixPerspectiveFovLH(DirectX::XM_PIDIV2, 1, 1, 100);
	DirectX::XMFLOAT4X4 inversePerspective;
	DirectX::XMStoreFloat4x4(&inversePerspective, DirectX::XMMatrixInverse(nullptr, perspective));
	std::memcpy(frame.inverse, &inversePerspective, sizeof(frame.inverse));
	frame.viewport.z = 2;
	vp.Width = 2;
	c->RSSetViewports(1, &vp);
	particles[0].positionLife.x = -1.5f;
	const float obliqueAlpha = 1 - std::pow(.5f, std::sqrt(1.25f));
	draw({ obliqueAlpha, 0, 0, obliqueAlpha }, "oblique perspective world ray distance");
	frame.control.y = 1;
	metadata[0].slots.w = 1;
	depthPixels.fill(.2f + .6f * (200.f / 297.f));
	c->UpdateSubresource(depth.Get(), 0, nullptr, depthPixels.data(), 12, 0);
	const float obliqueCut = 1 - std::pow(.5f, std::sqrt(1.25f) * .5f);
	draw({ obliqueCut, 0, 0, obliqueCut }, "oblique depth converts view Z to world ray distance");
	frame.control.y = 0;
	metadata[0].slots.w = 0;
	DirectX::XMFLOAT4X4 infiniteProjection{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, -1, 0 };
	DirectX::XMStoreFloat4x4(&inversePerspective, DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&infiniteProjection)));
	std::memcpy(frame.inverse, &inversePerspective, sizeof(frame.inverse));
	draw({ obliqueAlpha, 0, 0, obliqueAlpha }, "infinite far projection");
	infiniteProjection._33 = 0;
	infiniteProjection._43 = 1;
	DirectX::XMStoreFloat4x4(&inversePerspective, DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&infiniteProjection)));
	std::memcpy(frame.inverse, &inversePerspective, sizeof(frame.inverse));
	draw({ obliqueAlpha, 0, 0, obliqueAlpha }, "reversed infinite far projection");
	frame = savedFrame;
	vp.Width = 1;
	c->RSSetViewports(1, &vp);
	particles[0].positionLife.x = 0;
	metadata[0].matrix[10] = 1000;
	const float thin = 1 - std::exp(-std::log(2.f) / 1000);
	draw({ thin, 0, 0, thin }, "thin medium boundary cannot be skipped");
	metadata[0].matrix[10] = 1;
	for (auto& color : render[0].color)
		color.w = .5f;
	draw({ 1 - std::sqrt(.5f), 0, 0, 1 - std::sqrt(.5f) },
		"life alpha changes optical depth");
	for (auto& color : render[0].color)
		color.w = 1;
	// Two distinct density assets packed along Z, with asymmetric source X data.
	D3D11_TEXTURE3D_DESC asymmetricDescription = td;
	asymmetricDescription.Width = 2;
	asymmetricDescription.Depth = 2;
	const unsigned short asymmetricPixels[4] = { 0x3c00, 0x3c00, 0x3800, 0x3800 };
	D3D11_SUBRESOURCE_DATA asymmetricInitial{ asymmetricPixels, 4, 4 };
	ComPtr<ID3D11Texture3D> asymmetricTexture;
	ComPtr<ID3D11ShaderResourceView> asymmetricView;
	HR(d->CreateTexture3D(&asymmetricDescription, &asymmetricInitial,
		&asymmetricTexture));
	HR(d->CreateShaderResourceView(asymmetricTexture.Get(), nullptr,
		&asymmetricView));
	auto* av = asymmetricView.Get();
	c->PSSetShaderResources(3, 1, &av);
	metadata[0].atlasScale.z = metadata[1].atlasScale.z = .5f;
	metadata[1].atlasOffset.z = .5f;
	frame.control.x = 2;
	const float joint = 1 - std::pow(.5f, 1.5f);
	draw({ joint * 2 / 3, 0, joint / 3, joint }, "two different asset densities");
	frame.control.x = 1;
	GPUParticlesVolumeAsset::Asset sourceAsset;
	sourceAsset.dimensions = { 2, 1, 1 };
	sourceAsset.indexMinimum = { -4, 7, -2 };
	sourceAsset.indexToWorld = { 0, 0, 2, 0, 0, 1, 0, 0, -3, 0, 0, 0, 5, 6, 7, 1 };
	auto actualMetadata = GPUParticlesVolume::MakeMetadata(sourceAsset);
	std::memcpy(metadata[0].matrix, &actualMetadata.normalizedWorldToUVW,
		sizeof(metadata[0].matrix));
	metadata[0].dimensions = { 2, 1, 1, 0 };
	draw({ .5f, 0, 0, .5f },
		"production source rotation nonuniform negative index transform");
	const unsigned short rampPixels[4] = { 0x3c00, 0, 0x3800, 0 };
	ComPtr<ID3D11Texture3D> rampTexture;
	ComPtr<ID3D11ShaderResourceView> rampView;
	D3D11_SUBRESOURCE_DATA rampInitial{ rampPixels, 4, 4 };
	HR(d->CreateTexture3D(&asymmetricDescription, &rampInitial, &rampTexture));
	HR(d->CreateShaderResourceView(rampTexture.Get(), nullptr, &rampView));
	auto* ramp = rampView.Get();
	c->PSSetShaderResources(3, 1, &ramp);
	draw({ 1 - std::sqrt(.5f), 0, 0, 1 - std::sqrt(.5f) },
		"rotated asymmetric source density");
	c->PSSetShaderResources(3, 1, &densityView);
	sourceAsset.indexToWorld = { 1, 0, 0, 0, .5f, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 1 };
	actualMetadata = GPUParticlesVolume::MakeMetadata(sourceAsset);
	std::memcpy(metadata[0].matrix, &actualMetadata.normalizedWorldToUVW,
		sizeof(metadata[0].matrix));
	const float shearAlpha = 1 - std::pow(.5f, .4f);
	draw({ shearAlpha, 0, 0, shearAlpha },
		"production affine shear source transform");
	// Strong anisotropy: the long source X axis cannot determine sampling on
	// short Y/Z axes. Each off-center occupied layer has unit integrated tau.
	const auto previousMetadata = metadata[0];
	const auto previousRender = render[0];
	const auto previousFrame = frame;
	const auto previousParticle = particles[0];
	D3D11_TEXTURE3D_DESC layeredDescription = td;
	layeredDescription.Width = layeredDescription.Height = layeredDescription.Depth = 128;
	std::vector<unsigned short> layeredPixels(128u * 128u * 128u);
	for (unsigned layerZ = 0; layerZ < 128; ++layerZ)
		for (unsigned layerY = 0; layerY < 128; ++layerY)
			for (unsigned layerX = 0; layerX < 128; ++layerX)
				if (layerZ == 16)
					layeredPixels[(layerZ * 128u + layerY) * 128u + layerX] = 0x63d0;  // binary16(1000)
	D3D11_SUBRESOURCE_DATA layeredInitial{ layeredPixels.data(), 128 * 2, 128 * 128 * 2 };
	ComPtr<ID3D11Texture3D> layeredTexture;
	ComPtr<ID3D11ShaderResourceView> layeredView;
	HR(d->CreateTexture3D(&layeredDescription, &layeredInitial, &layeredTexture));
	HR(d->CreateShaderResourceView(layeredTexture.Get(), nullptr, &layeredView));
	auto* layered = layeredView.Get();
	c->PSSetShaderResources(3, 1, &layered);
	GPUParticlesVolumeAsset::Asset anisotropic;
	anisotropic.dimensions = { 128, 128, 128 };
	anisotropic.indexToWorld = { 1000, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	const auto setAffine = [&]() {
		const auto data = GPUParticlesVolume::MakeMetadata(anisotropic);
		std::memcpy(metadata[0].matrix, &data.normalizedWorldToUVW, sizeof(metadata[0].matrix));
		metadata[0].dimensions = { 128, 128, 128, 0 };
		metadata[0].atlasOffset = { 0, 0, 0, 0 };
		metadata[0].atlasScale = { 1, 1, 1, 0 };
	};
	setAffine();
	for (auto& size : render[0].size) size.x = 128;
	render[0].material = { 128, 0, 0, 0 };
	const float layerAlpha = 1 - std::exp(-1.f);
	draw({ layerAlpha, 0, 0, layerAlpha }, "anisotropic off-center density layer along short Z");
	// Separate Y plane avoids a bilinear union of coincident Y/Z planes in
	// the rotated case; each analytic expectation integrates ONE linear tent.
	std::fill(layeredPixels.begin(), layeredPixels.end(), static_cast<unsigned short>(0));
	for (unsigned layerZ = 0; layerZ < 128; ++layerZ)
		std::fill_n(layeredPixels.data() + (layerZ * 128u + 16u) * 128u, 128, static_cast<unsigned short>(0x63d0));
	ComPtr<ID3D11Texture3D> layeredYTexture;
	ComPtr<ID3D11ShaderResourceView> layeredYView;
	HR(d->CreateTexture3D(&layeredDescription, &layeredInitial, &layeredYTexture));
	HR(d->CreateShaderResourceView(layeredYTexture.Get(), nullptr, &layeredYView));
	auto* layeredY = layeredYView.Get();
	c->PSSetShaderResources(3, 1, &layeredY);
	frame.inverse[10] = 0;
	frame.inverse[9] = 10;
	frame.inverse[14] = 0;
	frame.inverse[13] = -1;
	frame.eye = { 0, -2, 0, 0 };
	particles[0].positionLife = { 0, 1, 0, 0 };
	draw({ layerAlpha, 0, 0, layerAlpha }, "anisotropic off-center density layer direction exchange Y");
	frame = previousFrame;
	particles[0] = previousParticle;
	c->PSSetShaderResources(3, 1, &layered);
	const float diagonal = std::sqrt(.5f);
	anisotropic.indexToWorld = { 1000, 0, 0, 0, 0, diagonal, diagonal, 0, 0, -diagonal, diagonal, 0, 0, 0, 0, 1 };
	setAffine();
	const float rotatedAlpha = 1 - std::exp(-std::sqrt(2.f));
	draw({ rotatedAlpha, 0, 0, rotatedAlpha }, "anisotropic rotated off-center layer converges");
	anisotropic.indexToWorld = { 1000, 0, 0, 0, 0, 1, 0, 0, 0, .5f, 1, 0, 0, 0, 0, 1 };
	setAffine();
	draw({ layerAlpha, 0, 0, layerAlpha }, "anisotropic shear off-center layer converges");
	metadata[0] = previousMetadata;
	render[0] = previousRender;
	frame = previousFrame;
	particles[0] = previousParticle;
	c->PSSetShaderResources(3, 1, &densityView);
	ID3D11ShaderResourceView* nullView = nullptr;
	c->PSSetShaderResources(3, 1, &nullView);
	draw({ 0, 0, 0, 0 }, "missing density is neutral");
	c->PSSetShaderResources(3, 1, &densityView);
	particles[0].positionLife.x = 3;
	draw({ 0, 0, 0, 0 }, "parallel slab outside");
	particles[0].positionLife.x = 0;
	particles[0].positionLife.w = 1;
	draw({ 0, 0, 0, 0 }, "expired particle");
	particles[0].positionLife.w = 0;
	particles[0].velocityMaxLife.w = 0;
	draw({ 0, 0, 0, 0 }, "dead particle");
	frame.control.x = 0;
	draw({ 0, 0, 0, 0 }, "empty");
	// Execute the exact production state guard, not a source-string assertion.
	auto* tv = pv.Get();
	for (UINT i = 0; i < 7; ++i)
		c->PSSetShaderResources(i >= 5 ? i + 11 : i, 1, &tv);
	{
		GPUParticlesVolume::Bindings saved(c.Get());
		for (UINT i = 0; i < 7; ++i)
			c->PSSetShaderResources(i >= 5 ? i + 11 : i, 1, &nullView);
		ID3D11Buffer* none = nullptr;
		c->PSSetConstantBuffers(2, 1, &none);
		ID3D11SamplerState* noSampler = nullptr;
		c->PSSetSamplers(1, 1, &noSampler);
		c->VSSetShader(nullptr, nullptr, 0);
		c->PSSetShader(nullptr, nullptr, 0);
		c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
		c->OMSetRenderTargets(0, nullptr, nullptr);
	}
	for (UINT i = 0; i < 7; ++i) {
		ComPtr<ID3D11ShaderResourceView> restored;
		c->PSGetShaderResources(i >= 5 ? i + 11 : i, 1, restored.GetAddressOf());
		check(restored.Get() == tv, "production PS SRV RAII");
	}
	ComPtr<ID3D11Buffer> restoredCB;
	c->PSGetConstantBuffers(2, 1, restoredCB.GetAddressOf());
	check(restoredCB.Get() == f, "production CB2 RAII");
	ComPtr<ID3D11SamplerState> restoredSampler;
	c->PSGetSamplers(1, 1, restoredSampler.GetAddressOf());
	check(restoredSampler.Get() == sm, "production sampler1 RAII");
	ComPtr<ID3D11VertexShader> restoredVS;
	c->VSGetShader(restoredVS.GetAddressOf(), nullptr, nullptr);
	check(restoredVS.Get() == vs.Get(), "production VS RAII");
	ComPtr<ID3D11PixelShader> restoredPS;
	c->PSGetShader(restoredPS.GetAddressOf(), nullptr, nullptr);
	check(restoredPS.Get() == ps.Get(), "production PS RAII");
	D3D11_PRIMITIVE_TOPOLOGY restoredTopology{};
	c->IAGetPrimitiveTopology(&restoredTopology);
	check(restoredTopology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
		"production topology RAII");
	std::printf("VOLUME_DRAW_CHECKS=%d FAILED=%d\n", checks, failed);
	return failed ? 1 : 0;
} catch (const std::exception& e) {
	std::printf("ERROR %s\n", e.what());
	return 2;
}
