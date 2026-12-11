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
	struct alignas(16) float4 { float x = 0, y = 0, z = 0, w = 0; };
	struct alignas(16) uint4 { uint32_t x = 0, y = 0, z = 0, w = 0; };
	struct float3 { float x = 0, y = 0, z = 0; };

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

	struct FroxelCB
	{
		DirectX::XMFLOAT4X4 inverseClip{};
		DirectX::XMFLOAT4X4 viewProj{};
		float4 eye{};
		float4 viewport{};
		float4 depthRange{};
		uint4 control{};
		uint4 flags{};
	};
	static_assert(sizeof(FroxelCB) == 208);

	struct ShadingParams
	{
		float4 lightingParams{};
		float4 extraParams{};
	};
	static_assert(sizeof(ShadingParams) == 32);

	struct IncludeHandler : ID3DInclude
	{
		HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR pFileName, LPCVOID, LPCVOID* ppData, UINT* pBytes) override
		{
			const char* roots[] = {
				"CommunityShaders\\features\\GPUParticles\\Shaders\\",
				"CommunityShaders\\package\\Shaders\\",
				"CommunityShaders\\features\\IBL\\Shaders\\",
				"CommunityShaders\\features\\Skylighting\\Shaders\\",
				"CommunityShaders\\features\\Volumetric Shadows\\Shaders\\",
				"CommunityShaders\\features\\Exponential Height Fog\\Shaders\\",
				"CommunityShaders\\features\\Light Limit Fix\\Shaders\\",
				"CommunityShaders\\features\\Inverse Square Lighting\\Shaders\\",
				"CommunityShaders\\features\\Dynamic Cubemaps\\Shaders\\",
				"CommunityShaders\\features\\Screen-Space Shadows\\Shaders\\",
				"CommunityShaders\\features\\Terrain Shadows\\Shaders\\",
				"CommunityShaders\\features\\Cloud Shadows\\Shaders\\"
			};
			for (const char* root : roots) {
				std::string path = std::string(root) + pFileName;
				FILE* f = nullptr;
				fopen_s(&f, path.c_str(), "rb");
				if (!f) continue;
				fseek(f, 0, SEEK_END);
				long sz = ftell(f);
				fseek(f, 0, SEEK_SET);
				char* buf = new char[sz];
				fread(buf, 1, sz, f);
				fclose(f);
				*ppData = buf;
				*pBytes = static_cast<UINT>(sz);
				return S_OK;
			}
			return E_FAIL;
		}
		HRESULT __stdcall Close(LPCVOID pData) override
		{
			delete[] static_cast<const char*>(pData);
			return S_OK;
		}
	};

	winrt::com_ptr<ID3DBlob> Compile(const wchar_t* path, const char* target)
	{
		IncludeHandler inc;
		winrt::com_ptr<ID3DBlob> blob, err;
		const char* stageDef = (target[0] == 'c') ? "COMPUTESHADER" : ((target[0] == 'p') ? "PSHADER" : "VSHADER");
		const D3D_SHADER_MACRO macros[] = { { stageDef, "1" }, { nullptr, nullptr } };
		HRESULT hr = D3DCompileFromFile(path, macros, &inc, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, blob.put(), err.put());
		if (FAILED(hr)) {
			if (err) std::printf("Shader error (%ls): %s\n", path, static_cast<const char*>(err->GetBufferPointer()));
			std::exit(2);
		}
		return blob;
	}

	template <class T>
	winrt::com_ptr<ID3D11Buffer> CreateStructBuf(ID3D11Device* dev, const std::vector<T>& data, ID3D11ShaderResourceView** srv)
	{
		D3D11_BUFFER_DESC d{};
		d.ByteWidth = static_cast<UINT>(sizeof(T) * data.size());
		d.StructureByteStride = sizeof(T);
		d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		d.Usage = D3D11_USAGE_IMMUTABLE;
		D3D11_SUBRESOURCE_DATA sd{ data.data(), 0, 0 };
		winrt::com_ptr<ID3D11Buffer> buf;
		if (FAILED(dev->CreateBuffer(&d, &sd, buf.put()))) std::exit(3);
		if (FAILED(dev->CreateShaderResourceView(buf.get(), nullptr, srv))) std::exit(3);
		return buf;
	}

	struct Tex3D
	{
		winrt::com_ptr<ID3D11Texture3D> tex;
		winrt::com_ptr<ID3D11ShaderResourceView> srv;
		winrt::com_ptr<ID3D11UnorderedAccessView> uav;
	};

	Tex3D CreateFroxelTex(ID3D11Device* dev, DXGI_FORMAT fmt)
	{
		Tex3D t;
		D3D11_TEXTURE3D_DESC d{ 160, 90, 64, 1, fmt, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
		if (FAILED(dev->CreateTexture3D(&d, nullptr, t.tex.put()))) std::exit(4);
		if (FAILED(dev->CreateShaderResourceView(t.tex.get(), nullptr, t.srv.put()))) std::exit(4);
		if (FAILED(dev->CreateUnorderedAccessView(t.tex.get(), nullptr, t.uav.put()))) std::exit(4);
		return t;
	}
}

int main()
{
	winrt::com_ptr<ID3D11Device> dev;
	winrt::com_ptr<ID3D11DeviceContext> ctx;
	D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, dev.put(), nullptr, ctx.put())))
		return 1;

	auto injB = Compile(L"CommunityShaders\\features\\GPUParticles\\Shaders\\GPUParticles\\VolumeFroxelInjectCS.hlsl", "cs_5_0");
	auto lgtB = Compile(L"CommunityShaders\\features\\GPUParticles\\Shaders\\GPUParticles\\VolumeFroxelLightCS.hlsl", "cs_5_0");
	auto intB = Compile(L"CommunityShaders\\features\\GPUParticles\\Shaders\\GPUParticles\\VolumeFroxelIntegrateCS.hlsl", "cs_5_0");
	auto vsB = Compile(L"CommunityShaders\\features\\GPUParticles\\Shaders\\GPUParticles\\VolumeVS.hlsl", "vs_5_0");
	auto psB = Compile(L"CommunityShaders\\features\\GPUParticles\\Shaders\\GPUParticles\\VolumeFroxelApplyPS.hlsl", "ps_5_0");

	winrt::com_ptr<ID3D11ComputeShader> injCS, lgtCS, intCS;
	winrt::com_ptr<ID3D11VertexShader> vs;
	winrt::com_ptr<ID3D11PixelShader> ps;
	dev->CreateComputeShader(injB->GetBufferPointer(), injB->GetBufferSize(), nullptr, injCS.put());
	dev->CreateComputeShader(lgtB->GetBufferPointer(), lgtB->GetBufferSize(), nullptr, lgtCS.put());
	dev->CreateComputeShader(intB->GetBufferPointer(), intB->GetBufferSize(), nullptr, intCS.put());
	dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, vs.put());
	dev->CreatePixelShader(psB->GetBufferPointer(), psB->GetBufferSize(), nullptr, ps.put());

	auto albedoSigma = CreateFroxelTex(dev.get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
	auto emission = CreateFroxelTex(dev.get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
	auto params = CreateFroxelTex(dev.get(), DXGI_FORMAT_R8G8B8A8_UNORM);
	auto lit = CreateFroxelTex(dev.get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
	auto scale = CreateFroxelTex(dev.get(), DXGI_FORMAT_R16_FLOAT);

	std::vector<float> densData(32 * 32 * 32, 1.0f);
	D3D11_TEXTURE3D_DESC dd{ 32, 32, 32, 1, DXGI_FORMAT_R32_FLOAT, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	D3D11_SUBRESOURCE_DATA dsd{ densData.data(), 32 * 4, 32 * 32 * 4 };
	winrt::com_ptr<ID3D11Texture3D> densTex;
	winrt::com_ptr<ID3D11ShaderResourceView> densSRV;
	dev->CreateTexture3D(&dd, &dsd, densTex.put());
	dev->CreateShaderResourceView(densTex.get(), nullptr, densSRV.put());

	D3D11_SAMPLER_DESC sd{};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	winrt::com_ptr<ID3D11SamplerState> samp;
	dev->CreateSamplerState(&sd, samp.put());

	const UINT W = 64, H = 36;
	D3D11_TEXTURE2D_DESC rtd{ W, H, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1,0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
	winrt::com_ptr<ID3D11Texture2D> rtTex, rtRead;
	winrt::com_ptr<ID3D11RenderTargetView> rtv;
	dev->CreateTexture2D(&rtd, nullptr, rtTex.put());
	dev->CreateRenderTargetView(rtTex.get(), nullptr, rtv.put());
	rtd.Usage = D3D11_USAGE_STAGING; rtd.BindFlags = 0; rtd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	dev->CreateTexture2D(&rtd, nullptr, rtRead.put());

	D3D11_TEXTURE2D_DESC zDesc{ W, H, 1, 1, DXGI_FORMAT_R32_FLOAT, {1,0}, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0 };
	winrt::com_ptr<ID3D11Texture2D> zTex;
	winrt::com_ptr<ID3D11ShaderResourceView> zSRV;
	dev->CreateTexture2D(&zDesc, nullptr, zTex.put());
	dev->CreateShaderResourceView(zTex.get(), nullptr, zSRV.put());

	D3D11_BUFFER_DESC cbd{ sizeof(FroxelCB), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	winrt::com_ptr<ID3D11Buffer> cb;
	dev->CreateBuffer(&cbd, nullptr, cb.put());

	D3D11_RASTERIZER_DESC rsd{ D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0.f, 0.f, FALSE, FALSE, FALSE, FALSE };
	winrt::com_ptr<ID3D11RasterizerState> rs;
	dev->CreateRasterizerState(&rsd, rs.put());
	D3D11_DEPTH_STENCIL_DESC dsd2{};
	dsd2.DepthEnable = FALSE;
	winrt::com_ptr<ID3D11DepthStencilState> dss;
	dev->CreateDepthStencilState(&dsd2, dss.put());

	EmitterRenderData erd{};
	for (int i = 0; i < 4; ++i) { erd.sizeKeys[i] = { 1, 1, 1, 1 }; erd.colorKeys[i] = { 1, 1, 1, 1 }; }
	erd.lightParams = { 0.0f, 1.0f, 0.0f, 0.0f };
	erd.materialBaseOpacity = { 0.8f, 0.8f, 0.8f, 1.0f };
	erd.materialParams = { 6.0f, 0.0f, 0.0f, 0.0f };
	erd.materialTextureIndices = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
	erd.slotParams = { 0xFFFFFFFFu, 0u, 0u, 0u };
	winrt::com_ptr<ID3D11ShaderResourceView> erdSRV;
	auto erdBuf = CreateStructBuf(dev.get(), std::vector<EmitterRenderData>{ erd }, erdSRV.put());

	VolumeMetadata meta{};
	DirectX::XMStoreFloat4x4(&meta.normalizedWorldToUVW, DirectX::XMMatrixTranslation(0.5f, 0.5f, 0.5f));
	meta.atlasOffset = { 0, 0, 0, 0 };
	meta.atlasScale = { 1, 1, 1, 0 };
	meta.dimensions = { 32, 32, 32, 0 };
	meta.slots = { 0, 1, 0, 1 };
	winrt::com_ptr<ID3D11ShaderResourceView> metaSRV;
	auto metaBuf = CreateStructBuf(dev.get(), std::vector<VolumeMetadata>{ meta }, metaSRV.put());

	auto runCase = [&](const std::vector<ParticleData>& parts, float aoStrength, float depthVal, float& outCenterAlpha, float& outCornerAlpha) {
		winrt::com_ptr<ID3D11ShaderResourceView> pSRV, instSRV, shSRV;
		auto pBuf = CreateStructBuf(dev.get(), parts, pSRV.put());
		std::vector<uint4> insts;
		for (uint32_t i = 0; i < parts.size(); ++i) insts.push_back({ 0u, i, 0u, 0u });
		auto instBuf = CreateStructBuf(dev.get(), insts, instSRV.put());
		ShadingParams sp{};
		sp.lightingParams = { 1.2f, 0.45f, aoStrength, 48.0f };
		auto shBuf = CreateStructBuf(dev.get(), std::vector<ShadingParams>{ sp }, shSRV.put());

		D3D11_MAPPED_SUBRESOURCE zm{};
		ctx->Map(zTex.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &zm);
		for (UINT y = 0; y < H; ++y) {
			float* row = reinterpret_cast<float*>(static_cast<uint8_t*>(zm.pData) + y * zm.RowPitch);
			for (UINT x = 0; x < W; ++x) row[x] = depthVal;
		}
		ctx->Unmap(zTex.get(), 0);

		const auto view = DirectX::XMMatrixLookAtLH(DirectX::XMVectorZero(), DirectX::XMVectorSet(0, 1, 0, 0), DirectX::XMVectorSet(0, 0, 1, 0));
		const auto proj = DirectX::XMMatrixPerspectiveFovLH(DirectX::XMConvertToRadians(60.0f), float(W) / float(H), 10.0f, 10000.0f);
		const auto vp = view * proj;
		DirectX::XMVECTOR det{};
		const auto inv = DirectX::XMMatrixTranspose(DirectX::XMMatrixInverse(&det, vp));

		FroxelCB fcb{};
		DirectX::XMStoreFloat4x4(&fcb.inverseClip, inv);
		DirectX::XMStoreFloat4x4(&fcb.viewProj, vp);
		fcb.eye = { 0, 0, 0, 0 };
		fcb.viewport = { 0, 0, float(W), float(H) };
		fcb.depthRange = { 0, 1, 16.0f, 8192.0f };
		fcb.control = { static_cast<uint32_t>(parts.size()), 1u, 0u, 1u };
		fcb.flags = { 1u, 0u, 0u, 0u };
		D3D11_MAPPED_SUBRESOURCE cm{};
		ctx->Map(cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cm);
		std::memcpy(cm.pData, &fcb, sizeof(fcb));
		ctx->Unmap(cb.get(), 0);

		auto* cbp = cb.get();
		auto* smp = samp.get();
		ID3D11UnorderedAccessView* nullUavs[5]{};
		ID3D11ShaderResourceView* nullSrvs[9]{};
		ctx->CSSetConstantBuffers(2, 1, &cbp);
		ctx->CSSetSamplers(1, 1, &smp);

		ID3D11ShaderResourceView* injSrvs[] = { pSRV.get(), erdSRV.get(), metaSRV.get(), densSRV.get(), instSRV.get(), shSRV.get() };
		ID3D11UnorderedAccessView* injUavs[] = { albedoSigma.uav.get(), emission.uav.get(), params.uav.get(), nullptr, scale.uav.get() };
		ctx->CSSetShaderResources(0, 6, injSrvs);
		ctx->CSSetUnorderedAccessViews(0, 5, injUavs, nullptr);
		ctx->CSSetShader(injCS.get(), nullptr, 0);
		ctx->Dispatch(20, 12, 16);
		ctx->CSSetUnorderedAccessViews(0, 5, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 6, nullSrvs);

		ID3D11ShaderResourceView* lgtSrvs[] = { albedoSigma.srv.get(), emission.srv.get(), params.srv.get(), nullptr, scale.srv.get() };
		ID3D11UnorderedAccessView* lgtUavs[] = { lit.uav.get() };
		ctx->CSSetShaderResources(0, 5, lgtSrvs);
		ctx->CSSetUnorderedAccessViews(0, 1, lgtUavs, nullptr);
		ctx->CSSetShader(lgtCS.get(), nullptr, 0);
		ctx->Dispatch(20, 12, 16);
		ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 5, nullSrvs);

		ID3D11ShaderResourceView* intSrvs[] = { lit.srv.get() };
		ID3D11UnorderedAccessView* intUavs[] = { emission.uav.get() };
		ctx->CSSetShaderResources(0, 1, intSrvs);
		ctx->CSSetUnorderedAccessViews(0, 1, intUavs, nullptr);
		ctx->CSSetShader(intCS.get(), nullptr, 0);
		ctx->Dispatch(20, 12, 1);
		ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 1, nullSrvs);

		float clear[4]{ 0, 0, 0, 0 };
		ctx->ClearRenderTargetView(rtv.get(), clear);
		auto* rtvp = rtv.get();
		ctx->OMSetRenderTargets(1, &rtvp, nullptr);
		D3D11_VIEWPORT viewp{ 0, 0, float(W), float(H), 0, 1 };
		ctx->RSSetViewports(1, &viewp);
		ctx->RSSetState(rs.get());
		ctx->OMSetDepthStencilState(dss.get(), 0);
		ctx->OMSetBlendState(nullptr, nullptr, ~0u);
		auto* appSrv = emission.srv.get();
		auto* zSrv = zSRV.get();
		ctx->PSSetShaderResources(0, 1, &appSrv);
		ctx->PSSetShaderResources(17, 1, &zSrv);
		ctx->PSSetConstantBuffers(2, 1, &cbp);
		ctx->PSSetSamplers(1, 1, &smp);
		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(vs.get(), nullptr, 0);
		ctx->PSSetShader(ps.get(), nullptr, 0);
		ctx->Draw(3, 0);

		ctx->CopyResource(rtRead.get(), rtTex.get());
		D3D11_MAPPED_SUBRESOURCE rm{};
		ctx->Map(rtRead.get(), 0, D3D11_MAP_READ, 0, &rm);
		auto readA = [&](UINT x, UINT y) {
			uint16_t h = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(rm.pData) + y * rm.RowPitch)[x * 4 + 3];
			uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
			uint32_t f = e == 0 ? (m == 0 ? 0 : s) : (s | ((e + 112) << 23) | (m << 13));
			float out = 0; std::memcpy(&out, &f, 4); return out;
		};
		outCenterAlpha = readA(W / 2, H / 2);
		outCornerAlpha = readA(0, 0);
		ctx->Unmap(rtRead.get(), 0);
	};

	ParticleData p1{ { 0, 400, 0 }, 1.0f, { 0, 0, 0 }, 5.0f, 200.0f, { 1, 1, 1 }, 0, {} };
	ParticleData p2{ { 0, 460, 0 }, 1.0f, { 0, 0, 0 }, 5.0f, 200.0f, { 1, 1, 1 }, 0, {} };
	ParticleData pIn{ { 0, 0, 0 }, 1.0f, { 0, 0, 0 }, 5.0f, 400.0f, { 1, 1, 1 }, 0, {} };

	float aSingle = 0, aCorner = 0, aOverlap = 0, aOverlapCorner = 0, aInside = 0, aInsideCorner = 0, aOccluded = 0, aOccCorner = 0;
	runCase({ p1 }, 1.2f, 1.0f, aSingle, aCorner);
	std::printf("  SingleCloud: centerAlpha=%.4f cornerAlpha=%.4f\n", aSingle, aCorner);
	if (!(aSingle > 0.2f && aCorner == 0.0f)) return 10;

	runCase({ p1, p2 }, 1.2f, 1.0f, aOverlap, aOverlapCorner);
	std::printf("  OverlapClouds: centerAlpha=%.4f cornerAlpha=%.4f\n", aOverlap, aOverlapCorner);
	if (!(aOverlap > aSingle && aOverlap <= 1.0f && aOverlapCorner == 0.0f)) return 11;

	runCase({ pIn }, 1.2f, 1.0f, aInside, aInsideCorner);
	std::printf("  InsideCloud: centerAlpha=%.4f cornerAlpha=%.4f\n", aInside, aInsideCorner);
	if (!(aInside > 0.2f)) return 12;

	const float zWall = 10000.0f * (250.0f - 10.0f) / (250.0f * (10000.0f - 10.0f));
	runCase({ p1 }, 1.2f, zWall, aOccluded, aOccCorner);
	std::printf("  DepthOccluded: centerAlpha=%.4f\n", aOccluded);
	if (!(aOccluded < 0.05f)) return 13;

	ParticleData pSmall{ { 0, 120, 0 }, 1.0f, { 0, 0, 0 }, 5.0f, 40.0f, { 1, 1, 1 }, 0, {} };
	ParticleData pLarge{ { 0, 2400, 0 }, 1.0f, { 0, 0, 0 }, 5.0f, 1600.0f, { 1, 1, 1 }, 0, {} };
	float aSmall = 0, aSmallCorner = 0, aLarge = 0, aLargeCorner = 0;
	runCase({ pSmall }, 1.2f, 1.0f, aSmall, aSmallCorner);
	runCase({ pLarge }, 1.2f, 1.0f, aLarge, aLargeCorner);
	std::printf("  ScaleAdaptive: smallAlpha=%.4f largeAlpha=%.4f\n", aSmall, aLarge);
	if (!(aSmall > 0.1f && aSmall <= 1.0f && aLarge > 0.1f && aLarge <= 1.0f)) return 14;

	std::printf("PASS: volume_froxel_probe (single, overlap, inside, depth-occluded, scale-adaptive)\n");
	return 0;
}
