#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "GPUParticlesRibbon.h"

using Microsoft::WRL::ComPtr;

namespace
{
	struct alignas(16) ProbeEmitterData
	{
		float position[3]{};
		float radius = 1.0f;
		float direction[3]{ 0.0f, 0.0f, 1.0f };
		float spread = 0.25f;
		float gravity[3]{};
		float spawnRate = 60.0f;
		float lifeMin = 0.04f;
		float lifeMax = 0.05f;
		float softness = 0.0f;
		float softenNearFade = 0.0f;
		float sizeKeys[4][4]{};
		float colorKeys[4][4]{};
		float speedMinMax[2]{ 10.0f, 20.0f };
		uint32_t maxParticles = 16;
		uint32_t textureIndex = 0xFFFFFFFFu;
		float prevPosition[3]{};
		float spawnRateDistance = 0.0f;
		uint32_t slotBase = 0;
		uint32_t maxSpawnPerFrame = 64;
		uint32_t spawnCount = 0;
		uint32_t emitterIndex = 0;
		float halfExtents[3]{};
		float shapeHeight = 0.0f;
		float shapeScale[3]{ 1.0f, 1.0f, 1.0f };
		float shapeJitter = 0.0f;
		uint32_t shapeType = 0;
		uint32_t shapeMode = 0;
		float surfaceBias = 0.0f;
		uint32_t pointCount = 0;
		uint32_t groupParams[4]{};
	};
	static_assert(sizeof(ProbeEmitterData) == 304);

	struct alignas(16) ProbePerFrameData
	{
		float deltaTimeAndTime[2]{};
		uint32_t frameIndex = 0;
		uint32_t padding0 = 0;
		float cameraPosAdjust[4]{};
		float debugParticlePos[4]{};
		float cameraView[16]{};
		float cameraProj[16]{};
		float cameraViewProj[16]{};
		float cameraViewInverse[16]{};
	};
	static_assert(sizeof(ProbePerFrameData) == 304);

	struct alignas(16) ProbeParticleData
	{
		float position[3]{};
		float life = 0.0f;
		float velocity[3]{};
		float maxLife = 0.0f;
		float size = 0.0f;
		float color[3]{};
		uint32_t emitterIndex = 0;
		float padding[3]{};
	};
	static_assert(sizeof(ProbeParticleData) == 64);

	void HR(HRESULT hr)
	{
		if (FAILED(hr)) {
			throw std::runtime_error("D3D11 HRESULT failed: " + std::to_string(static_cast<unsigned>(hr)));
		}
	}

	void Check(bool cond, const char* msg)
	{
		if (!cond) {
			throw std::runtime_error(msg);
		}
	}

	class ShaderInclude final : public ID3DInclude
	{
	public:
		ShaderInclude(std::filesystem::path a_root, std::filesystem::path a_pkgRoot) :
			root_(std::move(a_root)), pkgRoot_(std::move(a_pkgRoot)) {}

		HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR pFileName, LPCVOID, LPCVOID* ppData, UINT* pBytes) override
		{
			std::filesystem::path full = root_ / pFileName;
			std::ifstream ifs(full, std::ios::binary);
			if (!ifs.is_open() && !pkgRoot_.empty()) {
				full = pkgRoot_ / pFileName;
				ifs.open(full, std::ios::binary);
			}
			if (!ifs.is_open())
				return E_FAIL;
			std::ostringstream oss;
			oss << ifs.rdbuf();
			std::string content = oss.str();
			char* buf = new char[content.size()];
			std::memcpy(buf, content.data(), content.size());
			*ppData = buf;
			*pBytes = static_cast<UINT>(content.size());
			return S_OK;
		}

		HRESULT __stdcall Close(LPCVOID pData) override
		{
			delete[] static_cast<const char*>(pData);
			return S_OK;
		}

	private:
		std::filesystem::path root_;
		std::filesystem::path pkgRoot_;
	};

	ComPtr<ID3D11ComputeShader> CompileCS(
		ID3D11Device* device,
		const std::filesystem::path& shaderRoot,
		const std::filesystem::path& pkgRoot,
		const wchar_t* relPath,
		const std::vector<D3D_SHADER_MACRO>& defines)
	{
		ShaderInclude inc(shaderRoot, pkgRoot);
		std::filesystem::path fullPath = shaderRoot / relPath;
		ComPtr<ID3DBlob> code, errs;
		HRESULT hr = D3DCompileFromFile(
			fullPath.c_str(),
			defines.empty() ? nullptr : defines.data(),
			&inc,
			"main",
			"cs_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS,
			0,
			&code,
			&errs);
		if (FAILED(hr)) {
			std::string msg = errs ? std::string(static_cast<const char*>(errs->GetBufferPointer()), errs->GetBufferSize()) : "compile error";
			throw std::runtime_error("D3DCompileFromFile failed: " + msg);
		}
		ComPtr<ID3D11ComputeShader> cs;
		HR(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs));
		return cs;
	}

	struct RWBuf
	{
		ComPtr<ID3D11Buffer> buf;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11UnorderedAccessView> uav;
		UINT byteWidth = 0;
	};

	RWBuf MakeRWBuf(ID3D11Device* device, ID3D11DeviceContext* ctx, UINT count, UINT stride)
	{
		RWBuf out{};
		out.byteWidth = count * stride;
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = out.byteWidth;
		desc.StructureByteStride = stride;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		HR(device->CreateBuffer(&desc, nullptr, &out.buf));
		HR(device->CreateShaderResourceView(out.buf.Get(), nullptr, &out.srv));
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.NumElements = count;
		HR(device->CreateUnorderedAccessView(out.buf.Get(), &uavDesc, &out.uav));
		UINT zero[4]{};
		ctx->ClearUnorderedAccessViewUint(out.uav.Get(), zero);
		return out;
	}

	template <typename T>
	ComPtr<ID3D11Buffer> MakeCB(ID3D11Device* device)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = sizeof(T);
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		ComPtr<ID3D11Buffer> cb;
		HR(device->CreateBuffer(&desc, nullptr, &cb));
		return cb;
	}

	template <typename T>
	void UpdateCB(ID3D11DeviceContext* ctx, ID3D11Buffer* cb, const T& val)
	{
		D3D11_MAPPED_SUBRESOURCE mapped{};
		HR(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
		std::memcpy(mapped.pData, &val, sizeof(T));
		ctx->Unmap(cb, 0);
	}

	template <typename T>
	std::vector<T> ReadBack(ID3D11Device* device, ID3D11DeviceContext* ctx, const RWBuf& src)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = src.byteWidth;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Buffer> staging;
		HR(device->CreateBuffer(&desc, nullptr, &staging));
		ctx->CopyResource(staging.Get(), src.buf.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		HR(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		std::vector<T> out(src.byteWidth / sizeof(T));
		std::memcpy(out.data(), mapped.pData, src.byteWidth);
		ctx->Unmap(staging.Get(), 0);
		return out;
	}

	void UnbindAllCS(ID3D11DeviceContext* ctx)
	{
		ID3D11ShaderResourceView* srvs[4]{};
		ID3D11UnorderedAccessView* uavs[6]{};
		ID3D11Buffer* cbs[4]{};
		ctx->CSSetShaderResources(0, 4, srvs);
		ctx->CSSetUnorderedAccessViews(0, 6, uavs, nullptr);
		ctx->CSSetConstantBuffers(0, 4, cbs);
		ctx->CSSetShader(nullptr, nullptr, 0);
	}

	struct FlowConfig
	{
		uint32_t dense = 0;
		uint32_t slotBase = 0;
		uint32_t chainBase = 0;
		uint32_t quota = 8;
		uint32_t emitterIndex = 0;
		float pos[3]{};
		uint64_t sequence = 0;
	};

	struct RunResult
	{
		std::vector<GPUParticlesRibbon::ChainStream> streams;
		std::vector<uint32_t> counters;
		std::vector<GPUParticlesRibbon::Endpoint> endpoints;
		uint32_t endpointStride = 8;
	};

	RunResult RunScenario(
		ID3D11Device* device,
		ID3D11DeviceContext* ctx,
		ID3D11ComputeShader* emitCS,
		ID3D11ComputeShader* simulateCS,
		ID3D11ComputeShader* resetCS,
		ID3D11ComputeShader* chainCS,
		ID3D11ComputeShader* prepareCS,
		bool invertedSimBeforeEmit,
		uint32_t quota = 8,
		uint32_t endpointStride = 8)
	{
		constexpr uint32_t kNumFlows = 2;
		const uint32_t totalParticles = kNumFlows * quota;
		const uint32_t totalEndpoints = kNumFlows * endpointStride + quota;

		RWBuf particles = MakeRWBuf(device, ctx, totalParticles, sizeof(ProbeParticleData));
		RWBuf deadList = MakeRWBuf(device, ctx, totalParticles, sizeof(uint32_t));
		RWBuf deadCounts = MakeRWBuf(device, ctx, kNumFlows, sizeof(uint32_t));
		RWBuf slots = MakeRWBuf(device, ctx, totalParticles, sizeof(GPUParticlesRibbon::ChainSlot));
		RWBuf streams = MakeRWBuf(device, ctx, kNumFlows, sizeof(GPUParticlesRibbon::ChainStream));
		RWBuf receipts = MakeRWBuf(device, ctx, totalParticles, sizeof(GPUParticlesRibbon::BirthReceipt));
		RWBuf endpoints = MakeRWBuf(device, ctx, totalEndpoints, sizeof(GPUParticlesRibbon::Endpoint));
		RWBuf counters = MakeRWBuf(device, ctx, 8, sizeof(uint32_t));
		RWBuf dummyHistory = MakeRWBuf(device, ctx, 1, sizeof(GPUParticlesRibbon::HistoryPoint));

		std::array<ComPtr<ID3D11ShaderResourceView>, kNumFlows> streamSRVs;
		std::array<ComPtr<ID3D11UnorderedAccessView>, kNumFlows> streamUAVs;
		for (uint32_t f = 0; f < kNumFlows; ++f) {
			D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			sd.Buffer.FirstElement = f;
			sd.Buffer.NumElements = 1;
			HR(device->CreateShaderResourceView(streams.buf.Get(), &sd, &streamSRVs[f]));
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
			ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ud.Buffer.FirstElement = f;
			ud.Buffer.NumElements = 1;
			HR(device->CreateUnorderedAccessView(streams.buf.Get(), &ud, &streamUAVs[f]));
		}

		auto emitterCB = MakeCB<ProbeEmitterData>(device);
		auto perFrameCB = MakeCB<ProbePerFrameData>(device);
		auto ribbonCB = MakeCB<GPUParticlesRibbon::EmitterData>(device);

		std::array<FlowConfig, kNumFlows> flows{
			FlowConfig{ 0u, 0u, 0u, quota, 0u, { 10.0f, 20.0f, 30.0f }, 0ull },
			FlowConfig{ 1u, quota, quota, quota, 1u, { 50.0f, 60.0f, 70.0f }, 0ull }
		};

		auto makeRibbonData = [&](const FlowConfig& fc, uint32_t spawnCount, uint32_t frameIdx) {
			GPUParticlesRibbon::EmitterData r{};
			r.mode = { 1u, 0u, 0u, 0u };
			r.ranges = { fc.chainBase, fc.quota, fc.slotBase, fc.quota };
			r.render = { fc.dense * endpointStride, fc.chainBase, 1u, fc.emitterIndex };
			r.generation = { fc.dense + 1u, 0u, 1u, 0u };
			r.sampling = { 0.01f, 1.0f, 0.05f, 500.0f };
			r.geometry = { 10.0f, 1.0f, 1.0f, 0.0f };
			r.orientation = { 0.0f, 0.0f, 0.0f, 1.0f };
			r.previousSource = { fc.pos[0], fc.pos[1], fc.pos[2] };
			r.currentSource = { fc.pos[0], fc.pos[1], fc.pos[2] };
			r.sourceValid = 1u;
			r.deltaTime = 0.02f;
			r.birth = { static_cast<uint32_t>(fc.sequence), static_cast<uint32_t>(fc.sequence >> 32), spawnCount, 8u };
			r.publication = { frameIdx, 1u, 0u, GPUParticlesRibbon::PublicationFlags(fc.dense) };
			return r;
		};

		auto makeEmitterData = [&](const FlowConfig& fc, uint32_t spawnCount) {
			ProbeEmitterData e{};
			e.position[0] = fc.pos[0];
			e.position[1] = fc.pos[1];
			e.position[2] = fc.pos[2];
			e.prevPosition[0] = fc.pos[0];
			e.prevPosition[1] = fc.pos[1];
			e.prevPosition[2] = fc.pos[2];
			e.radius = 2.0f;
			e.direction[2] = 1.0f;
			e.lifeMin = 0.04f;
			e.lifeMax = 0.05f;
			for (int k = 0; k < 4; ++k) {
				e.sizeKeys[k][0] = 5.0f;
				e.colorKeys[k][0] = 1.0f;
				e.colorKeys[k][1] = 1.0f;
				e.colorKeys[k][2] = 1.0f;
				e.colorKeys[k][3] = 1.0f;
			}
			e.maxParticles = fc.quota;
			e.slotBase = fc.slotBase;
			e.maxSpawnPerFrame = fc.quota;
			e.spawnCount = spawnCount;
			e.emitterIndex = fc.emitterIndex;
			return e;
		};

		// Reset each flow once at initialization.
		for (const auto& fc : flows) {
			auto r = makeRibbonData(fc, 0u, 0u);
			UpdateCB(ctx, ribbonCB.Get(), r);
			ID3D11Buffer* b3 = ribbonCB.Get();
			ctx->CSSetConstantBuffers(3, 1, &b3);
			ID3D11UnorderedAccessView* resetViews[5]{
				particles.uav.Get(), deadList.uav.Get(), deadCounts.uav.Get(), slots.uav.Get(), streamUAVs[fc.dense].Get()
			};
			ctx->CSSetUnorderedAccessViews(0, 5, resetViews, nullptr);
			ctx->CSSetShader(resetCS, nullptr, 0);
			ctx->Dispatch(1, 1, 1);
			UnbindAllCS(ctx);
		}

		// Run 12 frames including 0-spawn frames (frames 3, 4, 7, 10) while particles expire (lifeMax=0.05, dt=0.02).
		const uint32_t spawnSchedule[12] = { 3, 3, 2, 0, 0, 3, 2, 0, 3, 3, 0, 2 };
		for (uint32_t frame = 0; frame < 12; ++frame) {
			ProbePerFrameData pf{};
			pf.deltaTimeAndTime[0] = 0.02f;
			pf.deltaTimeAndTime[1] = 0.02f * static_cast<float>(frame);
			pf.frameIndex = frame + 1u;
			UpdateCB(ctx, perFrameCB.Get(), pf);

			const uint32_t spawns = spawnSchedule[frame];
			if (invertedSimBeforeEmit) {
				for (auto& fc : flows) {
					auto r = makeRibbonData(fc, spawns, frame + 1u);
					fc.sequence += spawns;
					auto e = makeEmitterData(fc, spawns);
					UpdateCB(ctx, ribbonCB.Get(), r);
					UpdateCB(ctx, emitterCB.Get(), e);
					ID3D11Buffer* b01[2]{ emitterCB.Get(), perFrameCB.Get() };
					ID3D11Buffer* b3 = ribbonCB.Get();
					ctx->CSSetConstantBuffers(0, 2, b01);
					ctx->CSSetConstantBuffers(3, 1, &b3);
					ID3D11UnorderedAccessView* simUavs[3]{ particles.uav.Get(), deadList.uav.Get(), deadCounts.uav.Get() };

					ctx->CSSetUnorderedAccessViews(0, 3, simUavs, nullptr);
					ctx->CSSetShader(simulateCS, nullptr, 0);
					ctx->Dispatch((fc.quota + 63u) / 64u, 1, 1);
					UnbindAllCS(ctx);

					if (spawns > 0u) {
						ctx->CSSetConstantBuffers(0, 2, b01);
						ctx->CSSetConstantBuffers(3, 1, &b3);
						ID3D11UnorderedAccessView* emitUavs[4]{ particles.uav.Get(), deadList.uav.Get(), deadCounts.uav.Get(), receipts.uav.Get() };
						ctx->CSSetUnorderedAccessViews(0, 4, emitUavs, nullptr);
						ctx->CSSetShader(emitCS, nullptr, 0);
						ctx->Dispatch(1, 1, 1);
						UnbindAllCS(ctx);

						ctx->CSSetConstantBuffers(3, 1, &b3);
						ID3D11ShaderResourceView* chainSrvs[2]{ particles.srv.Get(), receipts.srv.Get() };
						ctx->CSSetShaderResources(0, 2, chainSrvs);
						ID3D11UnorderedAccessView* chainUavs[3]{ slots.uav.Get(), streamUAVs[fc.dense].Get(), counters.uav.Get() };
						ctx->CSSetUnorderedAccessViews(3, 3, chainUavs, nullptr);
						ctx->CSSetShader(chainCS, nullptr, 0);
						ctx->Dispatch(1, 1, 1);
						UnbindAllCS(ctx);
					}
				}
			} else {
				// U4-A Global 4-Phase Batched Pattern:
				// Phase 1: ALL flows Emit into sharded RibbonBirthReceipts[chainBase + birth].
				std::array<GPUParticlesRibbon::EmitterData, kNumFlows> frameRibbonData{};
				std::array<ProbeEmitterData, kNumFlows> frameEmitterData{};
				for (size_t fi = 0; fi < kNumFlows; ++fi) {
					auto& fc = flows[fi];
					frameRibbonData[fi] = makeRibbonData(fc, spawns, frame + 1u);
					fc.sequence += spawns;
					frameEmitterData[fi] = makeEmitterData(fc, spawns);
					if (spawns > 0u) {
						UpdateCB(ctx, ribbonCB.Get(), frameRibbonData[fi]);
						UpdateCB(ctx, emitterCB.Get(), frameEmitterData[fi]);
						ID3D11Buffer* b01[2]{ emitterCB.Get(), perFrameCB.Get() };
						ID3D11Buffer* b3 = ribbonCB.Get();
						ctx->CSSetConstantBuffers(0, 2, b01);
						ctx->CSSetConstantBuffers(3, 1, &b3);
						ID3D11UnorderedAccessView* emitUavs[4]{ particles.uav.Get(), deadList.uav.Get(), deadCounts.uav.Get(), receipts.uav.Get() };
						ctx->CSSetUnorderedAccessViews(0, 4, emitUavs, nullptr);
						ctx->CSSetShader(emitCS, nullptr, 0);
						ctx->Dispatch(1, 1, 1);
						UnbindAllCS(ctx);
					}
				}
				// Phase 2: ALL flows Simulate (after all Emits have finished).
				for (size_t fi = 0; fi < kNumFlows; ++fi) {
					UpdateCB(ctx, emitterCB.Get(), frameEmitterData[fi]);
					ID3D11Buffer* b01[2]{ emitterCB.Get(), perFrameCB.Get() };
					ctx->CSSetConstantBuffers(0, 2, b01);
					ID3D11UnorderedAccessView* simUavs[3]{ particles.uav.Get(), deadList.uav.Get(), deadCounts.uav.Get() };
					ctx->CSSetUnorderedAccessViews(0, 3, simUavs, nullptr);
					ctx->CSSetShader(simulateCS, nullptr, 0);
					ctx->Dispatch((flows[fi].quota + 63u) / 64u, 1, 1);
					UnbindAllCS(ctx);
				}
				// Phase 3: ALL flows FinishChain reading sharded RibbonReceipts[chainBase + birth].
				for (size_t fi = 0; fi < kNumFlows; ++fi) {
					UpdateCB(ctx, ribbonCB.Get(), frameRibbonData[fi]);
					ID3D11Buffer* b3 = ribbonCB.Get();
					ctx->CSSetConstantBuffers(3, 1, &b3);
					ID3D11ShaderResourceView* chainSrvs[2]{ particles.srv.Get(), receipts.srv.Get() };
					ctx->CSSetShaderResources(0, 2, chainSrvs);
					ID3D11UnorderedAccessView* chainUavs[3]{ slots.uav.Get(), streamUAVs[flows[fi].dense].Get(), counters.uav.Get() };
					ctx->CSSetUnorderedAccessViews(3, 3, chainUavs, nullptr);
					ctx->CSSetShader(chainCS, nullptr, 0);
					ctx->Dispatch(1, 1, 1);
					UnbindAllCS(ctx);
				}
			}
		}

		// Publish endpoints for both flows via RibbonPrepareCS.
		for (const auto& fc : flows) {
			auto r = makeRibbonData(fc, 0u, 12u);
			UpdateCB(ctx, ribbonCB.Get(), r);
			ID3D11Buffer* b3 = ribbonCB.Get();
			ctx->CSSetConstantBuffers(3, 1, &b3);
			ID3D11ShaderResourceView* prepSrvs[4]{ particles.srv.Get(), dummyHistory.srv.Get(), slots.srv.Get(), streamSRVs[fc.dense].Get() };
			ctx->CSSetShaderResources(0, 4, prepSrvs);
			ID3D11UnorderedAccessView* prepUav = endpoints.uav.Get();
			ctx->CSSetUnorderedAccessViews(0, 1, &prepUav, nullptr);
			ctx->CSSetShader(prepareCS, nullptr, 0);
			ctx->Dispatch(1, 1, 1);
			UnbindAllCS(ctx);
		}

		RunResult res{};
		res.streams = ReadBack<GPUParticlesRibbon::ChainStream>(device, ctx, streams);
		res.counters = ReadBack<uint32_t>(device, ctx, counters);
		res.endpoints = ReadBack<GPUParticlesRibbon::Endpoint>(device, ctx, endpoints);
		res.endpointStride = endpointStride;
		return res;
	}
}

int main(int argc, char** argv)
{
	try {
		std::filesystem::path shaderRoot = (argc > 1) ? argv[1] : "CommunityShaders/features/GPUParticles/Shaders";
		std::filesystem::path pkgRoot = (argc > 2) ? argv[2] : "CommunityShaders/package/Shaders";

		D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> ctx;
		UINT flags = D3D11_CREATE_DEVICE_DEBUG;
		HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx);
		if (FAILED(hr)) {
			flags = 0;
			HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx));
		}

		ComPtr<ID3D11InfoQueue> infoQueue;
		bool debugLayerOn = SUCCEEDED(device.As(&infoQueue));
		if (debugLayerOn) {
			infoQueue->SetMuteDebugOutput(FALSE);
		}

		D3D_SHADER_MACRO emitDefs[]{ { "GPUPARTICLES_RIBBON_CHAIN", "1" }, { nullptr, nullptr } };
		D3D_SHADER_MACRO resetDefs[]{ { "GPUPARTICLES_RIBBON_RESET", "1" }, { nullptr, nullptr } };
		auto emitCS = CompileCS(device.Get(), shaderRoot, pkgRoot, L"GPUParticles/EmitCS.hlsl", { emitDefs[0], emitDefs[1] });
		auto simulateCS = CompileCS(device.Get(), shaderRoot, pkgRoot, L"GPUParticles/SimulateCS.hlsl", {});
		auto resetCS = CompileCS(device.Get(), shaderRoot, pkgRoot, L"GPUParticles/RibbonChainCS.hlsl", { resetDefs[0], resetDefs[1] });
		auto chainCS = CompileCS(device.Get(), shaderRoot, pkgRoot, L"GPUParticles/RibbonChainCS.hlsl", {});
		auto prepareCS = CompileCS(device.Get(), shaderRoot, pkgRoot, L"GPUParticles/RibbonPrepareCS.hlsl", {});

		// 1. Positive control: Phase-locked Emit -> Simulate -> FinishChain across 2 concurrent dynamic flows + 0-spawn frames.
		auto pos = RunScenario(device.Get(), ctx.Get(), emitCS.Get(), simulateCS.Get(), resetCS.Get(), chainCS.Get(), prepareCS.Get(), false);
		Check(pos.counters[5] == 0u, "Positive scenario triggered RibbonFail (counters[5] != 0)");
		for (size_t f = 0; f < 2; ++f) {
			Check(pos.streams[f].valid == 1u, "Positive scenario stream invalidated");
			Check(pos.streams[f].count > 0u, "Positive scenario stream has zero live nodes");
		}
		uint32_t validEndpoints[2]{};
		for (size_t i = 0; i < pos.endpoints.size(); ++i) {
			if (pos.endpoints[i].valid == 1u) {
				validEndpoints[i / 8u]++;
			}
		}
		Check(validEndpoints[0] > 0u && validEndpoints[1] > 0u, "Positive scenario did not publish valid endpoints for both flows");

		// 2. Negative control: Reproduce 1-45-0 Sim -> Emit -> FinishChain (skipping 0-spawn) failure.
		auto neg = RunScenario(device.Get(), ctx.Get(), emitCS.Get(), simulateCS.Get(), resetCS.Get(), chainCS.Get(), prepareCS.Get(), true);
		Check(neg.counters[5] > 0u && neg.streams[0].valid == 0u, "Negative control did not reproduce RibbonFail");

		// 3. Multi-flow 128-particle endpoint slice non-overlap check (1-45-2 fix vs 1-45-1 stride=17 overlap).
		auto strideOk = RunScenario(device.Get(), ctx.Get(), emitCS.Get(), simulateCS.Get(), resetCS.Get(), chainCS.Get(), prepareCS.Get(), false, 128u, 128u);
		Check(strideOk.counters[5] == 0u, "128-slot scenario triggered RibbonFail");
		uint32_t flow0Valid128 = 0, flow1Valid128 = 0;
		for (uint32_t i = 0; i < 128u; ++i) {
			Check(strideOk.endpoints[i].emitterDense == 0u, "Flow 0 endpoint corrupted by Flow 1!");
			if (strideOk.endpoints[i].valid == 1u) ++flow0Valid128;
		}
		for (uint32_t i = 128u; i < 256u; ++i) {
			Check(strideOk.endpoints[i].emitterDense == 1u, "Flow 1 endpoint corrupted!");
			if (strideOk.endpoints[i].valid == 1u) ++flow1Valid128;
		}
		Check(flow0Valid128 > 0u && flow1Valid128 > 0u, "128-slot scenario had zero valid endpoints");

		auto strideOverlap = RunScenario(device.Get(), ctx.Get(), emitCS.Get(), simulateCS.Get(), resetCS.Get(), chainCS.Get(), prepareCS.Get(), false, 128u, 17u);
		Check(strideOverlap.endpoints[17].emitterDense == 1u, "Expected stride=17 to reproduce Flow 1 overwriting Flow 0 endpoint[17]");

		UINT64 debugErrors = 0;
		if (debugLayerOn) {
			const UINT64 numMsgs = infoQueue->GetNumStoredMessages();
			for (UINT64 i = 0; i < numMsgs; ++i) {
				SIZE_T len = 0;
				infoQueue->GetMessage(i, nullptr, &len);
				std::vector<char> buf(len);
				auto* msg = reinterpret_cast<D3D11_MESSAGE*>(buf.data());
				if (SUCCEEDED(infoQueue->GetMessage(i, msg, &len))) {
					if (msg->Severity <= D3D11_MESSAGE_SEVERITY_ERROR) {
						++debugErrors;
						std::cerr << "[D3D11 ERROR] " << msg->pDescription << "\n";
					}
				}
			}
		}
		Check(debugErrors == 0, "D3D11 Debug Layer reported errors");

		std::cout << "DYNAMIC_RIBBON_CHAIN_LIFECYCLE_PROBE=PASS flows=2 posValidEndpoints="
			<< validEndpoints[0] << "," << validEndpoints[1]
			<< " posFail=" << pos.counters[5]
			<< " negFail=" << neg.counters[5]
			<< " DEBUG_LAYER=" << (debugLayerOn ? "ON" : "OFF")
			<< " errors=" << debugErrors << "\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "DYNAMIC_RIBBON_CHAIN_LIFECYCLE_PROBE=FAIL: " << e.what() << "\n";
		return 1;
	}
}
