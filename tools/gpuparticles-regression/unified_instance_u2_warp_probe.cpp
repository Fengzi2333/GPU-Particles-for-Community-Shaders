#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include "GPUParticlesBatching.h"
#include "GPUParticlesCross.h"
#include "GPUParticlesRuntimeKernel.h"

#include <cassert>
#include <cmath>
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

	struct alignas(16) EmitBatchedCBData
	{
		uint32_t totalSpawns = 0;
		uint32_t prefixCount = 0;
		uint32_t frameIndex = 1;
		uint32_t pad = 0;
	};
	static_assert(sizeof(EmitBatchedCBData) == 16);

	struct alignas(16) SimulateBatchedCBData
	{
		float deltaTime = 0.0f;
		uint32_t activeChunkCount = 0;
		uint32_t pad[2]{};
	};
	static_assert(sizeof(SimulateBatchedCBData) == 16);

	struct alignas(16) SortBatchedCBData
	{
		uint32_t spanCount = 0;
		uint32_t totalEntries = 0;
		uint32_t maxPrimitives = 0;
		uint32_t pad = 0;
	};
	static_assert(sizeof(SortBatchedCBData) == 16);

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

	// Assertion 1: RuntimeKernel::ConfigureCrossSidecarPool allocates non-overlapping crossSlab and recycles after Draining -> Reaped.
	{
		GPUParticlesKernel::RuntimeKernel kernel(16u);
		kernel.ConfigurePool(0u, 2u, 0u);
		kernel.ConfigureCrossSidecarPool(128u, 2u);

		GPUParticlesKernel::ArchetypeSummary crossArch{};
		crossArch.name = "dyn_cross";
		crossArch.requestedQuota = 256u;
		crossArch.quantizedQuota = 256u;
		crossArch.lifeMax = 1.0f;
		crossArch.subpoolDemand.crossSlots = 256u;
		kernel.OnReloadEmitters(std::make_shared<const GPUParticlesKernel::ArchetypeRegistry>(
			std::vector<GPUParticlesKernel::ArchetypeSummary>{ crossArch }));

		GPUParticlesKernel::SpawnRequest req{};
		req.presetName = "dyn_cross";
		req.hostKind = GPUParticlesKernel::HostKind::WorldPosition;
		auto tok1 = kernel.SpawnInstanceSync(req);
		auto tok2 = kernel.SpawnInstanceSync(req);
		assert(tok1 != GPUParticlesKernel::kInvalidToken);
		assert(tok2 != GPUParticlesKernel::kInvalidToken);

		std::vector<GPUParticlesKernel::PendingSlabClear> clears;
		bool fullWipe = false;
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);

		const auto& r1 = kernel.Instances()[GPUParticlesKernel::TokenSlot(tok1)];
		const auto& r2 = kernel.Instances()[GPUParticlesKernel::TokenSlot(tok2)];
		assert(r1.sidecarSlab.valid && r1.sidecarSlab.quota == 256u && r1.sidecarSlab.slotBase >= 128u);
		assert(r2.sidecarSlab.valid && r2.sidecarSlab.quota == 256u && r2.sidecarSlab.slotBase >= 128u);
		assert(r1.sidecarSlab.slotBase + r1.sidecarSlab.quota <= r2.sidecarSlab.slotBase ||
			r2.sidecarSlab.slotBase + r2.sidecarSlab.quota <= r1.sidecarSlab.slotBase);

		const uint32_t freedCrossBase = r1.sidecarSlab.slotBase;
		kernel.EnqueueStop(tok1, true);
		kernel.ConsumeAndAdvance(0.5f, false, clears, fullWipe);
		assert(kernel.Instances()[GPUParticlesKernel::TokenSlot(tok1)].state == GPUParticlesKernel::InstanceState::Draining);
		kernel.ConsumeAndAdvance(1.0f, false, clears, fullWipe);
		assert(kernel.Instances()[GPUParticlesKernel::TokenSlot(tok1)].state == GPUParticlesKernel::InstanceState::Free);

		auto tok3 = kernel.SpawnInstanceSync(req);
		assert(tok3 != GPUParticlesKernel::kInvalidToken);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		const auto& r3 = kernel.Instances()[GPUParticlesKernel::TokenSlot(tok3)];
		assert(r3.sidecarSlab.valid && r3.sidecarSlab.slotBase == freedCrossBase);
	}

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl{};
	assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context)));

	const std::filesystem::path gpDir = gpRoot / "GPUParticles";
	const D3D_SHADER_MACRO crossMacros[] = { { "GPUPARTICLES_CROSS_BILLBOARD", "1" }, { nullptr, nullptr } };
	const D3D_SHADER_MACRO batchedSortMacros[] = { { "GPUPARTICLES_BATCHED_SORT", "1" }, { nullptr, nullptr } };
	const D3D_SHADER_MACRO sortedCrossVsMacros[] = {
		{ "GPUPARTICLES_SORTED_LIST", "1" },
		{ "GPUPARTICLES_CROSS_BILLBOARD", "1" },
		{ nullptr, nullptr }
	};

	auto emitCrossBlob = CompileShaderFile(gpDir / "EmitBatchedCS.hlsl", "cs_5_0", includeHandler, crossMacros);
	auto simCrossBlob = CompileShaderFile(gpDir / "SimulateBatchedCS.hlsl", "cs_5_0", includeHandler, crossMacros);
	auto sortBuildBlob = CompileShaderFile(gpDir / "SortBuildCS.hlsl", "cs_5_0", includeHandler, batchedSortMacros);
	auto vsBlob = CompileShaderFile(gpDir / "RenderVS.hlsl", "vs_5_0", includeHandler, sortedCrossVsMacros);

	ComPtr<ID3D11ComputeShader> emitCrossCS, simCrossCS, sortBuildBatchedCS;
	ComPtr<ID3D11VertexShader> renderVS;
	assert(SUCCEEDED(device->CreateComputeShader(emitCrossBlob->GetBufferPointer(), emitCrossBlob->GetBufferSize(), nullptr, &emitCrossCS)));
	assert(SUCCEEDED(device->CreateComputeShader(simCrossBlob->GetBufferPointer(), simCrossBlob->GetBufferSize(), nullptr, &simCrossCS)));
	assert(SUCCEEDED(device->CreateComputeShader(sortBuildBlob->GetBufferPointer(), sortBuildBlob->GetBufferSize(), nullptr, &sortBuildBatchedCS)));
	assert(SUCCEEDED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &renderVS)));

	// Main pool: 64 slots, dynamic Cross instance owns [0..64), globalInstanceId = 3 (staticCount=1 + dynSlot=2).
	// CrossState pool: 64 slots, auxBase = 16.
	constexpr uint32_t kPoolSlots = 64u;
	constexpr uint32_t kCrossSlots = 64u;
	constexpr uint32_t kGlobalId = 3u;
	constexpr uint32_t kAuxBase = 16u;

	std::vector<ParticleData> initParticles(kPoolSlots);
	ComPtr<ID3D11ShaderResourceView> particleSRV;
	ComPtr<ID3D11UnorderedAccessView> particleUAV;
	auto particleBuf = CreateStructuredBuffer(device.Get(), sizeof(ParticleData), kPoolSlots, initParticles.data(), true, &particleSRV, &particleUAV);

	std::vector<uint32_t> deadList(kPoolSlots);
	deadList[0] = 5u; // First popped slot will be slotBase(0) + 5 = 5
	std::vector<uint32_t> deadCounts{ 1u };
	ComPtr<ID3D11UnorderedAccessView> deadListUAV, deadCountUAV;
	auto deadListBuf = CreateStructuredBuffer(device.Get(), 4, kPoolSlots, deadList.data(), true, nullptr, &deadListUAV);
	auto deadCountBuf = CreateStructuredBuffer(device.Get(), 4, 1, deadCounts.data(), true, nullptr, &deadCountUAV);

	std::vector<GPUParticlesCross::State> initCross(kCrossSlots);
	ComPtr<ID3D11ShaderResourceView> crossStateSRV;
	ComPtr<ID3D11UnorderedAccessView> crossStateUAV;
	auto crossStateBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesCross::State), kCrossSlots, initCross.data(), true, &crossStateSRV, &crossStateUAV);

	std::vector<GPUParticlesCross::EmitterData> crossEmitters(4);
	for (auto& ce : crossEmitters)
		ce.modeParams.x = UINT32_MAX;
	auto& dynCe = crossEmitters[kGlobalId];
	dynCe.modeParams = { 0u, 0u, 3u, 0u }; // World, Live, 3 planes, Uniform
	dynCe.stateParams = { kAuxBase, kPoolSlots, 0u, 1u };
	dynCe.axisScale = { 1.0f, 1.0f, 1.0f, 0.0f };
	dynCe.layoutAngles = { 0.0f, 1.04719755f, 0.0f, 0.0f };
	dynCe.baseOrientation = { 0.70710678f, 0.0f, 0.0f, 0.70710678f };
	dynCe.rotationRanges = { 0.25f, 0.25f, 2.0f, 2.0f }; // fixed initial angle=0.25, angVel=2.0 rad/s
	dynCe.velocityParams = { 0.0001f, 0.0f, 0.0f, 0.0f };
	dynCe.identityParams = { kGlobalId, 1u, 1u, 0u };

	ComPtr<ID3D11ShaderResourceView> crossEmitterSRV;
	auto crossEmitterBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesCross::EmitterData), 4, crossEmitters.data(), false, &crossEmitterSRV);

	GPUParticlesBatch::InstanceSimData simInst{};
	simInst.positionAndRadius[2] = 25.0f;
	simInst.prevPositionAndSpread[2] = 25.0f;
	simInst.lifeAndShapeBias[0] = 1.0f;
	simInst.lifeAndShapeBias[1] = 1.0f;
	simInst.slotParams[0] = 0u; // slotBase
	simInst.slotParams[1] = kPoolSlots;
	simInst.slotParams[2] = 0u;
	simInst.slotParams[3] = 0u;
	simInst.shapeParams[0] = 0u;
	simInst.shapeParams[2] = 1u;
	simInst.shapeParams[3] = kGlobalId;
	simInst.overrides[2] = 1.0f;

	GPUParticlesBatch::EmitPrefixEntry prefix{ 1u, 0u, 0u, 1u };
	GPUParticlesBatch::ActiveSlabChunk chunk{ 0u, 0u };

	ComPtr<ID3D11ShaderResourceView> simSRV, prefixSRV, chunkSRV;
	auto simBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::InstanceSimData), 1, &simInst, false, &simSRV);
	auto prefixBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::EmitPrefixEntry), 1, &prefix, false, &prefixSRV);
	auto chunkBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::ActiveSlabChunk), 1, &chunk, false, &chunkSRV);

	D3D11_BUFFER_DESC cbDesc{};
	cbDesc.Usage = D3D11_USAGE_DEFAULT;
	cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

	EmitBatchedCBData emitCb{ 1u, 1u, 1u, 0u };
	cbDesc.ByteWidth = sizeof(EmitBatchedCBData);
	D3D11_SUBRESOURCE_DATA emitSrd{ &emitCb, 0, 0 };
	ComPtr<ID3D11Buffer> emitCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &emitSrd, &emitCB)));

	SimulateBatchedCBData simCb{ 0.25f, 1u, {} };
	cbDesc.ByteWidth = sizeof(SimulateBatchedCBData);
	D3D11_SUBRESOURCE_DATA simSrd{ &simCb, 0, 0 };
	ComPtr<ID3D11Buffer> simCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &simSrd, &simCB)));

	auto clearCS = [&]() {
		ID3D11UnorderedAccessView* nullUAVs[4]{ nullptr, nullptr, nullptr, nullptr };
		ID3D11ShaderResourceView* nullSRVs[3]{ nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, 4, nullUAVs, nullptr);
		context->CSSetShaderResources(0, 3, nullSRVs);
	};

	// Assertion 2: EmitBatchedCS (CROSS_BILLBOARD) initializes CrossState[kAuxBase + 5].
	clearCS();
	ID3D11UnorderedAccessView* emitUavs[4]{ particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get(), crossStateUAV.Get() };
	ID3D11ShaderResourceView* emitSrvs[3]{ simSRV.Get(), prefixSRV.Get(), crossEmitterSRV.Get() };
	ID3D11Buffer* emitCbs[1]{ emitCB.Get() };
	context->CSSetUnorderedAccessViews(0, 4, emitUavs, nullptr);
	context->CSSetShaderResources(0, 3, emitSrvs);
	context->CSSetConstantBuffers(0, 1, emitCbs);
	context->CSSetShader(emitCrossCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto statesAfterEmit = ReadbackStructured<GPUParticlesCross::State>(device.Get(), context.Get(), crossStateBuf.Get(), kCrossSlots);
	const auto& emittedState = statesAfterEmit[kAuxBase + 5u];
	assert(emittedState.valid == 1u);
	assert(std::fabs(emittedState.angleRadians - 0.25f) < 1e-4f);
	assert(std::fabs(emittedState.angularVelocityRadians - 2.0f) < 1e-4f);

	// Assertion 3a: SimulateBatchedCS (CROSS_BILLBOARD) advances angleRadians by 2.0 * 0.25 = 0.5 -> 0.75.
	clearCS();
	ID3D11ShaderResourceView* simSrvs[3]{ simSRV.Get(), chunkSRV.Get(), crossEmitterSRV.Get() };
	ID3D11Buffer* simCbs[1]{ simCB.Get() };
	context->CSSetUnorderedAccessViews(0, 4, emitUavs, nullptr);
	context->CSSetShaderResources(0, 3, simSrvs);
	context->CSSetConstantBuffers(0, 1, simCbs);
	context->CSSetShader(simCrossCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto statesAfterSim1 = ReadbackStructured<GPUParticlesCross::State>(device.Get(), context.Get(), crossStateBuf.Get(), kCrossSlots);
	assert(statesAfterSim1[kAuxBase + 5u].valid == 1u);
	assert(std::fabs(statesAfterSim1[kAuxBase + 5u].angleRadians - 0.75f) < 1e-4f);

	// Assertion 4: SortBuildCS (BATCHED_SORT) expands dynamic Cross slot 5 into 3 VisiblePrimitives, and RenderVS draws it!
	constexpr uint32_t kTotalEntries = 3u;
	ComPtr<ID3D11ShaderResourceView> sortSlotSRV, sortKeySRV;
	ComPtr<ID3D11UnorderedAccessView> sortSlotUAV, sortKeyUAV;
	auto sortSlotBuf = CreateStructuredBuffer(device.Get(), 4, kTotalEntries, nullptr, true, &sortSlotSRV, &sortSlotUAV);
	auto sortKeyBuf = CreateStructuredBuffer(device.Get(), 4, kTotalEntries, nullptr, true, &sortKeySRV, &sortKeyUAV);

	// span covering only slot 5 with 3 planes -> 3 entries [0..3)
	GPUParticlesBatch::SortWorkSpan span{ 0u, 3u, 5u, 1u, 3u, 0u, 0u, 0u };
	ComPtr<ID3D11ShaderResourceView> spanSRV;
	auto spanBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::SortWorkSpan), 1, &span, false, &spanSRV);

	PerFrameData pf{};
	pf.cameraPosAdjust[2] = 24.5f;
	pf.matrices[0][0] = 1.0f; pf.matrices[0][5] = 1.0f; pf.matrices[0][10] = 1.0f; pf.matrices[0][15] = 1.0f;
	pf.matrices[1][0] = 1.0f; pf.matrices[1][5] = 1.0f; pf.matrices[1][10] = 1.0f; pf.matrices[1][15] = 1.0f;
	cbDesc.ByteWidth = sizeof(PerFrameData);
	D3D11_SUBRESOURCE_DATA pfSrd{ &pf, 0, 0 };
	ComPtr<ID3D11Buffer> pfCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &pfSrd, &pfCB)));

	SortBatchedCBData sb{ 1u, kTotalEntries, 16777216u, 0u };
	cbDesc.ByteWidth = sizeof(SortBatchedCBData);
	D3D11_SUBRESOURCE_DATA sbSrd{ &sb, 0, 0 };
	ComPtr<ID3D11Buffer> sbCB;
	assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &sbSrd, &sbCB)));

	clearCS();
	ID3D11UnorderedAccessView* bUavs[2]{ sortSlotUAV.Get(), sortKeyUAV.Get() };
	ID3D11ShaderResourceView* bSrvs[2]{ particleSRV.Get(), spanSRV.Get() };
	ID3D11Buffer* pfPtr = pfCB.Get();
	ID3D11Buffer* sbPtr = sbCB.Get();
	context->CSSetUnorderedAccessViews(0, 2, bUavs, nullptr);
	context->CSSetShaderResources(0, 2, bSrvs);
	context->CSSetConstantBuffers(1, 1, &pfPtr);
	context->CSSetConstantBuffers(2, 1, &sbPtr);
	context->CSSetShader(sortBuildBatchedCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto builtSlots = ReadbackStructured<uint32_t>(device.Get(), context.Get(), sortSlotBuf.Get(), kTotalEntries);
	auto builtKeys = ReadbackStructured<uint32_t>(device.Get(), context.Get(), sortKeyBuf.Get(), kTotalEntries);
	assert(builtSlots[0] == PackCross(5u, 0u));
	assert(builtSlots[1] == PackCross(5u, 1u));
	assert(builtSlots[2] == PackCross(5u, 2u));
	assert(builtKeys[1] == builtKeys[0] + 1u && builtKeys[2] == builtKeys[1] + 1u);

	// Draw plane 0 via RenderVS (SORTED_LIST + CROSS_BILLBOARD) for dynamic Cross instance kGlobalId (3).
	{
		const char* probePsCode = R"(
			struct PSIn { float4 pos : SV_POSITION; float4 col : COLOR0; };
			float4 main(PSIn input) : SV_Target0 { return float4(0.2, 0.7, 1.0, 1.0); }
		)";
		ComPtr<ID3DBlob> psBlob, psErr;
		assert(SUCCEEDED(D3DCompile(probePsCode, std::strlen(probePsCode), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &psBlob, &psErr)));
		ComPtr<ID3D11PixelShader> ps;
		assert(SUCCEEDED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)));

		std::vector<uint8_t> rdBytes(4 * 272, 0);
		float ten = 10.0f;
		float white[4]{ 1, 1, 1, 1 };
		for (int k = 0; k < 4; ++k) {
			std::memcpy(&rdBytes[kGlobalId * 272 + k * 16], &ten, 4);
			std::memcpy(&rdBytes[kGlobalId * 272 + 64 + k * 16], white, 16);
		}
		ComPtr<ID3D11ShaderResourceView> rdSRV, pointSRV;
		auto rdBuf = CreateStructuredBuffer(device.Get(), 272, 4, rdBytes.data(), false, &rdSRV);
		std::vector<float> dummyPoint(kPoolSlots * 4u, 0.0f);
		auto pointBuf = CreateStructuredBuffer(device.Get(), 16, kPoolSlots, dummyPoint.data(), false, &pointSRV);

		uint32_t drawGeom[4]{ 1u, kTotalEntries, 1u, 0u };
		cbDesc.ByteWidth = 16;
		D3D11_SUBRESOURCE_DATA dgSrd{ drawGeom, 0, 0 };
		ComPtr<ID3D11Buffer> dgCB;
		assert(SUCCEEDED(device->CreateBuffer(&cbDesc, &dgSrd, &dgCB)));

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
		context->VSSetShader(renderVS.Get(), nullptr, 0);
		context->PSSetShader(ps.Get(), nullptr, 0);
		ID3D11Buffer* vsCbs[3]{ nullptr, pfCB.Get(), dgCB.Get() };
		context->VSSetConstantBuffers(0, 3, vsCbs);
		ID3D11ShaderResourceView* vsSrvs[6]{ particleSRV.Get(), sortSlotSRV.Get(), rdSRV.Get(), pointSRV.Get(), crossEmitterSRV.Get(), crossStateSRV.Get() };
		context->VSSetShaderResources(0, 6, vsSrvs);
		context->DrawInstanced(4, kTotalEntries, 0, 0);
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
		assert(px[2] > 0.9f && px[3] > 0.9f);
		context->Unmap(stagingTex.Get(), 0);
	}

	// Assertion 3b: SimulateBatchedCS clears CrossState when particle dies.
	SimulateBatchedCBData killCb{ 1.5f, 1u, {} };
	context->UpdateSubresource(simCB.Get(), 0, nullptr, &killCb, 0, 0);
	clearCS();
	context->CSSetUnorderedAccessViews(0, 4, emitUavs, nullptr);
	context->CSSetShaderResources(0, 3, simSrvs);
	context->CSSetConstantBuffers(0, 1, simCbs);
	context->CSSetShader(simCrossCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	// Next frame after life >= maxLife reclaims particle and clears CrossState.
	clearCS();
	context->CSSetUnorderedAccessViews(0, 4, emitUavs, nullptr);
	context->CSSetShaderResources(0, 3, simSrvs);
	context->CSSetConstantBuffers(0, 1, simCbs);
	context->CSSetShader(simCrossCS.Get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	clearCS();

	auto statesAfterKill = ReadbackStructured<GPUParticlesCross::State>(device.Get(), context.Get(), crossStateBuf.Get(), kCrossSlots);
	assert(statesAfterKill[kAuxBase + 5u].valid == 0u);

	std::printf("UNIFIED_INSTANCE_U2_WARP_PROBE=PASS\n");
	return 0;
}
