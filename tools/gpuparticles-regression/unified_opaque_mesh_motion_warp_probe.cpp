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

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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

	// Use explicit 304B raw CB array with known offsets verified from GPUParticles.h/hlsli
	struct alignas(16) RawEmitterCB
	{
		uint32_t words[76]{};
		void SetFloat3(size_t byteOffset, float x, float y, float z)
		{
			float v[3]{ x, y, z };
			std::memcpy(reinterpret_cast<uint8_t*>(words) + byteOffset, v, 12);
		}
		void SetUInt(size_t byteOffset, uint32_t v)
		{
			std::memcpy(reinterpret_cast<uint8_t*>(words) + byteOffset, &v, 4);
		}
	};
	static_assert(sizeof(RawEmitterCB) == 304);

	struct alignas(16) MeshVertex
	{
		float position[3]{};
		float normal[3]{ 0.0f, 0.0f, 1.0f };
		float uv[2]{ 0.0f, 0.0f };
		float tangent[4]{ 1.0f, 0.0f, 0.0f, 1.0f };
		float color[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
	};
	static_assert(sizeof(MeshVertex) == 64);

	struct alignas(16) PerFrameData
	{
		float deltaTimeAndTime[2]{ 0.05f, 1.0f };
		uint32_t frameIndex = 10;
		uint32_t flags = 0;
		float cameraPosAdjust[4]{};
		float debugParticlePos[4]{};
		float matrices[4][16]{};
	};
	static_assert(sizeof(PerFrameData) == 304);

	struct alignas(16) FrameBufferCB
	{
		float matrices[10][4][4]{}; // 640 bytes (c0..c39)
		float cameraPosAdjust[4]{};         // c40 (offset 640)
		float cameraPreviousPosAdjust[4]{}; // c41 (offset 656)
		float frameParams[4]{};             // c42 (offset 672)
		float dynRes1[4]{};                 // c43 (offset 688)
		float dynRes2[4]{};                 // c44 (offset 704)
	};
	static_assert(sizeof(FrameBufferCB) == 720);

	struct alignas(16) EmitBatchedCBData
	{
		uint32_t totalSpawns = 0;
		uint32_t prefixCount = 0;
		uint32_t frameIndex = 10;
		uint32_t pad = 0;
	};

	struct alignas(16) SimulateBatchedCBData
	{
		float deltaTime = 0.0f;
		uint32_t activeChunkCount = 0;
		uint32_t pad[2]{};
	};

	struct alignas(16) MeshMotionHistory
	{
		GPUParticlesCross::Float4 positionAndSize;
		GPUParticlesMesh::Quaternion orientation;
		GPUParticlesCross::Float4 axisScale;
		GPUParticlesCross::UInt4 identity;
	};
	static_assert(sizeof(MeshMotionHistory) == 64);

	struct alignas(16) MeshCaptureConstants
	{
		GPUParticlesCross::UInt4 publication;
		GPUParticlesCross::UInt4 frame;
	};
	static_assert(sizeof(MeshCaptureConstants) == 32);

	struct alignas(16) DrawPublication
	{
		GPUParticlesCross::UInt4 publication;
		GPUParticlesCross::UInt4 main;
		GPUParticlesCross::UInt4 expected;
		GPUParticlesCross::UInt4 control;
	};
	static_assert(sizeof(DrawPublication) == 64);

	struct alignas(16) SurfacePublication
	{
		uint32_t simulationFrame = 0, renderFrame = 0, ready = 0, terms = 0;
	};
	static_assert(sizeof(SurfacePublication) == 16);

	struct alignas(16) SurfaceGpu
	{
		GPUParticlesCross::Float4 baseOpacity{ 1, 1, 1, 1 };
		GPUParticlesCross::Float4 emission;
		GPUParticlesCross::Float4 parameters{ 0, .5f, 1, .04f };
		GPUParticlesCross::Float4 normalParameters{ 1, 0, 1, 1 };
		GPUParticlesCross::UInt4 textures0{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
		GPUParticlesCross::UInt4 textures1{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
		GPUParticlesCross::UInt4 channelsAndFlags;
	};
	static_assert(sizeof(SurfaceGpu) == 112);

	struct StreamOutVertex
	{
		float posCS[4];
		float worldPos[4];
		float prevWorldPos[4];
		uint32_t meshFlags[2];
	};
	static_assert(sizeof(StreamOutVertex) == 56);

	class ShaderInclude final : public ID3DInclude
	{
	public:
		ShaderInclude(std::filesystem::path a_gp, std::filesystem::path a_pkg) :
			gp_(std::move(a_gp)), pkg_(std::move(a_pkg)) {}

		HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR pFileName, LPCVOID, LPCVOID* ppData, UINT* pBytes) override
		{
			std::filesystem::path p = gp_ / pFileName;
			if (!std::filesystem::exists(p))
				p = pkg_ / pFileName;
			if (!std::filesystem::exists(p))
				return E_FAIL;
			std::ifstream f(p, std::ios::binary | std::ios::ate);
			if (!f)
				return E_FAIL;
			const auto sz = static_cast<size_t>(f.tellg());
			f.seekg(0);
			auto* buf = new char[sz];
			f.read(buf, static_cast<std::streamsize>(sz));
			*ppData = buf;
			*pBytes = static_cast<UINT>(sz);
			return S_OK;
		}
		HRESULT __stdcall Close(LPCVOID pData) override
		{
			delete[] static_cast<const char*>(pData);
			return S_OK;
		}
	private:
		std::filesystem::path gp_, pkg_;
	};

	ComPtr<ID3DBlob> CompileShader(
		const std::filesystem::path& a_file,
		const char* a_profile,
		ShaderInclude& a_inc,
		const std::vector<D3D_SHADER_MACRO>& a_macros)
	{
		ComPtr<ID3DBlob> code, err;
		const HRESULT hr = D3DCompileFromFile(
			a_file.c_str(),
			a_macros.empty() ? nullptr : a_macros.data(),
			&a_inc,
			"main",
			a_profile,
			D3DCOMPILE_OPTIMIZATION_LEVEL3,
			0,
			&code,
			&err);
		if (FAILED(hr)) {
			if (err)
				std::fprintf(stderr, "Shader error (%ls): %.*s\n", a_file.c_str(), static_cast<int>(err->GetBufferSize()), static_cast<const char*>(err->GetBufferPointer()));
			assert(false && "Shader compilation failed");
		}
		return code;
	}

	ComPtr<ID3D11Buffer> CreateStructuredBuffer(
		ID3D11Device* device, uint32_t stride, uint32_t count, const void* initData,
		bool uav, ID3D11ShaderResourceView** outSrv, ID3D11UnorderedAccessView** outUav)
	{
		D3D11_BUFFER_DESC d{};
		d.ByteWidth = stride * count;
		d.StructureByteStride = stride;
		d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		d.Usage = D3D11_USAGE_DEFAULT;
		d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0u);
		D3D11_SUBRESOURCE_DATA sub{ initData, 0, 0 };
		ComPtr<ID3D11Buffer> buf;
		const HRESULT hr = device->CreateBuffer(&d, initData ? &sub : nullptr, &buf);
		assert(SUCCEEDED(hr));
		if (outSrv) {
			D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.Format = DXGI_FORMAT_UNKNOWN;
			sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			sd.Buffer.NumElements = count;
			assert(SUCCEEDED(device->CreateShaderResourceView(buf.Get(), &sd, outSrv)));
		}
		if (outUav) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
			ud.Format = DXGI_FORMAT_UNKNOWN;
			ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ud.Buffer.NumElements = count;
			assert(SUCCEEDED(device->CreateUnorderedAccessView(buf.Get(), &ud, outUav)));
		}
		return buf;
	}

	ComPtr<ID3D11Buffer> CreateCB(ID3D11Device* device, uint32_t byteWidth, const void* data)
	{
		D3D11_BUFFER_DESC d{};
		d.ByteWidth = byteWidth;
		d.Usage = D3D11_USAGE_DEFAULT;
		d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA sub{ data, 0, 0 };
		ComPtr<ID3D11Buffer> cb;
		assert(SUCCEEDED(device->CreateBuffer(&d, data ? &sub : nullptr, &cb)));
		return cb;
	}

	template <class T>
	std::vector<T> Readback(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Buffer* buf, uint32_t count)
	{
		D3D11_BUFFER_DESC d{};
		buf->GetDesc(&d);
		d.Usage = D3D11_USAGE_STAGING;
		d.BindFlags = 0;
		d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		d.MiscFlags = 0;
		ComPtr<ID3D11Buffer> staging;
		assert(SUCCEEDED(device->CreateBuffer(&d, nullptr, &staging)));
		ctx->CopyResource(staging.Get(), buf);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		assert(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
		std::vector<T> out(count);
		std::memcpy(out.data(), mapped.pData, sizeof(T) * count);
		ctx->Unmap(staging.Get(), 0);
		return out;
	}

	uint32_t ExpectedBirthToken(uint32_t instanceGen, uint32_t simFrame)
	{
		return ((instanceGen & 0x3FFu) << 22u) | ((simFrame & 0x1FFFFFu) << 1u) | 1u;
	}

	bool Near(float a, float b, float eps = 1e-4f)
	{
		return std::isfinite(a) && std::fabs(a - b) <= eps;
	}
}

int main(int argc, char** argv)
{
	if (argc < 3) {
		std::fprintf(stderr, "Usage: unified_opaque_mesh_motion_warp_probe <gpShadersDir> <pkgShadersDir>\n");
		return 1;
	}
	const std::filesystem::path gpDir = argv[1];
	const std::filesystem::path pkgDir = argv[2];
	ShaderInclude inc(gpDir, pkgDir);

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> ctx;
	assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx)));

	const D3D_SHADER_MACRO meshMacro[] = { { "GPUPARTICLES_MESH", "1" }, { nullptr, nullptr } };
	const D3D_SHADER_MACRO deferredMacros[] = {
		{ "WINPC", nullptr }, { "DX11", nullptr }, { "VSHADER", nullptr },
		{ "GPUPARTICLES_MESH_SURFACE", "1" }, { "GPUPARTICLES_MESH_SURFACE_DIRECT", "1" }, { nullptr, nullptr }
	};
	auto emitBlob = CompileShader(gpDir / "GPUParticles/EmitBatchedCS.hlsl", "cs_5_0", inc, { meshMacro[0], { nullptr, nullptr } });
	auto simBlob = CompileShader(gpDir / "GPUParticles/SimulateBatchedCS.hlsl", "cs_5_0", inc, { meshMacro[0], { nullptr, nullptr } });
	auto capBlob = CompileShader(gpDir / "GPUParticles/MeshMotionCaptureCS.hlsl", "cs_5_0", inc, {});
	auto defVsBlob = CompileShader(gpDir / "GPUParticles/MeshDeferredVS.hlsl", "vs_5_0", inc,
		{ deferredMacros[0], deferredMacros[1], deferredMacros[2], deferredMacros[3], deferredMacros[4], { nullptr, nullptr } });

	ComPtr<ID3D11ComputeShader> emitCS, simCS, capCS;
	ComPtr<ID3D11VertexShader> defVS;
	ComPtr<ID3D11GeometryShader> soGS;
	assert(SUCCEEDED(device->CreateComputeShader(emitBlob->GetBufferPointer(), emitBlob->GetBufferSize(), nullptr, &emitCS)));
	assert(SUCCEEDED(device->CreateComputeShader(simBlob->GetBufferPointer(), simBlob->GetBufferSize(), nullptr, &simCS)));
	assert(SUCCEEDED(device->CreateComputeShader(capBlob->GetBufferPointer(), capBlob->GetBufferSize(), nullptr, &capCS)));
	assert(SUCCEEDED(device->CreateVertexShader(defVsBlob->GetBufferPointer(), defVsBlob->GetBufferSize(), nullptr, &defVS)));

	const D3D11_SO_DECLARATION_ENTRY soDecl[] = {
		{ 0, "SV_POSITION", 0, 0, 4, 0 },
		{ 0, "POSITION", 1, 0, 4, 0 },
		{ 0, "POSITION", 2, 0, 4, 0 },
		{ 0, "TEXCOORD", 15, 0, 2, 0 },
	};
	const UINT soStride = sizeof(StreamOutVertex);
	assert(SUCCEEDED(device->CreateGeometryShaderWithStreamOutput(
		defVsBlob->GetBufferPointer(), defVsBlob->GetBufferSize(), soDecl, 4, &soStride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &soGS)));

	// Pool layout: static Opaque id=0 (slotBase=0, quota=64, auxBase=0, gen=7)
	// Dynamic Opaque id=2 (slotBase=64, quota=64, auxBase=64, gen=1 initially, then gen=2 on ABA respawn)
	constexpr uint32_t kTotalSlots = 128u;
	constexpr uint32_t kTotalStates = 128u;
	constexpr uint32_t kEmitterRows = 4u;
	constexpr uint64_t kMeshGen = 0x1122334455667788ull;
	constexpr uint32_t kMainToken = 0x42u;

	std::vector<uint32_t> deadListInit(kTotalSlots);
	for (uint32_t i = 0; i < 64u; ++i) {
		deadListInit[i] = 63u - i;
		deadListInit[64u + i] = 63u - i;
	}
	std::vector<uint32_t> deadCountInit = { 64u, 64u, 64u, 64u };
	ComPtr<ID3D11ShaderResourceView> particleSRV, stateSRV, historySRV, simDataSRV, prefixSRV, activeSlabsSRV, meshMetaSRV, renderSRV, chunksSRV, vertSRV, triSRV, drawSRV, surfSRV;
	ComPtr<ID3D11UnorderedAccessView> particleUAV, deadListUAV, deadCountUAV, stateUAV, historyUAV;

	auto particleBuf = CreateStructuredBuffer(device.Get(), sizeof(ParticleData), kTotalSlots, nullptr, true, &particleSRV, &particleUAV);
	auto deadListBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), kTotalSlots, deadListInit.data(), true, nullptr, &deadListUAV);
	auto deadCountBuf = CreateStructuredBuffer(device.Get(), sizeof(uint32_t), kEmitterRows, deadCountInit.data(), true, nullptr, &deadCountUAV);
	auto stateBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesMesh::State), kTotalStates, nullptr, true, &stateSRV, &stateUAV);
	auto historyBuf = CreateStructuredBuffer(device.Get(), sizeof(MeshMotionHistory), kTotalStates, nullptr, true, &historySRV, &historyUAV);

	// 1 particle per emitter: static at (10,20,30) vel (10,0,0), dynamic at (100,200,300) vel (20,0,0)
	std::vector<GPUParticlesBatch::InstanceSimData> simData(kEmitterRows);
	auto initSimRow = [&](uint32_t id, float px, float py, float pz, float vx, uint32_t slotBase) {
		auto& s = simData[id];
		s.positionAndRadius[0] = px; s.positionAndRadius[1] = py; s.positionAndRadius[2] = pz; s.positionAndRadius[3] = 0.0f;
		s.prevPositionAndSpread[0] = px; s.prevPositionAndSpread[1] = py; s.prevPositionAndSpread[2] = pz; s.prevPositionAndSpread[3] = 0.0f;
		s.directionAndSpeedMin[0] = 1.0f; s.directionAndSpeedMin[3] = vx;
		s.gravityAndSpeedMax[3] = vx;
		s.lifeAndShapeBias[0] = 5.0f; s.lifeAndShapeBias[1] = 5.0f;
		s.slotParams[0] = slotBase; s.slotParams[1] = 64u; s.slotParams[2] = id; s.slotParams[3] = id;
		s.shapeParams[0] = 0u; s.shapeParams[2] = 1u; s.shapeParams[3] = id;
		s.overrides[0] = 1.0f; s.overrides[1] = 1.0f; s.overrides[2] = 1.0f;
	};
	initSimRow(0u, 10.0f, 20.0f, 30.0f, 10.0f, 0u);
	initSimRow(2u, 100.0f, 200.0f, 300.0f, 20.0f, 64u);
	auto simDataBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::InstanceSimData), kEmitterRows, simData.data(), false, &simDataSRV, nullptr);

	std::vector<GPUParticlesBatch::EmitPrefixEntry> prefixes = {
		{ 1u, 0u, 0u, 1u },
		{ 2u, 1u, 2u, 1u }
	};
	auto prefixBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::EmitPrefixEntry), 2u, prefixes.data(), false, &prefixSRV, nullptr);

	std::vector<GPUParticlesBatch::ActiveSlabChunk> chunks = {
		{ 0u, 0u },
		{ 64u, 2u }
	};
	auto chunksBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesBatch::ActiveSlabChunk), 2u, chunks.data(), false, &chunksSRV, nullptr);

	GPUParticlesMesh::Config cfg{};
	cfg.valid = true;
	cfg.axisScale = { 1.0f, 1.0f, 1.0f };
	std::vector<GPUParticlesMesh::EmitterGpu> meshMeta(kEmitterRows);
	meshMeta[0] = GPUParticlesMesh::BuildEmitterGpu(cfg, { 0, 0, 0, 1 }, 0u, 64u, 0u, 0u, kMeshGen, 10u, kMainToken, 7u);
	meshMeta[2] = GPUParticlesMesh::BuildEmitterGpu(cfg, { 0, 0, 0, 1 }, 64u, 64u, 64u, 2u, kMeshGen, 10u, kMainToken, 1u);
	auto meshMetaBuf = CreateStructuredBuffer(device.Get(), sizeof(GPUParticlesMesh::EmitterGpu), kEmitterRows, meshMeta.data(), false, &meshMetaSRV, nullptr);

	// 272B EmitterRenderData x 4
	std::vector<uint8_t> renderDataBytes(kEmitterRows * 272u, 0u);
	auto initRenderRow = [&](uint32_t id, uint32_t slotBase) {
		uint8_t* row = renderDataBytes.data() + id * 272u;
		float one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		for (int k = 0; k < 4; ++k) {
			std::memcpy(row + k * 16, one, 16);
			std::memcpy(row + 64 + k * 16, one, 16);
		}
		uint32_t sp[4] = { 0u, id, slotBase, 64u };
		std::memcpy(row + 160, sp, 16);
	};
	initRenderRow(0u, 0u);
	initRenderRow(2u, 64u);
	auto renderBuf = CreateStructuredBuffer(device.Get(), 272u, kEmitterRows, renderDataBytes.data(), false, &renderSRV, nullptr);

	std::array<MeshVertex, 3> verts{};
	verts[0].position[0] = 0.0f; verts[0].position[1] = 0.0f; verts[0].position[2] = 0.0f;
	verts[1].position[0] = 1.0f; verts[1].position[1] = 0.0f; verts[1].position[2] = 0.0f;
	verts[2].position[0] = 0.0f; verts[2].position[1] = 1.0f; verts[2].position[2] = 0.0f;
	auto vertBuf = CreateStructuredBuffer(device.Get(), sizeof(MeshVertex), 3u, verts.data(), false, &vertSRV, nullptr);
	GPUParticlesCross::UInt4 tri{ 0u, 1u, 2u, 0u };
	auto triBuf = CreateStructuredBuffer(device.Get(), 16u, 1u, &tri, false, &triSRV, nullptr);
	std::array<GPUParticlesCross::UInt4, kEmitterRows> draws{};
	draws[0] = { 0u, 1u, 0u, 1u };
	draws[2] = { 0u, 1u, 0u, 1u };
	auto drawBuf = CreateStructuredBuffer(device.Get(), 16u, kEmitterRows, draws.data(), false, &drawSRV, nullptr);
	SurfaceGpu surf{};
	auto surfBuf = CreateStructuredBuffer(device.Get(), sizeof(SurfaceGpu), 1u, &surf, false, &surfSRV, nullptr);

	GPUParticlesCross::UInt4 expPub{ static_cast<uint32_t>(kMeshGen & 0xFFFFFFFFull), static_cast<uint32_t>(kMeshGen >> 32), 10u, kMainToken };
	auto pubCB = CreateCB(device.Get(), 16u, &expPub);
	EmitBatchedCBData emitCbData{ 2u, 2u, 10u, 0u };
	auto emitCB = CreateCB(device.Get(), sizeof(emitCbData), &emitCbData);
	SimulateBatchedCBData simCbData{ 0.05f, 2u, { 0u, 0u } };
	auto simCB = CreateCB(device.Get(), sizeof(simCbData), &simCbData);
	MeshCaptureConstants capCbData{
		{ static_cast<uint32_t>(kMeshGen & 0xFFFFFFFFull), static_cast<uint32_t>(kMeshGen >> 32), 10u, kMainToken },
		{ 100u, 10u, 2u, 1u }
	};
	auto capCB = CreateCB(device.Get(), sizeof(capCbData), &capCbData);

	// 1) Emit static (gen=7) + dynamic (gen=1) at simFrame=10
	{
		ID3D11UnorderedAccessView* uavs[4] = { particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get(), stateUAV.Get() };
		ID3D11ShaderResourceView* srvs[3] = { simDataSRV.Get(), prefixSRV.Get(), meshMetaSRV.Get() };
		ID3D11Buffer* cbs[4] = { emitCB.Get(), nullptr, nullptr, pubCB.Get() };
		ctx->CSSetShader(emitCS.Get(), nullptr, 0);
		ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		ctx->CSSetShaderResources(0, 3, srvs);
		ctx->CSSetConstantBuffers(0, 4, cbs);
		ctx->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[4]{}; ID3D11ShaderResourceView* nullSrvs[3]{};
		ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 3, nullSrvs);
	}
	auto states10 = Readback<GPUParticlesMesh::State>(device.Get(), ctx.Get(), stateBuf.Get(), kTotalStates);
	const uint32_t staticToken = ExpectedBirthToken(7u, 10u);
	const uint32_t dynToken1 = ExpectedBirthToken(1u, 10u);
	assert(states10[0u].valid == staticToken);
	assert(states10[64u].valid == dynToken1);

	// 2) Capture frame (csFrame=100, simFrame=10) via 1 batched MeshMotionCaptureCS dispatch
	{
		ID3D11ShaderResourceView* srvs[5] = { particleSRV.Get(), stateSRV.Get(), meshMetaSRV.Get(), renderSRV.Get(), chunksSRV.Get() };
		ID3D11UnorderedAccessView* uavs[1] = { historyUAV.Get() };
		ID3D11Buffer* cbs[1] = { capCB.Get() };
		ctx->CSSetShader(capCS.Get(), nullptr, 0);
		ctx->CSSetShaderResources(0, 5, srvs);
		ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		ctx->CSSetConstantBuffers(0, 1, cbs);
		ctx->Dispatch(2, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[1]{}; ID3D11ShaderResourceView* nullSrvs[5]{};
		ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 5, nullSrvs);
	}
	auto hist100 = Readback<MeshMotionHistory>(device.Get(), ctx.Get(), historyBuf.Get(), kTotalStates);
	assert(hist100[0u].identity.x == 100u && hist100[0u].identity.y == 10u && hist100[0u].identity.z == 0u && hist100[0u].identity.w == staticToken);
	assert(hist100[64u].identity.x == 100u && hist100[64u].identity.y == 10u && hist100[64u].identity.z == 2u && hist100[64u].identity.w == dynToken1);
	const float capturedDynX = hist100[64u].positionAndSize.x;
	const float capturedStaticX = hist100[0u].positionAndSize.x;

	// 3) Advance to simFrame=11 (SimulateBatchedCS dt=0.05) -> both particles move forward in X, birthTokens preserved
	expPub.z = 11u;
	ctx->UpdateSubresource(pubCB.Get(), 0, nullptr, &expPub, 0, 0);
	meshMeta[0].publication.z = 11u;
	meshMeta[2].publication.z = 11u;
	ctx->UpdateSubresource(meshMetaBuf.Get(), 0, nullptr, meshMeta.data(), 0, 0);
	{
		ID3D11UnorderedAccessView* uavs[4] = { particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get(), stateUAV.Get() };
		ID3D11ShaderResourceView* srvs[3] = { simDataSRV.Get(), chunksSRV.Get(), meshMetaSRV.Get() };
		ID3D11Buffer* cbs[4] = { simCB.Get(), nullptr, nullptr, pubCB.Get() };
		ctx->CSSetShader(simCS.Get(), nullptr, 0);
		ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		ctx->CSSetShaderResources(0, 3, srvs);
		ctx->CSSetConstantBuffers(0, 4, cbs);
		ctx->Dispatch(2, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[4]{}; ID3D11ShaderResourceView* nullSrvs[3]{};
		ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 3, nullSrvs);
	}
	auto states11 = Readback<GPUParticlesMesh::State>(device.Get(), ctx.Get(), stateBuf.Get(), kTotalStates);
	auto parts11 = Readback<ParticleData>(device.Get(), ctx.Get(), particleBuf.Get(), kTotalSlots);
	assert(states11[0u].valid == staticToken && states11[64u].valid == dynToken1);
	assert(parts11[0u].position[0] > capturedStaticX + 0.4f);
	assert(parts11[64u].position[0] > capturedDynX + 0.8f);

	// Helper to run MeshDeferredVS + StreamOut for an emitter at csFrame=101, simFrame=11
	D3D11_BUFFER_DESC soDesc{};
	soDesc.ByteWidth = sizeof(StreamOutVertex) * 192u;
	soDesc.Usage = D3D11_USAGE_DEFAULT;
	soDesc.BindFlags = D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER;
	ComPtr<ID3D11Buffer> soBuf;
	assert(SUCCEEDED(device->CreateBuffer(&soDesc, nullptr, &soBuf)));

	FrameBufferCB fb{};
	for (int m = 0; m < 10; ++m)
		for (int i = 0; i < 4; ++i)
			fb.matrices[m][i][i] = 1.0f;
	fb.cameraPreviousPosAdjust[0] = 0.0f;
	auto fbCB = CreateCB(device.Get(), sizeof(FrameBufferCB), &fb);

	ComPtr<ID3D11ShaderReflection> vsReflect;
	assert(SUCCEEDED(D3DReflect(defVsBlob->GetBufferPointer(), defVsBlob->GetBufferSize(), IID_PPV_ARGS(&vsReflect))));
	D3D11_SHADER_DESC vsShaderDesc{};
	assert(SUCCEEDED(vsReflect->GetDesc(&vsShaderDesc)));
	std::string sharedCbName;
	for (UINT i = 0; i < vsShaderDesc.BoundResources; ++i) {
		D3D11_SHADER_INPUT_BIND_DESC rb{};
		if (SUCCEEDED(vsReflect->GetResourceBindingDesc(i, &rb)) && rb.Type == D3D_SIT_CBUFFER && rb.BindPoint == 5u) {
			sharedCbName = rb.Name;
			break;
		}
	}
	assert(!sharedCbName.empty());
	auto* sharedCbReflect = vsReflect->GetConstantBufferByName(sharedCbName.c_str());
	D3D11_SHADER_BUFFER_DESC sharedBufDesc{};
	assert(SUCCEEDED(sharedCbReflect->GetDesc(&sharedBufDesc)));
	UINT fcOffset = UINT_MAX;
	for (UINT v = 0; v < sharedBufDesc.Variables; ++v) {
		D3D11_SHADER_VARIABLE_DESC vd{};
		if (SUCCEEDED(sharedCbReflect->GetVariableByIndex(v)->GetDesc(&vd)) && vd.Name &&
			std::string(vd.Name).find("FrameCountAlwaysActive") != std::string::npos) {
			fcOffset = vd.StartOffset;
			break;
		}
	}
	assert(fcOffset != UINT_MAX);
	std::vector<uint8_t> sharedBytes(sharedBufDesc.Size, 0u);
	const uint32_t rawCSFrame101 = 101u;
	std::memcpy(sharedBytes.data() + fcOffset, &rawCSFrame101, sizeof(uint32_t));
	auto sharedCB = CreateCB(device.Get(), sharedBufDesc.Size, sharedBytes.data());

	DrawPublication drawPub{};
	drawPub.publication = { static_cast<uint32_t>(kMeshGen & 0xFFFFFFFFull), static_cast<uint32_t>(kMeshGen >> 32), 11u, kMainToken };
	drawPub.main = { kMainToken, 0x222u, 11u, 1u };
	drawPub.expected = { static_cast<uint32_t>(kMeshGen & 0xFFFFFFFFull), static_cast<uint32_t>(kMeshGen >> 32), kMainToken, 0x222u };
	drawPub.control = { 11u, kMainToken, 64u, 0u };
	auto drawPubCB = CreateCB(device.Get(), sizeof(drawPub), &drawPub);

	SurfacePublication surfPub{ 11u, 101u, 1u, 0u };
	auto surfPubCB = CreateCB(device.Get(), sizeof(surfPub), &surfPub);

	auto drawDeferredSO = [&](uint32_t emitterIdx, uint32_t slotBase, bool bindHistory) {
		RawEmitterCB em{};
		em.SetUInt(200, 64u);       // maxParticles
		em.SetUInt(236, emitterIdx); // emitterIndex
		em.SetUInt(224, slotBase);   // slotBase
		auto emCB = CreateCB(device.Get(), sizeof(em), &em);
		ID3D11Buffer* vsCbs[14]{};
		vsCbs[0] = emCB.Get(); vsCbs[4] = drawPubCB.Get(); vsCbs[5] = sharedCB.Get();
		vsCbs[9] = surfPubCB.Get(); vsCbs[12] = fbCB.Get();
		ctx->VSSetConstantBuffers(0, 14, vsCbs);
		ID3D11ShaderResourceView* c0[3] = { particleSRV.Get(), nullptr, renderSRV.Get() };
		ctx->VSSetShaderResources(0, 3, c0);
		ID3D11ShaderResourceView* g0[6] = {
			vertSRV.Get(), triSRV.Get(), meshMetaSRV.Get(), stateSRV.Get(), drawSRV.Get(),
			bindHistory ? historySRV.Get() : nullptr
		};
		ctx->VSSetShaderResources(11, 6, g0);
		ID3D11ShaderResourceView* s110 = surfSRV.Get();
		ctx->VSSetShaderResources(110, 1, &s110);
		ctx->VSSetShader(defVS.Get(), nullptr, 0);
		ctx->GSSetShader(soGS.Get(), nullptr, 0);
		ctx->PSSetShader(nullptr, nullptr, 0);
		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ID3D11Buffer* soTargets[1] = { soBuf.Get() };
		UINT offsets[1] = { 0u };
		ctx->SOSetTargets(1, soTargets, offsets);
		ctx->DrawInstanced(3u, 64u, 0u, 0u);
		ID3D11Buffer* nullTargets[1] = { nullptr };
		ctx->SOSetTargets(1, nullTargets, offsets);
		ctx->GSSetShader(nullptr, nullptr, 0);
		return Readback<StreamOutVertex>(device.Get(), ctx.Get(), soBuf.Get(), 3u);
	};

	// Verify static & dynamic emit valid history (prevWorldPos matches captured frame 100 pose!)
	auto staticOut = drawDeferredSO(0u, 0u, true);
	assert(staticOut[0].meshFlags[0] == 1u);
	assert(Near(staticOut[0].worldPos[0], parts11[0u].position[0]));
	assert(Near(staticOut[0].prevWorldPos[0], capturedStaticX));

	auto dynOut = drawDeferredSO(2u, 64u, true);
	assert(dynOut[0].meshFlags[0] == 1u);
	assert(Near(dynOut[0].worldPos[0], parts11[64u].position[0]));
	assert(Near(dynOut[0].prevWorldPos[0], capturedDynX));

	// 4) Graceful fallback when t16 = nullptr (runtime.motion unavailable)
	auto nullHistOut = drawDeferredSO(2u, 64u, false);
	assert(nullHistOut[0].meshFlags[0] == 1u);
	assert(Near(nullHistOut[0].prevWorldPos[0], nullHistOut[0].worldPos[0]));

	// 5) 1-frame ABA Negative Control: dynamic instance 2 evicted & respawned with instanceGeneration=2 at simFrame=11
	//    on the SAME globalInstanceId=2, slotBase=64, auxBase=64 while OpaqueMeshHistory[64] still holds frame 100 (gen=1)!
	meshMeta[2] = GPUParticlesMesh::BuildEmitterGpu(cfg, { 0, 0, 0, 1 }, 64u, 64u, 64u, 2u, kMeshGen, 11u, kMainToken, 2u);
	ctx->UpdateSubresource(meshMetaBuf.Get(), 0, nullptr, meshMeta.data(), 0, 0);
	// Reset slot 64 particle and freelist count=64, emit 1 new particle at x=500 with gen=2
	std::vector<ParticleData> resetParts = Readback<ParticleData>(device.Get(), ctx.Get(), particleBuf.Get(), kTotalSlots);
	resetParts[64u] = ParticleData{};
	ctx->UpdateSubresource(particleBuf.Get(), 0, nullptr, resetParts.data(), 0, 0);
	ctx->UpdateSubresource(deadCountBuf.Get(), 0, nullptr, deadCountInit.data(), 0, 0);
	initSimRow(2u, 500.0f, 200.0f, 300.0f, 0.0f, 64u);
	simData[0].shapeParams[2] = 0u;
	ctx->UpdateSubresource(simDataBuf.Get(), 0, nullptr, simData.data(), 0, 0);
	std::vector<GPUParticlesBatch::EmitPrefixEntry> abaPrefix = { { 1u, 0u, 2u, 1u } };
	ctx->UpdateSubresource(prefixBuf.Get(), 0, nullptr, abaPrefix.data(), 0, 0);
	emitCbData = { 1u, 1u, 11u, 0u };
	ctx->UpdateSubresource(emitCB.Get(), 0, nullptr, &emitCbData, 0, 0);
	{
		ID3D11UnorderedAccessView* uavs[4] = { particleUAV.Get(), deadListUAV.Get(), deadCountUAV.Get(), stateUAV.Get() };
		ID3D11ShaderResourceView* srvs[3] = { simDataSRV.Get(), prefixSRV.Get(), meshMetaSRV.Get() };
		ID3D11Buffer* cbs[4] = { emitCB.Get(), nullptr, nullptr, pubCB.Get() };
		ctx->CSSetShader(emitCS.Get(), nullptr, 0);
		ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
		ctx->CSSetShaderResources(0, 3, srvs);
		ctx->CSSetConstantBuffers(0, 4, cbs);
		ctx->Dispatch(1, 1, 1);
		ID3D11UnorderedAccessView* nullUavs[4]{}; ID3D11ShaderResourceView* nullSrvs[3]{};
		ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 3, nullSrvs);
	}
	auto statesABA = Readback<GPUParticlesMesh::State>(device.Get(), ctx.Get(), stateBuf.Get(), kTotalStates);
	const uint32_t dynToken2 = ExpectedBirthToken(2u, 11u);
	assert(statesABA[64u].valid == dynToken2 && dynToken2 != dynToken1);
	// History still has (csFrame=100, emitter=2, dynToken1); DeferredVS at csFrame=101 MUST reject stale history and fallback to worldPos!
	auto abaOut = drawDeferredSO(2u, 64u, true);
	assert(abaOut[0].meshFlags[0] == 1u);
	assert(Near(abaOut[0].worldPos[0], 500.0f));
	assert(Near(abaOut[0].prevWorldPos[0], 500.0f));

	std::printf("UNIFIED_OPAQUE_MESH_MOTION_WARP_PROBE=PASS\n");
	return 0;
}
