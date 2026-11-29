#define NOMINMAX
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
	struct uint128_t
	{
		uint32_t words[4]{};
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

	struct alignas(16) LightData
	{
		float3 color;
		float fade = 1.0f;
		float radius = 0.0f;
		float invRadius = 0.0f;
		float fadeZone = 0.0f;
		float sizeBias = 0.0f;
		float3 positionWS;
		uint32_t posPad = 0;
		uint128_t roomFlags{};
		uint32_t lightFlags = 0;
		uint32_t shadowMaskIndex = 0;
		uint32_t pad0 = 0;
		uint32_t pad1 = 0;
	};
	static_assert(sizeof(LightData) == 80);

	struct alignas(16) SceneLightEmitterEntry
	{
		uint4 range;
		uint4 countsAndFlags;
		float4 colorAndIntensity;
		float4 radiusParams;
		float4 falloffParams;
		float4 colorKeys[4];
		float4 sizeKeys;
	};
	static_assert(sizeof(SceneLightEmitterEntry) == 160);

	struct alignas(16) SceneLightInjectCB
	{
		float4 eyePositionAndFadeStartSq;
		uint4 limits;
		float4 fadeEndAndFlags;
		float4 frustumPlanes[6];
	};
	static_assert(sizeof(SceneLightInjectCB) == 144);

	struct alignas(16) ClusterAABB
	{
		float4 minPoint;
		float4 maxPoint;
	};
	static_assert(sizeof(ClusterAABB) == 32);

	struct alignas(16) LightGrid
	{
		uint32_t offset = 0;
		uint32_t lightCount = 0;
		uint32_t pad0[2]{};
	};
	static_assert(sizeof(LightGrid) == 16);

	struct alignas(16) LightCullingCB
	{
		uint32_t LightCount = 0;
		uint32_t MaxLightCount = 0;
		uint32_t pad[2]{};
		uint32_t ClusterSize[4]{ 1, 1, 1, 0 };
	};
	static_assert(sizeof(LightCullingCB) == 32);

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

	template <typename T>
	bool Readback(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* src, std::vector<T>& out)
	{
		D3D11_BUFFER_DESC desc{};
		src->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.MiscFlags = 0;
		winrt::com_ptr<ID3D11Buffer> staging;
		if (!Check(dev->CreateBuffer(&desc, nullptr, staging.put()), "CreateStaging"))
			return false;
		ctx->CopyResource(staging.get(), src);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (!Check(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped), "MapStaging"))
			return false;
		out.resize(desc.ByteWidth / sizeof(T));
		std::memcpy(out.data(), mapped.pData, desc.ByteWidth);
		ctx->Unmap(staging.get(), 0);
		return true;
	}
}

int main()
{
	winrt::com_ptr<ID3D11Device> device;
	winrt::com_ptr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
	if (!Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, device.put(), nullptr, context.put()), "CreateWARP"))
		return 1;

	winrt::com_ptr<ID3DBlob> injectBlob, cullBlob;
	if (!LoadBlob(L"CommunityShaders\\build\\ALL\\l3a-regression\\gp_light_inject_cs.bin", injectBlob))
		return 1;
	if (!LoadBlob(L"CommunityShaders\\build\\ALL\\l3a-regression\\llf_cluster_culling_cs.bin", cullBlob))
		return 1;

	winrt::com_ptr<ID3D11ComputeShader> injectCS, cullCS;
	if (!Check(device->CreateComputeShader(injectBlob->GetBufferPointer(), injectBlob->GetBufferSize(), nullptr, injectCS.put()), "CreateInjectCS"))
		return 1;
	if (!Check(device->CreateComputeShader(cullBlob->GetBufferPointer(), cullBlob->GetBufferSize(), nullptr, cullCS.put()), "CreateCullCS"))
		return 1;

	constexpr uint32_t kMaxLights = 1024;
	constexpr uint32_t kCpuLights = 2;
	constexpr uint32_t kMaxTotalLights = 4; // cap allows at most 2 GPU lights (indices 2, 3)

	std::vector<LightData> initLights(kMaxLights);
	initLights[0].color = { 1.0f, 0.5f, 0.25f };
	initLights[0].fade = 1.0f;
	initLights[0].radius = 200.0f;
	initLights[0].invRadius = 1.0f / 200.0f;
	initLights[0].positionWS = { 10.0f, 0.0f, 0.0f };
	initLights[0].lightFlags = 1u << 8;

	initLights[1].color = { 0.2f, 0.8f, 1.0f };
	initLights[1].fade = 0.75f;
	initLights[1].radius = 120.0f;
	initLights[1].invRadius = 1.0f / 120.0f;
	initLights[1].positionWS = { -20.0f, 5.0f, 0.0f };
	initLights[1].lightFlags = 1u << 8;

	initLights[4].color = { 99.0f, 99.0f, 99.0f };
	initLights[4].radius = 50000.0f;
	initLights[4].positionWS = { 0.0f, 0.0f, 0.0f };
	initLights[4].lightFlags = 1u << 8;

	auto makeStructBuf = [&](uint32_t stride, uint32_t count, const void* data, bool uav, winrt::com_ptr<ID3D11Buffer>& buf,
	                         winrt::com_ptr<ID3D11ShaderResourceView>& srv, winrt::com_ptr<ID3D11UnorderedAccessView>* uavOut = nullptr) -> bool {
		D3D11_BUFFER_DESC bd{};
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = stride;
		bd.ByteWidth = stride * count;
		D3D11_SUBRESOURCE_DATA sd{ data, 0, 0 };
		if (!Check(device->CreateBuffer(&bd, data ? &sd : nullptr, buf.put()), "CreateStructBuf"))
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC sdDesc{};
		sdDesc.Format = DXGI_FORMAT_UNKNOWN;
		sdDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		sdDesc.Buffer.NumElements = count;
		if (!Check(device->CreateShaderResourceView(buf.get(), &sdDesc, srv.put()), "CreateSRV"))
			return false;
		if (uavOut) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
			ud.Format = DXGI_FORMAT_UNKNOWN;
			ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ud.Buffer.NumElements = count;
			if (!Check(device->CreateUnorderedAccessView(buf.get(), &ud, uavOut->put()), "CreateUAV"))
				return false;
		}
		return true;
	};

	winrt::com_ptr<ID3D11Buffer> lightsBuf, totalCountBuf, particlesBuf, entriesBuf, clustersBuf, idxCounterBuf, idxListBuf, gridBuf;
	winrt::com_ptr<ID3D11ShaderResourceView> lightsSRV, totalCountSRV, particlesSRV, entriesSRV, clustersSRV;
	winrt::com_ptr<ID3D11UnorderedAccessView> lightsUAV, totalCountUAV, idxCounterUAV, idxListUAV, gridUAV;

	if (!makeStructBuf(sizeof(LightData), kMaxLights, initLights.data(), true, lightsBuf, lightsSRV, &lightsUAV)) return 1;
	uint32_t initCount = kCpuLights;
	if (!makeStructBuf(sizeof(uint32_t), 1, &initCount, true, totalCountBuf, totalCountSRV, &totalCountUAV)) return 1;

	// 7 particles (eye at 1000, 2000, 3000; frustum tests relPos.x >= -radius):
	// 0: alive, mid-life (age=0.5), inside frustum -> inject with curveSize(0.5)=2.0 => radius = 10*2*4 = 80
	// 1: dead (life=0) -> skipped
	// 2: alive, too far -> skipped
	// 3: alive, zero color -> skipped
	// 4: alive, behind near/left plane at relPos.x = -120 < -80 -> frustum culled!
	// 5: alive, just outside plane at relPos.x = -50 >= -80 -> sphere intersects frustum, kept!
	// 6: alive, valid -> hits maxTotalLights=4 cap, must not overwrite sentinel [4]
	std::vector<ParticleData> particles(7);
	particles[0] = { { 1015.0f, 2000.0f, 3000.0f }, 1.0f, {}, 2.0f, 10.0f, { 1.0f, 1.0f, 1.0f }, 0, {} };
	particles[1] = { { 1005.0f, 2000.0f, 3000.0f }, 0.0f, {}, 2.0f, 10.0f, { 1.0f, 1.0f, 1.0f }, 0, {} };
	particles[2] = { { 9999.0f, 2000.0f, 3000.0f }, 1.0f, {}, 2.0f, 10.0f, { 1.0f, 1.0f, 1.0f }, 0, {} };
	particles[3] = { { 1005.0f, 2000.0f, 3000.0f }, 1.0f, {}, 2.0f, 10.0f, { 0.0f, 0.0f, 0.0f }, 0, {} };
	particles[4] = { { 880.0f, 2000.0f, 3000.0f }, 1.0f, {}, 2.0f, 10.0f, { 1.0f, 1.0f, 1.0f }, 0, {} };
	particles[5] = { { 950.0f, 2025.0f, 3000.0f }, 1.0f, {}, 2.0f, 10.0f, { 1.0f, 1.0f, 1.0f }, 0, {} };
	particles[6] = { { 1020.0f, 2000.0f, 3030.0f }, 1.0f, {}, 2.0f, 10.0f, { 1.0f, 1.0f, 1.0f }, 0, {} };
	if (!makeStructBuf(sizeof(ParticleData), 7, particles.data(), false, particlesBuf, particlesSRV)) return 1;

	SceneLightEmitterEntry entry{};
	entry.range = { 0, 7, 1, 0 };
	entry.countsAndFlags = { 7, 0x7u, 0, 0 }; // InverseSquare + FadeInOut + UseColorCurve
	entry.colorAndIntensity = { 1.0f, 1.0f, 1.0f, 1.0f };
	entry.radiusParams = { 0.0f, 4.0f, 500.0f * 500.0f, 240.1f }; // dynamic radius via sizeKeys, explicit sizeBias
	entry.falloffParams = { 0.0f, 100.0f, 0.0f, 0.0f };
	// Color curve at age=0.5 (midpoint of keys[1] and keys[2]): (0.2, 0.6, 1.0, 0.8)
	entry.colorKeys[0] = { 1.0f, 0.0f, 0.0f, 1.0f };
	entry.colorKeys[1] = { 0.2f, 0.6f, 1.0f, 0.8f };
	entry.colorKeys[2] = { 0.2f, 0.6f, 1.0f, 0.8f };
	entry.colorKeys[3] = { 0.0f, 0.0f, 1.0f, 0.0f };
	entry.sizeKeys = { 1.0f, 2.0f, 2.0f, 0.5f }; // at age=0.5 => 2.0 => radius = 10 * 2 * 4 = 80
	if (!makeStructBuf(sizeof(SceneLightEmitterEntry), 1, &entry, false, entriesBuf, entriesSRV)) return 1;

	SceneLightInjectCB injectCBData{};
	injectCBData.eyePositionAndFadeStartSq = { 1000.0f, 2000.0f, 3000.0f, 0.0f };
	injectCBData.limits = { kCpuLights, kMaxTotalLights, 1, 7 };
	injectCBData.fadeEndAndFlags = { 0.0f, 1.0f, 1.0f, 0.0f }; // ISL loaded + frustum enabled
	// Simple frustum: plane 0 requires relPos.x >= -radius; planes 1..5 wide open
	injectCBData.frustumPlanes[0] = { 1.0f, 0.0f, 0.0f, 0.0f };
	for (int p = 1; p < 6; ++p)
		injectCBData.frustumPlanes[p] = { 0.0f, 0.0f, 1.0f, 10000.0f };

	auto makeCB = [&](uint32_t size, const void* data, winrt::com_ptr<ID3D11Buffer>& cb) -> bool {
		D3D11_BUFFER_DESC cd{};
		cd.Usage = D3D11_USAGE_DEFAULT;
		cd.ByteWidth = size;
		cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA sd{ data, 0, 0 };
		return Check(device->CreateBuffer(&cd, &sd, cb.put()), "CreateCB");
	};

	winrt::com_ptr<ID3D11Buffer> injectCB, cullCB, frameCB;
	if (!makeCB(sizeof(SceneLightInjectCB), &injectCBData, injectCB)) return 1;

	{
		ID3D11Buffer* cbs[] = { injectCB.get() };
		ID3D11ShaderResourceView* srvs[] = { particlesSRV.get(), entriesSRV.get() };
		ID3D11UnorderedAccessView* uavs[] = { lightsUAV.get(), totalCountUAV.get() };
		context->CSSetShader(injectCS.get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, cbs);
		context->CSSetShaderResources(0, 2, srvs);
		context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
		context->Dispatch(1, 1, 1);
		ID3D11ShaderResourceView* nSrvs[2]{};
		ID3D11UnorderedAccessView* nUavs[2]{};
		context->CSSetShaderResources(0, 2, nSrvs);
		context->CSSetUnorderedAccessViews(0, 2, nUavs, nullptr);
	}

	std::vector<LightData> outLights;
	std::vector<uint32_t> outCount;
	if (!Readback(device.get(), context.get(), lightsBuf.get(), outLights)) return 1;
	if (!Readback(device.get(), context.get(), totalCountBuf.get(), outCount)) return 1;

	if (std::memcmp(&outLights[0], &initLights[0], sizeof(LightData)) != 0 ||
	    std::memcmp(&outLights[1], &initLights[1], sizeof(LightData)) != 0) {
		std::printf("FAIL: CPU lights [0..1] modified\n");
		return 1;
	}
	if (std::memcmp(&outLights[4], &initLights[4], sizeof(LightData)) != 0) {
		std::printf("FAIL: Sentinel at slot 4 overwritten beyond maxTotalLights\n");
		return 1;
	}
	// Only particles 0, 5, 6 should pass culling => raw atomic count = 2 + 3 = 5
	if (outCount[0] != 5) {
		std::printf("FAIL: Expected raw atomic count 5 (frustum culled particle 4), got %u\n", outCount[0]);
		return 1;
	}
	// Verify dynamic radius (80.0), ISL sizeBias (240.1), fadeZone (1 / 80), and Color0..3 curve ratio (B > G > R)
	for (uint32_t idx = 2; idx <= 3; ++idx) {
		const auto& l = outLights[idx];
		if (std::abs(l.radius - 80.0f) > 1e-3f ||
		    std::abs(l.sizeBias - 240.1f) > 1e-2f ||
		    std::abs(l.fadeZone - (1.0f / 80.0f)) > 1e-4f ||
		    !(l.color.z > l.color.y && l.color.y > l.color.x) ||
		    (l.lightFlags & ((1u << 2) | (1u << 10))) != ((1u << 2) | (1u << 10))) {
			std::printf("FAIL: Injected light %u invalid radius=%f sizeBias=%f fadeZone=%f color=(%f,%f,%f) flags=0x%X\n",
				idx, l.radius, l.sizeBias, l.fadeZone, l.color.x, l.color.y, l.color.z, l.lightFlags);
			return 1;
		}
	}

	ClusterAABB cluster{ { -500.0f, -500.0f, -500.0f, 0.0f }, { 500.0f, 500.0f, 500.0f, 0.0f } };
	winrt::com_ptr<ID3D11ShaderResourceView> unusedIdxCounterSRV, unusedIdxListSRV, unusedGridSRV;
	if (!makeStructBuf(sizeof(ClusterAABB), 1, &cluster, false, clustersBuf, clustersSRV)) return 1;
	uint32_t zero = 0;
	if (!makeStructBuf(sizeof(uint32_t), 1, &zero, true, idxCounterBuf, unusedIdxCounterSRV, &idxCounterUAV)) return 1;
	std::vector<uint32_t> initList(128, 0xFFFFFFFFu);
	if (!makeStructBuf(sizeof(uint32_t), 128, initList.data(), true, idxListBuf, unusedIdxListSRV, &idxListUAV)) return 1;
	LightGrid initGrid{};
	if (!makeStructBuf(sizeof(LightGrid), 1, &initGrid, true, gridBuf, unusedGridSRV, &gridUAV)) return 1;

	LightCullingCB cullCBData{};
	cullCBData.LightCount = kCpuLights;
	cullCBData.MaxLightCount = kMaxTotalLights;
	cullCBData.ClusterSize[0] = 1;
	cullCBData.ClusterSize[1] = 1;
	cullCBData.ClusterSize[2] = 1;
	if (!makeCB(sizeof(LightCullingCB), &cullCBData, cullCB)) return 1;

	std::vector<float> fb(1024, 0.0f);
	fb[0] = 1.0f; fb[5] = 1.0f; fb[10] = 1.0f; fb[15] = 1.0f;
	if (!makeCB(static_cast<uint32_t>(fb.size() * sizeof(float)), fb.data(), frameCB)) return 1;

	{
		ID3D11Buffer* cbs[] = { cullCB.get() };
		ID3D11Buffer* cb12[] = { frameCB.get() };
		ID3D11ShaderResourceView* srvs[] = { clustersSRV.get(), lightsSRV.get(), totalCountSRV.get() };
		ID3D11UnorderedAccessView* uavs[] = { idxCounterUAV.get(), idxListUAV.get(), gridUAV.get() };
		context->CSSetShader(cullCS.get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, cbs);
		context->CSSetConstantBuffers(12, 1, cb12);
		context->CSSetShaderResources(0, 3, srvs);
		context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
		context->Dispatch(1, 1, 1);
		ID3D11ShaderResourceView* nSrvs[3]{};
		ID3D11UnorderedAccessView* nUavs[3]{};
		context->CSSetShaderResources(0, 3, nSrvs);
		context->CSSetUnorderedAccessViews(0, 3, nUavs, nullptr);
	}

	std::vector<LightGrid> outGrid;
	std::vector<uint32_t> outIdxList;
	if (!Readback(device.get(), context.get(), gridBuf.get(), outGrid)) return 1;
	if (!Readback(device.get(), context.get(), idxListBuf.get(), outIdxList)) return 1;

	if (outGrid[0].lightCount != 4) {
		std::printf("FAIL: Expected ClusterCullingCS lightCount=4, got %u\n", outGrid[0].lightCount);
		return 1;
	}
	for (uint32_t i = 0; i < 4; ++i) {
		if (outIdxList[i] != i) {
			std::printf("FAIL: Expected lightIndexList[%u]=%u, got %u\n", i, i, outIdxList[i]);
			return 1;
		}
	}

	std::printf("PASS: scene_light_inject_probe Phase 2 (frustum, color/size curves, ISL params, cap, ClusterCullingCS)\n");
	return 0;
}
