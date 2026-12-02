#define NOMINMAX
#include "GPUParticlesDynamicAtlas.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace GPUParticlesAtlas;

static void CheckHR(HRESULT hr, const char* what)
{
	if (FAILED(hr)) {
		std::fprintf(stderr, "HRESULT 0x%08X failed at %s\n", static_cast<unsigned>(hr), what);
		std::exit(1);
	}
}

static const char* kProbeHLSL = R"(
Texture2DArray<float4> baseTex : register(t0);
Texture2DArray<float> opacityTex : register(t1);
SamplerState linSamp : register(s0);
RWStructuredBuffer<float4> outResults : register(u0);

[numthreads(1, 1, 1)]
void main()
{
    outResults[0] = baseTex.SampleLevel(linSamp, float3(0.5, 0.5, 1.0), 0);
    outResults[1] = baseTex.SampleLevel(linSamp, float3(0.5, 0.5, 0.0), 0);
    outResults[2] = float4(opacityTex.SampleLevel(linSamp, float3(0.5, 0.5, 2.0), 0), 0, 0, 1);
    outResults[3] = float4(opacityTex.SampleLevel(linSamp, float3(0.5, 0.5, 0.0), 0), 0, 0, 1);
}
)";

int main()
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl{};
	CheckHR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context), "WARP");

	ComPtr<ID3DBlob> csBlob, errBlob;
	HRESULT hr = D3DCompile(kProbeHLSL, std::strlen(kProbeHLSL), "probe.hlsl", nullptr, nullptr, "main", "cs_5_0", 0, 0, &csBlob, &errBlob);
	if (FAILED(hr)) {
		if (errBlob) std::fprintf(stderr, "%s\n", static_cast<const char*>(errBlob->GetBufferPointer()));
		return 1;
	}
	ComPtr<ID3D11ComputeShader> cs;
	CheckHR(device->CreateComputeShader(csBlob->GetBufferPointer(), csBlob->GetBufferSize(), nullptr, &cs), "CreateCS");

	constexpr UINT kSize = 16;
	constexpr UINT kMips = 5; // 16, 8, 4, 2, 1
	constexpr UINT kSlices = 4;

	auto makeArray = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& srv) {
		D3D11_TEXTURE2D_DESC td{};
		td.Width = kSize;
		td.Height = kSize;
		td.MipLevels = kMips;
		td.ArraySize = kSlices;
		td.Format = fmt;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		CheckHR(device->CreateTexture2D(&td, nullptr, &tex), "CreateTexture2DArray");

		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = fmt;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
		sd.Texture2DArray.MipLevels = kMips;
		sd.Texture2DArray.ArraySize = kSlices;
		CheckHR(device->CreateShaderResourceView(tex.Get(), &sd, &srv), "CreateSRV");
	};

	ComPtr<ID3D11Texture2D> baseTex, opTex;
	ComPtr<ID3D11ShaderResourceView> baseSrv, opSrv;
	makeArray(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, baseTex, baseSrv);
	makeArray(DXGI_FORMAT_R8_UNORM, opTex, opSrv);

	// Zero-seed slice 0 to verify UpdateSubresource targets only slice 1 / slice 2 cleanly.
	std::vector<uint8_t> zeroRGBA(kSize * kSize * 4, 0);
	std::vector<uint8_t> zeroR8(kSize * kSize, 0);
	for (UINT mip = 0; mip < kMips; ++mip) {
		UINT w = std::max(1u, kSize >> mip);
		context->UpdateSubresource(baseTex.Get(), D3D11CalcSubresource(mip, 0, kMips), nullptr, zeroRGBA.data(), w * 4, 0);
		context->UpdateSubresource(opTex.Get(), D3D11CalcSubresource(mip, 0, kMips), nullptr, zeroR8.data(), w, 0);
	}

	// Upload linear 0.5 (128) -> sRGB encoded into BaseColor slice 1.
	std::vector<uint8_t> linRGBA(kSize * kSize * 4);
	for (size_t i = 0; i < kSize * kSize; ++i) {
		linRGBA[i * 4 + 0] = 128;
		linRGBA[i * 4 + 1] = 64;
		linRGBA[i * 4 + 2] = 0;
		linRGBA[i * 4 + 3] = 200;
	}
	std::vector<uint8_t> srgbMip(kSize * kSize * 4);
	ConvertLinearRGBA8ToSRGB8(linRGBA.data(), srgbMip.data(), kSize * kSize);
	std::vector<uint8_t> curRGBA = srgbMip;
	for (UINT mip = 0; mip < kMips; ++mip) {
		UINT w = std::max(1u, kSize >> mip);
		context->UpdateSubresource(baseTex.Get(), D3D11CalcSubresource(mip, 1, kMips), nullptr, curRGBA.data(), w * 4, 0);
		if (mip + 1 < kMips) {
			std::vector<uint8_t> next(std::max(1u, w / 2) * std::max(1u, w / 2) * 4);
			BoxDownsampleRGBA8(curRGBA.data(), w, w, next.data());
			curRGBA = std::move(next);
		}
	}

	// Upload alpha channel extracted to R8_UNORM into Opacity slice 2.
	std::vector<uint8_t> curR8(kSize * kSize);
	ExtractChannelToR8(linRGBA.data(), curR8.data(), kSize * kSize, 3);
	for (UINT mip = 0; mip < kMips; ++mip) {
		UINT w = std::max(1u, kSize >> mip);
		context->UpdateSubresource(opTex.Get(), D3D11CalcSubresource(mip, 2, kMips), nullptr, curR8.data(), w, 0);
		if (mip + 1 < kMips) {
			std::vector<uint8_t> next(std::max(1u, w / 2) * std::max(1u, w / 2));
			BoxDownsampleR8(curR8.data(), w, w, next.data());
			curR8 = std::move(next);
		}
	}

	D3D11_BUFFER_DESC rbd{};
	rbd.Usage = D3D11_USAGE_DEFAULT;
	rbd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	rbd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	rbd.StructureByteStride = 16;
	rbd.ByteWidth = 16 * 4;
	ComPtr<ID3D11Buffer> resBuf, resStage;
	CheckHR(device->CreateBuffer(&rbd, nullptr, &resBuf), "resBuf");
	rbd.Usage = D3D11_USAGE_STAGING;
	rbd.BindFlags = 0;
	rbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	CheckHR(device->CreateBuffer(&rbd, nullptr, &resStage), "resStage");

	D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
	ud.Format = DXGI_FORMAT_UNKNOWN;
	ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	ud.Buffer.NumElements = 4;
	ComPtr<ID3D11UnorderedAccessView> resUav;
	CheckHR(device->CreateUnorderedAccessView(resBuf.Get(), &ud, &resUav), "resUav");

	D3D11_SAMPLER_DESC sampD{};
	sampD.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sampD.AddressU = sampD.AddressV = sampD.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampD.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> samp;
	CheckHR(device->CreateSamplerState(&sampD, &samp), "Sampler");

	ID3D11ShaderResourceView* srvs[2] = { baseSrv.Get(), opSrv.Get() };
	ID3D11SamplerState* samps[1] = { samp.Get() };
	ID3D11UnorderedAccessView* uavs[1] = { resUav.Get() };
	context->CSSetShader(cs.Get(), nullptr, 0);
	context->CSSetShaderResources(0, 2, srvs);
	context->CSSetSamplers(0, 1, samps);
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
	context->Dispatch(1, 1, 1);

	context->CopyResource(resStage.Get(), resBuf.Get());
	D3D11_MAPPED_SUBRESOURCE map{};
	CheckHR(context->Map(resStage.Get(), 0, D3D11_MAP_READ, 0, &map), "Map");
	const auto* f = static_cast<const float*>(map.pData);

	// f[0..3]: BaseColor slice 1 hardware sRGB-decoded back to linear (~0.502, ~0.251, 0, 200/255)
	assert(std::fabs(f[0] - (128.0f / 255.0f)) < 0.015f);
	assert(std::fabs(f[1] - (64.0f / 255.0f)) < 0.015f);
	assert(std::fabs(f[2]) < 1e-4f);
	assert(std::fabs(f[3] - (200.0f / 255.0f)) < 0.01f);
	// Slice 0 untouched (all 0)
	assert(std::fabs(f[4]) < 1e-5f && std::fabs(f[7]) < 1e-5f);
	// Opacity R8_UNORM slice 2 .r == 200/255, slice 0 == 0
	assert(std::fabs(f[8] - (200.0f / 255.0f)) < 0.01f);
	assert(std::fabs(f[12]) < 1e-5f);

	std::printf("DYNAMIC_ATLAS_WARP_PROBE=PASS\n");
	return 0;
}
