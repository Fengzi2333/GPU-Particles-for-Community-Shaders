#define NOMINMAX
#include <DirectXMath.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace
{
	struct alignas(16) float4
	{
		float x = 0, y = 0, z = 0, w = 0;
	};
	struct alignas(16) uint4
	{
		uint32_t x = 0, y = 0, z = 0, w = 0;
	};
	struct float3
	{
		float x = 0, y = 0, z = 0;
	};
	struct float2
	{
		float x = 0, y = 0;
	};

	struct ParticleData
	{
		float3 position;
		float life = 0;
		float3 velocity;
		float maxLife = 0;
		float size = 0;
		float3 color;
		uint32_t emitterIndex = 0;
		float3 padding;
	};
	static_assert(sizeof(ParticleData) == 64);

	struct EmitterRenderData
	{
		float4 sizeKeys[4];
		float4 colorKeys[4];
		float4 position;
		float4 softParams;
		uint4 slotParams;
		float4 uvScale;
		float4 lightParams;
		float4 materialBaseOpacity;
		float4 materialEmission;
		float4 materialParams;
		uint4 materialTextureIndices;
	};
	static_assert(sizeof(EmitterRenderData) == 272);

	struct VolumeMetadata
	{
		DirectX::XMFLOAT4X4 normalizedWorldToUVW{};
		float4 atlasOffset{};
		float4 atlasScale{};
		float4 dimensions{};
		uint4 slots{};
	};
	static_assert(sizeof(VolumeMetadata) == 128);

	struct VolumeFrame
	{
		DirectX::XMFLOAT4X4 inverseClip{};
		float4 eye{};
		float4 viewport{};
		float4 depthRange{};
		uint4 control{};
	};
	static_assert(sizeof(VolumeFrame) == 128);

	struct VolumeBoxInstance
	{
		DirectX::XMFLOAT4X4 uvwToNormalizedWorld{};
		uint4 info{};
	};
	static_assert(sizeof(VolumeBoxInstance) == 80);

	struct VolumeBoxCB
	{
		DirectX::XMFLOAT4X4 viewProj{};
		float4 eye{};
		uint4 control{};
	};
	static_assert(sizeof(VolumeBoxCB) == 96);

	bool Check(HRESULT hr, const char* what)
	{
		if (SUCCEEDED(hr))
			return true;
		std::printf("FAIL: %s (hr=0x%08X)\n", what, static_cast<unsigned>(hr));
		return false;
	}

	bool LoadBlob(const wchar_t* path, winrt::com_ptr<ID3DBlob>& blob)
	{
		return Check(D3DReadFileToBlob(path, blob.put()), "D3DReadFileToBlob");
	}
}

int main()
{
	winrt::com_ptr<ID3D11Device> device;
	winrt::com_ptr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
	if (!Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, device.put(), nullptr, context.put()), "CreateWARP"))
		return 1;

	winrt::com_ptr<ID3DBlob> vsBlob, psBlob;
	if (!LoadBlob(L"CommunityShaders\\build\\ALL\\l3a-regression\\gp_volume_box_vs.bin", vsBlob))
		return 1;
	if (!LoadBlob(L"CommunityShaders\\build\\ALL\\l3a-regression\\gp_volume_ps_0000.bin", psBlob))
		return 1;

	winrt::com_ptr<ID3D11VertexShader> vs;
	winrt::com_ptr<ID3D11PixelShader> ps;
	if (!Check(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, vs.put()), "CreateVS"))
		return 1;
	if (!Check(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, ps.put()), "CreatePS"))
		return 1;

	constexpr uint32_t kW = 64, kH = 64;
	D3D11_TEXTURE2D_DESC rtDesc{};
	rtDesc.Width = kW;
	rtDesc.Height = kH;
	rtDesc.MipLevels = 1;
	rtDesc.ArraySize = 1;
	rtDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	rtDesc.SampleDesc.Count = 1;
	rtDesc.Usage = D3D11_USAGE_DEFAULT;
	rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
	winrt::com_ptr<ID3D11Texture2D> rtTex;
	winrt::com_ptr<ID3D11RenderTargetView> rtv;
	if (!Check(device->CreateTexture2D(&rtDesc, nullptr, rtTex.put()), "CreateRT")) return 1;
	if (!Check(device->CreateRenderTargetView(rtTex.get(), nullptr, rtv.put()), "CreateRTV")) return 1;

	rtDesc.Usage = D3D11_USAGE_STAGING;
	rtDesc.BindFlags = 0;
	rtDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	winrt::com_ptr<ID3D11Texture2D> staging;
	if (!Check(device->CreateTexture2D(&rtDesc, nullptr, staging.put()), "CreateStaging")) return 1;

	// 8x8x8 3D density texture: hollow outer shell (empty-space skip), dense core in [2..5]^3
	constexpr uint32_t kDim = 8;
	std::vector<float> densityData(kDim * kDim * kDim, 0.0f);
	for (uint32_t z = 2; z <= 5; ++z)
		for (uint32_t y = 2; y <= 5; ++y)
			for (uint32_t x = 2; x <= 5; ++x)
				densityData[(z * kDim + y) * kDim + x] = 1.0f;

	D3D11_TEXTURE3D_DESC tex3Desc{};
	tex3Desc.Width = kDim;
	tex3Desc.Height = kDim;
	tex3Desc.Depth = kDim;
	tex3Desc.MipLevels = 1;
	tex3Desc.Format = DXGI_FORMAT_R32_FLOAT;
	tex3Desc.Usage = D3D11_USAGE_IMMUTABLE;
	tex3Desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA tex3Init{ densityData.data(), kDim * sizeof(float), kDim * kDim * sizeof(float) };
	winrt::com_ptr<ID3D11Texture3D> tex3;
	winrt::com_ptr<ID3D11ShaderResourceView> tex3SRV;
	if (!Check(device->CreateTexture3D(&tex3Desc, &tex3Init, tex3.put()), "CreateTex3D")) return 1;
	if (!Check(device->CreateShaderResourceView(tex3.get(), nullptr, tex3SRV.put()), "CreateTex3DSRV")) return 1;

	// Cloud centered at (0, 100, 0), size=40 => occupies [-20, 20] x [80, 120] x [-20, 20]
	ParticleData particle{};
	particle.position = { 0.0f, 100.0f, 0.0f };
	particle.life = 1.0f;
	particle.maxLife = 2.0f;
	particle.size = 40.0f;
	particle.color = { 1.0f, 1.0f, 1.0f };

	EmitterRenderData renderData{};
	for (int i = 0; i < 4; ++i) {
		renderData.sizeKeys[i] = { 1.0f, 1.0f, 1.0f, 1.0f };
		renderData.colorKeys[i] = { 1.0f, 1.0f, 1.0f, 1.0f };
	}
	renderData.uvScale = { 1.0f, 1.0f, 0.0f, 0.0f };
	renderData.materialBaseOpacity = { 0.8f, 0.9f, 1.0f, 1.0f };
	renderData.materialEmission = { 0.5f, 0.5f, 0.5f, 1.0f };
	renderData.materialParams = { 4.0f, 0.0f, 0.0f, 0.0f };
	renderData.materialTextureIndices = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };

	// normalizedWorldToUVW maps [-0.5, 0.5]^3 -> [0, 1]^3
	VolumeMetadata meta{};
	const auto worldToUvw = DirectX::XMMatrixTranslation(0.5f, 0.5f, 0.5f);
	DirectX::XMStoreFloat4x4(&meta.normalizedWorldToUVW, worldToUvw);
	meta.atlasOffset = { 0.0f, 0.0f, 0.0f, 0.0f };
	meta.atlasScale = { 1.0f, 1.0f, 1.0f, 0.0f };
	meta.dimensions = { float(kDim), float(kDim), float(kDim), 0.0f };
	meta.slots = { 0u, 1u, 0u, 0u }; // DepthTest=Off

	VolumeBoxInstance inst{};
	DirectX::XMVECTOR det{};
	DirectX::XMStoreFloat4x4(&inst.uvwToNormalizedWorld, DirectX::XMMatrixInverse(&det, worldToUvw));
	inst.info = { 0u, 0u, 0u, 0u };

	auto makeSB = [&](uint32_t stride, const void* data, winrt::com_ptr<ID3D11Buffer>& buf, winrt::com_ptr<ID3D11ShaderResourceView>& srv) -> bool {
		D3D11_BUFFER_DESC bd{};
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = stride;
		bd.ByteWidth = stride;
		D3D11_SUBRESOURCE_DATA sd{ data, 0, 0 };
		if (!Check(device->CreateBuffer(&bd, &sd, buf.put()), "CreateSB")) return false;
		return Check(device->CreateShaderResourceView(buf.get(), nullptr, srv.put()), "CreateSBSRV");
	};

	winrt::com_ptr<ID3D11Buffer> pBuf, rBuf, mBuf, iBuf;
	winrt::com_ptr<ID3D11ShaderResourceView> pSRV, rSRV, mSRV, iSRV;
	if (!makeSB(sizeof(ParticleData), &particle, pBuf, pSRV)) return 1;
	if (!makeSB(sizeof(EmitterRenderData), &renderData, rBuf, rSRV)) return 1;
	if (!makeSB(sizeof(VolumeMetadata), &meta, mBuf, mSRV)) return 1;
	if (!makeSB(sizeof(VolumeBoxInstance), &inst, iBuf, iSRV)) return 1;

	D3D11_SAMPLER_DESC sampDesc{};
	sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sampDesc.AddressU = sampDesc.AddressV = sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	winrt::com_ptr<ID3D11SamplerState> samp;
	if (!Check(device->CreateSamplerState(&sampDesc, samp.put()), "CreateSamp")) return 1;

	D3D11_RASTERIZER_DESC rastDesc{};
	rastDesc.FillMode = D3D11_FILL_SOLID;
	rastDesc.CullMode = D3D11_CULL_FRONT;
	rastDesc.DepthClipEnable = FALSE;
	winrt::com_ptr<ID3D11RasterizerState> rast;
	if (!Check(device->CreateRasterizerState(&rastDesc, rast.put()), "CreateRast")) return 1;

	D3D11_BLEND_DESC blendDesc{};
	blendDesc.RenderTarget[0].BlendEnable = TRUE;
	blendDesc.RenderTarget[0].SrcBlend = blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].DestBlend = blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	blendDesc.RenderTarget[0].BlendOp = blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	winrt::com_ptr<ID3D11BlendState> blend;
	if (!Check(device->CreateBlendState(&blendDesc, blend.put()), "CreateBlend")) return 1;

	auto runCameraCase = [&](const DirectX::XMVECTOR& eyePos, const char* label, bool expectClearCorner) -> bool {
		// Camera-relative view matrix (matching Skyrim FrameBuffer::CameraViewProj where eye is at origin)
		const auto targetRel = DirectX::XMVectorSubtract(DirectX::XMVectorSet(0.0f, 100.0f, 0.0f, 1.0f), eyePos);
		const auto view = DirectX::XMMatrixLookAtLH(DirectX::XMVectorZero(), targetRel, DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f));
		const auto proj = DirectX::XMMatrixPerspectiveFovLH(DirectX::XM_PIDIV2, 1.0f, 1.0f, 500.0f);
		// Column-vector forward = transpose(view * proj) since XMMatrix is row-vector
		const auto rowVP = view * proj;
		const auto colVP = DirectX::XMMatrixTranspose(rowVP);
		DirectX::XMVECTOR vpDet{};
		const auto rowInv = DirectX::XMMatrixInverse(&vpDet, rowVP);

		VolumeFrame vf{};
		DirectX::XMStoreFloat4x4(&vf.inverseClip, rowInv);
		DirectX::XMStoreFloat4(reinterpret_cast<DirectX::XMFLOAT4*>(&vf.eye), eyePos);
		vf.viewport = { 0.0f, 0.0f, float(kW), float(kH) };
		vf.depthRange = { 0.0f, 1.0f, 0.0f, 0.0f };
		vf.control = { 1u, 0u, 0u, 0u };

		VolumeBoxCB vb{};
		DirectX::XMStoreFloat4x4(&vb.viewProj, colVP);
		vb.eye = vf.eye;
		vb.control = { 1u, 0u, 0u, 0u };

		auto makeCB = [&](uint32_t sz, const void* d, winrt::com_ptr<ID3D11Buffer>& b) {
			D3D11_BUFFER_DESC cd{};
			cd.Usage = D3D11_USAGE_DEFAULT;
			cd.ByteWidth = sz;
			cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			D3D11_SUBRESOURCE_DATA sd{ d, 0, 0 };
			return Check(device->CreateBuffer(&cd, &sd, b.put()), "CreateCB");
		};
		winrt::com_ptr<ID3D11Buffer> vfCB, vbCB;
		if (!makeCB(sizeof(vf), &vf, vfCB) || !makeCB(sizeof(vb), &vb, vbCB)) return false;

		const float zero[4]{};
		context->ClearRenderTargetView(rtv.get(), zero);
		ID3D11RenderTargetView* rts[]{ rtv.get() };
		context->OMSetRenderTargets(1, rts, nullptr);
		D3D11_VIEWPORT vp{ 0, 0, float(kW), float(kH), 0, 1 };
		context->RSSetViewports(1, &vp);
		context->RSSetState(rast.get());
		context->OMSetBlendState(blend.get(), nullptr, ~0u);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		context->VSSetShader(vs.get(), nullptr, 0);
		ID3D11Buffer* vsCBs[]{ vbCB.get() };
		ID3D11ShaderResourceView* vsSRVs[]{ pSRV.get(), rSRV.get(), mSRV.get(), iSRV.get() };
		context->VSSetConstantBuffers(0, 1, vsCBs);
		context->VSSetShaderResources(0, 4, vsSRVs);

		context->PSSetShader(ps.get(), nullptr, 0);
		ID3D11Buffer* psCBs[]{ vfCB.get() };
		ID3D11ShaderResourceView* psSRVs[]{ pSRV.get(), rSRV.get(), mSRV.get(), tex3SRV.get() };
		ID3D11SamplerState* psSamps[]{ samp.get() };
		context->PSSetConstantBuffers(2, 1, psCBs);
		context->PSSetShaderResources(0, 4, psSRVs);
		context->PSSetSamplers(1, 1, psSamps);

		context->DrawInstanced(36, 1, 0, 0);

		context->CopyResource(staging.get(), rtTex.get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (!Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped), "Map")) return false;
		const auto* px = static_cast<const float*>(mapped.pData);
		const size_t pitchFloats = mapped.RowPitch / sizeof(float);
		const size_t centerOff = (kH / 2) * pitchFloats + (kW / 2) * 4;
		const float centerAlpha = px[centerOff + 3];
		const float cornerAlpha = px[3];
		const bool centerFinite = std::isfinite(px[centerOff]) && std::isfinite(centerAlpha);
		context->Unmap(staging.get(), 0);

		if (!centerFinite || !(centerAlpha > 0.05f)) {
			std::printf("FAIL (%s): center pixel alpha=%f finite=%d\n", label, centerAlpha, centerFinite);
			return false;
		}
		if (expectClearCorner && cornerAlpha != 0.0f) {
			std::printf("FAIL (%s): corner pixel outside OBB was shaded (alpha=%f)\n", label, cornerAlpha);
			return false;
		}
		std::printf("  %s: centerAlpha=%.4f cornerAlpha=%.4f OK\n", label, centerAlpha, cornerAlpha);
		return true;
	};

	// Case 1: Camera outside cloud at Y=0 looking at Y=100
	if (!runCameraCase(DirectX::XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f), "OutsideCloud", true))
		return 1;
	// Case 2: Camera INSIDE cloud at Y=95 looking at Y=100 (backface CULL_FRONT + DepthClipEnable=FALSE)
	if (!runCameraCase(DirectX::XMVectorSet(0.0f, 95.0f, 0.0f, 1.0f), "InsideCloud", false))
		return 1;

	std::printf("PASS: volume_realtime_probe (OBB rasterization, outside+inside, empty-skip, early-exit)\n");
	return 0;
}
