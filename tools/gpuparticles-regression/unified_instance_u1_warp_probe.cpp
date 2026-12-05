#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include "GPUParticlesBatching.h"
#include "GPUParticlesBinderCore.h"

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

	struct alignas(16) SortBatchedCBData
	{
		uint32_t spanCount = 0;
		uint32_t totalEntries = 0;
		uint32_t maxPrimitives = 0;
		uint32_t pad = 0;
	};
	static_assert(sizeof(SortBatchedCBData) == 16);

	struct alignas(16) EmitBatchedCBData
	{
		uint32_t totalSpawns = 0;
		uint32_t prefixCount = 0;
		uint32_t frameIndex = 1;
		uint32_t pad = 0;
	};
	static_assert(sizeof(EmitBatchedCBData) == 16);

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
		D3D11_SUBRESOURCE_DATA srd{ initData, 0, 0 };
		ComPtr<ID3D11Buffer> buf;
		assert(SUCCEEDED(device->CreateBuffer(&desc, initData ? &srd : nullptr, &buf)));
		if (srvOut) {
			D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.Format = DXGI_FORMAT_UNKNOWN;
			sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			sd.Buffer.NumElements = count;
			assert(SUCCEEDED(device->CreateShaderResourceView(buf.Get(), &sd, srvOut->GetAddressOf())));
		}
		if (uavOut) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
			ud.Format = DXGI_FORMAT_UNKNOWN;
			ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ud.Buffer.NumElements = count;
			assert(SUCCEEDED(device->CreateUnorderedAccessView(buf.Get(), &ud, uavOut->GetAddressOf())));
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

	// Assertion 4: Binder JSON parser accepts // line comments and /* */ block comments.
	{
		const char* commentedJson = R"({
			/* Block comment header */
			"rules": [
				// {
				//   "id": "disabled_rule",
				//   "kind": "Environment",
				//   "preset": "Cone"
				// },
				{
					"id": "active_cross_test",
					"kind": "ModelForm",
					"preset": "unified_blend_cross_test",
					"modelPaths": ["brazier"]
				}
			]
		})";
		std::vector<GPUParticlesBinder::BindingRule> rules;
		std::vector<std::string> warnings;
		GPUParticlesBinder::ParseBindingsJson(commentedJson, "commented.json", rules, warnings);
		assert(warnings.empty());
		assert(rules.size() == 1);
		assert(rules[0].id == "active_cross_test");
		assert(rules[0].preset == "unified_blend_cross_test");
	}

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl{};
	assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context)));

	const std::filesystem::path gpDir = gpRoot / "GPUParticles";
	const D3D_SHADER_MACRO batchedMacros[] = { { "GPUPARTICLES_BATCHED_SORT", "1" }, { nullptr, nullptr } };
	auto buildBatchedBlob = CompileShaderFile(gpDir / "SortBuildCS.hlsl", "cs_5_0", includeHandler, batchedMacros);
	auto histBlob = CompileShaderFile(gpDir / "SortHistogramCS.hlsl", "cs_5_0", includeHandler);
	auto scanBlob = CompileShaderFile(gpDir / "SortScanCS.hlsl", "cs_5_0", includeHandler);
	auto scatterBlob = CompileShaderFile(gpDir / "SortScatterCS.hlsl", "cs_5_0", includeHandler);
	auto emitBatchedBlob = CompileShaderFile(gpDir / "EmitBatchedCS.hlsl", "cs_5_0", includeHandler);

	ComPtr<ID3D11ComputeShader> sortBuildBatchedCS, sortHistCS, sortScanCS, sortScatterCS, emitBatchedCS;
	assert(SUCCEEDED(device->CreateComputeShader(buildBatchedBlob->GetBufferPointer(), buildBatchedBlob->GetBufferSize(), nullptr, &sortBuildBatchedCS)));
	assert(SUCCEEDED(device->CreateComputeShader(histBlob->GetBufferPointer(), histBlob->GetBufferSize(), nullptr, &sortHistCS)));
	assert(SUCCEEDED(device->CreateComputeShader(scanBlob->GetBufferPointer(), scanBlob->GetBufferSize(), nullptr, &sortScanCS)));
	assert(SUCCEEDED(device->CreateComputeShader(scatterBlob->GetBufferPointer(), scatterBlob->GetBufferSize(), nullptr, &sortScatterCS)));
	assert(SUCCEEDED(device->CreateComputeShader(emitBatchedBlob->GetBufferPointer(), emitBatchedBlob->GetBufferSize(), nullptr, &emitBatchedCS)));

	// Assertion 3: EmitBatchedCS writes shapeParams.w (globalInstanceId = staticCount + slot) into particle.emitterIndex.
	std::vector<ParticleData> particles(4);
	// Static Cross slot 0 (near z=10)
	particles[0] = { { 0.0f, 0.0f, 10.0f }, 0.2f, {}, 1.0f, 1.0f, { 1, 1, 1 }, 0 };
	// Dynamic Smoke slot 1 (far z=40)
	particles[1] = { { 0.0f, 0.0f, 40.0f }, 0.2f, {}, 1.0f, 1.0f, { 1, 1, 1 }, 2 };
	// Dynamic Fire slot 2 (mid z=25) -> emitted via EmitBatchedCS below!
	particles[2] = {};
	// Slot 3 unused
	particles[3] = {};

	ComPtr<ID3D11ShaderResourceView> particleSRV;
	ComPtr<ID3D11UnorderedAccessView> particleUAV;
	auto particleBuf = CreateStructuredBuffer(device.Get(), sizeof(ParticleData), 4, particles.data(), true, &particleSRV, &particleUAV);

	std::vector<uint32_t> deadList{ 0u, 0u, 0u, 0u };
	std::vector<uint32_t> deadCounts{ 1u };
	ComPtr<ID3D11UnorderedAccessView> deadListUAV, deadCountUAV;
	auto deadListBuf = CreateStructuredBuffer(device.Get(), 4, 4, deadList.data(), true, nullptr, &deadListUAV);
	auto deadCountBuf = CreateStructuredBuffer(device.Get(), 4, 1, deadCounts.data(), true, nullptr, &deadCountUAV);

	GPUParticlesBatch::InstanceSimData simInst{};
	simInst.positionAndRadius[2] = 25.0f;
	simInst.prevPositionAndSpread[2] = 25.0f;
	simInst.lifeAndShapeBias[0] = 1.0f;
	simInst.lifeAndShapeBias[1] = 1.0f;
	simInst.slotParams[0] = 2;    // slotBase
	simInst.slotParams[1] = 1;    // quota
	simInst.slotParams[2] = 1;    // local slot
	simInst.slotParams[3] = 0;    // deadCountIndex
	simInst.shapeParams[0] = 0;   // Sphere
	simInst.shapeParams[2] = 1;   // spawnCount
	simInst.shapeParams[3] = 3;   // globalInstanceId = staticCount(1) + dynSlot(2) = 3
	simInst.overrides[2] = 1.0f;  // active

	GPUParticlesBatch::EmitPrefixEntry prefix{};
	prefix.prefixStart = 0;
	prefix.prefixEnd = 1;
	prefix.instanceSlot = 0;
	prefix.spawnCount = 1;

	ComPtr<ID3D11ShaderResourceView> simSRV, prefixSRV;
	auto simBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::InstanceSimData), 1, &simInst, false, &simSRV);
	auto prefixBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::EmitPrefixEntry), 1, &prefix, false, &prefixSRV);

	EmitBatchedCBData emitCb{ 1u, 1u, 1u, 0u };
	D3D11_BUFFER_DESC cbDesc{};
	cbDesc.Usage = D3D11_USAGE_DEFAULT;
	cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbDesc.ByteWidth = sizeof(EmitBatchedCBData);
	D3D11_SUBRESOURCE_DATA emitSrd{ &emitCb, 0, 0 };
	ComPtr<ID3D11Buffer> emitCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &emitSrd, &emitCB)));

	auto clearCS = [&]() {
		ID3D11UnorderedAccessView* nullUAVs[3]{ nullptr, nullptr, nullptr };
		ID3D11ShaderResourceView* nullSRVs[3]{ nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, 3, nullUAVs, nullptr);
		context->CSSetShaderResources(0, 3, nullSRVs);
	};

	clearCS();
	ID3D11UnorderedAccessView* emitUavs[3]{ particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get() };
	ID3D11ShaderResourceView* emitSrvs[2]{ simSRV.Get(), prefixSRV.Get() };
	ID3D11Buffer* emitCbs[1]{ emitCB.Get() };
	context->CSSetUnorderedAccessViews(0, 3, emitUavs, nullptr);
	context->CSSetShaderResources(0, 2, emitSrvs);
	context->CSSetConstantBuffers(0, 1, emitCbs);
	context->CSSetShader(emitBatchedCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto emittedParticles = ReadbackStructured<ParticleData>(device.Get(), context.Get(), particleBuf.Get(), 4);
	assert(emittedParticles[2].emitterIndex == 3u);
	assert(emittedParticles[2].maxLife == 1.0f);

	// Assertions 1 & 2:
	// 1 static CrossBillboard (1 particle * 3 planes = 3 entries at [0..3))
	// + 1 reserved Ribbon gap [3..4) pre-filled by RibbonSortBuild (0x80000000u | 0)
	// + 2 dynamic Billboard spans: smoke [4..5) at z=40, fire [5..6) at z=25.
	// Total entries = 6. Sorted back-to-front must be:
	// smoke(1) -> fire(2) -> ribbon(0x80000000) or wait: let's put ribbon at far z=50 bin!
	constexpr uint32_t kTotalEntries = 6;
	std::vector<uint32_t> initSlots = { 0u, 0u, 0u, 0x80000000u | 7u, 0u, 0u };
	std::vector<uint32_t> initKeys = { 32767u, 32767u, 32767u, 0u, 32767u, 32767u }; // bin 0 = farthest!
	ComPtr<ID3D11ShaderResourceView> slotSRV, keySRV, binSRV, sortedSRV;
	ComPtr<ID3D11UnorderedAccessView> slotUAV, keyUAV, binUAV, rankUAV, sortedUAV;
	auto slotBuf = CreateStructuredBuffer(device.Get(), 4, kTotalEntries, initSlots.data(), true, &slotSRV, &slotUAV);
	auto keyBuf = CreateStructuredBuffer(device.Get(), 4, kTotalEntries, initKeys.data(), true, &keySRV, &keyUAV);
	auto sortedBuf = CreateStructuredBuffer(device.Get(), 4, kTotalEntries, nullptr, true, &sortedSRV, &sortedUAV);
	auto binBuf = CreateStructuredBuffer(device.Get(), 4, 32768, nullptr, true, &binSRV, &binUAV);
	auto rankBuf = CreateStructuredBuffer(device.Get(), 4, 32768, nullptr, true, nullptr, &rankUAV);

	std::vector<GPUParticlesBatch::SortWorkSpan> spans(3);
	spans[0] = { 0u, 3u, 0u, 1u, 3u, 0u, 0u, 0u }; // Static Cross slot 0, 3 planes
	spans[1] = { 4u, 5u, 1u, 1u, 0u, 0u, 0u, 0u }; // Dynamic Smoke slot 1 (z=40)
	spans[2] = { 5u, 6u, 2u, 1u, 0u, 0u, 0u, 0u }; // Dynamic Fire slot 2 (z=25)
	ComPtr<ID3D11ShaderResourceView> spanSRV;
	auto spanBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::SortWorkSpan), 3, spans.data(), false, &spanSRV);

	PerFrameData perFrame{};
	cbDesc.ByteWidth = sizeof(PerFrameData);
	D3D11_SUBRESOURCE_DATA pfSrd{ &perFrame, 0, 0 };
	ComPtr<ID3D11Buffer> perFrameCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &pfSrd, &perFrameCB)));

	SortBatchedCBData sortBatchedData{ 3u, kTotalEntries, 16777216u, 0u };
	cbDesc.ByteWidth = sizeof(SortBatchedCBData);
	D3D11_SUBRESOURCE_DATA sbSrd{ &sortBatchedData, 0, 0 };
	ComPtr<ID3D11Buffer> sortBatchedCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &sbSrd, &sortBatchedCB)));

	EmitterData groupEmitter{};
	groupEmitter.maxParticles = kTotalEntries;
	groupEmitter.groupParams[0] = 0u;
	groupEmitter.groupParams[1] = kTotalEntries;
	groupEmitter.groupParams[3] = 16777216u;
	cbDesc.ByteWidth = sizeof(EmitterData);
	D3D11_SUBRESOURCE_DATA geSrd{ &groupEmitter, 0, 0 };
	ComPtr<ID3D11Buffer> emitterCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &geSrd, &emitterCB)));

	const UINT zero[4]{ 0, 0, 0, 0 };
	context->ClearUnorderedAccessViewUint(binUAV.Get(), zero);
	context->ClearUnorderedAccessViewUint(rankUAV.Get(), zero);

	// Pass 1: 1 batched build dispatch
	clearCS();
	ID3D11UnorderedAccessView* bUavs[2]{ slotUAV.Get(), keyUAV.Get() };
	ID3D11ShaderResourceView* bSrvs[2]{ particleSRV.Get(), spanSRV.Get() };
	ID3D11Buffer* pfPtr = perFrameCB.Get();
	ID3D11Buffer* sbPtr = sortBatchedCB.Get();
	context->CSSetUnorderedAccessViews(0, 2, bUavs, nullptr);
	context->CSSetShaderResources(0, 2, bSrvs);
	context->CSSetConstantBuffers(1, 1, &pfPtr);
	context->CSSetConstantBuffers(2, 1, &sbPtr);
	context->CSSetShader(sortBuildBatchedCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);

	// Pass 2: 1 histogram dispatch
	clearCS();
	ID3D11UnorderedAccessView* hUavs[1]{ binUAV.Get() };
	ID3D11ShaderResourceView* hSrvs[1]{ keySRV.Get() };
	ID3D11Buffer* hcbs[2]{ emitterCB.Get(), perFrameCB.Get() };
	context->CSSetUnorderedAccessViews(0, 1, hUavs, nullptr);
	context->CSSetShaderResources(0, 1, hSrvs);
	context->CSSetConstantBuffers(0, 2, hcbs);
	context->CSSetShader(sortHistCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);

	// Pass 3: scan
	clearCS();
	ID3D11UnorderedAccessView* sUavs[1]{ binUAV.Get() };
	context->CSSetUnorderedAccessViews(0, 1, sUavs, nullptr);
	context->CSSetShader(sortScanCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);

	// Pass 4: 1 scatter dispatch
	clearCS();
	ID3D11UnorderedAccessView* scUavs[2]{ rankUAV.Get(), sortedUAV.Get() };
	ID3D11ShaderResourceView* scSrvs[3]{ keySRV.Get(), slotSRV.Get(), binSRV.Get() };
	context->CSSetUnorderedAccessViews(0, 2, scUavs, nullptr);
	context->CSSetShaderResources(0, 3, scSrvs);
	context->CSSetConstantBuffers(0, 2, hcbs);
	context->CSSetShader(sortScatterCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto sorted = ReadbackStructured<uint32_t>(device.Get(), context.Get(), sortedBuf.Get(), kTotalEntries);
	const std::vector<uint32_t> expected = {
		0x80000000u | 7u, // Ribbon gap preserved untouched at bin 0
		1u,               // Dynamic Smoke z=40
		2u,               // Dynamic Fire z=25
		PackCross(0, 0), PackCross(0, 1), PackCross(0, 2) // Static Cross z=10
	};
	for (size_t i = 0; i < expected.size(); ++i)
		assert(sorted[i] == expected[i]);

	// Assertion 5: RenderVS (SORTED_LIST + CROSS_BILLBOARD) does NOT drop dynamic Billboard particles whose emitterIndex >= crossEmittersCount.
	{
		const D3D_SHADER_MACRO vsMacros[] = {
			{ "GPUPARTICLES_SORTED_LIST", "1" },
			{ "GPUPARTICLES_CROSS_BILLBOARD", "1" },
			{ nullptr, nullptr }
		};
		auto vsBlob = CompileShaderFile(gpDir / "RenderVS.hlsl", "vs_5_0", includeHandler, vsMacros);
		const char* probePsCode = R"(
			struct PSIn { float4 pos : SV_POSITION; float4 col : COLOR0; };
			float4 main(PSIn input) : SV_Target0 { return float4(1.0, 0.5, 0.25, 1.0); }
		)";
		ComPtr<ID3DBlob> psBlob, psErr;
		assert(SUCCEEDED(D3DCompile(probePsCode, std::strlen(probePsCode), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &psBlob, &psErr)));

		ComPtr<ID3D11VertexShader> vs;
		ComPtr<ID3D11PixelShader> ps;
		assert(SUCCEEDED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
		assert(SUCCEEDED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)));

		// Dynamic particle in slot 2 with emitterIndex=3, while crossEmitters only has 1 entry (index 0).
		struct alignas(16) EmitterRenderDataStub {
			float sizeKeys[16]{};
			float colorKeys[16]{};
			float rest[7 * 4]{};
		};
		static_assert(sizeof(EmitterRenderDataStub) == 240);
		// Use exact 272B stride matching EmitterRenderData in GPUParticles.hlsli
		std::vector<uint8_t> rdBytes(4 * 272, 0);
		float one = 10.0f;
		float white[4]{ 1, 1, 1, 1 };
		std::memcpy(&rdBytes[3 * 272 + 0], &one, 4);
		std::memcpy(&rdBytes[3 * 272 + 16], &one, 4);
		std::memcpy(&rdBytes[3 * 272 + 32], &one, 4);
		std::memcpy(&rdBytes[3 * 272 + 48], &one, 4);
		for (int k = 0; k < 4; ++k)
			std::memcpy(&rdBytes[3 * 272 + 64 + k * 16], white, 16);

		ComPtr<ID3D11ShaderResourceView> rdSRV, crossEmitterSRV, crossStateSRV, pointSRV;
		auto rdBuf = CreateStructuredBuffer(device.Get(), 272, 4, rdBytes.data(), false, &rdSRV);
		uint8_t dummyCrossEmitter[128]{};
		uint32_t invalidMode = 0xFFFFFFFFu;
		std::memcpy(dummyCrossEmitter, &invalidMode, 4);
		auto crossEmitterBuf = CreateStructuredBuffer(device.Get(), 128, 1, dummyCrossEmitter, false, &crossEmitterSRV);
		uint8_t dummyCrossState[32]{};
		auto crossStateBuf = CreateStructuredBuffer(device.Get(), 32, 1, dummyCrossState, false, &crossStateSRV);
		float dummyPoint[4]{};
		auto pointBuf = CreateStructuredBuffer(device.Get(), 16, 4, dummyPoint, false, &pointSRV);

		PerFrameData drawPf{};
		// Identity view & identity ortho proj, with camera at (0, 0, 24.5) looking at slot 2 (z=25 -> view.z=0.5).
		drawPf.cameraPosAdjust[2] = 24.5f;
		drawPf.matrices[0][0] = 1.0f; drawPf.matrices[0][5] = 1.0f; drawPf.matrices[0][10] = 1.0f; drawPf.matrices[0][15] = 1.0f;
		drawPf.matrices[1][0] = 1.0f; drawPf.matrices[1][5] = 1.0f; drawPf.matrices[1][10] = 1.0f; drawPf.matrices[1][15] = 1.0f;
		ComPtr<ID3D11Buffer> drawPfCB;
		cbDesc.ByteWidth = sizeof(PerFrameData);
		D3D11_SUBRESOURCE_DATA dpfSrd{ &drawPf, 0, 0 };
		assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &dpfSrd, &drawPfCB)));

		uint32_t drawGeom[4]{ 1u, 1u, 1u, 0u }; // GPUParticles_DrawGeometry.x == 1
		cbDesc.ByteWidth = 16;
		D3D11_SUBRESOURCE_DATA dgSrd{ drawGeom, 0, 0 };
		ComPtr<ID3D11Buffer> drawGeomCB;
		assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &dgSrd, &drawGeomCB)));

		uint32_t singleSortedSlot = 2u; // particle slot 2 (emitterIndex == 3 >= crossEmitterCount(1))
		ComPtr<ID3D11ShaderResourceView> singleSortedSRV;
		auto singleSortedBuf = CreateStructuredBuffer(device.Get(), 4, 1, &singleSortedSlot, false, &singleSortedSRV);

		D3D11_TEXTURE2D_DESC rtDesc{};
		rtDesc.Width = 16; rtDesc.Height = 16; rtDesc.MipLevels = 1; rtDesc.ArraySize = 1;
		rtDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		rtDesc.SampleDesc.Count = 1;
		rtDesc.Usage = D3D11_USAGE_DEFAULT;
		rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
		ComPtr<ID3D11Texture2D> rtTex;
		ComPtr<ID3D11RenderTargetView> rtv;
		assert(SUCCEEDED(device->CreateTexture2D(&rtDesc, nullptr, &rtTex)));
		assert(SUCCEEDED(device->CreateRenderTargetView(rtTex.Get(), nullptr, &rtv)));
		const float clearCol[4]{ 0, 0, 0, 0 };
		context->ClearRenderTargetView(rtv.Get(), clearCol);

		D3D11_RASTERIZER_DESC rsDesc{};
		rsDesc.FillMode = D3D11_FILL_SOLID;
		rsDesc.CullMode = D3D11_CULL_NONE;
		ComPtr<ID3D11RasterizerState> rs;
		assert(SUCCEEDED(device->CreateRasterizerState(&rsDesc, &rs)));
		context->RSSetState(rs.Get());

		D3D11_VIEWPORT vp{ 0, 0, 16, 16, 0, 1 };
		context->RSSetViewports(1, &vp);
		context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		context->IASetInputLayout(nullptr);
		context->VSSetShader(vs.Get(), nullptr, 0);
		context->PSSetShader(ps.Get(), nullptr, 0);
		ID3D11Buffer* vsCbs[3]{ nullptr, drawPfCB.Get(), drawGeomCB.Get() };
		context->VSSetConstantBuffers(0, 3, vsCbs);
		ID3D11ShaderResourceView* vsSrvs[6]{ particleSRV.Get(), singleSortedSRV.Get(), rdSRV.Get(), pointSRV.Get(), crossEmitterSRV.Get(), crossStateSRV.Get() };
		context->VSSetShaderResources(0, 6, vsSrvs);
		context->DrawInstanced(4, 1, 0, 0);
		context->OMSetRenderTargets(0, nullptr, nullptr);

		rtDesc.Usage = D3D11_USAGE_STAGING;
		rtDesc.BindFlags = 0;
		rtDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Texture2D> stagingTex;
		assert(SUCCEEDED(device->CreateTexture2D(&rtDesc, nullptr, &stagingTex)));
		context->CopyResource(stagingTex.Get(), rtTex.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		assert(SUCCEEDED(context->Map(stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
		const float* px = reinterpret_cast<const float*>(static_cast<const uint8_t*>(mapped.pData) + 8 * mapped.RowPitch + 8 * 16);
		assert(px[0] > 0.9f && px[3] > 0.9f);
		context->Unmap(stagingTex.Get(), 0);
	}

	std::printf("UNIFIED_INSTANCE_U1_WARP_PROBE=PASS\n");
	return 0;
}
