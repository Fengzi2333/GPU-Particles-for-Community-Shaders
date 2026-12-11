#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

using Microsoft::WRL::ComPtr;

namespace
{
	struct alignas(16) ProbeCB
	{
		float color[4];      // straight rgb, alpha
		float motion[4];     // motionX, motionY, fade, additivity
	};

	const char* kVsSource = R"(
struct VSOut {
	float4 pos : SV_Position;
};
VSOut main(uint id : SV_VertexID) {
	VSOut o;
	float2 uv = float2((id << 1) & 2, id & 2);
	o.pos = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.5f, 1.0f);
	return o;
}
)";

	const char* kPsSource = R"(
#include "GPUParticles/ParticleFade.hlsli"

cbuffer ProbeCB : register(b0)
{
	float4 straightColor;
	float4 motionAndParams; // x = motionX, y = motionY, z = fade, w = additivity
};

struct PSOut
{
	float4 color  : SV_Target0;
	float4 motion : SV_Target1;
};

PSOut main()
{
	float4 material = float4(straightColor.rgb * straightColor.a, straightColor.a);
	material = GPUParticles_ApplyCoverage(material, motionAndParams.z);

	float4 outputColor = material;
	const float additivity = saturate(motionAndParams.w);
	outputColor.a *= (1.0f - additivity);
	if (!all(isfinite(outputColor)) || max(max(outputColor.r, max(outputColor.g, outputColor.b)), outputColor.a) < 1e-4f) {
		discard;
	}

	PSOut o;
	o.color = outputColor;
	o.motion = (outputColor.a > 0.0f) ? float4(motionAndParams.xy, 0.0f, saturate(outputColor.a)) : float4(0.0f, 0.0f, 0.0f, 0.0f);
	return o;
}
)";

	struct IncludeHandler final : public ID3DInclude
	{
		std::filesystem::path gpRoot;
		std::filesystem::path pkgRoot;
		IncludeHandler(std::filesystem::path gp, std::filesystem::path pkg) : gpRoot(std::move(gp)), pkgRoot(std::move(pkg)) {}

		HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR pFileName, LPCVOID, LPCVOID* ppData, UINT* pBytes) override
		{
			std::filesystem::path p = gpRoot / pFileName;
			if (!std::filesystem::exists(p))
				p = pkgRoot / pFileName;
			FILE* f = nullptr;
			_wfopen_s(&f, p.c_str(), L"rb");
			if (!f)
				return E_FAIL;
			fseek(f, 0, SEEK_END);
			long sz = ftell(f);
			fseek(f, 0, SEEK_SET);
			auto* buf = new char[static_cast<size_t>(sz)];
			fread(buf, 1, static_cast<size_t>(sz), f);
			fclose(f);
			*ppData = buf;
			*pBytes = static_cast<UINT>(sz);
			return S_OK;
		}

		HRESULT __stdcall Close(LPCVOID pData) override
		{
			delete[] static_cast<const char*>(pData);
			return S_OK;
		}
	};

	bool Near(float a, float b, float eps = 1e-3f)
	{
		return std::fabs(a - b) <= eps;
	}
}

int main(int argc, char** argv)
{
	assert(argc >= 3);
	IncludeHandler includeHandler{ std::filesystem::path(argv[1]), std::filesystem::path(argv[2]) };

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl{};
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context);
	assert(SUCCEEDED(hr));

	ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
	hr = D3DCompile(kVsSource, std::strlen(kVsSource), "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsBlob, &errBlob);
	assert(SUCCEEDED(hr));
	hr = D3DCompile(kPsSource, std::strlen(kPsSource), "ps", nullptr, &includeHandler, "main", "ps_5_0", 0, 0, &psBlob, &errBlob);
	if (FAILED(hr) && errBlob) {
		std::fprintf(stderr, "%s\n", static_cast<const char*>(errBlob->GetBufferPointer()));
	}
	assert(SUCCEEDED(hr));

	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	assert(SUCCEEDED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
	assert(SUCCEEDED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)));

	D3D11_TEXTURE2D_DESC texDesc{};
	texDesc.Width = 1;
	texDesc.Height = 1;
	texDesc.MipLevels = 1;
	texDesc.ArraySize = 1;
	texDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	texDesc.SampleDesc.Count = 1;
	texDesc.Usage = D3D11_USAGE_DEFAULT;
	texDesc.BindFlags = D3D11_BIND_RENDER_TARGET;

	ComPtr<ID3D11Texture2D> colorTex, motionTex;
	ComPtr<ID3D11RenderTargetView> colorRtv, motionRtv;
	assert(SUCCEEDED(device->CreateTexture2D(&texDesc, nullptr, &colorTex)));
	assert(SUCCEEDED(device->CreateTexture2D(&texDesc, nullptr, &motionTex)));
	assert(SUCCEEDED(device->CreateRenderTargetView(colorTex.Get(), nullptr, &colorRtv)));
	assert(SUCCEEDED(device->CreateRenderTargetView(motionTex.Get(), nullptr, &motionRtv)));

	texDesc.Usage = D3D11_USAGE_STAGING;
	texDesc.BindFlags = 0;
	texDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ComPtr<ID3D11Texture2D> colorStage, motionStage;
	assert(SUCCEEDED(device->CreateTexture2D(&texDesc, nullptr, &colorStage)));
	assert(SUCCEEDED(device->CreateTexture2D(&texDesc, nullptr, &motionStage)));

	D3D11_BLEND_DESC bd{};
	bd.IndependentBlendEnable = TRUE;
	bd.RenderTarget[0].BlendEnable = TRUE;
	bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
	bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

	bd.RenderTarget[1].BlendEnable = TRUE;
	bd.RenderTarget[1].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	bd.RenderTarget[1].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[1].BlendOp = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[1].SrcBlendAlpha = D3D11_BLEND_ZERO;
	bd.RenderTarget[1].DestBlendAlpha = D3D11_BLEND_ONE;
	bd.RenderTarget[1].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

	ComPtr<ID3D11BlendState> blendState;
	assert(SUCCEEDED(device->CreateBlendState(&bd, &blendState)));

	D3D11_BUFFER_DESC cbd{};
	cbd.ByteWidth = sizeof(ProbeCB);
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ComPtr<ID3D11Buffer> cb;
	assert(SUCCEEDED(device->CreateBuffer(&cbd, nullptr, &cb)));

	D3D11_VIEWPORT vp{ 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
	context->RSSetViewports(1, &vp);
	ID3D11RenderTargetView* rtvs[2] = { colorRtv.Get(), motionRtv.Get() };
	context->OMSetRenderTargets(2, rtvs, nullptr);
	context->OMSetBlendState(blendState.Get(), nullptr, 0xFFFFFFFF);
	context->VSSetShader(vs.Get(), nullptr, 0);
	context->PSSetShader(ps.Get(), nullptr, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11Buffer* cbs[1] = { cb.Get() };
	context->PSSetConstantBuffers(0, 1, cbs);

	auto clearTargets = [&]() {
		const float bgColor[4] = { 0.2f, 0.3f, 0.4f, 0.75f };
		const float bgMotion[4] = { 0.1f, -0.2f, 0.0f, 1.0f };
		context->ClearRenderTargetView(colorRtv.Get(), bgColor);
		context->ClearRenderTargetView(motionRtv.Get(), bgMotion);
	};

	auto drawLayer = [&](float r, float g, float b, float a, float mx, float my, float fade, float additivity) {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		assert(SUCCEEDED(context->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)));
		ProbeCB data{ { r, g, b, a }, { mx, my, fade, additivity } };
		std::memcpy(mapped.pData, &data, sizeof(data));
		context->Unmap(cb.Get(), 0);
		context->Draw(3, 0);
	};

	auto readTargets = [&](float outColor[4], float outMotion[4]) {
		context->CopyResource(colorStage.Get(), colorTex.Get());
		context->CopyResource(motionStage.Get(), motionTex.Get());
		D3D11_MAPPED_SUBRESOURCE mc{}, mm{};
		assert(SUCCEEDED(context->Map(colorStage.Get(), 0, D3D11_MAP_READ, 0, &mc)));
		assert(SUCCEEDED(context->Map(motionStage.Get(), 0, D3D11_MAP_READ, 0, &mm)));
		std::memcpy(outColor, mc.pData, 16);
		std::memcpy(outMotion, mm.pData, 16);
		context->Unmap(colorStage.Get(), 0);
		context->Unmap(motionStage.Get(), 0);
	};

	float c[4]{}, m[4]{};

	// 1. Alpha (additivity = 0.0)
	clearTargets();
	drawLayer(0.8f, 0.2f, 0.1f, 0.5f, 0.4f, 0.6f, 1.0f, 0.0f);
	readTargets(c, m);
	assert(Near(c[0], 0.8f * 0.5f + 0.2f * 0.5f));
	assert(Near(c[3], 0.75f));
	assert(Near(m[0], 0.4f * 0.5f + 0.1f * 0.5f));
	assert(Near(m[1], 0.6f * 0.5f - 0.2f * 0.5f));

	// 2. Pure Additive (additivity = 1.0): RT0 adds, RT0.a & RT1 motion untouched!
	clearTargets();
	drawLayer(1.0f, 0.5f, 0.0f, 0.6f, 0.9f, 0.9f, 1.0f, 1.0f);
	readTargets(c, m);
	assert(Near(c[0], 0.2f + 0.6f));
	assert(Near(c[1], 0.3f + 0.3f));
	assert(Near(c[3], 0.75f));
	assert(Near(m[0], 0.1f) && Near(m[1], -0.2f));

	// 3. Hybrid (additivity = 0.5)
	clearTargets();
	drawLayer(0.6f, 0.4f, 0.2f, 0.8f, 0.5f, 0.0f, 1.0f, 0.5f);
	readTargets(c, m);
	// finalAlpha = 0.8 * (1 - 0.5) = 0.4
	assert(Near(c[0], 0.6f * 0.8f + 0.2f * (1.0f - 0.4f)));
	assert(Near(m[0], 0.5f * 0.4f + 0.1f * 0.6f));

	// 4. Interleaved back-to-front: Far Smoke (a=0.5, add=0) -> Mid Fire (a=0.5, add=1) -> Near Smoke (a=0.5, add=0)
	clearTargets();
	drawLayer(0.1f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f); // Far Smoke
	drawLayer(1.0f, 0.5f, 0.0f, 0.5f, 0.0f, 0.0f, 1.0f, 1.0f); // Mid Fire (adds on far smoke)
	drawLayer(0.2f, 0.2f, 0.2f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f); // Near Smoke (occludes mid fire!)
	readTargets(c, m);
	const float afterFarR = 0.1f * 0.5f + 0.2f * 0.5f;
	const float afterFireR = afterFarR + 1.0f * 0.5f;
	const float afterNearR = 0.2f * 0.5f + afterFireR * 0.5f;
	assert(Near(c[0], afterNearR));

	// 5. Soft fade = 0.5 on pure additive: RGB halves, still not discarded!
	clearTargets();
	drawLayer(0.8f, 0.0f, 0.0f, 0.5f, 0.9f, 0.9f, 0.5f, 1.0f);
	readTargets(c, m);
	assert(Near(c[0], 0.2f + 0.8f * 0.5f * 0.5f));
	assert(Near(m[0], 0.1f) && Near(m[1], -0.2f));

	std::printf("UNIFIED_BLEND_SORTING_WARP_PROBE=PASS\n");
	return 0;
}
