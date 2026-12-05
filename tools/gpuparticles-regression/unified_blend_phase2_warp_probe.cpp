#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
	struct alignas(16) ParticleData
	{
		float position[3]{};
		float life = 0.0f;
		float velocity[3]{};
		float maxLife = 0.0f;
		float size = 1.0f;
		float color[3]{ 1.0f, 1.0f, 1.0f };
		uint32_t emitterIndex = 0;
		float padding[3]{};
	};
	static_assert(sizeof(ParticleData) == 64);

	struct alignas(16) EmitterData
	{
		uint8_t prefix[64]{};
		float sizeKeys[16]{};
		float colorKeys[16]{};
		float speedMinMax[2]{};
		uint32_t maxParticles = 0;
		uint32_t textureIndex = 0xFFFFFFFFu;
		uint8_t mid[80]{};
		uint32_t groupParams[4]{};
	};
	static_assert(sizeof(EmitterData) == 304);
	static_assert(offsetof(EmitterData, maxParticles) == 200);
	static_assert(offsetof(EmitterData, mid) == 208);
	static_assert(offsetof(EmitterData, groupParams) == 288);

	struct alignas(16) PerFrameData
	{
		float deltaTimeAndTime[2]{ 0.016f, 1.0f };
		uint32_t frameIndex = 1;
		uint32_t flags = 0;
		float cameraPosAdjust[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		float debugParticlePos[4]{};
		float matrices[4][16]{};
	};
	static_assert(sizeof(PerFrameData) == 304);

	struct alignas(16) MeshTriangleConstants
	{
		uint32_t entryCount = 0;
		uint32_t particleCount = 0;
		uint32_t descriptorCount = 0;
		uint32_t ribbonCount = 0;
		uint32_t outputCapacity = 0;
		uint32_t triangleLimit = 0;
		uint32_t epoch = 1;
		uint32_t expectedEpoch = 1;
		uint32_t ready = 1;
		uint32_t scanCount = 0;
		uint32_t baseIndex = 0;
		uint32_t phase = 0;
		uint32_t reserved[4]{};
	};
	static_assert(sizeof(MeshTriangleConstants) == 64);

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

	ComPtr<ID3DBlob> CompileShaderFile(const std::filesystem::path& path, const char* target, IncludeHandler& include, const D3D_SHADER_MACRO* macros = nullptr)
	{
		ComPtr<ID3DBlob> blob, err;
		HRESULT hr = D3DCompileFromFile(path.c_str(), macros, &include, "main", target, D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &err);
		if (FAILED(hr)) {
			if (err)
				std::fprintf(stderr, "Shader compile error (%ls): %s\n", path.c_str(), static_cast<const char*>(err->GetBufferPointer()));
			assert(false);
		}
		return blob;
	}

	ComPtr<ID3D11Buffer> CreateStructuredBuffer(ID3D11Device* device, uint32_t elemSize, uint32_t count, const void* initData, bool uav, ComPtr<ID3D11ShaderResourceView>* srvOut = nullptr, ComPtr<ID3D11UnorderedAccessView>* uavOut = nullptr)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = elemSize * count;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0u);
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = elemSize;
		D3D11_SUBRESOURCE_DATA srd{};
		srd.pSysMem = initData;
		ComPtr<ID3D11Buffer> buf;
		HRESULT hr = device->CreateBuffer(&desc, initData ? &srd : nullptr, &buf);
		assert(SUCCEEDED(hr));

		if (srvOut) {
			D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.Format = DXGI_FORMAT_UNKNOWN;
			sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			sd.Buffer.NumElements = count;
			hr = device->CreateShaderResourceView(buf.Get(), &sd, srvOut->GetAddressOf());
			assert(SUCCEEDED(hr));
		}
		if (uavOut) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
			ud.Format = DXGI_FORMAT_UNKNOWN;
			ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ud.Buffer.NumElements = count;
			hr = device->CreateUnorderedAccessView(buf.Get(), &ud, uavOut->GetAddressOf());
			assert(SUCCEEDED(hr));
		}
		return buf;
	}

	template <typename T>
	std::vector<T> ReadbackStructured(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Buffer* src, uint32_t count)
	{
		D3D11_BUFFER_DESC desc{};
		src->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.MiscFlags = 0;
		ComPtr<ID3D11Buffer> staging;
		assert(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &staging)));
		context->CopyResource(staging.Get(), src);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		assert(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
		std::vector<T> out(count);
		std::memcpy(out.data(), mapped.pData, sizeof(T) * count);
		context->Unmap(staging.Get(), 0);
		return out;
	}

	uint32_t PackCross(uint32_t slot, uint32_t plane)
	{
		return 0x40000000u | ((plane & 0x1Fu) << 25u) | (slot & 0x1FFFFFFu);
	}
}

int main(int argc, char** argv)
{
	assert(argc >= 3);
	const std::filesystem::path gpRoot(argv[1]);
	const std::filesystem::path pkgRoot(argv[2]);
	IncludeHandler includeHandler{ gpRoot, pkgRoot };

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl{};
	assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context)));

	const std::filesystem::path gpDir = gpRoot / "GPUParticles";
	auto buildBlob = CompileShaderFile(gpDir / "SortBuildCS.hlsl", "cs_5_0", includeHandler);
	auto histBlob = CompileShaderFile(gpDir / "SortHistogramCS.hlsl", "cs_5_0", includeHandler);
	auto scanBlob = CompileShaderFile(gpDir / "SortScanCS.hlsl", "cs_5_0", includeHandler);
	auto scatterBlob = CompileShaderFile(gpDir / "SortScatterCS.hlsl", "cs_5_0", includeHandler);
	auto countBlob = CompileShaderFile(gpDir / "MeshTriangleCountCS.hlsl", "cs_5_0", includeHandler);

	// Also verify RenderVS compiles cleanly with SORTED_LIST + CROSS_BILLBOARD + RIBBON_RENDER.
	const D3D_SHADER_MACRO vsMacros[] = {
		{ "GPUPARTICLES_SORTED_LIST", "1" },
		{ "GPUPARTICLES_CROSS_BILLBOARD", "1" },
		{ "GPUPARTICLES_RIBBON_RENDER", "1" },
		{ nullptr, nullptr }
	};
	auto vsBlob = CompileShaderFile(gpDir / "RenderVS.hlsl", "vs_5_0", includeHandler, vsMacros);
	assert(vsBlob != nullptr);

	ComPtr<ID3D11ComputeShader> sortBuildCS, sortHistCS, sortScanCS, sortScatterCS, meshCountCS;
	assert(SUCCEEDED(device->CreateComputeShader(buildBlob->GetBufferPointer(), buildBlob->GetBufferSize(), nullptr, &sortBuildCS)));
	assert(SUCCEEDED(device->CreateComputeShader(histBlob->GetBufferPointer(), histBlob->GetBufferSize(), nullptr, &sortHistCS)));
	assert(SUCCEEDED(device->CreateComputeShader(scanBlob->GetBufferPointer(), scanBlob->GetBufferSize(), nullptr, &sortScanCS)));
	assert(SUCCEEDED(device->CreateComputeShader(scatterBlob->GetBufferPointer(), scatterBlob->GetBufferSize(), nullptr, &sortScatterCS)));
	assert(SUCCEEDED(device->CreateComputeShader(countBlob->GetBufferPointer(), countBlob->GetBufferSize(), nullptr, &meshCountCS)));

	// 3 particles:
	// slot 0: CrossBillboard near (0, 0, 10)
	// slot 1: CrossBillboard far  (0, 0, 30)
	// slot 2: Billboard mid       (0, 0, 20)
	std::vector<ParticleData> particles(3);
	particles[0] = { { 0.0f, 0.0f, 10.0f }, 0.2f, {}, 1.0f, 1.0f, { 1, 1, 1 }, 0 };
	particles[1] = { { 0.0f, 0.0f, 30.0f }, 0.2f, {}, 1.0f, 1.0f, { 1, 1, 1 }, 0 };
	particles[2] = { { 0.0f, 0.0f, 20.0f }, 0.2f, {}, 1.0f, 1.0f, { 1, 1, 1 }, 1 };

	ComPtr<ID3D11ShaderResourceView> particleSRV;
	auto particleBuf = CreateStructuredBuffer(device.Get(), sizeof(ParticleData), 3, particles.data(), false, &particleSRV);

	constexpr uint32_t kEntries = 7; // 2*3 Cross + 1 Billboard
	constexpr uint32_t kBins = 32768;
	ComPtr<ID3D11ShaderResourceView> slotSRV, keySRV, binSRV, sortedSRV;
	ComPtr<ID3D11UnorderedAccessView> slotUAV, keyUAV, binUAV, rankUAV, sortedUAV;
	auto slotBuf = CreateStructuredBuffer(device.Get(), 4, kEntries, nullptr, true, &slotSRV, &slotUAV);
	auto keyBuf = CreateStructuredBuffer(device.Get(), 4, kEntries, nullptr, true, &keySRV, &keyUAV);
	auto sortedBuf = CreateStructuredBuffer(device.Get(), 4, kEntries, nullptr, true, &sortedSRV, &sortedUAV);
	auto binBuf = CreateStructuredBuffer(device.Get(), 4, kBins, nullptr, true, &binSRV, &binUAV);
	auto rankBuf = CreateStructuredBuffer(device.Get(), 4, kBins, nullptr, true, nullptr, &rankUAV);

	D3D11_BUFFER_DESC cbDesc{};
	cbDesc.Usage = D3D11_USAGE_DEFAULT;
	cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbDesc.ByteWidth = sizeof(EmitterData);
	ComPtr<ID3D11Buffer> emitterCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, nullptr, &emitterCB)));

	cbDesc.ByteWidth = sizeof(PerFrameData);
	PerFrameData perFrame{};
	D3D11_SUBRESOURCE_DATA pfSrd{ &perFrame, 0, 0 };
	ComPtr<ID3D11Buffer> perFrameCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &pfSrd, &perFrameCB)));

	EmitterData crossEmitter{};
	crossEmitter.maxParticles = 2;
	std::memcpy(&crossEmitter.mid[16], &crossEmitter.maxParticles, 4); // slotBase = 0 (bytes 224)
	uint32_t slotBase0 = 0;
	std::memcpy(&crossEmitter.mid[16], &slotBase0, 4);
	crossEmitter.groupParams[0] = 0;        // groupBase
	crossEmitter.groupParams[1] = 6;        // entryCount = 2 * 3
	crossEmitter.groupParams[2] = 3;        // crossPlanes
	crossEmitter.groupParams[3] = 16777216; // maxPrimitives

	EmitterData bbEmitter{};
	bbEmitter.maxParticles = 1;
	uint32_t slotBase1 = 2;
	std::memcpy(&bbEmitter.mid[16], &slotBase1, 4);
	bbEmitter.groupParams[0] = 6;
	bbEmitter.groupParams[1] = 1;
	bbEmitter.groupParams[2] = 0;
	bbEmitter.groupParams[3] = 16777216;

	auto clearCS = [&]() {
		ID3D11UnorderedAccessView* nullUAVs[2]{ nullptr, nullptr };
		ID3D11ShaderResourceView* nullSRVs[3]{ nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, 2, nullUAVs, nullptr);
		context->CSSetShaderResources(0, 3, nullSRVs);
	};

	auto runSortOnce = [&]() -> std::vector<uint32_t> {
		const UINT zero[4]{ 0, 0, 0, 0 };
		context->ClearUnorderedAccessViewUint(binUAV.Get(), zero);
		context->ClearUnorderedAccessViewUint(rankUAV.Get(), zero);

		for (const auto* e : { &crossEmitter, &bbEmitter }) {
			context->UpdateSubresource(emitterCB.Get(), 0, nullptr, e, 0, 0);
			ID3D11Buffer* cbs[2]{ emitterCB.Get(), perFrameCB.Get() };
			context->CSSetConstantBuffers(0, 2, cbs);

			clearCS();
			ID3D11UnorderedAccessView* uavs[2]{ slotUAV.Get(), keyUAV.Get() };
			ID3D11ShaderResourceView* srvs[1]{ particleSRV.Get() };
			context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
			context->CSSetShaderResources(0, 1, srvs);
			context->CSSetShader(sortBuildCS.Get(), nullptr, 0);
			context->Dispatch(1, 1, 1);

			clearCS();
			ID3D11UnorderedAccessView* huavs[1]{ binUAV.Get() };
			ID3D11ShaderResourceView* hsrvs[1]{ keySRV.Get() };
			context->CSSetUnorderedAccessViews(0, 1, huavs, nullptr);
			context->CSSetShaderResources(0, 1, hsrvs);
			context->CSSetShader(sortHistCS.Get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
		}

		clearCS();
		ID3D11UnorderedAccessView* suavs[1]{ binUAV.Get() };
		context->CSSetUnorderedAccessViews(0, 1, suavs, nullptr);
		context->CSSetShader(sortScanCS.Get(), nullptr, 0);
		context->Dispatch(1, 1, 1);

		for (const auto* e : { &crossEmitter, &bbEmitter }) {
			context->UpdateSubresource(emitterCB.Get(), 0, nullptr, e, 0, 0);
			ID3D11Buffer* cbs[2]{ emitterCB.Get(), perFrameCB.Get() };
			context->CSSetConstantBuffers(0, 2, cbs);
			clearCS();
			ID3D11UnorderedAccessView* scuavs[2]{ rankUAV.Get(), sortedUAV.Get() };
			ID3D11ShaderResourceView* scsrvs[3]{ keySRV.Get(), slotSRV.Get(), binSRV.Get() };
			context->CSSetUnorderedAccessViews(0, 2, scuavs, nullptr);
			context->CSSetShaderResources(0, 3, scsrvs);
			context->CSSetShader(sortScatterCS.Get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
		}
		clearCS();
		return ReadbackStructured<uint32_t>(device.Get(), context.Get(), sortedBuf.Get(), kEntries);
	};

	const std::vector<uint32_t> expectedOrder = {
		PackCross(1, 0), PackCross(1, 1), PackCross(1, 2),
		2u,
		PackCross(0, 0), PackCross(0, 1), PackCross(0, 2)
	};

	// Assertions 1 & 2: Cross per-plane packing, deterministic intra-particle ordering across 3 runs, and Billboard interleaving.
	for (int run = 0; run < 3; ++run) {
		auto actual = runSortOnce();
		for (size_t i = 0; i < expectedOrder.size(); ++i)
			assert(actual[i] == expectedOrder[i]);
	}

	// Assertion 3: MeshTriangleCountCS handles CrossPrimitive(2 tris), Billboard(2 tris), Ribbon(2 tris), Invalid(0 tris).
	std::vector<uint32_t> mixedRefs = expectedOrder;
	mixedRefs.push_back(0x80000000u | 0u); // Ribbon segment 0
	mixedRefs.push_back(0xFFFFFFFFu);      // Invalid sentinel
	constexpr uint32_t kMixedCount = 9;
	ComPtr<ID3D11ShaderResourceView> mixedRefSRV;
	auto mixedRefBuf = CreateStructuredBuffer(device.Get(), 4, kMixedCount, mixedRefs.data(), false, &mixedRefSRV);

	uint32_t geomDesc[2][4]{
		{ 2, 0, 3, 1 }, // emitter 0: CrossBillboard (d.x == 2, planes == 3, valid == 1)
		{ 0, 0, 0, 1 }  // emitter 1: Billboard (d.x == 0, valid == 1)
	};
	ComPtr<ID3D11ShaderResourceView> geomSRV;
	auto geomBuf = CreateStructuredBuffer(device.Get(), 16, 2, geomDesc, false, &geomSRV);

	ComPtr<ID3D11UnorderedAccessView> countsUAV;
	auto countsBuf = CreateStructuredBuffer(device.Get(), 4, kMixedCount, nullptr, true, nullptr, &countsUAV);

	struct alignas(16) ByteStatus { uint32_t v[4]{ 0, 1, 0, 1 }; } statusInit;
	D3D11_BUFFER_DESC stDesc{};
	stDesc.ByteWidth = 16;
	stDesc.Usage = D3D11_USAGE_DEFAULT;
	stDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	stDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
	D3D11_SUBRESOURCE_DATA stSrd{ &statusInit, 0, 0 };
	ComPtr<ID3D11Buffer> statusBuf;
	assert(SUCCEEDED(device->CreateBuffer(&stDesc, &stSrd, &statusBuf)));
	D3D11_UNORDERED_ACCESS_VIEW_DESC stUavDesc{};
	stUavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
	stUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	stUavDesc.Buffer.NumElements = 4;
	stUavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
	ComPtr<ID3D11UnorderedAccessView> statusUAV;
	assert(SUCCEEDED(device->CreateUnorderedAccessView(statusBuf.Get(), &stUavDesc, &statusUAV)));

	MeshTriangleConstants mtc{};
	mtc.entryCount = kMixedCount;
	mtc.particleCount = 3;
	mtc.descriptorCount = 2;
	mtc.ribbonCount = 1;
	mtc.outputCapacity = 64;
	mtc.triangleLimit = 64;
	D3D11_BUFFER_DESC mtDesc{};
	mtDesc.ByteWidth = sizeof(MeshTriangleConstants);
	mtDesc.Usage = D3D11_USAGE_DEFAULT;
	mtDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	D3D11_SUBRESOURCE_DATA mtSrd{ &mtc, 0, 0 };
	ComPtr<ID3D11Buffer> mtCB;
	assert(SUCCEEDED(device->CreateBuffer(&mtDesc, &mtSrd, &mtCB)));

	clearCS();
	ID3D11Buffer* mtcbs[1]{ mtCB.Get() };
	ID3D11ShaderResourceView* mtsrvs[3]{ mixedRefSRV.Get(), particleSRV.Get(), geomSRV.Get() };
	ID3D11UnorderedAccessView* mtuavs[4]{ countsUAV.Get(), nullptr, nullptr, statusUAV.Get() };
	context->CSSetConstantBuffers(0, 1, mtcbs);
	context->CSSetShaderResources(0, 3, mtsrvs);
	context->CSSetUnorderedAccessViews(0, 4, mtuavs, nullptr);
	context->CSSetShader(meshCountCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto triCounts = ReadbackStructured<uint32_t>(device.Get(), context.Get(), countsBuf.Get(), kMixedCount);
	for (uint32_t i = 0; i < 8; ++i)
		assert(triCounts[i] == 2u);
	assert(triCounts[8] == 0u);

	// Assertion 4: MaxSortPrimitives clamping prevents out-of-bounds writes.
	const std::vector<uint32_t> sentinelInit(kEntries, 0xCAFEBABEu);
	auto clampedSlotBuf = CreateStructuredBuffer(device.Get(), 4, kEntries, sentinelInit.data(), true, nullptr, &slotUAV);
	auto clampedKeyBuf = CreateStructuredBuffer(device.Get(), 4, kEntries, sentinelInit.data(), true, nullptr, &keyUAV);
	EmitterData clampedEmitter = crossEmitter;
	clampedEmitter.groupParams[0] = 2; // groupBase
	clampedEmitter.groupParams[1] = 6; // entryCount
	clampedEmitter.groupParams[3] = 4; // maxPrimitives clamp
	context->UpdateSubresource(emitterCB.Get(), 0, nullptr, &clampedEmitter, 0, 0);
	ID3D11Buffer* cbs[2]{ emitterCB.Get(), perFrameCB.Get() };
	context->CSSetConstantBuffers(0, 2, cbs);
	ID3D11UnorderedAccessView* cuavs[2]{ slotUAV.Get(), keyUAV.Get() };
	ID3D11ShaderResourceView* csrvs[1]{ particleSRV.Get() };
	context->CSSetUnorderedAccessViews(0, 2, cuavs, nullptr);
	context->CSSetShaderResources(0, 1, csrvs);
	context->CSSetShader(sortBuildCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto clampedSlots = ReadbackStructured<uint32_t>(device.Get(), context.Get(), clampedSlotBuf.Get(), kEntries);
	assert(clampedSlots[0] == 0xCAFEBABEu && clampedSlots[1] == 0xCAFEBABEu);
	assert(clampedSlots[2] != 0xCAFEBABEu && clampedSlots[3] != 0xCAFEBABEu);
	assert(clampedSlots[4] == 0xCAFEBABEu && clampedSlots[5] == 0xCAFEBABEu && clampedSlots[6] == 0xCAFEBABEu);

	std::printf("UNIFIED_BLEND_PHASE2_WARP_PROBE=PASS\n");
	return 0;
}
