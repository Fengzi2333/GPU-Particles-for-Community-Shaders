#include "GPUParticlesBatching.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace GPUParticlesBatch;

struct ParticleData
{
	float position[3];
	float life;
	float velocity[3];
	float maxLife;
	float size;
	float color[3];
	uint32_t emitterIndex;
	float padding[3];
};
static_assert(sizeof(ParticleData) == 64);

struct alignas(16) EmitBatchedCB
{
	uint32_t totalSpawns;
	uint32_t prefixCount;
	uint32_t frameIndex;
	uint32_t padding;
};

struct alignas(16) SimulateBatchedCB
{
	float deltaTime;
	uint32_t activeChunkCount;
	uint32_t padding[2];
};

static void CheckHR(HRESULT hr, const char* what)
{
	if (FAILED(hr)) {
		std::fprintf(stderr, "HRESULT 0x%08X failed at %s\n", static_cast<unsigned>(hr), what);
		std::exit(1);
	}
}

int main()
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL fl{};
	CheckHR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context), "WARP");

	ComPtr<ID3DBlob> emitBlob, simBlob;
	CheckHR(D3DReadFileToBlob(L"EmitBatchedCS.cso", &emitBlob), "EmitBatchedCS.cso");
	CheckHR(D3DReadFileToBlob(L"SimulateBatchedCS.cso", &simBlob), "SimulateBatchedCS.cso");
	ComPtr<ID3D11ComputeShader> emitCS, simCS;
	CheckHR(device->CreateComputeShader(emitBlob->GetBufferPointer(), emitBlob->GetBufferSize(), nullptr, &emitCS), "CreateEmitCS");
	CheckHR(device->CreateComputeShader(simBlob->GetBufferPointer(), simBlob->GetBufferSize(), nullptr, &simCS), "CreateSimCS");

	// 64 heterogeneous analytic instances separated by unallocated 64-slot empty gaps!
	constexpr uint32_t kNumInstances = 64;
	std::vector<InstanceSimData> instances(kNumInstances);
	uint32_t cursor = 0;
	for (uint32_t i = 0; i < kNumInstances; ++i) {
		const uint32_t quota = (i % 8 == 0) ? 256u : 64u;
		auto& inst = instances[i];
		inst.positionAndRadius[0] = static_cast<float>(i * 10);
		inst.positionAndRadius[3] = 5.0f;
		inst.prevPositionAndSpread[0] = inst.positionAndRadius[0];
		inst.prevPositionAndSpread[3] = 0.25f;
		inst.directionAndSpeedMin[2] = 1.0f;
		inst.directionAndSpeedMin[3] = 10.0f;
		inst.gravityAndSpeedMax[2] = -10.0f;
		inst.gravityAndSpeedMax[3] = 20.0f;
		inst.lifeAndShapeBias[0] = 1.0f;
		inst.lifeAndShapeBias[1] = 1.0f;
		inst.lifeAndShapeBias[2] = 0.5f;
		inst.lifeAndShapeBias[3] = 16.0f;
		inst.halfExtentsAndJitter[0] = inst.halfExtentsAndJitter[1] = inst.halfExtentsAndJitter[2] = 4.0f;
		inst.slotParams[0] = cursor;
		inst.slotParams[1] = quota;
		inst.slotParams[2] = i;
		inst.slotParams[3] = i;
		inst.shapeParams[0] = i % 4u; // Cycle Sphere/Box/Cone/Cylinder
		inst.shapeParams[1] = 1u;     // Volume
		inst.shapeParams[2] = 12u + (i % 5u);
		inst.overrides[0] = 1.0f;
		inst.overrides[1] = 1.0f;
		inst.overrides[2] = 1.0f;
		cursor += quota + 64u; // Leave an unallocated 64-slot empty gap after EVERY instance!
	}
	const uint32_t totalPoolSlots = cursor;

	std::vector<EmitPrefixEntry> prefix;
	std::vector<uint32_t> dedicated;
	const uint32_t totalSpawns = BatchFrameBuilder::BuildEmitPrefixTable(instances, prefix, dedicated);
	assert(dedicated.empty());

	std::vector<ActiveSlabChunk> slabs;
	BatchFrameBuilder::BuildActiveSlabTable(instances, slabs);

	std::vector<ParticleData> initParticles(totalPoolSlots);
	std::vector<uint32_t> initDeadList(totalPoolSlots, 0);
	std::vector<uint32_t> initDeadCounts(kNumInstances, 0);
	for (uint32_t i = 0; i < kNumInstances; ++i) {
		initDeadCounts[i] = instances[i].slotParams[1];
		for (uint32_t l = 0; l < instances[i].slotParams[1]; ++l)
			initDeadList[instances[i].slotParams[0] + l] = l;
	}

	auto makeBuf = [&](UINT stride, UINT count, const void* data, bool uavFlag, ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11UnorderedAccessView>& uav, ComPtr<ID3D11Buffer>& stage) {
		D3D11_BUFFER_DESC bd{};
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uavFlag ? D3D11_BIND_UNORDERED_ACCESS : 0);
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = stride;
		bd.ByteWidth = stride * count;
		D3D11_SUBRESOURCE_DATA sd{ data, 0, 0 };
		CheckHR(device->CreateBuffer(&bd, &sd, &buf), "CreateBuffer");

		D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.NumElements = count;
		CheckHR(device->CreateShaderResourceView(buf.Get(), &srvd, &srv), "CreateSRV");

		if (uavFlag) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
			uavd.Format = DXGI_FORMAT_UNKNOWN;
			uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uavd.Buffer.NumElements = count;
			CheckHR(device->CreateUnorderedAccessView(buf.Get(), &uavd, &uav), "CreateUAV");

			bd.Usage = D3D11_USAGE_STAGING;
			bd.BindFlags = 0;
			bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			CheckHR(device->CreateBuffer(&bd, nullptr, &stage), "CreateStaging");
		}
	};

	ComPtr<ID3D11Buffer> pBuf, pStage, dBuf, dStage, cBuf, cStage, iBuf, preBuf, slabBuf;
	ComPtr<ID3D11ShaderResourceView> pSrv, dSrv, cSrv, iSrv, preSrv, slabSrv;
	ComPtr<ID3D11UnorderedAccessView> pUav, dUav, cUav, unusedUav;
	makeBuf(sizeof(ParticleData), totalPoolSlots, initParticles.data(), true, pBuf, pSrv, pUav, pStage);
	makeBuf(sizeof(uint32_t), totalPoolSlots, initDeadList.data(), true, dBuf, dSrv, dUav, dStage);
	makeBuf(sizeof(uint32_t), kNumInstances, initDeadCounts.data(), true, cBuf, cSrv, cUav, cStage);
	makeBuf(sizeof(InstanceSimData), kNumInstances, instances.data(), false, iBuf, iSrv, unusedUav, pStage);
	makeBuf(sizeof(EmitPrefixEntry), static_cast<UINT>(prefix.size()), prefix.data(), false, preBuf, preSrv, unusedUav, pStage);
	makeBuf(sizeof(ActiveSlabChunk), static_cast<UINT>(slabs.size()), slabs.data(), false, slabBuf, slabSrv, unusedUav, pStage);

	auto makeCB = [&](UINT size, const void* data) {
		D3D11_BUFFER_DESC bd{};
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bd.ByteWidth = size;
		D3D11_SUBRESOURCE_DATA sd{ data, 0, 0 };
		ComPtr<ID3D11Buffer> cb;
		CheckHR(device->CreateBuffer(&bd, &sd, &cb), "CreateCB");
		return cb;
	};

	EmitBatchedCB emitCbData{ totalSpawns, static_cast<uint32_t>(prefix.size()), 1u, 0u };
	SimulateBatchedCB simCbData1{ 0.1f, static_cast<uint32_t>(slabs.size()), { 0u, 0u } };
	SimulateBatchedCB simCbData2{ 2.0f, static_cast<uint32_t>(slabs.size()), { 0u, 0u } };
	ComPtr<ID3D11Buffer> emitCB = makeCB(sizeof(EmitBatchedCB), &emitCbData);
	ComPtr<ID3D11Buffer> simCB1 = makeCB(sizeof(SimulateBatchedCB), &simCbData1);
	ComPtr<ID3D11Buffer> simCB2 = makeCB(sizeof(SimulateBatchedCB), &simCbData2);

	// 1. Single EmitBatchedCS dispatch for all 64 instances
	ID3D11UnorderedAccessView* uavs[3] = { pUav.Get(), dUav.Get(), cUav.Get() };
	ID3D11ShaderResourceView* emitSrvs[2] = { iSrv.Get(), preSrv.Get() };
	ID3D11Buffer* emitCbs[1] = { emitCB.Get() };
	context->CSSetShader(emitCS.Get(), nullptr, 0);
	context->CSSetConstantBuffers(0, 1, emitCbs);
	context->CSSetShaderResources(0, 2, emitSrvs);
	context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	context->Dispatch((totalSpawns + 63u) / 64u, 1u, 1u);

	// 2. Single SimulateBatchedCS dispatch (0.1s live flight)
	ID3D11ShaderResourceView* simSrvs[2] = { iSrv.Get(), slabSrv.Get() };
	ID3D11Buffer* simCbs1[1] = { simCB1.Get() };
	context->CSSetShader(simCS.Get(), nullptr, 0);
	context->CSSetConstantBuffers(0, 1, simCbs1);
	context->CSSetShaderResources(0, 2, simSrvs);
	context->Dispatch(static_cast<UINT>(slabs.size()), 1u, 1u);

	context->CopyResource(pStage.Get(), pBuf.Get());
	context->CopyResource(cStage.Get(), cBuf.Get());
	D3D11_MAPPED_SUBRESOURCE mapP{}, mapC{};
	CheckHR(context->Map(pStage.Get(), 0, D3D11_MAP_READ, 0, &mapP), "MapP1");
	CheckHR(context->Map(cStage.Get(), 0, D3D11_MAP_READ, 0, &mapC), "MapC1");
	const auto* outP = static_cast<const ParticleData*>(mapP.pData);
	const auto* outC = static_cast<const uint32_t*>(mapC.pData);

	const ParticleData zeroP{};
	for (uint32_t i = 0; i < kNumInstances; ++i) {
		const uint32_t base = instances[i].slotParams[0];
		const uint32_t quota = instances[i].slotParams[1];
		const uint32_t spawned = instances[i].shapeParams[2];
		assert(outC[i] == quota - spawned);
		uint32_t aliveCount = 0;
		for (uint32_t l = 0; l < quota; ++l) {
			if (outP[base + l].maxLife > 0.0f) {
				++aliveCount;
				assert(outP[base + l].emitterIndex == i);
			}
		}
		assert(aliveCount == spawned);
		// Unallocated 64-slot gap after this instance MUST be 100% untouched zero!
		for (uint32_t g = 0; g < 64u; ++g) {
			assert(std::memcmp(&outP[base + quota + g], &zeroP, sizeof(ParticleData)) == 0);
		}
	}
	context->Unmap(pStage.Get(), 0);
	context->Unmap(cStage.Get(), 0);

	// 3. Second SimulateBatchedCS dispatch advances life past maxLife=1.0s;
	// third dispatch retires expired particles on the next frame (matching SimulateCS.hlsl).
	ID3D11Buffer* simCbs2[1] = { simCB2.Get() };
	context->CSSetConstantBuffers(0, 1, simCbs2);
	context->Dispatch(static_cast<UINT>(slabs.size()), 1u, 1u);
	context->Dispatch(static_cast<UINT>(slabs.size()), 1u, 1u);

	context->CopyResource(cStage.Get(), cBuf.Get());
	CheckHR(context->Map(cStage.Get(), 0, D3D11_MAP_READ, 0, &mapC), "MapC2");
	outC = static_cast<const uint32_t*>(mapC.pData);
	for (uint32_t i = 0; i < kNumInstances; ++i) {
		assert(outC[i] == instances[i].slotParams[1]);
	}

	std::printf("BATCHED_FASTPATH_WARP_PROBE=PASS\n");
	return 0;
}
