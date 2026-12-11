#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include "GPUParticlesBatching.h"
#include "GPUParticlesCross.h"
#include "GPUParticlesMeshConfig.h"
#include "GPUParticlesMeshGpu.h"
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

	struct alignas(16) MeshStateGpu
	{
		float baseOrientation[4]{};
		float rotation[4]{};
		float angularVelocity[3]{};
		uint32_t valid = 0;
	};
	static_assert(sizeof(MeshStateGpu) == 48);

	struct alignas(16) GeometryDescriptor
	{
		uint32_t mode = 0;
		uint32_t triangles = 0;
		uint32_t planes = 1;
		uint32_t valid = 1;
	};
	static_assert(sizeof(GeometryDescriptor) == 16);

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

	struct alignas(16) BridgeConstants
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
	static_assert(sizeof(BridgeConstants) == 64);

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
		desc.StructureByteStride = elemSize;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		D3D11_SUBRESOURCE_DATA init{};
		init.pSysMem = initData;
		ComPtr<ID3D11Buffer> buf;
		assert(SUCCEEDED(device->CreateBuffer(&desc, initData ? &init : nullptr, &buf)));
		if (srvOut) {
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_UNKNOWN;
			srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			srv.Buffer.NumElements = count;
			assert(SUCCEEDED(device->CreateShaderResourceView(buf.Get(), &srv, &(*srvOut))));
		}
		if (uavOut && uav) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
			uavDesc.Format = DXGI_FORMAT_UNKNOWN;
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uavDesc.Buffer.NumElements = count;
			assert(SUCCEEDED(device->CreateUnorderedAccessView(buf.Get(), &uavDesc, &(*uavOut))));
		}
		return buf;
	}

	ComPtr<ID3D11Buffer> CreateRawBuffer(ID3D11Device* device, uint32_t bytes, bool uav, ComPtr<ID3D11UnorderedAccessView>* uavOut = nullptr, const void* initBytes = nullptr)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = bytes;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		std::vector<uint8_t> zeros(bytes, 0);
		D3D11_SUBRESOURCE_DATA init{ initBytes ? initBytes : zeros.data(), 0, 0 };
		ComPtr<ID3D11Buffer> buf;
		assert(SUCCEEDED(device->CreateBuffer(&desc, &init, &buf)));
		if (uavOut && uav) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
			uavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uavDesc.Buffer.NumElements = bytes / 4u;
			uavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
			assert(SUCCEEDED(device->CreateUnorderedAccessView(buf.Get(), &uavDesc, &(*uavOut))));
		}
		return buf;
	}

	ComPtr<ID3D11Buffer> CreateCB(ID3D11Device* device, uint32_t bytes, const void* initData)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = bytes;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA init{};
		init.pSysMem = initData;
		ComPtr<ID3D11Buffer> buf;
		assert(SUCCEEDED(device->CreateBuffer(&desc, initData ? &init : nullptr, &buf)));
		return buf;
	}

	template <typename T>
	std::vector<T> ReadbackStructured(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Buffer* src, uint32_t count)
	{
		D3D11_BUFFER_DESC desc{};
		src->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.MiscFlags = 0;
		ComPtr<ID3D11Buffer> staging;
		assert(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &staging)));
		ctx->CopyResource(staging.Get(), src);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		assert(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
		std::vector<T> out(count);
		std::memcpy(out.data(), mapped.pData, sizeof(T) * count);
		ctx->Unmap(staging.Get(), 0);
		return out;
	}
}

int wmain(int argc, wchar_t** argv)
{
	assert(argc >= 3);
	const std::filesystem::path gpRoot = argv[1];
	const std::filesystem::path pkgRoot = argv[2];
	const std::filesystem::path gpShaders = gpRoot / "GPUParticles";

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> ctx;
	D3D_FEATURE_LEVEL fl{};
	assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &ctx)));

	IncludeHandler include(gpRoot, pkgRoot);
	const D3D_SHADER_MACRO meshMacros[] = { { "GPUPARTICLES_MESH", "1" }, { nullptr, nullptr } };
	const D3D_SHADER_MACRO batchedSortMacros[] = { { "GPUPARTICLES_BATCHED_SORT", "1" }, { nullptr, nullptr } };

	ComPtr<ID3D11ComputeShader> emitMeshCS, simMeshCS, sortBuildCS, triCountCS;
	{
		auto b = CompileShaderFile(gpShaders / "EmitBatchedCS.hlsl", "cs_5_0", include, meshMacros);
		assert(SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &emitMeshCS)));
	}
	{
		auto b = CompileShaderFile(gpShaders / "SimulateBatchedCS.hlsl", "cs_5_0", include, meshMacros);
		assert(SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &simMeshCS)));
	}
	{
		auto b = CompileShaderFile(gpShaders / "SortBuildCS.hlsl", "cs_5_0", include, batchedSortMacros);
		assert(SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &sortBuildCS)));
	}
	{
		auto b = CompileShaderFile(gpShaders / "MeshTriangleCountCS.hlsl", "cs_5_0", include, nullptr);
		assert(SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &triCountCS)));
	}

	// Layout:
	// - Main pool: 128 slots ([0..63] = dynamic billboard id=1, [64..127] = dynamic mesh id=2)
	// - MeshState sidecar arena: 64 slots at base=16
	constexpr uint32_t kTotalSlots = 128u;
	constexpr uint32_t kMeshAuxBase = 16u;
	constexpr uint32_t kMeshStateTotal = 128u;
	constexpr uint32_t kEmitterRows = 4u;

	std::vector<ParticleData> initParticles(kTotalSlots);
	// Pre-populate 1 live billboard at slot 0 (emitterIndex=1)
	initParticles[0].position[0] = 5.0f;
	initParticles[0].maxLife = 2.0f;
	initParticles[0].life = 0.2f;
	initParticles[0].emitterIndex = 1u;

	std::vector<uint32_t> initDeadList(kTotalSlots, 0u);
	for (uint32_t i = 0; i < 64u; ++i)
		initDeadList[64u + i] = 63u - i; // Mesh slab [64..127]
	std::vector<uint32_t> initDeadCounts = { 0u, 64u, 0u, 0u };
	std::vector<MeshStateGpu> initMeshStates(kMeshStateTotal);

	ComPtr<ID3D11ShaderResourceView> particleSRV, meshMetaSRV;
	ComPtr<ID3D11UnorderedAccessView> particleUAV, deadListUAV, deadCountUAV, meshStateUAV;
	auto particleBuf = CreateStructuredBuffer(device.Get(), sizeof(ParticleData), kTotalSlots, initParticles.data(), true, &particleSRV, &particleUAV);
	auto deadListBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), kTotalSlots, initDeadList.data(), true, nullptr, &deadListUAV);
	auto deadCountBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), 4u, initDeadCounts.data(), true, nullptr, &deadCountUAV);
	auto meshStateBuf = CreateStructuredBuffer(device.Get(), sizeof(MeshStateGpu), kMeshStateTotal, initMeshStates.data(), true, nullptr, &meshStateUAV);

	// InstanceSimData for dynamic mesh at instanceSlot=1, globalInstanceId=2
	std::vector<GPUParticlesBatch::InstanceSimData> simData(2);
	{
		auto& ms = simData[1];
		ms.positionAndRadius[0] = 10.0f;
		ms.positionAndRadius[3] = 1.0f;
		ms.prevPositionAndSpread[0] = 10.0f;
		ms.directionAndSpeedMin[2] = 1.0f;
		ms.directionAndSpeedMin[3] = 5.0f;
		ms.gravityAndSpeedMax[3] = 5.0f;
		ms.lifeAndShapeBias[0] = 1.0f;
		ms.lifeAndShapeBias[1] = 1.0f;
		ms.slotParams[0] = 64u;
		ms.slotParams[1] = 64u;
		ms.slotParams[2] = 1u;
		ms.slotParams[3] = 1u;
		ms.shapeParams[0] = 0u;
		ms.shapeParams[2] = 4u; // spawn 4 mesh particles
		ms.shapeParams[3] = 2u; // globalInstanceId = 2
		ms.overrides[0] = 1.0f;
		ms.overrides[1] = 1.0f;
		ms.overrides[2] = 1.0f;
	}
	ComPtr<ID3D11ShaderResourceView> simDataSRV;
	auto simDataBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::InstanceSimData), 2u, simData.data(), false, &simDataSRV);

	std::vector<GPUParticlesBatch::EmitPrefixEntry> prefixEntries = { { 4u, 0u, 1u, 4u } };
	ComPtr<ID3D11ShaderResourceView> prefixSRV;
	auto prefixBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::EmitPrefixEntry), 1u, prefixEntries.data(), false, &prefixSRV);

	std::vector<GPUParticlesBatch::ActiveSlabChunk> activeSlabs = { { 64u, 1u } };
	ComPtr<ID3D11ShaderResourceView> activeSlabsSRV;
	auto activeSlabsBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::ActiveSlabChunk), 1u, activeSlabs.data(), false, &activeSlabsSRV);

	// MeshEmitters[2]
	std::vector<GPUParticlesMesh::EmitterGpu> meshEmitters(kEmitterRows);
	{
		GPUParticlesMesh::Config cfg{};
		cfg.valid = true;
		cfg.angularDegreesMin = { 0.0f, 0.0f, 180.0f };
		cfg.angularDegreesMax = { 0.0f, 0.0f, 180.0f };
		meshEmitters[2] = GPUParticlesMesh::BuildEmitterGpu(cfg, GPUParticlesCross::Quaternion{ 0, 0, 0, 1 },
			kMeshAuxBase, 64u, 64u, 2u, 1ull, 1u, 1u);
	}
	auto meshMetaBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesMesh::EmitterGpu), kEmitterRows, meshEmitters.data(), false, &meshMetaSRV);

	GPUParticlesMesh::UInt4 pubData{ 1u, 0u, 1u, 1u };
	auto pubCB = CreateCB(device.Get(), sizeof(GPUParticlesMesh::UInt4), &pubData);

	EmitBatchedCBData emitCb{ 4u, 1u, 1u, 0u };
	auto emitCB = CreateCB(device.Get(), sizeof(EmitBatchedCBData), &emitCb);

	// 1. Dispatch EmitBatchedCS (GPUPARTICLES_MESH=1)
	{
		ID3D11UnorderedAccessView* uavs[4] = { particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get(), meshStateUAV.Get() };
		ID3D11ShaderResourceView* srvs[3] = { simDataSRV.Get(), prefixSRV.Get(), meshMetaSRV.Get() };
		ID3D11Buffer* cbs[4] = { emitCB.Get(), nullptr, nullptr, pubCB.Get() };
		ctx->CSSetShader(emitMeshCS.Get(), nullptr, 0);
		ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		ctx->CSSetShaderResources(0, 3, srvs);
		ctx->CSSetConstantBuffers(0, 4, cbs);
		ctx->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[4]{};
		ID3D11ShaderResourceView* nullSrvs[3]{};
		ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 3, nullSrvs);
	}

	auto statesAfterEmit = ReadbackStructured<MeshStateGpu>(device.Get(), ctx.Get(), meshStateBuf.Get(), kMeshStateTotal);
	uint32_t validAfterEmit = 0;
	for (uint32_t i = kMeshAuxBase; i < kMeshAuxBase + 4u; ++i) {
		if ((statesAfterEmit[i].valid & 1u) != 0u) {
			++validAfterEmit;
			const float qLen = std::sqrt(
				statesAfterEmit[i].rotation[0] * statesAfterEmit[i].rotation[0] +
				statesAfterEmit[i].rotation[1] * statesAfterEmit[i].rotation[1] +
				statesAfterEmit[i].rotation[2] * statesAfterEmit[i].rotation[2] +
				statesAfterEmit[i].rotation[3] * statesAfterEmit[i].rotation[3]);
			assert(std::abs(qLen - 1.0f) < 1e-3f);
		}
	}
	assert(validAfterEmit == 4u);

	// 2. Dispatch SimulateBatchedCS (GPUPARTICLES_MESH=1) for dt=0.1s -> rotation must advance
	SimulateBatchedCBData simCb{ 0.1f, 1u, { 0u, 0u } };
	auto simCB = CreateCB(device.Get(), sizeof(SimulateBatchedCBData), &simCb);
	{
		ID3D11UnorderedAccessView* uavs[4] = { particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get(), meshStateUAV.Get() };
		ID3D11ShaderResourceView* srvs[3] = { simDataSRV.Get(), activeSlabsSRV.Get(), meshMetaSRV.Get() };
		ID3D11Buffer* cbs[4] = { simCB.Get(), nullptr, nullptr, pubCB.Get() };
		ctx->CSSetShader(simMeshCS.Get(), nullptr, 0);
		ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		ctx->CSSetShaderResources(0, 3, srvs);
		ctx->CSSetConstantBuffers(0, 4, cbs);
		ctx->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[4]{};
		ID3D11ShaderResourceView* nullSrvs[3]{};
		ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 3, nullSrvs);
	}

	auto statesAfterSim = ReadbackStructured<MeshStateGpu>(device.Get(), ctx.Get(), meshStateBuf.Get(), kMeshStateTotal);
	assert(std::abs(statesAfterSim[kMeshAuxBase].rotation[2] - statesAfterEmit[kMeshAuxBase].rotation[2]) > 1e-3f);

	// 3. Test SortBuildCS (GPUPARTICLES_BATCHED_SORT=1) + MeshTriangleCountCS on mixed Billboard (id=1) + Mesh (id=2, 12 tris)
	std::vector<GPUParticlesBatch::SortWorkSpan> spans(2);
	spans[0].entryStart = 0u;
	spans[0].entryEnd = 1u;
	spans[0].slotBase = 0u;
	spans[0].maxParticles = 1u;
	spans[1].entryStart = 1u;
	spans[1].entryEnd = 5u;
	spans[1].slotBase = 64u;
	spans[1].maxParticles = 4u;

	ComPtr<ID3D11ShaderResourceView> spansSRV, sortedIndicesSRV, descSRV;
	ComPtr<ID3D11UnorderedAccessView> sortKeysUAV, sortIndicesUAV, triCountsUAV, bridgeStatusUAV;
	auto spansBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::SortWorkSpan), 2u, spans.data(), false, &spansSRV);
	auto sortKeysBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), 8u, nullptr, true, nullptr, &sortKeysUAV);
	auto sortIndicesBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), 8u, nullptr, true, &sortedIndicesSRV, &sortIndicesUAV);

	PerFrameData pf{};
	auto pfCB = CreateCB(device.Get(), sizeof(PerFrameData), &pf);
	SortBatchedCBData sortCb{ 2u, 5u, 128u, 0u };
	auto sortCB = CreateCB(device.Get(), sizeof(SortBatchedCBData), &sortCb);

	{
		ID3D11ShaderResourceView* srvs[2] = { particleSRV.Get(), spansSRV.Get() };
		ID3D11UnorderedAccessView* uavs[2] = { sortIndicesUAV.Get(), sortKeysUAV.Get() };
		ID3D11Buffer* cbs[3] = { nullptr, pfCB.Get(), sortCB.Get() };
		ctx->CSSetShader(sortBuildCS.Get(), nullptr, 0);
		ctx->CSSetShaderResources(0, 2, srvs);
		ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
		ctx->CSSetConstantBuffers(0, 3, cbs);
		ctx->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[2]{};
		ID3D11ShaderResourceView* nullSrvs[2]{};
		ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 2, nullSrvs);
	}

	std::vector<GeometryDescriptor> descriptors(kEmitterRows);
	descriptors[1] = { 0u, 0u, 1u, 1u };   // Billboard -> 2 tris
	descriptors[2] = { 4u, 12u, 1u, 1u };  // Mesh -> 12 tris
	auto descBuf = CreateStructuredBuffer(device.Get(), sizeof(GeometryDescriptor), kEmitterRows, descriptors.data(), false, &descSRV);
	auto triCountsBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), 5u, nullptr, true, nullptr, &triCountsUAV);
	const uint32_t initBridgeStatus[4] = { 0u, 1u, 0u, 1u };
	auto bridgeStatusBuf = CreateRawBuffer(device.Get(), 16u, true, &bridgeStatusUAV, initBridgeStatus);

	BridgeConstants bc{};
	bc.entryCount = 5u;
	bc.particleCount = kTotalSlots;
	bc.descriptorCount = kEmitterRows;
	bc.outputCapacity = 64u;
	bc.triangleLimit = 64u;
	auto bridgeCB = CreateCB(device.Get(), sizeof(BridgeConstants), &bc);

	{
		ID3D11ShaderResourceView* srvs[3] = { sortedIndicesSRV.Get(), particleSRV.Get(), descSRV.Get() };
		ID3D11UnorderedAccessView* uavs[4] = { triCountsUAV.Get(), nullptr, nullptr, bridgeStatusUAV.Get() };
		ID3D11Buffer* cbs[1] = { bridgeCB.Get() };
		ctx->CSSetShader(triCountCS.Get(), nullptr, 0);
		ctx->CSSetShaderResources(0, 3, srvs);
		ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		ctx->CSSetConstantBuffers(0, 1, cbs);
		ctx->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[4]{};
		ID3D11ShaderResourceView* nullSrvs[3]{};
		ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 3, nullSrvs);
	}

	auto triCounts = ReadbackStructured<uint32_t>(device.Get(), ctx.Get(), triCountsBuf.Get(), 5u);
	assert(triCounts[0] == 2u);
	for (uint32_t i = 1; i < 5u; ++i)
		assert(triCounts[i] == 12u);

	// 4. Advance SimulateBatchedCS past maxLife (dt=1.5s), then 1 more tick to reap dead slots -> MeshState cleared & main slots recycled
	simCb.deltaTime = 1.5f;
	ctx->UpdateSubresource(simCB.Get(), 0, nullptr, &simCb, 0, 0);
	for (int tick = 0; tick < 2; ++tick) {
		ID3D11UnorderedAccessView* uavs[4] = { particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get(), meshStateUAV.Get() };
		ID3D11ShaderResourceView* srvs[3] = { simDataSRV.Get(), activeSlabsSRV.Get(), meshMetaSRV.Get() };
		ID3D11Buffer* cbs[4] = { simCB.Get(), nullptr, nullptr, pubCB.Get() };
		ctx->CSSetShader(simMeshCS.Get(), nullptr, 0);
		ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		ctx->CSSetShaderResources(0, 3, srvs);
		ctx->CSSetConstantBuffers(0, 4, cbs);
		ctx->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[4]{};
		ID3D11ShaderResourceView* nullSrvs[3]{};
		ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 3, nullSrvs);
	}

	auto statesAfterDeath = ReadbackStructured<MeshStateGpu>(device.Get(), ctx.Get(), meshStateBuf.Get(), kMeshStateTotal);
	for (uint32_t i = kMeshAuxBase; i < kMeshAuxBase + 4u; ++i)
		assert(statesAfterDeath[i].valid == 0u);
	auto deadCountsAfter = ReadbackStructured<uint32_t>(device.Get(), ctx.Get(), deadCountBuf.Get(), 4u);
	assert(deadCountsAfter[1] == 64u);

	std::printf("UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS\n");
	return 0;
}
