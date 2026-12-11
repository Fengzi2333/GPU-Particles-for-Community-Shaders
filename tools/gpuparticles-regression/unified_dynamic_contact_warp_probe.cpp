#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include "GPUParticlesBatching.h"
#include "GPUParticlesContactPipeline.h"
#include "GPUParticlesCross.h"
#include "GPUParticlesMeshGpu.h"

#include <algorithm>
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

	struct alignas(16) NativeContactRowGpu
	{
		ParticleData particle{};
		float birthVelocity[3]{};
		uint32_t birthSeed = 0u;
		float birthAgeOffset = 0.0f;
		uint32_t birth = 0u;
		uint32_t reserved[2]{};
	};
	static_assert(sizeof(NativeContactRowGpu) == 96);

	struct alignas(16) MeshStateGpu
	{
		float baseOrientation[4]{};
		float rotation[4]{};
		float angularVelocity[3]{};
		uint32_t birthToken = 0u;
	};
	static_assert(sizeof(MeshStateGpu) == 48);

	struct alignas(16) ClearSlabCBData
	{
		uint32_t slotBase = 0;
		uint32_t quota = 0;
		uint32_t deadCountIndex = 0;
		uint32_t resetDeadCount = 1;
		uint32_t logicalQuota = 0;
		uint32_t pad[3]{};
	};
	static_assert(sizeof(ClearSlabCBData) == 32);

	struct alignas(16) BatchPublishCBData
	{
		uint32_t chunkCount = 0;
		uint32_t pad[3]{};
	};
	static_assert(sizeof(BatchPublishCBData) == 16);

	struct alignas(16) SimulateBatchedCBData
	{
		float deltaTime = 0.0f;
		uint32_t activeChunkCount = 0;
		uint32_t pad[2]{};
	};
	static_assert(sizeof(SimulateBatchedCBData) == 16);

	struct alignas(16) PerFrameHeaderCB
	{
		float deltaTimeAndTime[2]{ 0.016f, 1.0f };
		uint32_t frameIndex = 77u;
		uint32_t pad0 = 0u;
	};
	static_assert(sizeof(PerFrameHeaderCB) == 16);

	struct alignas(16) MeshPublicationCBData
	{
		uint32_t expected[4]{};
	};
	static_assert(sizeof(MeshPublicationCBData) == 16);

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

	template <typename T>
	ComPtr<ID3D11Buffer> CreateConstantBuffer(ID3D11Device* device, const T& data)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = sizeof(T);
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ &data, 0, 0 };
		ComPtr<ID3D11Buffer> buf;
		assert(SUCCEEDED(device->CreateBuffer(&desc, &init, &buf)));
		return buf;
	}

	template <typename T>
	std::vector<T> ReadbackStructured(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Buffer* buf, uint32_t count)
	{
		D3D11_BUFFER_DESC desc{};
		buf->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		ComPtr<ID3D11Buffer> staging;
		assert(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &staging)));
		ctx->CopyResource(staging.Get(), buf);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		assert(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
		std::vector<T> out(count);
		std::memcpy(out.data(), mapped.pData, sizeof(T) * count);
		ctx->Unmap(staging.Get(), 0);
		return out;
	}

	void TestWorkRunRowsSortingAndFreeCount()
	{
		using namespace GPUParticlesContact;
		Work work(128u, 4u);
		Ticket t{ Scene{ 1ull, 1u, 1u }, 1ull, 1ull, 1u };
		work.Begin(t, 0.016f);

		// Stage two non-monotonic inputs (64..95 before 0..31)
		Work::Input high{};
		high.instanceToken = 200ull;
		high.emitterIndex = 6u;
		high.begin = 64u;
		high.quota = 32u;
		high.active = true;
		high.config.mode = Mode::Off;
		work.inputs.push_back(high);

		Work::Input low{};
		low.instanceToken = 100ull;
		low.emitterIndex = 5u;
		low.begin = 0u;
		low.quota = 32u;
		low.active = true;
		low.config.mode = Mode::Off;
		work.inputs.push_back(low);

		for (uint32_t i = 0u; i < 12u; ++i) {
			work.rows[64u + i].particle.maxLife = 1.0f;
			work.rows[64u + i].particle.life = 0.2f;
		}
		for (uint32_t i = 0u; i < 5u; ++i) {
			work.rows[0u + i].particle.maxLife = 1.0f;
			work.rows[0u + i].particle.life = 0.2f;
		}

		std::sort(work.inputs.begin(), work.inputs.end(), [](const Work::Input& a, const Work::Input& b) {
			return a.begin < b.begin;
		});
		const bool ok = RunRows(
			work,
			[] { return true; },
			[](Vec3, Vec3, uint32_t&) -> Query { return {}; });
		assert(ok);
		assert(work.inputs[0].begin == 0u && work.inputs[0].outFreeCount == 27u);
		assert(work.inputs[1].begin == 64u && work.inputs[1].outFreeCount == 20u);
	}
}

int main(int argc, char** argv)
{
	assert(argc >= 3);
	const std::filesystem::path gpShaders = argv[1];
	const std::filesystem::path pkgShaders = argv[2];
	const std::filesystem::path csDir = gpShaders / "GPUParticles";

	TestWorkRunRowsSortingAndFreeCount();

	D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> ctx;
	assert(SUCCEEDED(D3D11CreateDevice(
		nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
		&featureLevel, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx)));

	IncludeHandler inc(gpShaders, pkgShaders);

	const D3D_SHADER_MACRO crossMacros[] = { { "GPUPARTICLES_CROSS_BILLBOARD", "1" }, { nullptr, nullptr } };
	const D3D_SHADER_MACRO meshMacros[] = { { "GPUPARTICLES_MESH", "1" }, { nullptr, nullptr } };

	auto clearBlob = CompileShaderFile(csDir / "ClearSlabCS.hlsl", "cs_5_0", inc);
	auto pubPlainBlob = CompileShaderFile(csDir / "NativeContactPublishCS.hlsl", "cs_5_0", inc);
	auto pubCrossBlob = CompileShaderFile(csDir / "NativeContactPublishCS.hlsl", "cs_5_0", inc, crossMacros);
	auto pubMeshBlob = CompileShaderFile(csDir / "NativeContactPublishCS.hlsl", "cs_5_0", inc, meshMacros);
	auto simPlainBlob = CompileShaderFile(csDir / "SimulateBatchedCS.hlsl", "cs_5_0", inc);

	ComPtr<ID3D11ComputeShader> clearCS, pubPlainCS, pubCrossCS, pubMeshCS, simPlainCS;
	assert(SUCCEEDED(device->CreateComputeShader(clearBlob->GetBufferPointer(), clearBlob->GetBufferSize(), nullptr, &clearCS)));
	assert(SUCCEEDED(device->CreateComputeShader(pubPlainBlob->GetBufferPointer(), pubPlainBlob->GetBufferSize(), nullptr, &pubPlainCS)));
	assert(SUCCEEDED(device->CreateComputeShader(pubCrossBlob->GetBufferPointer(), pubCrossBlob->GetBufferSize(), nullptr, &pubCrossCS)));
	assert(SUCCEEDED(device->CreateComputeShader(pubMeshBlob->GetBufferPointer(), pubMeshBlob->GetBufferSize(), nullptr, &pubMeshCS)));
	assert(SUCCEEDED(device->CreateComputeShader(simPlainBlob->GetBufferPointer(), simPlainBlob->GetBufferSize(), nullptr, &simPlainCS)));

	constexpr uint32_t kPoolSlots = 512u;
	constexpr uint32_t kRowSlots = 272u;
	constexpr uint32_t kCounters = 8u;
	constexpr uint32_t kSimFrame = 77u;

	std::vector<ParticleData> initParticles(kPoolSlots);
	std::vector<uint32_t> initDeadList(kPoolSlots, 0xFFFFFFFFu);
	std::vector<uint32_t> initDeadCounts(kCounters, 0u);
	std::vector<GPUParticlesCross::State> initCrossStates(kPoolSlots);
	std::vector<MeshStateGpu> initMeshStates(kPoolSlots);

	ComPtr<ID3D11ShaderResourceView> pSrv, rowSrv;
	ComPtr<ID3D11UnorderedAccessView> pUav, dlUav, dcUav, crossUav, meshUav;
	auto particleBuf = CreateStructuredBuffer(device.Get(), sizeof(ParticleData), kPoolSlots, initParticles.data(), true, &pSrv, &pUav);
	auto deadListBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), kPoolSlots, initDeadList.data(), true, nullptr, &dlUav);
	auto deadCountBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), kCounters, initDeadCounts.data(), true, nullptr, &dcUav);
	auto crossStateBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesCross::State), kPoolSlots, initCrossStates.data(), true, nullptr, &crossUav);
	auto meshStateBuf = CreateStructuredBuffer(device.Get(), sizeof(MeshStateGpu), kPoolSlots, initMeshStates.data(), true, nullptr, &meshUav);

	// Clear slab 1 (slotBase=128, quota=64, deadCountIndex=1)
	{
		ClearSlabCBData cb{ 128u, 64u, 1u, 1u, 64u, {} };
		auto cbBuf = CreateConstantBuffer(device.Get(), cb);
		ID3D11Buffer* cbs[1] = { cbBuf.Get() };
		ID3D11UnorderedAccessView* uavs[3] = { pUav.Get(), dlUav.Get(), dcUav.Get() };
		ctx->CSSetShader(clearCS.Get(), nullptr, 0);
		ctx->CSSetConstantBuffers(0, 1, cbs);
		ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
		ctx->Dispatch(1u, 1u, 1u);
		ID3D11UnorderedAccessView* nulls[3]{};
		ctx->CSSetUnorderedAccessViews(0, 3, nulls, nullptr);
	}

	// Build 4 spans across Plain (static 80-slot multi-chunk + dynamic 64-slot), Cross (64-slot), Mesh (64-slot)
	std::vector<NativeContactRowGpu> rows(kRowSlots);
	// Span 0 (static, contactBase=0, slotBase=0, quota=80, emitterIndex=0): 45 live, 35 dead -> freeCount=35
	for (uint32_t i = 0u; i < 45u; ++i) {
		auto& r = rows[i];
		r.particle.position[0] = 100.0f + float(i);
		r.particle.position[1] = 200.0f;
		r.particle.position[2] = 300.0f;
		r.particle.life = 0.5f;
		r.particle.maxLife = 2.0f;
		r.particle.velocity[2] = 15.0f;
		r.particle.size = 4.0f;
		r.particle.emitterIndex = 0u;
	}
	// Span 1 (dynamic Plain, contactBase=80, slotBase=128, quota=64, emitterIndex=1): 40 live near death -> freeCount=24
	for (uint32_t i = 0u; i < 40u; ++i) {
		auto& r = rows[80u + i];
		r.particle.position[0] = -50.0f;
		r.particle.position[1] = float(i);
		r.particle.position[2] = 12.0f;
		r.particle.life = 1.98f;
		r.particle.maxLife = 2.0f;
		r.particle.velocity[0] = 5.0f;
		r.particle.size = 3.0f;
		r.particle.emitterIndex = 1u;
	}
	// Span 2 (dynamic Cross, contactBase=144, slotBase=256, quota=64, emitterIndex=2): 16 live birth rows -> freeCount=48
	for (uint32_t i = 0u; i < 16u; ++i) {
		auto& r = rows[144u + i];
		r.particle.position[2] = 50.0f;
		r.particle.life = 0.01f;
		r.particle.maxLife = 1.5f;
		r.particle.velocity[1] = 20.0f;
		r.particle.emitterIndex = 2u;
		r.birth = 1u;
		r.birthVelocity[1] = 20.0f;
		r.birthSeed = 1000u + i;
		r.birthAgeOffset = -0.004f;
	}
	// Span 3 (dynamic Opaque Mesh, contactBase=208, slotBase=320, quota=64, emitterIndex=3): 10 live birth rows -> freeCount=54
	for (uint32_t i = 0u; i < 10u; ++i) {
		auto& r = rows[208u + i];
		r.particle.position[1] = 80.0f;
		r.particle.life = 0.01f;
		r.particle.maxLife = 1.5f;
		r.particle.velocity[0] = 12.0f;
		r.particle.emitterIndex = 3u;
		r.birth = 1u;
		r.birthVelocity[0] = 12.0f;
		r.birthSeed = 2000u + i;
		r.birthAgeOffset = -0.002f;
	}
	auto rowBuf = CreateStructuredBuffer(device.Get(), sizeof(NativeContactRowGpu), kRowSlots, rows.data(), false, &rowSrv);

	// Prepare CrossEmitters & MeshEmitters tables (stride matches runtime ABI!)
	std::vector<GPUParticlesCross::EmitterData> crossEmitters(4);
	{
		auto& ce = crossEmitters[2];
		ce.modeParams = { 0u, 0u, 2u, 0u };
		ce.stateParams = { 256u, 64u, 256u, 9u };
		ce.axisScale = { 1.0f, 1.0f, 1.0f, 0.0f };
		ce.layoutAngles = { 0.0f, 1.570796f, 0.25f, 0.0f };
		ce.baseOrientation = { 0.0f, 0.0f, 0.0f, 1.0f };
		ce.rotationRanges = { 0.0f, 0.0f, 1.0f, 1.0f };
		ce.velocityParams = { 0.1f, 0.0f, 0.0f, 0.0f };
		ce.identityParams = { 2u, kSimFrame, 9u, 0u };
	}
	ComPtr<ID3D11ShaderResourceView> crossEmitterSrv;
	auto crossEmitterBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesCross::EmitterData), 4u, crossEmitters.data(), false, &crossEmitterSrv);

	constexpr uint32_t kMeshMainToken = 42u;
	constexpr uint32_t kDynamicGen10 = 13u;
	std::vector<GPUParticlesMesh::EmitterGpu> meshEmitters(4);
	{
		auto& me = meshEmitters[3];
		me.mode = { 0u, 0u, 0u, 1u };
		me.states = { 320u, 64u, 320u, 3u };
		me.axisScale = { 1.0f, 1.0f, 1.0f, 0.0f };
		me.orientationOffset = { 0.0f, 0.0f, 0.0f, 1.0f };
		me.frameOrientation = { 0.0f, 0.0f, 0.0f, 1.0f };
		me.angularVelocityMin = { 0.5f, 0.5f, 0.0f, 0.0f };
		me.angularVelocityMax = { 0.5f, 0.5f, 0.0f, 0.0f };
		me.publication = { 1u, 0u, kSimFrame, kMeshMainToken };
		me.instanceIdentity = { kDynamicGen10, 0u, 0u, 0u };
	}
	ComPtr<ID3D11ShaderResourceView> meshEmitterSrv;
	auto meshEmitterBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesMesh::EmitterGpu), 4u, meshEmitters.data(), false, &meshEmitterSrv);

	PerFrameHeaderCB pfCb{ { 0.016f, 1.0f }, kSimFrame, 0u };
	auto pfCbBuf = CreateConstantBuffer(device.Get(), pfCb);
	MeshPublicationCBData meshPubCb{ { 1u, 0u, kSimFrame, kMeshMainToken } };
	auto meshPubCbBuf = CreateConstantBuffer(device.Get(), meshPubCb);

	auto runBatch = [&](ID3D11ComputeShader* cs,
						const std::vector<GPUParticlesContact::ContactPublishSpan>& spans,
						ID3D11ShaderResourceView* auxEmitterSrv,
						ID3D11UnorderedAccessView* auxStateUav,
						ID3D11Buffer* meshCb3) {
		std::vector<GPUParticlesBatch::ActiveSlabChunk> chunks;
		for (uint32_t s = 0u; s < static_cast<uint32_t>(spans.size()); ++s) {
			for (uint32_t off = 0u; off < spans[s].quota; off += 64u) {
				chunks.push_back({ spans[s].slotBase + off, s });
			}
		}
		ComPtr<ID3D11ShaderResourceView> spanSrv, chunkSrv;
		auto spanBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesContact::ContactPublishSpan), static_cast<uint32_t>(spans.size()), spans.data(), false, &spanSrv);
		auto chunkBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::ActiveSlabChunk), static_cast<uint32_t>(chunks.size()), chunks.data(), false, &chunkSrv);
		BatchPublishCBData cb0Data{ static_cast<uint32_t>(chunks.size()), {} };
		auto cb0 = CreateConstantBuffer(device.Get(), cb0Data);

		ID3D11Buffer* cbs01[2] = { cb0.Get(), pfCbBuf.Get() };
		ID3D11ShaderResourceView* srvs[4] = { rowSrv.Get(), spanSrv.Get(), auxEmitterSrv, chunkSrv.Get() };
		ctx->CSSetShader(cs, nullptr, 0);
		ctx->CSSetConstantBuffers(0, 2, cbs01);
		if (meshCb3) ctx->CSSetConstantBuffers(3, 1, &meshCb3);
		ctx->CSSetShaderResources(0, 4, srvs);
		ctx->CSSetUnorderedAccessViews(0, 1, pUav.GetAddressOf(), nullptr);
		ctx->CSSetUnorderedAccessViews(2, 1, dcUav.GetAddressOf(), nullptr);
		if (auxStateUav) ctx->CSSetUnorderedAccessViews(3, 1, &auxStateUav, nullptr);
		ctx->Dispatch(static_cast<UINT>(chunks.size()), 1u, 1u);

		ID3D11UnorderedAccessView* nullUav = nullptr;
		ID3D11ShaderResourceView* nullSrvs[4]{};
		ID3D11Buffer* nullCb = nullptr;
		ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
		ctx->CSSetUnorderedAccessViews(2, 1, &nullUav, nullptr);
		if (auxStateUav) ctx->CSSetUnorderedAccessViews(3, 1, &nullUav, nullptr);
		if (meshCb3) ctx->CSSetConstantBuffers(3, 1, &nullCb);
		ctx->CSSetShaderResources(0, 4, nullSrvs);
	};

	// 1) Batched Plain (Static 80-slot multi-chunk + Dynamic 64-slot)
	{
		GPUParticlesContact::ContactPublishSpan s0{ 0u, 0u, 80u, 0u, 0u, 35u, 0.016f, 0u, { 0, 0, 0, 1 } };
		GPUParticlesContact::ContactPublishSpan s1{ 80u, 128u, 64u, 1u, 1u, 24u, 0.016f, 0u, { 0, 0, 0, 1 } };
		runBatch(pubPlainCS.Get(), { s0, s1 }, nullptr, nullptr, nullptr);
	}
	// 2) Batched Cross
	{
		GPUParticlesContact::ContactPublishSpan s2{ 144u, 256u, 64u, 2u, 2u, 48u, 0.016f, 0u, { 0, 0, 0, 1 } };
		runBatch(pubCrossCS.Get(), { s2 }, crossEmitterSrv.Get(), crossUav.Get(), nullptr);
	}
	// 3) Batched Opaque Mesh
	{
		GPUParticlesContact::ContactPublishSpan s3{ 208u, 320u, 64u, 3u, 3u, 54u, 0.016f, 0u, { 0, 0, 0, 1 } };
		runBatch(pubMeshCS.Get(), { s3 }, meshEmitterSrv.Get(), meshUav.Get(), meshPubCbBuf.Get());
	}

	auto particlesOut = ReadbackStructured<ParticleData>(device.Get(), ctx.Get(), particleBuf.Get(), kPoolSlots);
	auto deadCountsOut = ReadbackStructured<uint32_t>(device.Get(), ctx.Get(), deadCountBuf.Get(), kCounters);
	auto crossOut = ReadbackStructured<GPUParticlesCross::State>(device.Get(), ctx.Get(), crossStateBuf.Get(), kPoolSlots);
	auto meshOut = ReadbackStructured<MeshStateGpu>(device.Get(), ctx.Get(), meshStateBuf.Get(), kPoolSlots);

	assert(deadCountsOut[0] == 35u);
	assert(deadCountsOut[1] == 24u);
	assert(deadCountsOut[2] == 48u);
	assert(deadCountsOut[3] == 54u);
	assert(std::fabs(particlesOut[44].position[0] - 144.0f) < 1e-4f && particlesOut[44].maxLife == 2.0f);
	assert(particlesOut[79].maxLife == 0.0f);
	assert(particlesOut[128].emitterIndex == 1u && particlesOut[167].maxLife == 2.0f && particlesOut[168].maxLife == 0.0f);
	assert(crossOut[256].valid == 1u && crossOut[256 + 16].valid == 0u);
	const uint32_t expectedBirthToken = ((kDynamicGen10 & 0x3FFu) << 22u) | ((kSimFrame & 0x1FFFFFu) << 1u) | 1u;
	assert(meshOut[320].birthToken == expectedBirthToken);
	assert(meshOut[320 + 10].birthToken == 0u);

	// 4) DrainOnly handoff: run SimulateBatchedCS (dt=0.03s -> particles with life=1.98/maxLife=2.0 cross maxLife and die on 2nd step)
	{
		GPUParticlesBatch::InstanceSimData simInst{};
		simInst.gravityAndSpeedMax[2] = -10.0f;
		simInst.slotParams[0] = 128u;
		simInst.slotParams[1] = 64u;
		simInst.slotParams[2] = 0u;
		simInst.slotParams[3] = 1u; // deadCountIndex=1
		ComPtr<ID3D11ShaderResourceView> simSrv, chunkSrv;
		auto simBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::InstanceSimData), 1u, &simInst, false, &simSrv);
		GPUParticlesBatch::ActiveSlabChunk chunk{ 128u, 0u };
		auto chunkBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::ActiveSlabChunk), 1u, &chunk, false, &chunkSrv);
		SimulateBatchedCBData simCb{ 0.03f, 1u, {} };
		auto cb0 = CreateConstantBuffer(device.Get(), simCb);
		ID3D11Buffer* cbs[1] = { cb0.Get() };
		ID3D11ShaderResourceView* srvs[2] = { simSrv.Get(), chunkSrv.Get() };
		ID3D11UnorderedAccessView* uavs[3] = { pUav.Get(), dlUav.Get(), dcUav.Get() };

		ctx->CSSetShader(simPlainCS.Get(), nullptr, 0);
		ctx->CSSetConstantBuffers(0, 1, cbs);
		ctx->CSSetShaderResources(0, 2, srvs);
		ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
		ctx->Dispatch(1u, 1u, 1u); // Step 1: life becomes 2.01 >= 2.0
		ctx->Dispatch(1u, 1u, 1u); // Step 2: SimulateBatchedCS retires all 40 live particles cleanly!
		ID3D11UnorderedAccessView* nulls[3]{};
		ID3D11ShaderResourceView* nullSrvs[2]{};
		ctx->CSSetUnorderedAccessViews(0, 3, nulls, nullptr);
		ctx->CSSetShaderResources(0, 2, nullSrvs);
	}

	auto deadCountsAfterDrain = ReadbackStructured<uint32_t>(device.Get(), ctx.Get(), deadCountBuf.Get(), kCounters);
	assert(deadCountsAfterDrain[1] == 64u); // 24 + 40 retired == 64 (zero freelist overflow!)

	std::printf("UNIFIED_DYNAMIC_CONTACT_WARP_PROBE=PASS\n");
	return 0;
}
