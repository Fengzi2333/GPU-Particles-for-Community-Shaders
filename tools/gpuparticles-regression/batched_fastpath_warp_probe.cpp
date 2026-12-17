#include "GPUParticlesBatching.h"
#include "GPUParticlesContactCore.h"
#include "GPUParticlesNativeInputsCore.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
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

using SimulateBatchedCB = GPUParticlesBatch::SimulateBatchedCBData;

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
	SimulateBatchedCB simCbData1{ 0.1f, static_cast<uint32_t>(slabs.size()), 0u, 0.0f };
	SimulateBatchedCB simCbData2{ 2.0f, static_cast<uint32_t>(slabs.size()), 0u, 0.0f };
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
	context->Unmap(cStage.Get(), 0);

	// 4. Dual-backend Curl Noise parity & negative AxialAccel clamp-to-zero checks
	{
		std::vector<ParticleData> testParticles(128);
		testParticles[0].position[0] = -12345.6f;
		testParticles[0].position[1] = 67890.1f;
		testParticles[0].position[2] = 345.2f;
		testParticles[0].velocity[0] = 0.0f;
		testParticles[0].velocity[1] = 0.0f;
		testParticles[0].velocity[2] = 0.0f;
		testParticles[0].life = 0.0f;
		testParticles[0].maxLife = 5.0f;
		testParticles[0].emitterIndex = 0u;

		testParticles[64].position[0] = 10.0f;
		testParticles[64].position[1] = 20.0f;
		testParticles[64].position[2] = 30.0f;
		testParticles[64].velocity[0] = 10.0f;
		testParticles[64].velocity[1] = 0.0f;
		testParticles[64].velocity[2] = 0.0f;
		testParticles[64].life = 0.0f;
		testParticles[64].maxLife = 5.0f;
		testParticles[64].emitterIndex = 1u;

		std::vector<InstanceSimData> testInst(2);
		testInst[0].slotParams[0] = 0u;
		testInst[0].slotParams[1] = 64u;
		testInst[0].slotParams[2] = 0u;
		testInst[0].slotParams[3] = 0u;
		testInst[0].overrides[2] = 1.0f;
		testInst[0].forceParams[0] = 0.0f;
		testInst[0].forceParams[1] = 0.0f;
		testInst[0].forceParams[2] = 100.0f; // turbulenceStrength
		testInst[0].forceParams[3] = 0.03f;  // turbulenceFreq

		testInst[1].slotParams[0] = 64u;
		testInst[1].slotParams[1] = 64u;
		testInst[1].slotParams[2] = 1u;
		testInst[1].slotParams[3] = 1u;
		testInst[1].overrides[2] = 1.0f;
		testInst[1].forceParams[0] = 0.0f;
		testInst[1].forceParams[1] = -500.0f; // negative axialAccel brake
		testInst[1].forceParams[2] = 0.0f;
		testInst[1].forceParams[3] = 0.0f;

		std::vector<ActiveSlabChunk> testSlabs = { { 0u, 0u }, { 64u, 1u } };
		ComPtr<ID3D11Buffer> tpBuf, tpStage, tiBuf, tsBuf;
		ComPtr<ID3D11ShaderResourceView> tpSrv, tiSrv, tsSrv;
		ComPtr<ID3D11UnorderedAccessView> tpUav, tUnusedUav;
		makeBuf(sizeof(ParticleData), 128u, testParticles.data(), true, tpBuf, tpSrv, tpUav, tpStage);
		makeBuf(sizeof(InstanceSimData), 2u, testInst.data(), false, tiBuf, tiSrv, tUnusedUav, pStage);
		makeBuf(sizeof(ActiveSlabChunk), 2u, testSlabs.data(), false, tsBuf, tsSrv, tUnusedUav, pStage);

		SimulateBatchedCB testSimCb{ 0.1f, 2u, 0u, 12.5f };
		ComPtr<ID3D11Buffer> tSimCB = makeCB(sizeof(SimulateBatchedCB), &testSimCb);
		ID3D11UnorderedAccessView* tUavs[3] = { tpUav.Get(), dUav.Get(), cUav.Get() };
		ID3D11ShaderResourceView* tSrvs[2] = { tiSrv.Get(), tsSrv.Get() };
		ID3D11Buffer* tCbs[1] = { tSimCB.Get() };
		context->CSSetShader(simCS.Get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, tCbs);
		context->CSSetShaderResources(0, 2, tSrvs);
		context->CSSetUnorderedAccessViews(0, 3, tUavs, nullptr);
		context->Dispatch(2u, 1u, 1u);

		context->CopyResource(tpStage.Get(), tpBuf.Get());
		D3D11_MAPPED_SUBRESOURCE mapTP{};
		CheckHR(context->Map(tpStage.Get(), 0, D3D11_MAP_READ, 0, &mapTP), "MapTP");
		const auto* outTP = static_cast<const ParticleData*>(mapTP.pData);

		const GPUParticlesContact::Vec3 expectedCurl = GPUParticlesContact::detail::CurlNoise3D(
			{ -12345.6f * 0.03f, 67890.1f * 0.03f, 345.2f * 0.03f }, 12.5f);
		const float expVx = expectedCurl.x * 100.0f * 0.1f;
		const float expVy = expectedCurl.y * 100.0f * 0.1f;
		const float expVz = expectedCurl.z * 100.0f * 0.1f;
		assert(std::fabs(outTP[0].velocity[0] - expVx) < 1e-3f);
		assert(std::fabs(outTP[0].velocity[1] - expVy) < 1e-3f);
		assert(std::fabs(outTP[0].velocity[2] - expVz) < 1e-3f);

		assert(std::fabs(outTP[64].velocity[0]) < 1e-6f);
		assert(std::fabs(outTP[64].velocity[1]) < 1e-6f);
		assert(std::fabs(outTP[64].velocity[2]) < 1e-6f);
		context->Unmap(tpStage.Get(), 0);
	}

	// 5. P3 Local SimulationSpace: SimulateBatchedCS (t4 -> LocalAtlasBoundsU32) & SortBuildBatchedCS (t2 -> world distance bin)
	{
		ComPtr<ID3DBlob> sortBlob;
		CheckHR(D3DReadFileToBlob(L"SortBuildBatchedCS.cso", &sortBlob), "SortBuildBatchedCS.cso");
		ComPtr<ID3D11ComputeShader> sortCS;
		CheckHR(device->CreateComputeShader(sortBlob->GetBufferPointer(), sortBlob->GetBufferSize(), nullptr, &sortCS), "CreateSortBuildBatchedCS");

		std::vector<ParticleData> localParticles(64);
		localParticles[0].position[0] = 10.0f;
		localParticles[0].position[1] = 0.0f;
		localParticles[0].position[2] = 0.0f;
		localParticles[0].life = 0.5f;
		localParticles[0].maxLife = 5.0f;
		localParticles[0].size = 2.0f;
		localParticles[0].emitterIndex = 0u;

		std::vector<InstanceSimData> localInst(1);
		localInst[0].slotParams[0] = 0u;
		localInst[0].slotParams[1] = 64u;
		localInst[0].slotParams[2] = 0u;
		localInst[0].slotParams[3] = 0u;
		localInst[0].overrides[2] = 1.0f;

		std::vector<ActiveSlabChunk> localSlabs = { { 0u, 0u } };
		std::vector<uint32_t> atlasMap = { 1u };
		std::vector<uint32_t> atlasBounds(6, 0xFFFFFFFFu);

		// curPos = (1000, 2000, 3000, 1.0), curRot = +90 deg around Z => (10, 0, 0) -> (1000, 2010, 3000)
		std::vector<InstancePoseEntry> poses(1);
		poses[0].curPos[0] = 1000.0f;
		poses[0].curPos[1] = 2000.0f;
		poses[0].curPos[2] = 3000.0f;
		poses[0].curPos[3] = 1.0f;
		poses[0].curRot[2] = 0.70710678f;
		poses[0].curRot[3] = 0.70710678f;

		ComPtr<ID3D11Buffer> lpBuf, liBuf, lsBuf, mapBuf, boundsBuf, boundsStage, poseBuf;
		ComPtr<ID3D11ShaderResourceView> lpSrv, liSrv, lsSrv, mapSrv, poseSrv, lUnusedSrv;
		ComPtr<ID3D11UnorderedAccessView> lpUav, boundsUav, lUnusedUav;
		makeBuf(sizeof(ParticleData), 64u, localParticles.data(), true, lpBuf, lpSrv, lpUav, pStage);
		makeBuf(sizeof(InstanceSimData), 1u, localInst.data(), false, liBuf, liSrv, lUnusedUav, pStage);
		makeBuf(sizeof(ActiveSlabChunk), 1u, localSlabs.data(), false, lsBuf, lsSrv, lUnusedUav, pStage);
		makeBuf(sizeof(uint32_t), 1u, atlasMap.data(), false, mapBuf, mapSrv, lUnusedUav, pStage);
		makeBuf(sizeof(uint32_t), 6u, atlasBounds.data(), true, boundsBuf, lUnusedSrv, boundsUav, boundsStage);
		makeBuf(sizeof(InstancePoseEntry), 1u, poses.data(), false, poseBuf, poseSrv, lUnusedUav, pStage);

		SimulateBatchedCB localSimCb{ 0.01f, 1u, 1u, 0.0f };
		ComPtr<ID3D11Buffer> lSimCB = makeCB(sizeof(SimulateBatchedCB), &localSimCb);
		ID3D11UnorderedAccessView* lUavs[5] = { lpUav.Get(), dUav.Get(), cUav.Get(), nullptr, boundsUav.Get() };
		ID3D11ShaderResourceView* lSrvs[5] = { liSrv.Get(), lsSrv.Get(), nullptr, mapSrv.Get(), poseSrv.Get() };
		ID3D11Buffer* lCbs[1] = { lSimCB.Get() };
		context->CSSetShader(simCS.Get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, lCbs);
		context->CSSetShaderResources(0, 5, lSrvs);
		context->CSSetUnorderedAccessViews(0, 5, lUavs, nullptr);
		context->Dispatch(1u, 1u, 1u);

		ID3D11UnorderedAccessView* nullUavs5[5]{};
		ID3D11ShaderResourceView* nullSrvs5[5]{};
		context->CSSetUnorderedAccessViews(0, 5, nullUavs5, nullptr);
		context->CSSetShaderResources(0, 5, nullSrvs5);

		context->CopyResource(boundsStage.Get(), boundsBuf.Get());
		D3D11_MAPPED_SUBRESOURCE mapB{};
		CheckHR(context->Map(boundsStage.Get(), 0, D3D11_MAP_READ, 0, &mapB), "MapBounds");
		const auto* rawBounds = static_cast<const uint32_t*>(mapB.pData);
		auto decodeOrdered = [](uint32_t u) {
			uint32_t mask = (u & 0x80000000u) ? 0x80000000u : 0xFFFFFFFFu;
			uint32_t raw = u ^ mask;
			float f = 0.0f;
			std::memcpy(&f, &raw, sizeof(float));
			return f;
		};
		const float minX = decodeOrdered(rawBounds[0]);
		const float minY = decodeOrdered(rawBounds[1]);
		const float minZ = decodeOrdered(rawBounds[2]);
		const float maxX = decodeOrdered(~rawBounds[3]);
		const float maxY = decodeOrdered(~rawBounds[4]);
		const float maxZ = decodeOrdered(~rawBounds[5]);
		context->Unmap(boundsStage.Get(), 0);
		assert(std::fabs(minX - 998.0f) < 1e-2f && std::fabs(maxX - 1002.0f) < 1e-2f);
		assert(std::fabs(minY - 2008.0f) < 1e-2f && std::fabs(maxY - 2012.0f) < 1e-2f);
		assert(std::fabs(minZ - 2998.0f) < 1e-2f && std::fabs(maxZ - 3002.0f) < 1e-2f);

		// Verify SortBuildBatchedCS lifts particle.position to world space (1000, 2010, 3000)
		struct alignas(16) SortBatchedCB { uint32_t spanCount; uint32_t totalEntries; uint32_t maxPrimitives; uint32_t pad; };
		struct alignas(16) PerFrameCB {
			float deltaTimeAndTime[2]; uint32_t frameIndex; uint32_t flags;
			float cameraPosAdjust[4]; float debugParticlePos[4];
			float cameraView[16]; float cameraProj[16]; float cameraViewProj[16]; float cameraViewInv[16];
		};
		static_assert(sizeof(PerFrameCB) == 304);

		SortWorkSpan span{};
		span.entryStart = 0u;
		span.entryEnd = 1u;
		span.slotBase = 0u;
		span.maxParticles = 64u;
		SortBatchedCB sortCbData{ 1u, 1u, 1024u, 0u };
		PerFrameCB pfData{};
		pfData.cameraPosAdjust[0] = 1000.0f;
		pfData.cameraPosAdjust[1] = 2010.0f;
		pfData.cameraPosAdjust[2] = 3001.0f;

		ComPtr<ID3D11Buffer> spanBuf, slotBuf, keyBuf, keyStage;
		ComPtr<ID3D11ShaderResourceView> spanSrv;
		ComPtr<ID3D11UnorderedAccessView> slotUav, keyUav;
		uint32_t zeroInit = 0xFFFFFFFFu;
		makeBuf(sizeof(SortWorkSpan), 1u, &span, false, spanBuf, spanSrv, lUnusedUav, pStage);
		makeBuf(sizeof(uint32_t), 1u, &zeroInit, true, slotBuf, lUnusedSrv, slotUav, pStage);
		makeBuf(sizeof(uint32_t), 1u, &zeroInit, true, keyBuf, lUnusedSrv, keyUav, keyStage);
		ComPtr<ID3D11Buffer> sbCB = makeCB(sizeof(SortBatchedCB), &sortCbData);
		ComPtr<ID3D11Buffer> pfCB = makeCB(sizeof(PerFrameCB), &pfData);

		ID3D11UnorderedAccessView* sUavs[2] = { slotUav.Get(), keyUav.Get() };
		ID3D11ShaderResourceView* sSrvs[3] = { lpSrv.Get(), spanSrv.Get(), poseSrv.Get() };
		ID3D11Buffer* sCbs[3] = { nullptr, pfCB.Get(), sbCB.Get() };
		context->CSSetShader(sortCS.Get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 3, sCbs);
		context->CSSetShaderResources(0, 3, sSrvs);
		context->CSSetUnorderedAccessViews(0, 2, sUavs, nullptr);
		context->Dispatch(1u, 1u, 1u);

		context->CopyResource(keyStage.Get(), keyBuf.Get());
		D3D11_MAPPED_SUBRESOURCE mapK{};
		CheckHR(context->Map(keyStage.Get(), 0, D3D11_MAP_READ, 0, &mapK), "MapKey");
		const uint32_t sortBin = *static_cast<const uint32_t*>(mapK.pData);
		context->Unmap(keyStage.Get(), 0);
		assert(std::abs(static_cast<int>(sortBin) - 16511) <= 1);
	}

	// 6. Tiered Collision: GPUParticlesContact::Parse + DepthCollisionPrepareCS + SimulateBatchedCS GPU Depth Bounce / Kill / Thickness
	{
		const auto cfgDepth = GPUParticlesContact::Parse("Bounce", "0.5", "0.1", "Depth", "48.0");
		assert(cfgDepth.has_value() && cfgDepth->IsDepth() && !cfgDepth->IsNativePick() && std::fabs(cfgDepth->thickness - 48.0f) < 1e-4f);
		const auto cfgDefault = GPUParticlesContact::Parse("Bounce", nullptr, nullptr, nullptr, nullptr);
		assert(cfgDefault.has_value() && cfgDefault->IsNativePick() && !cfgDefault->IsDepth());
		assert(!GPUParticlesContact::Parse("Bounce", nullptr, nullptr, "InvalidBackend", nullptr).has_value());
		assert(!GPUParticlesContact::Parse("Bounce", nullptr, nullptr, "Depth", "-5.0").has_value());

		ComPtr<ID3DBlob> prepBlob;
		CheckHR(D3DReadFileToBlob(L"DepthCollisionPrepareCS.cso", &prepBlob), "DepthCollisionPrepareCS.cso");
		ComPtr<ID3D11ComputeShader> prepCS;
		CheckHR(device->CreateComputeShader(prepBlob->GetBufferPointer(), prepBlob->GetBufferSize(), nullptr, &prepCS), "CreateDepthPrepCS");

		// 16x16 raw depth -> 8x8 half-res linear depth. near=1.0, far=1000.0
		auto rawNdcZ = [](float z) { return (1000.0f * (z - 1.0f)) / (z * 999.0f); };
		std::vector<float> rawDepth(16u * 16u, rawNdcZ(100.0f));
		// Thin foreground pillar at half-res px (2,2) -> full-res (4..5, 4..5) at z=20
		for (uint32_t y = 4u; y < 6u; ++y)
			for (uint32_t x = 4u; x < 6u; ++x)
				rawDepth[y * 16u + x] = rawNdcZ(20.0f);

		D3D11_TEXTURE2D_DESC rtd{};
		rtd.Width = 16u; rtd.Height = 16u; rtd.MipLevels = 1u; rtd.ArraySize = 1u;
		rtd.Format = DXGI_FORMAT_R32_FLOAT; rtd.SampleDesc.Count = 1u;
		rtd.Usage = D3D11_USAGE_DEFAULT; rtd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA rsd{ rawDepth.data(), 16u * sizeof(float), 0u };
		ComPtr<ID3D11Texture2D> rawTex;
		ComPtr<ID3D11ShaderResourceView> rawSrv;
		CheckHR(device->CreateTexture2D(&rtd, &rsd, &rawTex), "CreateRawDepthTex");
		CheckHR(device->CreateShaderResourceView(rawTex.Get(), nullptr, &rawSrv), "CreateRawDepthSrv");

		D3D11_TEXTURE2D_DESC ltd{};
		ltd.Width = 8u; ltd.Height = 8u; ltd.MipLevels = 1u; ltd.ArraySize = 1u;
		ltd.Format = DXGI_FORMAT_R32_FLOAT; ltd.SampleDesc.Count = 1u;
		ltd.Usage = D3D11_USAGE_DEFAULT; ltd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		ComPtr<ID3D11Texture2D> linTex;
		ComPtr<ID3D11ShaderResourceView> linSrv;
		ComPtr<ID3D11UnorderedAccessView> linUav;
		CheckHR(device->CreateTexture2D(&ltd, nullptr, &linTex), "CreateLinDepthTex");
		CheckHR(device->CreateShaderResourceView(linTex.Get(), nullptr, &linSrv), "CreateLinDepthSrv");
		CheckHR(device->CreateUnorderedAccessView(linTex.Get(), nullptr, &linUav), "CreateLinDepthUav");

		struct alignas(16) DepthPrepCB { float camData[4]; float vp[4]; uint32_t sizes[4]; };
		DepthPrepCB dpCb{ { 1000.0f, 0.0f, 999.0f, 1000.0f }, { 0.0f, 0.0f, 16.0f, 16.0f }, { 8u, 8u, 16u, 16u } };
		ComPtr<ID3D11Buffer> dpCBBuf = makeCB(sizeof(DepthPrepCB), &dpCb);
		ID3D11Buffer* dpCbs[1] = { dpCBBuf.Get() };
		ID3D11ShaderResourceView* dpSrvs[1] = { rawSrv.Get() };
		ID3D11UnorderedAccessView* dpUavs[1] = { linUav.Get() };
		context->CSSetShader(prepCS.Get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, dpCbs);
		context->CSSetShaderResources(0, 1, dpSrvs);
		context->CSSetUnorderedAccessViews(0, 1, dpUavs, nullptr);
		context->Dispatch(1u, 1u, 1u);
		ID3D11UnorderedAccessView* nullUav1[1]{};
		ID3D11ShaderResourceView* nullSrv1[1]{};
		context->CSSetUnorderedAccessViews(0, 1, nullUav1, nullptr);
		context->CSSetShaderResources(0, 1, nullSrv1);

		// Perspective VP (row_major column-vector: clip = P * camRel)
		DirectX::XMFLOAT4X4 vpMat(
			1.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 0.0f,
			0.0f, 0.0f, 1000.0f / 999.0f, -1000.0f / 999.0f,
			0.0f, 0.0f, 1.0f, 0.0f);
		DirectX::XMVECTOR det{};
		DirectX::XMFLOAT4X4 invVpMat{};
		DirectX::XMStoreFloat4x4(&invVpMat, DirectX::XMMatrixInverse(&det, DirectX::XMLoadFloat4x4(&vpMat)));

		struct alignas(16) DepthColCB {
			DirectX::XMFLOAT4X4 vp; DirectX::XMFLOAT4X4 invVp;
			float camPos[4]; float texInfo[4]; float nearFar[4];
		};
		DepthColCB dcCb{ vpMat, invVpMat, { 0.0f, 0.0f, 0.0f, 1.0f }, { 8.0f, 8.0f, 0.125f, 0.125f }, { 1.0f, 1000.0f, 0.0f, 0.0f } };
		ComPtr<ID3D11Buffer> dcCBBuf = makeCB(sizeof(DepthColCB), &dcCb);

		std::vector<ParticleData> dParticles(192);
		// Instance 0 (Bounce): crosses z=100 at px=(4,4)
		dParticles[0].position[2] = 99.0f; dParticles[0].velocity[2] = 20.0f; dParticles[0].maxLife = 5.0f; dParticles[0].size = 2.0f; dParticles[0].emitterIndex = 0u;
		// Instance 1 (Kill): crosses z=100 at px=(4,4)
		dParticles[64].position[2] = 99.0f; dParticles[64].velocity[2] = 20.0f; dParticles[64].maxLife = 5.0f; dParticles[64].size = 2.0f; dParticles[64].emitterIndex = 1u;
		// Instance 2 (Bounce, thickness=48): crosses z=90 behind pillar z=20 at px=(2,2) -> pen=70 > 48 => no hit
		dParticles[128].position[0] = -33.75f; dParticles[128].position[1] = 33.75f; dParticles[128].position[2] = 89.0f;
		dParticles[128].velocity[2] = 10.0f; dParticles[128].maxLife = 5.0f; dParticles[128].size = 2.0f; dParticles[128].emitterIndex = 2u;

		std::vector<InstanceSimData> dInst(3);
		for (uint32_t k = 0; k < 3u; ++k) {
			dInst[k].slotParams[0] = k * 64u; dInst[k].slotParams[1] = 64u; dInst[k].slotParams[2] = k; dInst[k].slotParams[3] = k;
			dInst[k].overrides[2] = 1.0f;
		}
		dInst[0].collisionParams[0] = 1.0f; dInst[0].collisionParams[1] = 0.5f; dInst[0].collisionParams[2] = 0.0f; dInst[0].collisionParams[3] = 48.0f;
		dInst[1].collisionParams[0] = 2.0f; dInst[1].collisionParams[1] = 0.5f; dInst[1].collisionParams[2] = 0.0f; dInst[1].collisionParams[3] = 48.0f;
		dInst[2].collisionParams[0] = 1.0f; dInst[2].collisionParams[1] = 0.5f; dInst[2].collisionParams[2] = 0.0f; dInst[2].collisionParams[3] = 48.0f;

		std::vector<ActiveSlabChunk> dSlabs = { { 0u, 0u }, { 64u, 1u }, { 128u, 2u } };
		std::vector<uint32_t> dDeadCounts(3, 0u);
		ComPtr<ID3D11Buffer> dpBuf, dpStage, diBuf, dsBuf, ddcBuf, ddcStage;
		ComPtr<ID3D11ShaderResourceView> dpSrv, diSrv, dsSrv, ddcSrv, dUnusedSrv;
		ComPtr<ID3D11UnorderedAccessView> dpUav, ddcUav, dUnusedUav;
		makeBuf(sizeof(ParticleData), 192u, dParticles.data(), true, dpBuf, dpSrv, dpUav, dpStage);
		makeBuf(sizeof(InstanceSimData), 3u, dInst.data(), false, diBuf, diSrv, dUnusedUav, pStage);
		makeBuf(sizeof(ActiveSlabChunk), 3u, dSlabs.data(), false, dsBuf, dsSrv, dUnusedUav, pStage);
		makeBuf(sizeof(uint32_t), 3u, dDeadCounts.data(), true, ddcBuf, ddcSrv, ddcUav, ddcStage);

		SimulateBatchedCB dSimCb{ 0.1f, 3u, 0u, 0.0f };
		ComPtr<ID3D11Buffer> dSimCBBuf = makeCB(sizeof(SimulateBatchedCB), &dSimCb);
		ID3D11Buffer* dCbs[2] = { dSimCBBuf.Get(), dcCBBuf.Get() };
		ID3D11ShaderResourceView* dSrvs[6] = { diSrv.Get(), dsSrv.Get(), nullptr, nullptr, nullptr, linSrv.Get() };
		ID3D11UnorderedAccessView* dUavs[3] = { dpUav.Get(), dUav.Get(), ddcUav.Get() };
		context->CSSetShader(simCS.Get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 2, dCbs);
		context->CSSetShaderResources(0, 6, dSrvs);
		context->CSSetUnorderedAccessViews(0, 3, dUavs, nullptr);
		context->Dispatch(3u, 1u, 1u);

		ID3D11UnorderedAccessView* nullUavs3[3]{};
		ID3D11ShaderResourceView* nullSrvs6[6]{};
		context->CSSetUnorderedAccessViews(0, 3, nullUavs3, nullptr);
		context->CSSetShaderResources(0, 6, nullSrvs6);

		context->CopyResource(dpStage.Get(), dpBuf.Get());
		context->CopyResource(ddcStage.Get(), ddcBuf.Get());
		D3D11_MAPPED_SUBRESOURCE mapDP{}, mapDDC{};
		CheckHR(context->Map(dpStage.Get(), 0, D3D11_MAP_READ, 0, &mapDP), "MapDP");
		CheckHR(context->Map(ddcStage.Get(), 0, D3D11_MAP_READ, 0, &mapDDC), "MapDDC");
		const auto* outDP = static_cast<const ParticleData*>(mapDP.pData);
		const auto* outDDC = static_cast<const uint32_t*>(mapDDC.pData);
		// Bounce: reflected Z velocity = -20 * 0.5 = -10
		assert(std::fabs(outDP[0].velocity[2] + 10.0f) < 1e-2f);
		// Kill: maxLife == 0, deadCounts[1] == 1
		assert(outDP[64].maxLife == 0.0f && outDDC[1] == 1u);
		// Thin pillar behind: no hit, velocity[2] stays +10
		assert(std::fabs(outDP[128].velocity[2] - 10.0f) < 1e-3f);
		context->Unmap(dpStage.Get(), 0);
		context->Unmap(ddcStage.Get(), 0);
	}

	// 7. Generic Third-Party Mod Event TriggerSpec & Mailbox matching
	{
		using namespace GPUParticlesNativeInputs;
		const auto tNone = ParseTriggerSpec("None");
		const auto tSpell = ParseTriggerSpec("SpellCast ; cast");
		const auto tAnim = ParseTriggerSpec("Anim:TKDodgeStart # dodge");
		const auto tAnimLower = ParseTriggerSpec("anim:tkdodgestart");
		const auto tMod = ParseTriggerSpec("Mod:TKDR_DodgeStart");
		assert(tNone && !*tNone);
		assert(tSpell && tSpell->kind == TriggerEvent::SpellCast);
		assert(tAnim && tAnim->kind == TriggerEvent::AnimEvent);
		assert(tAnimLower && *tAnim == *tAnimLower);
		assert(tMod && tMod->kind == TriggerEvent::ModEvent);
		assert(!ParseTriggerSpec("Anim:").has_value());
		assert(!ParseTriggerSpec("Mod:   ").has_value());
		assert(!ParseTriggerSpec("UnknownEvent").has_value());

		detail::Mailbox::Batch batch{};
		batch.notices[0] = { detail::Notice::Kind::AnimEvent, 0x1001u, 0u, HashTagLower("TKDodgeStart") };
		batch.notices[1] = { detail::Notice::Kind::AnimEvent, 0x2002u, 0u, HashTagLower("TKDodgeStart") };
		batch.notices[2] = { detail::Notice::Kind::ModEvent, 0u, 0u, HashTagLower("TKDR_DodgeStart") };
		batch.notices[3] = { detail::Notice::Kind::ModEvent, 0x1001u, 0u, HashTagLower("TKDR_DodgeStart") };
		batch.size = 4u;

		assert(batch.Count(*tAnim, 0x1001u) == 1u);
		assert(batch.Count(*tAnim, 0x3003u) == 0u);
		// Global broadcast ModEvent (cause == 0) matches both empty source and specific source; targeted (0x1001) matches 0x1001 only
		assert(batch.Count(*tMod, 0u) == 1u);
		assert(batch.Count(*tMod, 0x1001u) == 2u);
		assert(batch.Count(*tMod, 0x2002u) == 1u);
	}

	// 8. P5 World-Space Delta Follow (HostFollow): frame-rate independence, Path/Point birth pre-comp,
	//    GPU/CPU parity, lateral wall-push (PushOutside) & T2 WorldFollowMotionVelocityWS
	{
		// 8a. Frame-rate independence & GPU vs CPU parity (10x0.016s vs 2x0.08s, w0=0.8, k=1.5)
		auto runGpuSteps = [&](uint32_t steps, float dt, float w0, float k, float hostVx, float initLife) -> float {
			ParticleData p{};
			p.life = initLife;
			p.maxLife = 2.0f;
			p.size = 1.0f;
			p.emitterIndex = 0u;
			InstanceSimData inst{};
			inst.slotParams[0] = 0u; inst.slotParams[1] = 1u; inst.slotParams[2] = 0u; inst.slotParams[3] = 0u;
			inst.overrides[2] = 1.0f;
			inst.forceParams2[2] = k;
			inst.hostFollowDeltaAndWeight[0] = hostVx * dt;
			inst.hostFollowDeltaAndWeight[3] = w0;
			ActiveSlabChunk slab{ 0u, 0u };
			uint32_t dc = 0u;

			ComPtr<ID3D11Buffer> gpBuf, gpStage, giBuf, gsBuf, gdcBuf, gdcStage;
			ComPtr<ID3D11ShaderResourceView> gpSrv, giSrv, gsSrv, gdcSrv;
			ComPtr<ID3D11UnorderedAccessView> gpUav, gdcUav, unusedUav;
			makeBuf(sizeof(ParticleData), 1u, &p, true, gpBuf, gpSrv, gpUav, gpStage);
			makeBuf(sizeof(InstanceSimData), 1u, &inst, false, giBuf, giSrv, unusedUav, pStage);
			makeBuf(sizeof(ActiveSlabChunk), 1u, &slab, false, gsBuf, gsSrv, unusedUav, pStage);
			makeBuf(sizeof(uint32_t), 1u, &dc, true, gdcBuf, gdcSrv, gdcUav, gdcStage);

			SimulateBatchedCB cb{ dt, 1u, 0u, 0.0f };
			ComPtr<ID3D11Buffer> cbBuf = makeCB(sizeof(SimulateBatchedCB), &cb);
			ID3D11Buffer* cbs[1] = { cbBuf.Get() };
			ID3D11ShaderResourceView* srvs[6] = { giSrv.Get(), gsSrv.Get(), nullptr, nullptr, nullptr, nullptr };
			ID3D11UnorderedAccessView* uavs[3] = { gpUav.Get(), dUav.Get(), gdcUav.Get() };
			for (uint32_t s = 0; s < steps; ++s) {
				context->CSSetShader(simCS.Get(), nullptr, 0);
				context->CSSetConstantBuffers(0, 1, cbs);
				context->CSSetShaderResources(0, 6, srvs);
				context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
				context->Dispatch(1u, 1u, 1u);
			}
			ID3D11UnorderedAccessView* nullU3[3]{};
			ID3D11ShaderResourceView* nullS6[6]{};
			context->CSSetUnorderedAccessViews(0, 3, nullU3, nullptr);
			context->CSSetShaderResources(0, 6, nullS6);
			context->CopyResource(gpStage.Get(), gpBuf.Get());
			D3D11_MAPPED_SUBRESOURCE m{};
			CheckHR(context->Map(gpStage.Get(), 0, D3D11_MAP_READ, 0, &m), "MapP5");
			const float outX = static_cast<const ParticleData*>(m.pData)->position[0];
			context->Unmap(gpStage.Get(), 0);
			return outX;
		};

		const float gpuFine = runGpuSteps(10u, 0.016f, 0.8f, 1.5f, 100.0f, 0.0f);
		const float gpuCoarse = runGpuSteps(2u, 0.08f, 0.8f, 1.5f, 100.0f, 0.0f);
		// Fine (10 steps) vs Coarse (2 steps) converge to same integral within discrete Euler step width
		assert(std::fabs(gpuFine - gpuCoarse) < 0.8f);
		// Same-dt GPU vs CPU parity < 1e-3
		GPUParticlesContact::Row cpuRow{};
		cpuRow.particle.maxLife = 2.0f;
		cpuRow.particle.size = 1.0f;
		GPUParticlesContact::Forces cpuForces{};
		cpuForces.hostFollowDelta = { 100.0f * 0.016f, 0.0f, 0.0f };
		cpuForces.hostFollowWeight = 0.8f;
		cpuForces.hostFollowFalloff = 1.5f;
		GPUParticlesContact::Config cpuCfg{};
		for (uint32_t s = 0; s < 10u; ++s) {
			GPUParticlesContact::Step(cpuRow, cpuCfg, cpuForces, 0.016f, 0.0f, [](GPUParticlesContact::Vec3, GPUParticlesContact::Vec3) {
				return GPUParticlesContact::Query{ GPUParticlesContact::QueryKind::Miss, 0.0f, {} };
			});
		}
		assert(std::fabs(gpuFine - cpuRow.particle.position.x) < 1e-3f);

		// 8b. Birth pre-compensation (Path & Point, w0=1.0, k=0 -> exact convergence to curPos=10)
		GPUParticlesContact::BirthInput bIn{};
		bIn.previousOrigin = { 0.0f, 0.0f, 0.0f };
		bIn.origin = { 10.0f, 0.0f, 0.0f };
		bIn.direction = { 0.0f, 0.0f, 1.0f };
		bIn.lifeMin = 1.0f; bIn.lifeMax = 1.0f;
		bIn.hostFollowWeight = 1.0f;
		GPUParticlesContact::Forces bForces{};
		bForces.hostFollowDelta = { 10.0f, 0.0f, 0.0f };
		bForces.hostFollowWeight = 1.0f;
		bForces.hostFollowFalloff = 0.0f;
		// Path mode (pointBurstCount=0)
		auto pathRow = GPUParticlesContact::Birth(bIn, 0u, 0u, 1u, 0u, 4u, 0.1f, 0u, 1.0f);
		GPUParticlesContact::Step(pathRow, cpuCfg, bForces, 0.1f, 0.0f, [](GPUParticlesContact::Vec3, GPUParticlesContact::Vec3) {
			return GPUParticlesContact::Query{ GPUParticlesContact::QueryKind::Miss, 0.0f, {} };
		});
		assert(std::fabs(pathRow.particle.position.x - 10.0f) < 1e-3f);
		// Point mode (pointBurstCount=4, burstTime=0.5)
		auto pointRow = GPUParticlesContact::Birth(bIn, 0u, 0u, 1u, 0u, 4u, 0.1f, 4u, 0.5f);
		GPUParticlesContact::Step(pointRow, cpuCfg, bForces, 0.1f, 0.0f, [](GPUParticlesContact::Vec3, GPUParticlesContact::Vec3) {
			return GPUParticlesContact::Query{ GPUParticlesContact::QueryKind::Miss, 0.0f, {} };
		});
		assert(std::fabs(pointRow.particle.position.x - 10.0f) < 1e-3f);
		// k > 0 (k=2.0) within 5% birth age jitter tolerance
		bForces.hostFollowFalloff = 2.0f;
		auto falloffRow = GPUParticlesContact::Birth(bIn, 0u, 0u, 1u, 0u, 4u, 0.1f, 4u, 0.5f);
		GPUParticlesContact::Step(falloffRow, cpuCfg, bForces, 0.1f, 0.0f, [](GPUParticlesContact::Vec3, GPUParticlesContact::Vec3) {
			return GPUParticlesContact::Query{ GPUParticlesContact::QueryKind::Miss, 0.0f, {} };
		});
		assert(falloffRow.particle.position.x <= 10.0f + 1e-3f && falloffRow.particle.position.x >= 9.0f - 1e-3f);

		// 8c. Lateral wall push (PushOutside): rising particle pushed into wall at x=10 stays < 10, velocity untouched
		GPUParticlesContact::Row wallRow{};
		wallRow.particle.position = { 9.0f, 0.0f, 0.0f };
		wallRow.particle.velocity = { 0.0f, 0.0f, 50.0f };
		wallRow.particle.maxLife = 2.0f;
		wallRow.particle.size = 1.0f;
		GPUParticlesContact::Config wallCfg{};
		wallCfg.mode = GPUParticlesContact::Mode::Bounce;
		wallCfg.restitution = 0.5f;
		wallCfg.tangentialDamping = 0.25f;
		GPUParticlesContact::Forces wallForces{};
		wallForces.hostFollowDelta = { 5.0f, 0.0f, 0.0f };
		wallForces.hostFollowWeight = 1.0f;
		const auto wallRes = GPUParticlesContact::Step(wallRow, wallCfg, wallForces, 0.1f, 0.0f, [](GPUParticlesContact::Vec3 from, GPUParticlesContact::Vec3 to) {
			assert(to.x > from.x);
			const float frac = (10.0f - from.x) / (to.x - from.x);
			return GPUParticlesContact::Query{ GPUParticlesContact::QueryKind::Hit, frac, { -1.0f, 0.0f, 0.0f } };
		});
		assert(wallRes == GPUParticlesContact::StepResult::Bounce);
		assert(wallRow.particle.position.x < 10.0f);
		assert(std::fabs(wallRow.particle.velocity.x) < 1e-5f && std::fabs(wallRow.particle.velocity.z - 50.0f) < 1e-5f);

		// 8d. T2 WorldFollowMotionVelocityWS HLSL helper check
		const std::string poseProbeSrc = R"(
#include "InstancePose.hlsli"
StructuredBuffer<GPUParticles_InstancePose> Poses : register(t0);
RWStructuredBuffer<float4> OutVel : register(u0);
[numthreads(3, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	float3 v = GPUParticles_WorldFollowMotionVelocityWS(0.2f, 2.0f, id.x, Poses);
	OutVel[id.x] = float4(v, 0.0f);
}
)";
		ComPtr<ID3DBlob> poseCsBlob, poseErrBlob;
		CheckHR(D3DCompile(poseProbeSrc.data(), poseProbeSrc.size(),
				"../../../features/GPUParticles/Shaders/GPUParticles/InstancePoseProbe.hlsl",
				nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_5_0", 0, 0, &poseCsBlob, &poseErrBlob),
			"CompilePoseCS");
		ComPtr<ID3D11ComputeShader> poseCs;
		CheckHR(device->CreateComputeShader(poseCsBlob->GetBufferPointer(), poseCsBlob->GetBufferSize(), nullptr, &poseCs), "CreatePoseCS");
		std::array<GPUParticlesBatch::InstancePoseEntry, 3> poseEntries{};
		poseEntries[0].curPos[3] = 0.0f; poseEntries[0].curRot[3] = 1.0f; // Plain World
		poseEntries[1].curPos[3] = 1.0f; poseEntries[1].curRot[0] = 50.0f; poseEntries[1].curRot[3] = 1.0f; // Local
		poseEntries[2].curPos[3] = -1.0f; // HostFollow (w0=1.0, k=0, v=(120, -30, 0))
		poseEntries[2].curRot[0] = 120.0f; poseEntries[2].curRot[1] = -30.0f; poseEntries[2].curRot[2] = 0.0f; poseEntries[2].curRot[3] = 1.0f;
		poseEntries[2].prevRot[0] = 0.0f; poseEntries[2].prevRot[1] = 0.016f;
		ComPtr<ID3D11Buffer> peBuf, ovBuf, ovStage;
		ComPtr<ID3D11ShaderResourceView> peSrv, ovSrv;
		ComPtr<ID3D11UnorderedAccessView> ovUav, peUnusedUav;
		std::array<float, 12> zeros{};
		makeBuf(sizeof(GPUParticlesBatch::InstancePoseEntry), 3u, poseEntries.data(), false, peBuf, peSrv, peUnusedUav, pStage);
		makeBuf(16u, 3u, zeros.data(), true, ovBuf, ovSrv, ovUav, ovStage);
		ID3D11ShaderResourceView* peSrvs[1] = { peSrv.Get() };
		ID3D11UnorderedAccessView* ovUavs[1] = { ovUav.Get() };
		context->CSSetShader(poseCs.Get(), nullptr, 0);
		context->CSSetShaderResources(0, 1, peSrvs);
		context->CSSetUnorderedAccessViews(0, 1, ovUavs, nullptr);
		context->Dispatch(1u, 1u, 1u);
		ID3D11UnorderedAccessView* nullU1[1]{};
		ID3D11ShaderResourceView* nullS1[1]{};
		context->CSSetUnorderedAccessViews(0, 1, nullU1, nullptr);
		context->CSSetShaderResources(0, 1, nullS1);
		context->CopyResource(ovStage.Get(), ovBuf.Get());
		D3D11_MAPPED_SUBRESOURCE mOV{};
		CheckHR(context->Map(ovStage.Get(), 0, D3D11_MAP_READ, 0, &mOV), "MapOV");
		const auto* ovPtr = static_cast<const float*>(mOV.pData);
		assert(std::fabs(ovPtr[0]) < 1e-5f && std::fabs(ovPtr[1]) < 1e-5f && std::fabs(ovPtr[2]) < 1e-5f);
		assert(std::fabs(ovPtr[4]) < 1e-5f && std::fabs(ovPtr[5]) < 1e-5f && std::fabs(ovPtr[6]) < 1e-5f);
		assert(std::fabs(ovPtr[8] - 120.0f) < 1e-3f && std::fabs(ovPtr[9] + 30.0f) < 1e-3f && std::fabs(ovPtr[10]) < 1e-5f);
		context->Unmap(ovStage.Get(), 0);
	}

	std::printf("BATCHED_FASTPATH_WARP_PROBE=PASS\n");
	return 0;
}
