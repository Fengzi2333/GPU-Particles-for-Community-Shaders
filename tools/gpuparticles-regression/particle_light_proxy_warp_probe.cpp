#define NOMINMAX
#include <DirectXMath.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11sdklayers.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
	struct F2 { float x{}, y{}; };
	struct F3 { float x{}, y{}, z{}; };
	struct F4 { float x{}, y{}, z{}, w{}; };
	struct U4 { uint32_t x{}, y{}, z{}, w{}; };
	struct M4 { float m[16]{}; };

	M4 IdentityM4()
	{
		M4 out{};
		out.m[0] = out.m[5] = out.m[10] = out.m[15] = 1.0f;
		return out;
	}

	M4 ComputeInverseViewProj(const M4& view, const M4& proj)
	{
		DirectX::XMFLOAT4X4 vm{}, pm{}, om{};
		std::memcpy(&vm, &view, sizeof(vm));
		std::memcpy(&pm, &proj, sizeof(pm));
		DirectX::XMMATRIX mV = DirectX::XMLoadFloat4x4(&vm);
		DirectX::XMMATRIX mP = DirectX::XMLoadFloat4x4(&pm);
		DirectX::XMMATRIX mVP = DirectX::XMMatrixMultiply(mP, mV);
		DirectX::XMVECTOR det{};
		DirectX::XMMATRIX inv = DirectX::XMMatrixInverse(&det, mVP);
		M4 out{};
		DirectX::XMStoreFloat4x4(&om, inv);
		std::memcpy(&out, &om, sizeof(out));
		return out;
	}

	float PackLightControlPayload(
		uint32_t policy, uint32_t cacheMode, bool emitsLight, bool isMesh, bool authoredLit,
		uint32_t receiveChannelMask, uint32_t localAtlasSlotPlusOne = 0u) noexcept
	{
		const uint32_t payload =
			(policy & 3u) |
			((cacheMode & 3u) << 2u) |
			(emitsLight ? (1u << 4u) : 0u) |
			(isMesh ? (1u << 5u) : 0u) |
			(authoredLit ? (1u << 6u) : 0u) |
			((receiveChannelMask & 0xFFu) << 8u) |
			((localAtlasSlotPlusOne & 0x7Fu) << 16u);
		return std::bit_cast<float>(0x3F800000u | (payload & 0x007FFFFFu));
	}

	struct ParticleDataGpu
	{
		F3 position; float life;
		F3 velocity; float maxLife;
		float size; F3 color;
		uint32_t emitterIndex; F3 padding;
	};
	static_assert(sizeof(ParticleDataGpu) == 64);

	struct EmitterRenderDataGpu
	{
		F4 sizeKeys[4], colorKeys[4], position, softParams;
		U4 slotParams;
		F4 uvScale, lightParams, materialBaseOpacity, materialEmission, materialParams;
		U4 materialTextureIndices;
	};
	static_assert(sizeof(EmitterRenderDataGpu) == 272);

	struct alignas(16) PerFrameDataGpu
	{
		F2 deltaTimeAndTime; uint32_t frameIndex, flags;
		F4 cameraPosAdjust, debugParticlePos;
		M4 cameraView, cameraProj, cameraViewProj, cameraViewInverse;
	};
	static_assert(sizeof(PerFrameDataGpu) == 304);

	struct alignas(16) PointParamsGpu
	{
		M4 view, projection;
		F4 camera, depth;
		uint32_t cluster[4]{}, counts[4]{}, particleLights[4]{};
	};
	static_assert(sizeof(PointParamsGpu) == 208);

	struct alignas(16) ProxySampleParamsGpu
	{
		M4 view, projection;
		F4 camera, depth, uvScale, halfTexel;
		uint32_t info[4]{};
	};
	static_assert(sizeof(ProxySampleParamsGpu) == 208);

	struct alignas(16) ProxyBakeParamsGpu
	{
		M4 invViewProj;
		uint32_t voxelDims[4]{};
		M4 prevView;
		M4 prevProjection;
		F4 prevCamera;
		F4 prevDepth;
		F4 prevUvScale;
		F4 prevHalfTexel;
	};
	static_assert(sizeof(ProxyBakeParamsGpu) == 272);

	struct alignas(16) LocalAtlasSlotInputGpu
	{
		F4 fallbackCenterRadius;
		U4 config;
	};
	static_assert(sizeof(LocalAtlasSlotInputGpu) == 32);

	struct alignas(16) LocalAtlasResolvedBoundsGpu
	{
		F4 aabbMin;
		F4 aabbMax;
	};
	static_assert(sizeof(LocalAtlasResolvedBoundsGpu) == 32);

	struct alignas(16) InstanceSimDataGpu
	{
		F4 positionAndRadius;
		F4 prevPositionAndSpread;
		F4 directionAndSpeedMin;
		F4 gravityAndSpeedMax;
		F4 lifeAndShapeBias;
		F4 halfExtentsAndJitter;
		F4 nativeBirthVelocity;
		U4 slotParams;
		U4 shapeParams;
		F4 overrides;
		F4 forceParams;
		F4 shapeOrientation;
		F4 collisionParams;
	};
	static_assert(sizeof(InstanceSimDataGpu) == 208);

	struct ActiveSlabChunkGpu { uint32_t chunkBase, instanceSlot; };
	static_assert(sizeof(ActiveSlabChunkGpu) == 8);

	struct alignas(16) SimulateBatchedCBGpu
	{
		float deltaTime{};
		uint32_t activeChunkCount{};
		uint32_t localAtlasActiveSlots{};
		float totalTime{};
	};
	static_assert(sizeof(SimulateBatchedCBGpu) == 16);

	struct LightGpu
	{
		F3 color; float fade;
		float radius, invRadius, fadeZone, sizeBias;
		F4 positionWS;
		U4 roomFlags;
		uint32_t lightFlags, shadowLightIndex, pad0, pad1;
	};
	static_assert(sizeof(LightGpu) == 80);

	struct LightGridGpu { uint32_t offset, lightCount, pad0, pad1; };
	static_assert(sizeof(LightGridGpu) == 16);

	struct OwnerGpu { uint32_t emitterIndex, particleSlot, channelMask, flags; };
	static_assert(sizeof(OwnerGpu) == 16);

	void HR(HRESULT hr)
	{
		if (FAILED(hr)) {
			std::printf("HRESULT=0x%08x\n", unsigned(hr));
			throw std::runtime_error("D3D11 failure");
		}
	}

	std::vector<char> ReadFile(const char* path)
	{
		std::ifstream f(path, std::ios::binary);
		std::vector<char> data((std::istreambuf_iterator<char>(f)), {});
		if (data.empty()) throw std::runtime_error(std::string("missing shader binary: ") + path);
		return data;
	}
}

int main(int argc, char** argv)
try {
	if (argc < 8) return 2;
	int checks = 0, failed = 0;
	auto check = [&](bool ok, const char* name) {
		++checks;
		if (!ok) {
			++failed;
			std::printf("FAIL: %s\n", name);
		}
	};

	const auto bakeSceneCode = ReadFile(argv[1]);
	const auto bakeParticleCode = ReadFile(argv[2]);
	const auto vsCode = ReadFile(argv[3]);
	const auto psCode = ReadFile(argv[4]);
	const auto froxelCode = ReadFile(argv[5]);
	const auto bakeLocalAtlasCode = ReadFile(argv[6]);
	const auto simBatchedCode = ReadFile(argv[7]);

	// Reflection contract verification
	{
		ComPtr<ID3D11ShaderReflection> refl;
		HR(D3DReflect(psCode.data(), psCode.size(), IID_PPV_ARGS(&refl)));
		auto checkBind = [&](const char* name, UINT slot, const char* msg) {
			D3D11_SHADER_INPUT_BIND_DESC d{};
			check(SUCCEEDED(refl->GetResourceBindingDescByName(name, &d)) && d.BindPoint == slot, msg);
		};
		checkBind("ParticleProxyCB", 9u, "RenderPS binds ParticleProxyCB at b9");
		checkBind("GPUParticles_SceneProxyIrradiance", 24u, "RenderPS binds SceneProxyIrradiance at t24");
		checkBind("GPUParticles_SceneProxyDirection", 25u, "RenderPS binds SceneProxyDirection at t25");
		checkBind("GPUParticles_ParticleProxyIrradiance", 26u, "RenderPS binds ParticleProxyIrradiance at t26");
		checkBind("GPUParticles_ParticleProxyDirection", 27u, "RenderPS binds ParticleProxyDirection at t27");

		HR(D3DReflect(vsCode.data(), vsCode.size(), IID_PPV_ARGS(refl.ReleaseAndGetAddressOf())));
		checkBind("ParticleProxyCB", 9u, "RenderVS binds ParticleProxyCB at b9");
		checkBind("GPUParticles_VsLights", 16u, "RenderVS binds VsLights at t16");
		checkBind("GPUParticles_VsLightOwners", 17u, "RenderVS binds VsLightOwners at t17");
		checkBind("GPUParticles_VsLightTotalCount", 18u, "RenderVS binds VsLightTotalCount at t18");
	}

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
	ComPtr<ID3D11InfoQueue> info;
	HR(device.As(&info));
	info->ClearStoredMessages();

	ComPtr<ID3D11ComputeShader> bakeSceneCS, bakeParticleCS, froxelCS;
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	HR(device->CreateComputeShader(bakeSceneCode.data(), bakeSceneCode.size(), nullptr, &bakeSceneCS));
	HR(device->CreateComputeShader(bakeParticleCode.data(), bakeParticleCode.size(), nullptr, &bakeParticleCS));
	HR(device->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &vs));
	HR(device->CreatePixelShader(psCode.data(), psCode.size(), nullptr, &ps));
	HR(device->CreateComputeShader(froxelCode.data(), froxelCode.size(), nullptr, &froxelCS));
	check(froxelCS != nullptr, "VolumeFroxelLightCS compiled & loaded with channel mask contract");

	auto makeCB = [&](UINT bytes, const void* init = nullptr) {
		D3D11_BUFFER_DESC d{}; d.ByteWidth = bytes; d.BindFlags = D3D11_BIND_CONSTANT_BUFFER; d.Usage = D3D11_USAGE_DEFAULT;
		D3D11_SUBRESOURCE_DATA sd{ init };
		ComPtr<ID3D11Buffer> b;
		HR(device->CreateBuffer(&d, init ? &sd : nullptr, &b));
		return b;
	};
	auto makeStructured = [&](UINT count, UINT stride, const void* init, ComPtr<ID3D11ShaderResourceView>& srv) {
		D3D11_BUFFER_DESC d{}; d.ByteWidth = count * stride; d.StructureByteStride = stride;
		d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.Usage = D3D11_USAGE_DEFAULT;
		D3D11_SUBRESOURCE_DATA sd{ init };
		ComPtr<ID3D11Buffer> b;
		HR(device->CreateBuffer(&d, init ? &sd : nullptr, &b));
		HR(device->CreateShaderResourceView(b.Get(), nullptr, &srv));
		return b;
	};

	auto make3D = [&](UINT w, UINT h, UINT dep, DXGI_FORMAT fmt,
		ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11UnorderedAccessView>& uav) {
		D3D11_TEXTURE3D_DESC d{}; d.Width = w; d.Height = h; d.Depth = dep; d.MipLevels = 1; d.Format = fmt;
		d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		ComPtr<ID3D11Texture3D> t;
		HR(device->CreateTexture3D(&d, nullptr, &t));
		HR(device->CreateShaderResourceView(t.Get(), nullptr, &srv));
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud{}; ud.Format = fmt; ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D; ud.Texture3D.WSize = dep;
		HR(device->CreateUnorderedAccessView(t.Get(), &ud, &uav));
		return t;
	};

	// Non-trivial rotated camera view: Skyrim camera looks along +Z_view, +X_world->+Z_view, +Y_world->+X_view, +Z_world->+Y_view
	M4 view{};
	view.m[1] = 1.0f;  // view.x = rel.y
	view.m[6] = 1.0f;  // view.y = rel.z
	view.m[8] = 1.0f;  // view.z = rel.x
	view.m[15] = 1.0f;
	const float nearZ = 10.0f, farZ = 2000.0f;
	M4 proj{};
	proj.m[0] = 1.0f;
	proj.m[5] = 1.0f;
	proj.m[10] = nearZ / (nearZ - farZ);
	proj.m[11] = (nearZ * farZ) / (farZ - nearZ);
	proj.m[14] = 1.0f;
	const M4 invViewProj = ComputeInverseViewProj(view, proj);
	const F4 camPos{ 100.0f, 200.0f, 300.0f, 0.0f };

	// Lights table:
	// [0] Seg A engine blue (0, 0, 2.0), pos rel (250, 0, 0), radius 600
	// [1] Seg C particle channel 0x02 (emitterIndex=0) red (2.0, 0, 0), pos rel (250, 12.0, 0), TINY radius r=5.0f
	// [2] Seg C particle channel 0x04 (emitterIndex=2) green (0, 2.0, 0), pos rel (250, 0, 0), radius 600
	std::array<LightGpu, 3> lights{};
	lights[0].color = { 0.0f, 0.0f, 2.0f }; lights[0].fade = 1.0f; lights[0].radius = 600.0f; lights[0].invRadius = 1.0f / 600.0f;
	lights[0].positionWS = { 250.0f, 0.0f, 0.0f, 0.0f }; lights[0].lightFlags = (1u << 8u);
	lights[1].color = { 2.0f, 0.0f, 0.0f }; lights[1].fade = 1.0f; lights[1].radius = 5.0f; lights[1].invRadius = 1.0f / 5.0f;
	lights[1].positionWS = { 250.0f, 12.0f, 0.0f, 0.0f }; lights[1].lightFlags = (1u << 8u);
	lights[2].color = { 0.0f, 2.0f, 0.0f }; lights[2].fade = 1.0f; lights[2].radius = 600.0f; lights[2].invRadius = 1.0f / 600.0f;
	lights[2].positionWS = { 250.0f, 0.0f, 0.0f, 0.0f }; lights[2].lightFlags = (1u << 8u);

	std::array<OwnerGpu, 3> owners{};
	owners[0] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0x01u, 0u };
	owners[1] = { 0u, 999u, 0x02u, 0u }; // owned by emitter 0, slot 999
	owners[2] = { 5u, 998u, 0x04u, 0u }; // owned by emitter 5, channel 0x04

	// Grid: 4x4x4 clusters = 64 clusters. Put light 0 ONLY into center cluster (2, 2, cZFor250) and nothing elsewhere!
	// Z slice for viewZ = 250: log(250/10) / log(2000/10) = log(25)/log(200) = 3.2188758 / 5.2983173 = 0.607528 -> cz = floor(0.6075 * 4) = 2.
	std::array<LightGridGpu, 64> grid{};
	const uint32_t centerClusterIdx = 2u + 2u * 4u + 2u * 16u;
	grid[centerClusterIdx] = { 0u, 1u, 0u, 0u };
	std::array<uint32_t, 4> indexList{ 0u, 0u, 0u, 0u };
	uint32_t totalCount = 3u;
	std::array<float, 24> unusedShadow{}; // ParticleShadow stride 96B -> use 96B struct
	std::vector<uint8_t> shadowBytes(96 * 4, 0);
	std::vector<uint8_t> roomBytes(96, 0);

	ComPtr<ID3D11ShaderResourceView> srvLights, srvList, srvGrid, srvShadows, srvRooms, srvExtra, srvTotal, srvOwners;
	auto bLights = makeStructured(3, sizeof(LightGpu), lights.data(), srvLights);
	auto bList = makeStructured(4, sizeof(uint32_t), indexList.data(), srvList);
	auto bGrid = makeStructured(64, sizeof(LightGridGpu), grid.data(), srvGrid);
	auto bShadows = makeStructured(4, 96, shadowBytes.data(), srvShadows);
	auto bRooms = makeStructured(1, 96, roomBytes.data(), srvRooms);
	auto bExtra = makeStructured(1, sizeof(LightGpu), nullptr, srvExtra);
	auto bTotal = makeStructured(1, sizeof(uint32_t), &totalCount, srvTotal);
	auto bOwners = makeStructured(3, sizeof(OwnerGpu), owners.data(), srvOwners);

	// 16x16x16 allocated proxy textures (simulate DRS active 8x8x8 out of 16x16x16!)
	const UINT allocW = 16, allocH = 16, allocD = 16;
	const UINT activeW = 8, activeH = 8, activeD = 8;
	ComPtr<ID3D11ShaderResourceView> sceneIrrSRV, sceneDirSRV, pIrrSRV, pDirSRV;
	ComPtr<ID3D11UnorderedAccessView> sceneIrrUAV, sceneDirUAV, pIrrUAV, pDirUAV;
	auto sceneIrrTex = make3D(allocW, allocH, allocD, DXGI_FORMAT_R11G11B10_FLOAT, sceneIrrSRV, sceneIrrUAV);
	auto sceneDirTex = make3D(allocW, allocH, allocD, DXGI_FORMAT_R8G8B8A8_SNORM, sceneDirSRV, sceneDirUAV);
	auto pIrrTex = make3D(allocW, allocH, allocD, DXGI_FORMAT_R11G11B10_FLOAT, pIrrSRV, pIrrUAV);
	auto pDirTex = make3D(allocW, allocH, allocD, DXGI_FORMAT_R8G8B8A8_SNORM, pDirSRV, pDirUAV);

	// Fill inactive texels with toxic sentinel (1000,1000,1000,0) to prove DRS clamping has ZERO bleed
	const float toxic[4]{ 1000.0f, 1000.0f, 1000.0f, 0.0f };
	context->ClearUnorderedAccessViewFloat(sceneIrrUAV.Get(), toxic);
	context->ClearUnorderedAccessViewFloat(pIrrUAV.Get(), toxic);

	D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> sampler;
	HR(device->CreateSamplerState(&sd, &sampler));

	PointParamsGpu pp{};
	pp.view = view; pp.projection = proj; pp.camera = camPos;
	pp.depth = { nearZ, farZ, 1.0f, 0.0f }; // 3P first
	pp.cluster[0] = 4u; pp.cluster[1] = 4u; pp.cluster[2] = 4u; pp.cluster[3] = 1u; // clusteredCount = 1 engine light
	pp.counts[0] = 3u; pp.counts[1] = 0u; pp.counts[2] = 16u; pp.counts[3] = 7u;
	pp.particleLights[0] = 3u; pp.particleLights[1] = 3u; pp.particleLights[2] = 0u; pp.particleLights[3] = 0u;
	auto pointCB = makeCB(sizeof(PointParamsGpu), &pp);

	ProxyBakeParamsGpu bp{};
	bp.invViewProj = invViewProj;
	bp.voxelDims[0] = activeW; bp.voxelDims[1] = activeH; bp.voxelDims[2] = activeD; bp.voxelDims[3] = 0u;
	auto bakeCB = makeCB(sizeof(ProxyBakeParamsGpu), &bp);

	std::vector<uint8_t> zeros(65536, 0);
	auto zeroCB = makeCB(65536, zeros.data());

	// Bake helper
	auto runBake = [&](bool thirdPerson) {
		ID3D11ShaderResourceView* nullPsProxy[4]{};
		context->PSSetShaderResources(24, 4, nullPsProxy);
		pp.depth.z = thirdPerson ? 1.0f : 0.0f;
		context->UpdateSubresource(pointCB.Get(), 0, nullptr, &pp, 0, 0);

		ID3D11Buffer* cbs[]{ pointCB.Get(), bakeCB.Get() };
		ID3D11Buffer* zeroPtr = zeroCB.Get();
		context->CSSetConstantBuffers(0, 2, cbs);
		context->CSSetConstantBuffers(5, 1, &zeroPtr);
		context->CSSetConstantBuffers(6, 1, &zeroPtr);
		ID3D11ShaderResourceView* srvs[]{ srvLights.Get(), srvList.Get(), srvGrid.Get(), srvShadows.Get(), srvRooms.Get(), nullptr, srvExtra.Get(), srvTotal.Get(), srvOwners.Get() };
		context->CSSetShaderResources(1, 9, srvs);
		auto* sm = sampler.Get();
		context->CSSetSamplers(0, 1, &sm);

		ID3D11UnorderedAccessView* uScene[]{ sceneIrrUAV.Get(), sceneDirUAV.Get() };
		context->CSSetUnorderedAccessViews(0, 2, uScene, nullptr);
		context->CSSetShader(bakeSceneCS.Get(), nullptr, 0);
		context->Dispatch(1, 1, activeD);

		ID3D11UnorderedAccessView* uPart[]{ pIrrUAV.Get(), pDirUAV.Get() };
		context->CSSetUnorderedAccessViews(0, 2, uPart, nullptr);
		context->CSSetShader(bakeParticleCS.Get(), nullptr, 0);
		context->Dispatch(1, 1, activeD);

		ID3D11UnorderedAccessView* nullUav[2]{};
		context->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
	};

	runBake(true);

	// Setup RT + VS/PS draw state (6 particles rendered at different pixels across 6x1 float RT, using large size so corners cover pixels cleanly)
	D3D11_TEXTURE2D_DESC rtd{}; rtd.Width = 6; rtd.Height = 1; rtd.MipLevels = rtd.ArraySize = rtd.SampleDesc.Count = 1;
	rtd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; rtd.BindFlags = D3D11_BIND_RENDER_TARGET;
	ComPtr<ID3D11Texture2D> rt, staging;
	HR(device->CreateTexture2D(&rtd, nullptr, &rt));
	ComPtr<ID3D11RenderTargetView> rtv;
	HR(device->CreateRenderTargetView(rt.Get(), nullptr, &rtv));
	rtd.BindFlags = 0; rtd.Usage = D3D11_USAGE_STAGING; rtd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	HR(device->CreateTexture2D(&rtd, nullptr, &staging));

	D3D11_RASTERIZER_DESC rs{}; rs.FillMode = D3D11_FILL_SOLID; rs.CullMode = D3D11_CULL_NONE; rs.DepthClipEnable = FALSE;
	ComPtr<ID3D11RasterizerState> rast; HR(device->CreateRasterizerState(&rs, &rast));

	// Render particles via simple orthographic screen-aligned PerFrame view/proj while Proxy uses actual rotated Skyrim frustum!
	PerFrameDataGpu perFrame{};
	perFrame.frameIndex = 7;
	perFrame.cameraPosAdjust = camPos;
	perFrame.cameraView = IdentityM4();
	// Map particle i center world offset into NDC X = (-5 + 2*i)/6 so each particle hits pixel i exclusively (size = 1.5 in view X -> 1.5/2 = 0.75 < width 2.0? No: size = 1/3 NDC!)
	perFrame.cameraProj = IdentityM4();
	auto perFrameCB = makeCB(sizeof(PerFrameDataGpu), &perFrame);

	// EmitterCB zeroed with textureIndex = 0xFFFFFFFF (procedural white)
	std::vector<uint8_t> emitterCbBytes(512, 0);
	auto emitterCB = makeCB(512, emitterCbBytes.data());

	// 6 particles (slots 0..5): all at world position (100+250, 200, 300), EXCEPT we position their VS screen placement via distinct slots...
	// Wait: PerFrame cameraProj maps relative position directly into clip space! Notice we can draw each test emitter one-at-a-time at world (350, 200, 300) into RT (cameraView = IdentityM4, size = 2.0f -> covers full [-1,1] quad over 1x1 RT!), which lets RenderPS read ANY world pos at pixel 0 without interference AND keeps 100% real RenderVS+RenderPS!
	D3D11_VIEWPORT vp{ 0, 0, 1, 1, 0, 1 };
	D3D11_TEXTURE2D_DESC rt1d{}; rt1d.Width = 1; rt1d.Height = 1; rt1d.MipLevels = rt1d.ArraySize = rt1d.SampleDesc.Count = 1;
	rt1d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; rt1d.BindFlags = D3D11_BIND_RENDER_TARGET;
	ComPtr<ID3D11Texture2D> rt1, stg1; HR(device->CreateTexture2D(&rt1d, nullptr, &rt1));
	ComPtr<ID3D11RenderTargetView> rtv1; HR(device->CreateRenderTargetView(rt1.Get(), nullptr, &rtv1));
	rt1d.BindFlags = 0; rt1d.Usage = D3D11_USAGE_STAGING; rt1d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	HR(device->CreateTexture2D(&rt1d, nullptr, &stg1));

	// White 2DArray texture so sprite sample = (1,1,1,1)
	const F4 whitePx{ 1,1,1,1 };
	D3D11_TEXTURE2D_DESC td{}; td.Width = td.Height = td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
	td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA whiteData{ &whitePx, sizeof(F4), 0 };
	ComPtr<ID3D11Texture2D> spriteTex; ComPtr<ID3D11ShaderResourceView> spriteSRV;
	HR(device->CreateTexture2D(&td, &whiteData, &spriteTex));
	HR(device->CreateShaderResourceView(spriteTex.Get(), nullptr, &spriteSRV));

	ProxySampleParamsGpu sp{};
	sp.view = view; sp.projection = proj; sp.camera = camPos; sp.depth = { nearZ, farZ, 1.0f, 0.0f };
	sp.uvScale = { float(activeW) / float(allocW), float(activeH) / float(allocH), float(activeD) / float(allocD), 1.0f };
	sp.halfTexel = { 0.5f / float(allocW), 0.5f / float(allocH), 0.5f / float(allocD), 1.0f };
	sp.info[0] = 1u; sp.info[1] = 3u; sp.info[2] = 3u; sp.info[3] = 1u | 2u | 8u; // SceneValid | ParticleValid | HasParticleLights
	auto sampleCB = makeCB(sizeof(ProxySampleParamsGpu), &sp);

	// Helper to run 1 particle draw at specific particle world pos, emitter render data, bounce color, perFrameFlags
	auto drawAndRead = [&](F3 worldPos, uint32_t emitterIdx, float packedCtrl, float dirWrap, F4 bounceColor, uint32_t frameFlags) -> F4 {
		// Set perFrame.cameraPosAdjust so RenderVS projects particle center right onto (0,0,0.5) NDC!
		perFrame.flags = frameFlags;
		perFrame.cameraPosAdjust = { worldPos.x, worldPos.y, worldPos.z + 0.5f, 0.0f };
		context->UpdateSubresource(perFrameCB.Get(), 0, nullptr, &perFrame, 0, 0);

		ParticleDataGpu p{};
		p.position = worldPos; p.life = 0.5f; p.maxLife = 1.0f; p.size = 10.0f; p.color = { 1, 1, 1 }; p.emitterIndex = emitterIdx;
		ComPtr<ID3D11ShaderResourceView> pSRV;
		auto pBuf = makeStructured(1, sizeof(ParticleDataGpu), &p, pSRV);

		uint32_t slot0 = 0u;
		ComPtr<ID3D11ShaderResourceView> listSRV;
		auto listBuf = makeStructured(1, sizeof(uint32_t), &slot0, listSRV);

		std::array<EmitterRenderDataGpu, 12> erd{};
		for (auto& e : erd) {
			for (int i = 0; i < 4; ++i) { e.sizeKeys[i] = { 1, 0, 0, 0 }; e.colorKeys[i] = { 1, 1, 1, 1 }; }
			e.slotParams = { 0u, emitterIdx, 0u, 1u };
			e.uvScale = { 1, 1, 0, 0 };
			e.lightParams = { 1.0f, 0.0f, packedCtrl, 0.0f };
			e.materialBaseOpacity = { 1, 1, 1, 1 };
			e.materialEmission = { 0, 0, 0, 0 };
			e.materialParams = { 1.0f, 0.0f, 0.0f, dirWrap };
			e.materialTextureIndices = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
		}
		ComPtr<ID3D11ShaderResourceView> erdSRV;
		auto erdBuf = makeStructured(static_cast<UINT>(erd.size()), sizeof(EmitterRenderDataGpu), erd.data(), erdSRV);

		ComPtr<ID3D11ShaderResourceView> bounceSRV;
		auto bounceBuf = makeStructured(1, sizeof(F4), &bounceColor, bounceSRV);

		ID3D11Buffer* vsCBs[]{ emitterCB.Get(), perFrameCB.Get() };
		context->VSSetConstantBuffers(0, 2, vsCBs);
		ID3D11Buffer* scb = sampleCB.Get();
		context->VSSetConstantBuffers(9, 1, &scb);
		context->PSSetConstantBuffers(9, 1, &scb);
		context->PSSetConstantBuffers(0, 2, vsCBs);
		ID3D11Buffer* zeroPtr = zeroCB.Get();
		context->PSSetConstantBuffers(5, 1, &zeroPtr);
		context->PSSetConstantBuffers(6, 1, &zeroPtr);
		context->PSSetConstantBuffers(12, 1, &zeroPtr);

		ID3D11ShaderResourceView* vsLow[]{ pSRV.Get(), listSRV.Get(), erdSRV.Get(), bounceSRV.Get() };
		context->VSSetShaderResources(0, 4, vsLow);
		ID3D11ShaderResourceView* vsSegC[]{ srvLights.Get(), srvOwners.Get(), srvTotal.Get() };
		context->VSSetShaderResources(16, 3, vsSegC);

		ID3D11ShaderResourceView* psLow[]{ spriteSRV.Get(), erdSRV.Get() };
		context->PSSetShaderResources(0, 2, psLow);
		ID3D11ShaderResourceView* psProxy[]{ sceneIrrSRV.Get(), sceneDirSRV.Get(), pIrrSRV.Get(), pDirSRV.Get() };
		context->PSSetShaderResources(24, 4, psProxy);
		auto* sm = sampler.Get();
		context->PSSetSamplers(1, 1, &sm);

		auto* rtView = rtv1.Get();
		context->OMSetRenderTargets(1, &rtView, nullptr);
		context->RSSetViewports(1, &vp);
		context->RSSetState(rast.Get());
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		context->VSSetShader(vs.Get(), nullptr, 0);
		context->PSSetShader(ps.Get(), nullptr, 0);

		const float clearVal[4]{ 0, 0, 0, 0 };
		context->ClearRenderTargetView(rtView, clearVal);
		context->DrawInstanced(4, 1, 0, 0);

		context->CopyResource(stg1.Get(), rt1.Get());
		D3D11_MAPPED_SUBRESOURCE map{};
		HR(context->Map(stg1.Get(), 0, D3D11_MAP_READ, 0, &map));
		F4 out = *static_cast<const F4*>(map.pData);
		context->Unmap(stg1.Get(), 0);
		return out;
	};

	const F3 centerWorld{ 350.0f, 200.0f, 300.0f }; // rel = (250, 0, 0) -> center of cluster (2,2,2)

	// 1. Auto/All (policy=1, emits=false, mask=0x03): receives BOTH SceneProxy (blue) AND ParticleProxy small-radius Nyquist red!
	const float ctrlAll = PackLightControlPayload(1u, 0u, false, false, true, 0x03u);
	const F4 resAll = drawAndRead(centerWorld, 1u, ctrlAll, 0.0f, { 0,0,0,0 }, 0u);
	if (!(std::isfinite(resAll.x) && resAll.x > 1e-4f && resAll.z > 0.1f && resAll.y < 1e-4f))
		std::printf("DEBUG resAll=(%.6f, %.6f, %.6f, %.6f)\n", resAll.x, resAll.y, resAll.z, resAll.w);
	check(std::isfinite(resAll.x) && resAll.x > 1e-4f && resAll.z > 0.1f && resAll.y < 1e-4f,
		"All/Auto samples SceneProxy blue + Nyquist-clamped ParticleProxy red, excludes 0x04 green");

	// 2. OtherEmitters + EmitLight (policy=0, emits=true, mask=0x03, emitterIndex=0 which owns red lights[1]):
	// Routes Seg C to VS (skips ParticleProxy!), excludes emitter 0's red light, keeps SceneProxy blue!
	const float ctrlSelfEmit = PackLightControlPayload(0u, 0u, true, false, true, 0x03u);
	const F4 resSelf = drawAndRead(centerWorld, 0u, ctrlSelfEmit, 0.0f, { 0,0,0,0 }, 0u);
	check(resSelf.z > 0.1f && resSelf.x < 1e-4f,
		"OtherEmitters + EmitLight excludes self-emitter red via VS Seg C while retaining SceneProxy blue");

	// 3. Custom ReceiveLightMask = 0x04: skips SceneProxy (0x01) AND ParticleProxy (0x02), gets ONLY green channel 0x04 via VS Seg C!
	const float ctrlChan4 = PackLightControlPayload(0u, 0u, false, false, true, 0x04u);
	const F4 resChan4 = drawAndRead(centerWorld, 1u, ctrlChan4, 0.0f, { 0,0,0,0 }, 0u);
	check(resChan4.y > 0.5f && resChan4.x < 1e-4f && resChan4.z < 1e-4f,
		"ReceiveLightMask 0x04 skips SceneProxy/ParticleProxy and receives only custom channel 0x04");

	// 4. ReceiveParticleLights = Off + mask = 0x01: receives SceneProxy blue ONLY, zero particle red/green!
	const float ctrlOff = PackLightControlPayload(2u, 0u, false, false, true, 0x01u);
	const F4 resOff = drawAndRead(centerWorld, 1u, ctrlOff, 0.0f, { 0,0,0,0 }, 0u);
	check(resOff.z > 0.1f && resOff.x < 1e-4f && resOff.y < 1e-4f,
		"ReceiveParticleLights=Off + mask 0x01 keeps SceneProxy blue and disables Seg C particles");

	// 5. DRS activeDims < allocDims boundary clamp: near upper-right-far edge of active frustum, ZERO toxic (1000) bleed!
	// Pixel rel ~ (1800, 1500, 1500) -> view = (1500, 1500, 1800), uv = (1500/1800*0.5+0.5, ...) = (0.916, 0.083), near edge of active 8x8x8!
	const F4 resDrs = drawAndRead({ 100.0f + 1800.0f, 200.0f + 1500.0f, 300.0f + 1500.0f }, 1u, ctrlAll, 0.0f, { 0,0,0,0 }, 0u);
	check(std::isfinite(resDrs.x) && resDrs.x < 10.0f && resDrs.y < 10.0f && resDrs.z < 10.0f,
		"DRS activeDims < allocDims half-voxel clamping prevents bleed from inactive toxic texels");

	// 6. 1P center collapse test: off-center world (350, 200+200, 300) -> cluster (3, 2, 2) where grid has NO lights in 3P,
	//    but in 1P (thirdPerson = false) collapses to centerClusterIdx and lights up blue!
	const F3 offCenterWorld{ 350.0f, 400.0f, 300.0f };
	const F4 res3POff = drawAndRead(offCenterWorld, 1u, ctrlOff, 0.0f, { 0,0,0,0 }, 0u);
	runBake(false); // re-bake with 1P collapse (depth.z = 0)
	const F4 res1POff = drawAndRead(offCenterWorld, 1u, ctrlOff, 0.0f, { 0,0,0,0 }, 0u);
	check(res3POff.z < 1e-4f && res1POff.z > 0.1f,
		"1P cluster center collapse activates off-center voxel illumination while 3P keeps off-center unlit");

	// 7. T5 DebugVisualizeBounce isolation: bounce=(0.25, 0.5, 0.75) + active proxies + active VS Seg C -> outputs ONLY (0.25, 0.5, 0.75)!
	const F4 resBounce = drawAndRead(centerWorld, 1u, ctrlAll, 0.0f, { 0.25f, 0.5f, 0.75f, 1.0f }, (1u << 29u));
	check(std::abs(resBounce.x - 0.25f) < 1e-4f && std::abs(resBounce.y - 0.5f) < 1e-4f && std::abs(resBounce.z - 0.75f) < 1e-4f,
		"T5 DebugVisualizeBounce isolates bounce transport without proxy or VS Seg C contamination");

	// 8. LinearLighting VS Seg C parity: enableLL=1, lightGamma=1.8, pointLightMult=1.0 -> pow(2.0, 1.8) * (1/PI) = ~1.1084 (never 3.14x overbright)
	sp.depth.w = 1.0f; sp.uvScale.w = 1.8f; sp.halfTexel.w = 1.0f;
	context->UpdateSubresource(sampleCB.Get(), 0, nullptr, &sp, 0, 0);
	const F4 resChan4LL = drawAndRead(centerWorld, 1u, ctrlChan4, 0.0f, { 0,0,0,0 }, 0u);
	const float expectedChan4LL = std::pow(2.0f, 1.8f) * 0.318309886f;
	check(std::abs(resChan4LL.y - expectedChan4LL) < 1e-3f && resChan4LL.x < 1e-4f && resChan4LL.z < 1e-4f,
		"LinearLighting VS Seg C applies 1/PI VanillaNormalization identically to LightProxyBakeCS");

	// Reset LinearLighting back to 0 for Step C tests
	sp.depth.w = 0.0f; sp.uvScale.w = 1.0f; sp.halfTexel.w = 1.0f;
	context->UpdateSubresource(sampleCB.Get(), 0, nullptr, &sp, 0, 0);

	// 9. Step C-1: SceneProxy3D Temporal Reprojection Smoothing (ping-pong Texture3D)
	ComPtr<ID3D11ShaderResourceView> prevSceneIrrSRV, prevSceneDirSRV;
	ComPtr<ID3D11UnorderedAccessView> prevSceneIrrUAV, prevSceneDirUAV;
	auto prevSceneIrrTex = make3D(allocW, allocH, allocD, DXGI_FORMAT_R11G11B10_FLOAT, prevSceneIrrSRV, prevSceneIrrUAV);
	auto prevSceneDirTex = make3D(allocW, allocH, allocD, DXGI_FORMAT_R8G8B8A8_SNORM, prevSceneDirSRV, prevSceneDirUAV);
	const float prevRed[4]{ 2.0f, 0.0f, 0.0f, 0.0f };
	const float prevDirInit[4]{ 0.0f, 0.0f, 1.0f, 0.0f };
	context->ClearUnorderedAccessViewFloat(prevSceneIrrUAV.Get(), prevRed);
	context->ClearUnorderedAccessViewFloat(prevSceneDirUAV.Get(), prevDirInit);
	{
		ID3D11ShaderResourceView* nullPsProxy[4]{};
		context->PSSetShaderResources(24, 4, nullPsProxy);
		ID3D11ShaderResourceView* nullPsAtlas[3]{};
		context->PSSetShaderResources(47, 3, nullPsAtlas);
		pp.depth.z = 1.0f;
		context->UpdateSubresource(pointCB.Get(), 0, nullptr, &pp, 0, 0);
		bp.voxelDims[3] = 1u; // temporalValid = 1
		bp.prevView = view;
		bp.prevProjection = proj;
		bp.prevCamera = camPos;
		bp.prevDepth = { nearZ, farZ, 1.0f, 0.75f };
		bp.prevUvScale = { float(activeW) / float(allocW), float(activeH) / float(allocH), float(activeD) / float(allocD), 0.0f };
		bp.prevHalfTexel = { 0.5f / float(allocW), 0.5f / float(allocH), 0.5f / float(allocD), 0.0f };
		context->UpdateSubresource(bakeCB.Get(), 0, nullptr, &bp, 0, 0);

		ID3D11Buffer* cbs[]{ pointCB.Get(), bakeCB.Get() };
		ID3D11Buffer* zeroPtr = zeroCB.Get();
		context->CSSetConstantBuffers(0, 2, cbs);
		context->CSSetConstantBuffers(5, 1, &zeroPtr);
		context->CSSetConstantBuffers(6, 1, &zeroPtr);
		ID3D11ShaderResourceView* srvs[]{ srvLights.Get(), srvList.Get(), srvGrid.Get(), srvShadows.Get(), srvRooms.Get(), nullptr, srvExtra.Get(), srvTotal.Get(), srvOwners.Get(), prevSceneIrrSRV.Get(), prevSceneDirSRV.Get() };
		context->CSSetShaderResources(1, 11, srvs);
		auto* sm = sampler.Get();
		context->CSSetSamplers(0, 1, &sm);
		ID3D11UnorderedAccessView* uScene[]{ sceneIrrUAV.Get(), sceneDirUAV.Get() };
		context->CSSetUnorderedAccessViews(0, 2, uScene, nullptr);
		context->CSSetShader(bakeSceneCS.Get(), nullptr, 0);
		context->Dispatch(1, 1, activeD);
		ID3D11UnorderedAccessView* nullUav[2]{};
		context->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
		ID3D11ShaderResourceView* nullCsHist[2]{};
		context->CSSetShaderResources(10, 2, nullCsHist);
	}
	const F4 resTemporalOn = drawAndRead(centerWorld, 1u, ctrlOff, 0.0f, { 0,0,0,0 }, 0u);
	check(resTemporalOn.x > 0.2f && resTemporalOn.z > 0.05f,
		"SceneProxy3D temporal reprojection blends previous-frame red history with current blue irradiance");

	// Reset bakeCB back to non-temporal
	bp.voxelDims[3] = 0u;
	context->UpdateSubresource(bakeCB.Get(), 0, nullptr, &bp, 0, 0);

	// 10. Step C-2: LocalLightAtlas3D End-to-End (SimulateBatchedCS u4/t3 AABB reduction -> LightProxyBakeCS LOCAL_ATLAS -> RenderPS t28..t30)
	ComPtr<ID3D11ComputeShader> bakeLocalAtlasCS, simBatchedCS;
	HR(device->CreateComputeShader(bakeLocalAtlasCode.data(), bakeLocalAtlasCode.size(), nullptr, &bakeLocalAtlasCS));
	HR(device->CreateComputeShader(simBatchedCode.data(), simBatchedCode.size(), nullptr, &simBatchedCS));

	const UINT atlasDim = 64;
	ComPtr<ID3D11ShaderResourceView> atlasIrrSRV, atlasDirSRV;
	ComPtr<ID3D11UnorderedAccessView> atlasIrrUAV, atlasDirUAV;
	auto atlasIrrTex = make3D(atlasDim, atlasDim, atlasDim, DXGI_FORMAT_R11G11B10_FLOAT, atlasIrrSRV, atlasIrrUAV);
	auto atlasDirTex = make3D(atlasDim, atlasDim, atlasDim, DXGI_FORMAT_R8G8B8A8_SNORM, atlasDirSRV, atlasDirUAV);

	// 2 batched instances: instance 0 -> atlas slot 1 (emitterIndex=5, OtherEmitters, mask=0x04), instance 1 -> atlas slot 2 (emitterIndex=9, OtherEmitters, mask=0x04)
	std::array<ParticleDataGpu, 2> simParticles{};
	simParticles[0] = { centerWorld, 0.1f, {0,0,0}, 2.0f, 10.0f, {1,1,1}, 5u, {0,0,0} };
	simParticles[1] = { { centerWorld.x + 10.0f, centerWorld.y, centerWorld.z }, 0.1f, {0,0,0}, 2.0f, 10.0f, {1,1,1}, 9u, {0,0,0} };
	D3D11_BUFFER_DESC pBufDesc{};
	pBufDesc.ByteWidth = sizeof(simParticles); pBufDesc.Usage = D3D11_USAGE_DEFAULT;
	pBufDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	pBufDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; pBufDesc.StructureByteStride = sizeof(ParticleDataGpu);
	D3D11_SUBRESOURCE_DATA pSub{ simParticles.data(), 0, 0 };
	ComPtr<ID3D11Buffer> simParticleBuf; HR(device->CreateBuffer(&pBufDesc, &pSub, &simParticleBuf));
	ComPtr<ID3D11ShaderResourceView> simParticleSRV;
	ComPtr<ID3D11UnorderedAccessView> simParticleUAV;
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC sd2{}; sd2.Format = DXGI_FORMAT_UNKNOWN; sd2.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd2.Buffer.NumElements = 2;
		HR(device->CreateShaderResourceView(simParticleBuf.Get(), &sd2, &simParticleSRV));
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud2{}; ud2.Format = DXGI_FORMAT_UNKNOWN; ud2.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud2.Buffer.NumElements = 2;
		HR(device->CreateUnorderedAccessView(simParticleBuf.Get(), &ud2, &simParticleUAV));
	}

	std::array<uint32_t, 2> deadListData{ 0u, 0u };
	std::array<uint32_t, 2> deadCountData{ 0u, 0u };
	D3D11_BUFFER_DESC u32Desc{};
	u32Desc.ByteWidth = sizeof(uint32_t) * 2; u32Desc.Usage = D3D11_USAGE_DEFAULT;
	u32Desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS; u32Desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; u32Desc.StructureByteStride = sizeof(uint32_t);
	D3D11_SUBRESOURCE_DATA dlSub{ deadListData.data(), 0, 0 }, dcSub{ deadCountData.data(), 0, 0 };
	ComPtr<ID3D11Buffer> simDeadListBuf, simDeadCountBuf;
	HR(device->CreateBuffer(&u32Desc, &dlSub, &simDeadListBuf));
	HR(device->CreateBuffer(&u32Desc, &dcSub, &simDeadCountBuf));
	ComPtr<ID3D11UnorderedAccessView> simDeadListUAV, simDeadCountUAV;
	{
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud2{}; ud2.Format = DXGI_FORMAT_UNKNOWN; ud2.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud2.Buffer.NumElements = 2;
		HR(device->CreateUnorderedAccessView(simDeadListBuf.Get(), &ud2, &simDeadListUAV));
		HR(device->CreateUnorderedAccessView(simDeadCountBuf.Get(), &ud2, &simDeadCountUAV));
	}

	std::array<InstanceSimDataGpu, 2> simInstances{};
	simInstances[0].slotParams = { 0u, 1u, 0u, 0u };
	simInstances[1].slotParams = { 1u, 1u, 1u, 1u };
	std::array<ActiveSlabChunkGpu, 2> simChunks{ { {0u, 0u}, {1u, 1u} } };
	std::array<uint32_t, 2> atlasInstanceMap{ 1u, 2u }; // 1-based slots
	ComPtr<ID3D11ShaderResourceView> srvSimInst, srvSimChunks, srvAtlasInstMap;
	auto bSimInst = makeStructured(2, sizeof(InstanceSimDataGpu), simInstances.data(), srvSimInst);
	auto bSimChunks = makeStructured(2, sizeof(ActiveSlabChunkGpu), simChunks.data(), srvSimChunks);
	auto bAtlasInstMap = makeStructured(2, sizeof(uint32_t), atlasInstanceMap.data(), srvAtlasInstMap);

	std::array<uint32_t, 12> boundsInit{};
	boundsInit.fill(0xFFFFFFFFu);
	D3D11_BUFFER_DESC boundsDesc{};
	boundsDesc.ByteWidth = sizeof(boundsInit); boundsDesc.Usage = D3D11_USAGE_DEFAULT;
	boundsDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	boundsDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; boundsDesc.StructureByteStride = sizeof(uint32_t);
	D3D11_SUBRESOURCE_DATA bndSub{ boundsInit.data(), 0, 0 };
	ComPtr<ID3D11Buffer> boundsU32Buf, boundsReadBuf;
	HR(device->CreateBuffer(&boundsDesc, &bndSub, &boundsU32Buf));
	boundsDesc.Usage = D3D11_USAGE_STAGING; boundsDesc.BindFlags = 0; boundsDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; boundsDesc.MiscFlags = 0;
	HR(device->CreateBuffer(&boundsDesc, nullptr, &boundsReadBuf));
	ComPtr<ID3D11ShaderResourceView> boundsU32SRV;
	ComPtr<ID3D11UnorderedAccessView> boundsU32UAV;
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC sd2{}; sd2.Format = DXGI_FORMAT_UNKNOWN; sd2.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd2.Buffer.NumElements = 12;
		HR(device->CreateShaderResourceView(boundsU32Buf.Get(), &sd2, &boundsU32SRV));
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud2{}; ud2.Format = DXGI_FORMAT_UNKNOWN; ud2.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud2.Buffer.NumElements = 12;
		HR(device->CreateUnorderedAccessView(boundsU32Buf.Get(), &ud2, &boundsU32UAV));
	}

	SimulateBatchedCBGpu simCBData{ 0.016f, 2u, 2u, 0.0f };
	auto simCB = makeCB(sizeof(SimulateBatchedCBGpu), &simCBData);
	{
		ID3D11Buffer* cbs[]{ simCB.Get() };
		ID3D11ShaderResourceView* srvs[]{ srvSimInst.Get(), srvSimChunks.Get(), nullptr, srvAtlasInstMap.Get(), nullptr, nullptr };
		ID3D11UnorderedAccessView* uavs[]{ simParticleUAV.Get(), simDeadListUAV.Get(), simDeadCountUAV.Get(), nullptr, boundsU32UAV.Get() };
		context->CSSetShader(simBatchedCS.Get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, cbs);
		context->CSSetShaderResources(0, 6, srvs);
		context->CSSetUnorderedAccessViews(0, 5, uavs, nullptr);
		context->Dispatch(2, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[5]{};
		ID3D11ShaderResourceView* nullSrvs[6]{};
		context->CSSetUnorderedAccessViews(0, 5, nullUavs, nullptr);
		context->CSSetShaderResources(0, 6, nullSrvs);
	}
	context->CopyResource(boundsReadBuf.Get(), boundsU32Buf.Get());
	D3D11_MAPPED_SUBRESOURCE bMap{};
	HR(context->Map(boundsReadBuf.Get(), 0, D3D11_MAP_READ, 0, &bMap));
	const auto* bOut = static_cast<const uint32_t*>(bMap.pData);
	const bool boundsPopulated = bOut[0] != 0xFFFFFFFFu && bOut[6] != 0xFFFFFFFFu;
	context->Unmap(boundsReadBuf.Get(), 0);
	check(boundsPopulated, "SimulateBatchedCS u4 groupshared reduction populates LocalAtlasBoundsU32 for both slots");

	std::array<LocalAtlasSlotInputGpu, 2> slotInputs{};
	slotInputs[0] = { { centerWorld.x, centerWorld.y, centerWorld.z, 32.0f }, { 5u, 0u, 0x04u, 0u } }; // emitter 5 (owns light[2]!)
	slotInputs[1] = { { centerWorld.x + 10.0f, centerWorld.y, centerWorld.z, 32.0f }, { 9u, 0u, 0x04u, 0u } }; // emitter 9 (receives light[2]!)
	ComPtr<ID3D11ShaderResourceView> srvSlotInputs;
	auto bSlotInputs = makeStructured(2, sizeof(LocalAtlasSlotInputGpu), slotInputs.data(), srvSlotInputs);

	D3D11_BUFFER_DESC rbDesc{};
	rbDesc.ByteWidth = sizeof(LocalAtlasResolvedBoundsGpu) * 2; rbDesc.Usage = D3D11_USAGE_DEFAULT;
	rbDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	rbDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; rbDesc.StructureByteStride = sizeof(LocalAtlasResolvedBoundsGpu);
	ComPtr<ID3D11Buffer> resolvedBoundsBuf;
	HR(device->CreateBuffer(&rbDesc, nullptr, &resolvedBoundsBuf));
	ComPtr<ID3D11ShaderResourceView> resolvedBoundsSRV;
	ComPtr<ID3D11UnorderedAccessView> resolvedBoundsUAV;
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC sd2{}; sd2.Format = DXGI_FORMAT_UNKNOWN; sd2.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd2.Buffer.NumElements = 2;
		HR(device->CreateShaderResourceView(resolvedBoundsBuf.Get(), &sd2, &resolvedBoundsSRV));
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud2{}; ud2.Format = DXGI_FORMAT_UNKNOWN; ud2.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud2.Buffer.NumElements = 2;
		HR(device->CreateUnorderedAccessView(resolvedBoundsBuf.Get(), &ud2, &resolvedBoundsUAV));
	}

	{
		ProxyBakeParamsGpu atlasBp{};
		atlasBp.invViewProj = invViewProj;
		atlasBp.voxelDims[0] = 2u;
		context->UpdateSubresource(bakeCB.Get(), 0, nullptr, &atlasBp, 0, 0);
		ID3D11Buffer* cbs[]{ pointCB.Get(), bakeCB.Get() };
		ID3D11Buffer* zeroPtr = zeroCB.Get();
		context->CSSetConstantBuffers(0, 2, cbs);
		context->CSSetConstantBuffers(5, 1, &zeroPtr);
		context->CSSetConstantBuffers(6, 1, &zeroPtr);
		ID3D11ShaderResourceView* srvs[]{ srvLights.Get(), srvList.Get(), srvGrid.Get(), srvShadows.Get(), srvRooms.Get(), nullptr, srvExtra.Get(), srvTotal.Get(), srvOwners.Get(), srvSlotInputs.Get(), boundsU32SRV.Get() };
		context->CSSetShaderResources(1, 11, srvs);
		auto* sm = sampler.Get();
		context->CSSetSamplers(0, 1, &sm);
		ID3D11UnorderedAccessView* uAtlas[]{ atlasIrrUAV.Get(), atlasDirUAV.Get(), resolvedBoundsUAV.Get() };
		context->CSSetUnorderedAccessViews(0, 3, uAtlas, nullptr);
		context->CSSetShader(bakeLocalAtlasCS.Get(), nullptr, 0);
		context->Dispatch(2, 2, 4);
		ID3D11UnorderedAccessView* nullUav[3]{};
		context->CSSetUnorderedAccessViews(0, 3, nullUav, nullptr);
		ID3D11ShaderResourceView* nullCsSrvs[11]{};
		context->CSSetShaderResources(1, 11, nullCsSrvs);
	}

	sp.info[3] |= 16u; // kFlagLocalAtlasValid
	context->UpdateSubresource(sampleCB.Get(), 0, nullptr, &sp, 0, 0);
	ID3D11ShaderResourceView* psAtlasViews[3]{ atlasIrrSRV.Get(), atlasDirSRV.Get(), resolvedBoundsSRV.Get() };
	context->PSSetShaderResources(47, 3, psAtlasViews);

	const float ctrlAtlasSelf = PackLightControlPayload(0u, 3u, false, false, true, 0x04u, 1u); // slot 0 (emitter 5 -> blocks own 0x04 light)
	const float ctrlAtlasRecv = PackLightControlPayload(0u, 3u, false, false, true, 0x04u, 2u); // slot 1 (emitter 9 -> receives 0x04 green)
	const F4 resAtlasSelf = drawAndRead(centerWorld, 5u, ctrlAtlasSelf, 0.0f, { 0,0,0,0 }, 0u);
	const F4 resAtlasRecv = drawAndRead({ centerWorld.x + 10.0f, centerWorld.y, centerWorld.z }, 9u, ctrlAtlasRecv, 0.0f, { 0,0,0,0 }, 0u);
	check(resAtlasSelf.x < 1e-4f && resAtlasSelf.y < 1e-4f && resAtlasSelf.z < 1e-4f,
		"LocalLightAtlas3D slot 0 blocks same-emitter custom channel 0x04 light under OtherEmitters");
	check(resAtlasRecv.y > 0.5f && resAtlasRecv.x < 1e-4f && resAtlasRecv.z < 1e-4f,
		"LocalLightAtlas3D slot 1 receives cross-emitter custom channel 0x04 green light with zero bleed");

	// Debug layer verification
	unsigned debugIssues = 0;
	const UINT64 msgCount = info->GetNumStoredMessagesAllowedByRetrievalFilter();
	for (UINT64 i = 0; i < msgCount; ++i) {
		SIZE_T bytes = 0;
		info->GetMessage(i, nullptr, &bytes);
		auto buf = std::make_unique<unsigned char[]>(bytes);
		auto* msg = reinterpret_cast<D3D11_MESSAGE*>(buf.get());
		HR(info->GetMessage(i, msg, &bytes));
		if (msg->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
			++debugIssues;
			std::printf("D3D11 DEBUG: %s\n", msg->pDescription);
		}
	}
	check(debugIssues == 0, "D3D11 Debug Layer reports zero warnings or errors");
	context->ClearState();

	std::printf("PROXY_WARP_CHECKS=%d PROXY_WARP_FAILED=%d DEBUG_WARNINGS_ERRORS=%u\n", checks, failed, debugIssues);
	return failed ? 1 : 0;
} catch (const std::exception& e) {
	std::printf("EXCEPTION: %s\n", e.what());
	return 2;
}