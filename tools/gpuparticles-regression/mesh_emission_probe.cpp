#define NOMINMAX
#include "GPUParticlesMeshLoader.h"
#include "GPUParticlesMeshResources.h"
#include <DirectXMath.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
	struct V2 { float x, y; };
	struct V3 { float x, y, z; };
	struct V4 { float x, y, z, w; };
	struct U4 { uint32_t x, y, z, w; };
	struct Mat4 { float m[4][4]{}; };

	struct ParticleData
	{
		V3 position; float life;
		V3 velocity; float maxLife;
		float size; V3 color;
		uint32_t emitterIndex; V3 padding;
	};
	struct EmitterData
	{
		V3 position; float radius;
		V3 direction; float spread;
		V3 gravity; float spawnRate;
		float lifeMin, lifeMax, softness, softenNearFade;
		V4 sizeKeys[4];
		V4 colorKeys[4];
		V2 speedMinMax; uint32_t maxParticles, textureIndex;
		V3 prevPosition; float spawnRateDistance;
		uint32_t slotBase, maxSpawnPerFrame, spawnCount, emitterIndex;
		V3 halfExtents; float shapeHeight;
		V3 shapeScale; float shapeJitter;
		uint32_t shapeType, shapeMode; float surfaceBias; uint32_t pointCount;
		U4 groupParams;
	};
	struct PerFrameData
	{
		V2 dtTime; uint32_t frameIndex, padding0;
		V4 cameraPosAdjust, debugParticlePos;
		Mat4 cameraView, cameraProj, cameraViewProj, cameraViewInverse;
	};
	struct ScanCB { uint32_t triangleCount, blockCount; float smoothCellSize; uint32_t pad1; };
	struct MeshEmitCB { uint32_t triangleCount, flags; float normalSmooth, normalSmoothRadius; Mat4 transform; };
	static_assert(sizeof(ParticleData) == 64 && sizeof(EmitterData) == 304 && sizeof(PerFrameData) == 304 && sizeof(ScanCB) == 16 && sizeof(MeshEmitCB) == 80);

	void Require(bool ok, const char* msg) { if (!ok) throw std::runtime_error(msg); }
	void Check(HRESULT hr, const char* msg) { if (FAILED(hr)) throw std::runtime_error(msg); }

	ComPtr<ID3D11Buffer> MakeBuf(ID3D11Device* dev, UINT bytes, UINT bind, UINT stride = 0, const void* init = nullptr,
		D3D11_USAGE usage = D3D11_USAGE_DEFAULT, UINT cpu = 0, UINT miscFlags = 0)
	{
		D3D11_BUFFER_DESC d{};
		d.ByteWidth = bytes; d.BindFlags = bind; d.Usage = usage; d.CPUAccessFlags = cpu;
		d.StructureByteStride = stride;
		d.MiscFlags = miscFlags ? miscFlags : (stride ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0);
		D3D11_SUBRESOURCE_DATA sd{ init, 0, 0 };
		ComPtr<ID3D11Buffer> b;
		Check(dev->CreateBuffer(&d, init ? &sd : nullptr, &b), "CreateBuffer");
		return b;
	}

	ComPtr<ID3D11ShaderResourceView> MakeRawSRV(ID3D11Device* dev, ID3D11Buffer* buf, UINT bytes)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = DXGI_FORMAT_R32_TYPELESS;
		srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
		srv.BufferEx.FirstElement = 0;
		srv.BufferEx.NumElements = bytes / 4u;
		srv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
		ComPtr<ID3D11ShaderResourceView> out;
		Check(dev->CreateShaderResourceView(buf, &srv, &out), "MakeRawSRV");
		return out;
	}

	class MemoryProvider final : public GPUParticlesMesh::Resources::Provider
	{
	public:
		std::string objText;
		GPUParticlesMesh::Asset::Result<std::unique_ptr<GPUParticlesMesh::Resources::Stream>> OpenResource(std::string_view path, uint64_t) const override
		{
			if (path != "meshes/test_emit.obj")
				return GPUParticlesMesh::Asset::Fail(GPUParticlesMesh::Asset::ErrorCode::Path, "Missing test OBJ");
			struct MemStream final : public GPUParticlesMesh::Resources::Stream
			{
				std::string data;
				explicit MemStream(std::string d) : data(std::move(d)) {}
				uint64_t Size() const override { return data.size(); }
				GPUParticlesMesh::Asset::Result<std::string> ReadAll(uint64_t) override { return data; }
			};
			return std::make_unique<MemStream>(objText);
		}
	};

	void TestLoaderDeduplication()
	{
		auto provider = std::make_shared<MemoryProvider>();
		provider->objText =
			"v 0 0 0\nv 2 0 0\nv 0 1 0\n"
			"v 10 0 0\nv 16 0 0\nv 10 3 0\n"
			"f 1 2 3\nf 4 5 6\n";

		GPUParticlesMesh::MeshLoader loader;
		Require(loader.Reset(1, provider).has_value(), "Loader reset gen 1");

		GPUParticlesMesh::Config cfg{};
		cfg.asset = "meshes/test_emit.obj";
		cfg.format = GPUParticlesMesh::AssetFormat::OBJ;
		cfg.valid = true;
		GPUParticlesMesh::Asset::MaterialSource fallbackMat{};
		fallbackMat.name = "mesh_emission_geometry";

		Require(loader.Submit({ 1, (1ull << 32) | 0u, cfg, {}, fallbackMat }).has_value(), "Submit emitter 0");
		Require(loader.Submit({ 1, (1ull << 32) | 1u, cfg, {}, fallbackMat }).has_value(), "Submit emitter 1");
		Require(loader.PumpGameThread().has_value(), "PumpGameThread");
		const auto drained = loader.Drain(1);
		Require(drained.size() == 2 && drained[0].asset && drained[1].asset, "Both emitters drained");
		Require(drained[0].asset.get() == drained[1].asset.get(), "Shared OBJ must deduplicate to same asset");
		Require(loader.Usage().imports == 1, "Shared OBJ must only import once");

		Require(loader.Reset(2, provider).has_value(), "Loader reset gen 2");
		Require(loader.Drain(1).empty(), "Stale generation must not leak after Reset");
	}
}

int wmain(int argc, wchar_t** argv)
{
	try {
		Require(argc == 9, "Usage: mesh_emission_probe AREA_BIN SCAN_BLOCKS_BIN ADD_OFFSETS_BIN EMIT_BIN CAP_STATIC_BIN CAP_SKINNED_BIN CAP_SKINNED_MSN_VC_BIN SMOOTH_ACCUM_BIN");
		TestLoaderDeduplication();

		ComPtr<ID3DBlob> areaBlob, scanBlob, addBlob, emitBlob, capStaticBlob, capSkinnedBlob, capSkinnedMsnVcBlob, smoothAccumBlob;
		Check(D3DReadFileToBlob(argv[1], &areaBlob), "Read AreaCS");
		Check(D3DReadFileToBlob(argv[2], &scanBlob), "Read ScanBlocks");
		Check(D3DReadFileToBlob(argv[3], &addBlob), "Read AddOffsets");
		Check(D3DReadFileToBlob(argv[4], &emitBlob), "Read EmitCS");
		Check(D3DReadFileToBlob(argv[5], &capStaticBlob), "Read CaptureVS static");
		Check(D3DReadFileToBlob(argv[6], &capSkinnedBlob), "Read CaptureVS skinned");
		Check(D3DReadFileToBlob(argv[7], &capSkinnedMsnVcBlob), "Read CaptureVS skinned MSN+VC");
		Check(D3DReadFileToBlob(argv[8], &smoothAccumBlob), "Read SmoothAccumCS");

		ComPtr<ID3D11Device> dev;
		ComPtr<ID3D11DeviceContext> ctx;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx), "WARP");

		ComPtr<ID3D11ComputeShader> areaCS, scanCS, addCS, emitCS, smoothAccumCS;
		Check(dev->CreateComputeShader(areaBlob->GetBufferPointer(), areaBlob->GetBufferSize(), nullptr, &areaCS), "Create AreaCS");
		Check(dev->CreateComputeShader(scanBlob->GetBufferPointer(), scanBlob->GetBufferSize(), nullptr, &scanCS), "Create ScanCS");
		Check(dev->CreateComputeShader(addBlob->GetBufferPointer(), addBlob->GetBufferSize(), nullptr, &addCS), "Create AddCS");
		Check(dev->CreateComputeShader(emitBlob->GetBufferPointer(), emitBlob->GetBufferSize(), nullptr, &emitCS), "Create EmitCS");
		Check(dev->CreateComputeShader(smoothAccumBlob->GetBufferPointer(), smoothAccumBlob->GetBufferSize(), nullptr, &smoothAccumCS), "Create SmoothAccumCS");

		const D3D11_SO_DECLARATION_ENTRY soDecl{ 0, "POSITION", 0, 0, 3, 0 };
		const UINT soStride = 12u;
		ComPtr<ID3D11VertexShader> capStaticVS, capSkinnedVS, capSkinnedMsnVcVS;
		ComPtr<ID3D11GeometryShader> capStaticSO, capSkinnedSO, capSkinnedMsnVcSO;
		Check(dev->CreateVertexShader(capStaticBlob->GetBufferPointer(), capStaticBlob->GetBufferSize(), nullptr, &capStaticVS), "Create capStaticVS");
		Check(dev->CreateGeometryShaderWithStreamOutput(capStaticBlob->GetBufferPointer(), capStaticBlob->GetBufferSize(), &soDecl, 1, &soStride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &capStaticSO), "Create capStaticSO");
		Check(dev->CreateVertexShader(capSkinnedBlob->GetBufferPointer(), capSkinnedBlob->GetBufferSize(), nullptr, &capSkinnedVS), "Create capSkinnedVS");
		Check(dev->CreateGeometryShaderWithStreamOutput(capSkinnedBlob->GetBufferPointer(), capSkinnedBlob->GetBufferSize(), &soDecl, 1, &soStride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &capSkinnedSO), "Create capSkinnedSO");
		Check(dev->CreateVertexShader(capSkinnedMsnVcBlob->GetBufferPointer(), capSkinnedMsnVcBlob->GetBufferSize(), nullptr, &capSkinnedMsnVcVS), "Create capSkinnedMsnVcVS");
		Check(dev->CreateGeometryShaderWithStreamOutput(capSkinnedMsnVcBlob->GetBufferPointer(), capSkinnedMsnVcBlob->GetBufferSize(), &soDecl, 1, &soStride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &capSkinnedMsnVcSO), "Create capSkinnedMsnVcSO");

		auto runAreaCdfOnRawBuf = [&](ID3D11ShaderResourceView* vertSRV, uint32_t triCount, std::vector<float>& outCdf, ComPtr<ID3D11ShaderResourceView>& outCdfSRV, float* outLast4B = nullptr) {
			const uint32_t blockCount = (triCount + 255u) / 256u;
			auto cBuf = MakeBuf(dev.Get(), triCount * sizeof(float), D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, sizeof(float));
			auto bBuf = MakeBuf(dev.Get(), 256u * sizeof(float), D3D11_BIND_UNORDERED_ACCESS, sizeof(float));
			auto cStage = MakeBuf(dev.Get(), triCount * sizeof(float), 0, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
			auto lastStage = MakeBuf(dev.Get(), 16u, 0, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
			Check(dev->CreateShaderResourceView(cBuf.Get(), nullptr, &outCdfSRV), "cSRV");
			ComPtr<ID3D11UnorderedAccessView> cUAV, bUAV;
			Check(dev->CreateUnorderedAccessView(cBuf.Get(), nullptr, &cUAV), "cUAV");
			Check(dev->CreateUnorderedAccessView(bBuf.Get(), nullptr, &bUAV), "bUAV");

			ScanCB scb{ triCount, blockCount, 0u, 0u };
			auto sBuf = MakeBuf(dev.Get(), sizeof(ScanCB), D3D11_BIND_CONSTANT_BUFFER, 0, &scb);
			auto* sPtr = sBuf.Get();
			ID3D11UnorderedAccessView* uavs[]{ cUAV.Get(), bUAV.Get() };
			ctx->CSSetConstantBuffers(0, 1, &sPtr);
			ctx->CSSetShaderResources(0, 1, &vertSRV);
			ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
			ctx->CSSetShader(areaCS.Get(), nullptr, 0);
			ctx->Dispatch(blockCount, 1, 1);
			ID3D11ShaderResourceView* nullSrv = nullptr;
			ctx->CSSetShaderResources(0, 1, &nullSrv);
			if (blockCount > 1u) {
				ctx->CSSetShader(scanCS.Get(), nullptr, 0);
				ctx->Dispatch(1, 1, 1);
				ctx->CSSetShader(addCS.Get(), nullptr, 0);
				ctx->Dispatch(blockCount, 1, 1);
			}
			ID3D11UnorderedAccessView* nullUavs[2]{};
			ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
			ctx->CopyResource(cStage.Get(), cBuf.Get());
			D3D11_MAPPED_SUBRESOURCE mr{};
			Check(ctx->Map(cStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map CDF");
			outCdf.resize(triCount);
			std::memcpy(outCdf.data(), mr.pData, triCount * sizeof(float));
			ctx->Unmap(cStage.Get(), 0);
			if (outLast4B) {
				const D3D11_BOX srcBox{ (triCount - 1u) * 4u, 0u, 0u, triCount * 4u, 1u, 1u };
				ctx->CopySubresourceRegion(lastStage.Get(), 0u, 0u, 0u, 0u, cBuf.Get(), 0u, &srcBox);
				D3D11_MAPPED_SUBRESOURCE lmr{};
				Check(ctx->Map(lastStage.Get(), 0u, D3D11_MAP_READ, 0u, &lmr), "Map last 4B");
				*outLast4B = *static_cast<const float*>(lmr.pData);
				ctx->Unmap(lastStage.Get(), 0u);
			}
		};

		auto runAreaCdf = [&](const std::vector<V3>& verts, std::vector<float>& outCdf, ComPtr<ID3D11ShaderResourceView>& outVertSRV, ComPtr<ID3D11ShaderResourceView>& outCdfSRV, float* outLast4B = nullptr) {
			const uint32_t triCount = static_cast<uint32_t>(verts.size() / 3);
			const UINT bytes = static_cast<UINT>(verts.size() * sizeof(V3));
			auto vBuf = MakeBuf(dev.Get(), bytes, D3D11_BIND_SHADER_RESOURCE, 0, verts.data(), D3D11_USAGE_IMMUTABLE, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
			outVertSRV = MakeRawSRV(dev.Get(), vBuf.Get(), bytes);
			runAreaCdfOnRawBuf(outVertSRV.Get(), triCount, outCdf, outCdfSRV, outLast4B);
		};

		// Test 1: 600-triangle cross-block prefix sum with degenerate + NaN faces.
		{
			std::vector<V3> verts;
			verts.reserve(600 * 3);
			double expectedTotal = 0.0;
			const float qnan = std::nanf("");
			for (uint32_t i = 0; i < 600; ++i) {
				if (i % 17 == 0) {
					verts.push_back({ 0, 0, 0 }); verts.push_back({ 0, 0, 0 }); verts.push_back({ 1, 0, 0 });
				} else if (i % 53 == 0) {
					verts.push_back({ qnan, 0, 0 }); verts.push_back({ 1, 0, 0 }); verts.push_back({ 0, 1, 0 });
				} else {
					const float side = 1.0f + float(i % 5);
					verts.push_back({ 0, 0, 0 }); verts.push_back({ side, 0, 0 }); verts.push_back({ 0, 1.0f, 0 });
					expectedTotal += 0.5 * side;
				}
			}
			std::vector<float> cdf;
			float last4BArea = 0.0f;
			ComPtr<ID3D11ShaderResourceView> vSRV, cSRV;
			runAreaCdf(verts, cdf, vSRV, cSRV, &last4BArea);
			for (size_t i = 0; i < cdf.size(); ++i) {
				Require(std::isfinite(cdf[i]) && cdf[i] >= 0.0f, "CDF must stay finite and non-negative");
				if (i > 0) Require(cdf[i] >= cdf[i - 1], "CDF must be monotonically non-decreasing");
			}
			Require(std::abs(double(cdf.back()) - expectedTotal) < 1e-2, "Cross-block total area mismatch");
			Require(std::abs(double(last4BArea) - expectedTotal) < 1e-2, "4-byte CopySubresourceRegion total area mismatch");
			std::printf("  CrossBlock600: totalArea=%.4f expected=%.4f OK\n", cdf.back(), expectedTotal);
		}

		// Test 2 & 3: 1:9 area ratio + surface normal velocity + rigid transform in EmitCS.
		{
			const std::vector<V3> verts{
				{ 0, 0, 0 }, { 2, 0, 0 }, { 0, 1, 0 },     // area = 1.0, local normal = +Z
				{ 10, 0, 0 }, { 16, 0, 0 }, { 10, 3, 0 }   // area = 9.0, local normal = +Z
			};
			std::vector<float> cdf;
			ComPtr<ID3D11ShaderResourceView> vSRV, cSRV;
			runAreaCdf(verts, cdf, vSRV, cSRV);
			Require(std::abs(cdf[0] - 1.0f) < 1e-5f && std::abs(cdf[1] - 10.0f) < 1e-5f, "1:9 CDF values mismatch");

			constexpr uint32_t N = 4096;
			std::vector<uint32_t> dead(N);
			for (uint32_t i = 0; i < N; ++i) dead[i] = i;
			uint32_t deadCountInit = N;

			auto pBuf = MakeBuf(dev.Get(), N * sizeof(ParticleData), D3D11_BIND_UNORDERED_ACCESS, sizeof(ParticleData));
			auto dBuf = MakeBuf(dev.Get(), N * sizeof(uint32_t), D3D11_BIND_UNORDERED_ACCESS, sizeof(uint32_t), dead.data());
			auto dcBuf = MakeBuf(dev.Get(), sizeof(uint32_t), D3D11_BIND_UNORDERED_ACCESS, sizeof(uint32_t), &deadCountInit);
			auto pStage = MakeBuf(dev.Get(), N * sizeof(ParticleData), 0, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
			ComPtr<ID3D11UnorderedAccessView> pUAV, dUAV, dcUAV;
			Check(dev->CreateUnorderedAccessView(pBuf.Get(), nullptr, &pUAV), "pUAV");
			Check(dev->CreateUnorderedAccessView(dBuf.Get(), nullptr, &dUAV), "dUAV");
			Check(dev->CreateUnorderedAccessView(dcBuf.Get(), nullptr, &dcUAV), "dcUAV");

			EmitterData em{};
			em.position = { 100.0f, 200.0f, 300.0f };
			em.prevPosition = em.position;
			em.direction = { 0.0f, 1.0f, 0.0f };
			em.spread = 0.0f; // zero spread: velocity aligns strictly with surface normal
			em.lifeMin = em.lifeMax = 2.0f;
			em.speedMinMax = { 10.0f, 10.0f };
			em.maxParticles = N;
			em.maxSpawnPerFrame = N;
			em.spawnCount = N;
			em.shapeType = 5u; // Mesh
			em.shapeMode = 2u; // Surface
			em.shapeScale = { 1.0f, 1.0f, 1.0f };
			for (int i = 0; i < 4; ++i) { em.sizeKeys[i] = { 1, 1, 1, 1 }; em.colorKeys[i] = { 1, 1, 1, 1 }; }

			PerFrameData pf{};
			pf.dtTime = { 0.016f, 1.0f };
			pf.frameIndex = 7u;

			// Rotate +90 deg around X so local +Z normal maps to world -Y, plus translate (100,200,300).
			MeshEmitCB mcb{};
			mcb.triangleCount = 2u;
			mcb.flags = 1u | 2u | 4u;
			mcb.transform = { {
				{ 1,  0,  0, 100 },
				{ 0,  0, -1, 200 },
				{ 0,  1,  0, 300 },
				{ 0,  0,  0,   1 }
			} };

			auto emCB = MakeBuf(dev.Get(), sizeof(EmitterData), D3D11_BIND_CONSTANT_BUFFER, 0, &em);
			auto pfCB = MakeBuf(dev.Get(), sizeof(PerFrameData), D3D11_BIND_CONSTANT_BUFFER, 0, &pf);
			auto meCB = MakeBuf(dev.Get(), sizeof(MeshEmitCB), D3D11_BIND_CONSTANT_BUFFER, 0, &mcb);

			ID3D11UnorderedAccessView* uavs[]{ pUAV.Get(), dUAV.Get(), dcUAV.Get() };
			ID3D11ShaderResourceView* srvs[]{ nullptr, vSRV.Get(), cSRV.Get() };
			ID3D11Buffer* cbs[]{ emCB.Get(), pfCB.Get() };
			auto* mePtr = meCB.Get();
			ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
			ctx->CSSetShaderResources(0, 3, srvs);
			ctx->CSSetConstantBuffers(0, 2, cbs);
			ctx->CSSetConstantBuffers(5, 1, &mePtr);
			ctx->CSSetShader(emitCS.Get(), nullptr, 0);
			ctx->Dispatch((N + 63u) / 64u, 1, 1);

			ID3D11UnorderedAccessView* nullUavs[3]{};
			ctx->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
			ctx->CopyResource(pStage.Get(), pBuf.Get());

			D3D11_MAPPED_SUBRESOURCE mr{};
			Check(ctx->Map(pStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map particles");
			std::vector<ParticleData> out(N);
			std::memcpy(out.data(), mr.pData, N * sizeof(ParticleData));
			ctx->Unmap(pStage.Get(), 0);

			uint32_t smallHits = 0, largeHits = 0;
			for (uint32_t i = 0; i < N; ++i) {
				const auto& p = out[i];
				// Local y=0 plane maps to world y=200 after +90 deg X rotation + (100,200,300) translation.
				Require(std::abs(p.position.y - 200.0f) < 1e-3f, "Transformed mesh position off plane");
				// Velocity must align with transformed face normal (0, -1, 0) * 10.
				Require(std::abs(p.velocity.x) < 1e-3f && std::abs(p.velocity.y + 10.0f) < 1e-3f && std::abs(p.velocity.z) < 1e-3f,
					"Surface normal velocity mismatch");
				if (p.position.x < 105.0f) ++smallHits;
				else ++largeHits;
			}
			const double smallRatio = double(smallHits) / N;
			const double largeRatio = double(largeHits) / N;
			std::printf("  AreaRatio1to9: small=%.4f large=%.4f (expected ~0.10 / ~0.90) OK\n", smallRatio, largeRatio);
			Require(smallRatio >= 0.06 && smallRatio <= 0.14 && largeRatio >= 0.86 && largeRatio <= 0.94,
				"Area-weighted triangle sampling ratio out of expected bounds");
		}

		// M2 Test 1 & 4: Static SO multi-submesh append + OffscreenCached deltaTransform.
		{
			const UINT soBytes = 2u * 36u;
			auto soBuf = MakeBuf(dev.Get(), soBytes, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_SHADER_RESOURCE, 0, nullptr, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
			auto soSRV = MakeRawSRV(dev.Get(), soBuf.Get(), soBytes);
			auto soStage = MakeBuf(dev.Get(), soBytes, 0, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);

			const D3D11_INPUT_ELEMENT_DESC ilDesc[]{ { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
			ComPtr<ID3D11InputLayout> il;
			Check(dev->CreateInputLayout(ilDesc, 1, capStaticBlob->GetBufferPointer(), capStaticBlob->GetBufferSize(), &il), "Static IL");

			const V3 tri1[3]{ { 0, 0, 0 }, { 2, 0, 0 }, { 0, 1, 0 } };
			const V3 tri2[3]{ { 10, 0, 0 }, { 12, 0, 0 }, { 10, 1, 0 } };
			const uint16_t idx[3]{ 0, 1, 2 };
			auto vb1 = MakeBuf(dev.Get(), sizeof(tri1), D3D11_BIND_VERTEX_BUFFER, 0, tri1);
			auto vb2 = MakeBuf(dev.Get(), sizeof(tri2), D3D11_BIND_VERTEX_BUFFER, 0, tri2);
			auto ib = MakeBuf(dev.Get(), sizeof(idx), D3D11_BIND_INDEX_BUFFER, 0, idx);

			struct alignas(16) B2Static { V4 world[3]; };
			B2Static b2{ { { 1, 0, 0, 10 }, { 0, 1, 0, 20 }, { 0, 0, 1, 30 } } };
			struct alignas(16) B12Frame { V4 rows[41]; };
			B12Frame b12{};
			b12.rows[40] = { 1000.0f, 2000.0f, 3000.0f, 0.0f };
			auto b2CB = MakeBuf(dev.Get(), sizeof(B2Static), D3D11_BIND_CONSTANT_BUFFER, 0, &b2);
			auto b12CB = MakeBuf(dev.Get(), sizeof(B12Frame), D3D11_BIND_CONSTANT_BUFFER, 0, &b12);

			ctx->IASetInputLayout(il.Get());
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
			auto* b2Ptr = b2CB.Get();
			auto* b12Ptr = b12CB.Get();
			ctx->VSSetConstantBuffers(2, 1, &b2Ptr);
			ctx->VSSetConstantBuffers(12, 1, &b12Ptr);
			ctx->VSSetShader(capStaticVS.Get(), nullptr, 0);
			ctx->GSSetShader(capStaticSO.Get(), nullptr, 0);
			ctx->PSSetShader(nullptr, nullptr, 0);
			ctx->OMSetRenderTargets(0, nullptr, nullptr);

			const UINT stride = sizeof(V3), vbOff = 0u;
			auto* vb1Ptr = vb1.Get();
			auto* vb2Ptr = vb2.Get();
			auto* soPtr = soBuf.Get();
			const UINT zeroOff = 0u, appendOff = 0xFFFFFFFFu;
			ctx->IASetVertexBuffers(0, 1, &vb1Ptr, &stride, &vbOff);
			ctx->SOSetTargets(1, &soPtr, &zeroOff);
			ctx->DrawIndexed(3, 0, 0);
			ctx->IASetVertexBuffers(0, 1, &vb2Ptr, &stride, &vbOff);
			ctx->SOSetTargets(1, &soPtr, &appendOff);
			ctx->DrawIndexed(3, 0, 0);
			ctx->SOSetTargets(0, nullptr, nullptr);
			ctx->VSSetShader(nullptr, nullptr, 0);
			ctx->GSSetShader(nullptr, nullptr, 0);

			ctx->CopyResource(soStage.Get(), soBuf.Get());
			D3D11_MAPPED_SUBRESOURCE mr{};
			Check(ctx->Map(soStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map static SO");
			const auto* captured = static_cast<const V3*>(mr.pData);
			Require(std::abs(captured[0].x - 1010.0f) < 1e-3f && std::abs(captured[0].y - 2020.0f) < 1e-3f && std::abs(captured[0].z - 3030.0f) < 1e-3f, "Static SO tri1 v0 mismatch");
			Require(std::abs(captured[3].x - 1020.0f) < 1e-3f && std::abs(captured[3].y - 2020.0f) < 1e-3f && std::abs(captured[3].z - 3030.0f) < 1e-3f, "Static SO multi-submesh append v0 mismatch");
			ctx->Unmap(soStage.Get(), 0);

			std::vector<float> cdf;
			ComPtr<ID3D11ShaderResourceView> cSRV;
			runAreaCdfOnRawBuf(soSRV.Get(), 2u, cdf, cSRV);
			Require(std::abs(cdf[0] - 1.0f) < 1e-4f && std::abs(cdf[1] - 2.0f) < 1e-4f, "Static SO CDF mismatch");

			// Explicit byte-offset append across separate SO sessions (simulating late-entering submesh on cached static prop).
			const UINT explicitOff = 1u * 36u;
			ctx->IASetInputLayout(il.Get());
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
			ctx->VSSetConstantBuffers(2, 1, &b2Ptr);
			ctx->VSSetConstantBuffers(12, 1, &b12Ptr);
			ctx->VSSetShader(capStaticVS.Get(), nullptr, 0);
			ctx->GSSetShader(capStaticSO.Get(), nullptr, 0);
			ctx->PSSetShader(nullptr, nullptr, 0);
			ctx->OMSetRenderTargets(0, nullptr, nullptr);
			ctx->IASetVertexBuffers(0, 1, &vb1Ptr, &stride, &vbOff);
			ctx->SOSetTargets(1, &soPtr, &zeroOff);
			ctx->DrawIndexed(3, 0, 0);
			ctx->SOSetTargets(0, nullptr, nullptr);

			ctx->IASetVertexBuffers(0, 1, &vb2Ptr, &stride, &vbOff);
			ctx->SOSetTargets(1, &soPtr, &explicitOff);
			ctx->DrawIndexed(3, 0, 0);
			ctx->SOSetTargets(0, nullptr, nullptr);
			ctx->VSSetShader(nullptr, nullptr, 0);
			ctx->GSSetShader(nullptr, nullptr, 0);

			ctx->CopyResource(soStage.Get(), soBuf.Get());
			Check(ctx->Map(soStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map explicit-offset static SO");
			const auto* capExp = static_cast<const V3*>(mr.pData);
			Require(std::abs(capExp[0].x - 1010.0f) < 1e-3f && std::abs(capExp[3].x - 1020.0f) < 1e-3f, "Explicit-offset SO append vertex mismatch");
			ctx->Unmap(soStage.Get(), 0);
			runAreaCdfOnRawBuf(soSRV.Get(), 2u, cdf, cSRV);
			Require(std::abs(cdf[1] - 2.0f) < 1e-4f, "Explicit-offset SO append CDF mismatch");

			// OffscreenCached deltaTransform: captured root at (1010,2020,3030) rot 0 -> current root at (1050,2060,3070) rot +90Z.
			const DirectX::XMFLOAT4X4 capRoot{
				1, 0, 0, 1010,
				0, 1, 0, 2020,
				0, 0, 1, 3030,
				0, 0, 0,    1
			};
			const DirectX::XMFLOAT4X4 curRoot{
				0, -1, 0, 1050,
				1,  0, 0, 2060,
				0,  0, 1, 3070,
				0,  0, 0,    1
			};
			DirectX::XMVECTOR det{};
			const DirectX::XMMATRIX deltaM = DirectX::XMMatrixMultiply(
				DirectX::XMLoadFloat4x4(&curRoot),
				DirectX::XMMatrixInverse(&det, DirectX::XMLoadFloat4x4(&capRoot)));
			DirectX::XMFLOAT4X4 deltaF{};
			DirectX::XMStoreFloat4x4(&deltaF, deltaM);

			constexpr uint32_t M = 64;
			std::vector<uint32_t> dead(M);
			for (uint32_t i = 0; i < M; ++i) dead[i] = i;
			uint32_t dcInit = M;
			auto pBuf = MakeBuf(dev.Get(), M * sizeof(ParticleData), D3D11_BIND_UNORDERED_ACCESS, sizeof(ParticleData));
			auto dBuf = MakeBuf(dev.Get(), M * sizeof(uint32_t), D3D11_BIND_UNORDERED_ACCESS, sizeof(uint32_t), dead.data());
			auto dcBuf = MakeBuf(dev.Get(), sizeof(uint32_t), D3D11_BIND_UNORDERED_ACCESS, sizeof(uint32_t), &dcInit);
			auto pStage = MakeBuf(dev.Get(), M * sizeof(ParticleData), 0, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
			ComPtr<ID3D11UnorderedAccessView> pUAV, dUAV, dcUAV;
			Check(dev->CreateUnorderedAccessView(pBuf.Get(), nullptr, &pUAV), "pUAV2");
			Check(dev->CreateUnorderedAccessView(dBuf.Get(), nullptr, &dUAV), "dUAV2");
			Check(dev->CreateUnorderedAccessView(dcBuf.Get(), nullptr, &dcUAV), "dcUAV2");

			EmitterData em{};
			em.position = { 1050.0f, 2060.0f, 3070.0f };
			em.prevPosition = em.position;
			em.direction = { 0.0f, 0.0f, 1.0f };
			em.spread = 0.0f;
			em.lifeMin = em.lifeMax = 1.0f;
			em.speedMinMax = { 10.0f, 10.0f };
			em.maxParticles = M; em.maxSpawnPerFrame = M; em.spawnCount = M;
			em.shapeType = 5u; em.shapeMode = 2u; em.shapeScale = { 1.0f, 1.0f, 1.0f };
			for (int i = 0; i < 4; ++i) { em.sizeKeys[i] = { 1, 1, 1, 1 }; em.colorKeys[i] = { 1, 1, 1, 1 }; }
			PerFrameData pf{}; pf.dtTime = { 0.016f, 1.0f }; pf.frameIndex = 11u;
			MeshEmitCB mcb{}; mcb.triangleCount = 2u; mcb.flags = 1u | 2u | 4u;
			std::memcpy(&mcb.transform, &deltaF, sizeof(deltaF));
			auto emCB = MakeBuf(dev.Get(), sizeof(EmitterData), D3D11_BIND_CONSTANT_BUFFER, 0, &em);
			auto pfCB = MakeBuf(dev.Get(), sizeof(PerFrameData), D3D11_BIND_CONSTANT_BUFFER, 0, &pf);
			auto meCB = MakeBuf(dev.Get(), sizeof(MeshEmitCB), D3D11_BIND_CONSTANT_BUFFER, 0, &mcb);
			ID3D11UnorderedAccessView* uavs[]{ pUAV.Get(), dUAV.Get(), dcUAV.Get() };
			ID3D11ShaderResourceView* srvs[]{ nullptr, soSRV.Get(), cSRV.Get() };
			ID3D11Buffer* cbs[]{ emCB.Get(), pfCB.Get() };
			auto* mePtr = meCB.Get();
			ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
			ctx->CSSetShaderResources(0, 3, srvs);
			ctx->CSSetConstantBuffers(0, 2, cbs);
			ctx->CSSetConstantBuffers(5, 1, &mePtr);
			ctx->CSSetShader(emitCS.Get(), nullptr, 0);
			ctx->Dispatch(1, 1, 1);
			ID3D11UnorderedAccessView* nullUavs[3]{};
			ctx->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
			ctx->CopyResource(pStage.Get(), pBuf.Get());
			Check(ctx->Map(pStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map OffscreenCached");
			const auto* outP = static_cast<const ParticleData*>(mr.pData);
			for (uint32_t i = 0; i < M; ++i) {
				// After +90 deg Z around (1010,2020,3030) and move to (1050,2060,3070),
				// local x in [0,12], y in [0,1] maps to world x in [1049,1050], y in [2060,2072], z == 3070.
				Require(outP[i].position.x >= 1048.99f && outP[i].position.x <= 1050.01f, "OffscreenCached deltaTransform X mismatch");
				Require(outP[i].position.y >= 2059.99f && outP[i].position.y <= 2072.01f, "OffscreenCached deltaTransform Y mismatch");
				Require(std::abs(outP[i].position.z - 3070.0f) < 1e-3f, "OffscreenCached deltaTransform Z mismatch");
			}
			ctx->Unmap(pStage.Get(), 0);
			std::puts("  M2 StaticSO + MultiSubmesh + OffscreenCached deltaTransform: OK");
		}

		// M2 Test 2 & 3: Skinned SO + Overflow truncation (maxTriangles = 2, draw 4 triangles).
		{
			const UINT soBytes = 2u * 36u;
			auto soBuf = MakeBuf(dev.Get(), soBytes, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_SHADER_RESOURCE, 0, nullptr, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
			auto soStage = MakeBuf(dev.Get(), soBytes, 0, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);

			struct SkinVtx { V3 pos; float uv[2]; float n[4]; float bt[4]; float bw[4]; uint8_t bi[4]; };
			const D3D11_INPUT_ELEMENT_DESC ilDesc[]{
				{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "NORMAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "BINORMAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 52, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 68, D3D11_INPUT_PER_VERTEX_DATA, 0 }
			};
			ComPtr<ID3D11InputLayout> il;
			Check(dev->CreateInputLayout(ilDesc, 6, capSkinnedBlob->GetBufferPointer(), capSkinnedBlob->GetBufferSize(), &il), "Skinned IL");

			// Non-zero dummy UV/normal/binormal ensure register-slot alignment bugs would fail loudly.
			const SkinVtx verts[4]{
				{ { 1, 0, 0 }, { 0.5f, 0.75f }, { 0, 0, 1, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } },
				{ { 0, 2, 0 }, { 0.25f, 0.5f }, { 0, 0, 1, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } },
				{ { 0, 0, 0 }, { 0.1f, 0.2f },  { 0, 0, 1, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } },
				{ { 5, 5, 0 }, { 0.9f, 0.8f },  { 0, 0, 1, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } }
			};
			// 4 triangles drawn, buffer capacity = 2 triangles -> last 2 must truncate cleanly.
			const uint16_t idx[12]{ 0, 1, 2,  0, 2, 3,  1, 2, 3,  0, 1, 3 };
			auto vb = MakeBuf(dev.Get(), sizeof(verts), D3D11_BIND_VERTEX_BUFFER, 0, verts);
			auto ib = MakeBuf(dev.Get(), sizeof(idx), D3D11_BIND_INDEX_BUFFER, 0, idx);

			struct alignas(16) B10Bones { V4 bones[240]; };
			B10Bones b10{};
			// Bone 1 (indices 3..5): +90 deg Z rotation + translation (1005, 2006, 3007) in world space (since BonesPivot = CameraPosAdjust = (1000,2000,3000) is subtracted in GetBoneTransformMatrix).
			b10.bones[3] = { 0, -1, 0, 1005 };
			b10.bones[4] = { 1,  0, 0, 2006 };
			b10.bones[5] = { 0,  0, 1, 3007 };
			struct alignas(16) B12Frame { V4 rows[41]; };
			B12Frame b12{};
			b12.rows[40] = { 1000.0f, 2000.0f, 3000.0f, 0.0f };
			auto b10CB = MakeBuf(dev.Get(), sizeof(B10Bones), D3D11_BIND_CONSTANT_BUFFER, 0, &b10);
			auto b12CB = MakeBuf(dev.Get(), sizeof(B12Frame), D3D11_BIND_CONSTANT_BUFFER, 0, &b12);

			ctx->IASetInputLayout(il.Get());
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			const UINT stride = sizeof(SkinVtx), vbOff = 0u;
			auto* vbPtr = vb.Get();
			ctx->IASetVertexBuffers(0, 1, &vbPtr, &stride, &vbOff);
			ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
			auto* b10Ptr = b10CB.Get();
			auto* b12Ptr = b12CB.Get();
			ctx->VSSetConstantBuffers(10, 1, &b10Ptr);
			ctx->VSSetConstantBuffers(12, 1, &b12Ptr);
			ctx->VSSetShader(capSkinnedVS.Get(), nullptr, 0);
			ctx->GSSetShader(capSkinnedSO.Get(), nullptr, 0);
			ctx->PSSetShader(nullptr, nullptr, 0);
			ctx->OMSetRenderTargets(0, nullptr, nullptr);
			auto* soPtr = soBuf.Get();
			const UINT zeroOff = 0u;
			ctx->SOSetTargets(1, &soPtr, &zeroOff);
			ctx->DrawIndexed(12, 0, 0);
			ctx->SOSetTargets(0, nullptr, nullptr);
			ctx->VSSetShader(nullptr, nullptr, 0);
			ctx->GSSetShader(nullptr, nullptr, 0);

			ctx->CopyResource(soStage.Get(), soBuf.Get());
			D3D11_MAPPED_SUBRESOURCE mr{};
			Check(ctx->Map(soStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map skinned SO");
			const auto* captured = static_cast<const V3*>(mr.pData);
			// Vertex 0: (1,0,0) -> rot90Z (0,1,0) + (5,6,7) + (1000,2000,3000)?
			// Wait: GetBoneTransformMatrix subtracts BonesPivot (1000,2000,3000) from bone translation, then CaptureVS adds CameraPosAdjust (1000,2000,3000) back -> exact (1005, 2007, 3007)!
			// Vertex 1: (0,2,0) -> rot90Z (-2,0,0) + (1005,2006,3007) = (1003, 2006, 3007).
			Require(std::abs(captured[0].x - 1005.0f) < 1e-3f && std::abs(captured[0].y - 2007.0f) < 1e-3f && std::abs(captured[0].z - 3007.0f) < 1e-3f, "Skinned SO v0 mismatch");
			Require(std::abs(captured[1].x - 1003.0f) < 1e-3f && std::abs(captured[1].y - 2006.0f) < 1e-3f && std::abs(captured[1].z - 3007.0f) < 1e-3f, "Skinned SO v1 mismatch");
			ctx->Unmap(soStage.Get(), 0);

			// Also verify SKINNED + MODELSPACENORMALS + VC input layout (v3/v4).
			struct SkinMsnVcVtx { V3 pos; float uv[2]; float col[4]; float bw[4]; uint8_t bi[4]; };
			const D3D11_INPUT_ELEMENT_DESC ilMsnVcDesc[]{
				{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 52, D3D11_INPUT_PER_VERTEX_DATA, 0 }
			};
			ComPtr<ID3D11InputLayout> ilMsnVc;
			Check(dev->CreateInputLayout(ilMsnVcDesc, 5, capSkinnedMsnVcBlob->GetBufferPointer(), capSkinnedMsnVcBlob->GetBufferSize(), &ilMsnVc), "Skinned MSN+VC IL");
			const SkinMsnVcVtx msnVerts[3]{
				{ { 1, 0, 0 }, { 0.5f, 0.75f }, { 1, 1, 1, 1 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } },
				{ { 0, 2, 0 }, { 0.25f, 0.5f }, { 1, 1, 1, 1 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } },
				{ { 0, 0, 0 }, { 0.1f, 0.2f },  { 1, 1, 1, 1 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } }
			};
			auto vbMsn = MakeBuf(dev.Get(), sizeof(msnVerts), D3D11_BIND_VERTEX_BUFFER, 0, msnVerts);
			const UINT strideMsn = sizeof(SkinMsnVcVtx);
			auto* vbMsnPtr = vbMsn.Get();
			ctx->IASetInputLayout(ilMsnVc.Get());
			ctx->IASetVertexBuffers(0, 1, &vbMsnPtr, &strideMsn, &vbOff);
			ctx->VSSetShader(capSkinnedMsnVcVS.Get(), nullptr, 0);
			ctx->GSSetShader(capSkinnedMsnVcSO.Get(), nullptr, 0);
			ctx->SOSetTargets(1, &soPtr, &zeroOff);
			ctx->DrawIndexed(3, 0, 0);
			ctx->SOSetTargets(0, nullptr, nullptr);
			ctx->VSSetShader(nullptr, nullptr, 0);
			ctx->GSSetShader(nullptr, nullptr, 0);
			ctx->CopyResource(soStage.Get(), soBuf.Get());
			Check(ctx->Map(soStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map skinned MSN+VC SO");
			const auto* capMsn = static_cast<const V3*>(mr.pData);
			Require(std::abs(capMsn[0].x - 1005.0f) < 1e-3f && std::abs(capMsn[0].y - 2007.0f) < 1e-3f && std::abs(capMsn[0].z - 3007.0f) < 1e-3f, "Skinned MSN+VC SO v0 mismatch");
			ctx->Unmap(soStage.Get(), 0);

			// First-person world-eye override: b12:c40 (BonesPivot) = (0,0,120.5), bone1 = (5,6,127.5), b5 (CaptureWorldEye) = (2111,2031,7096,1).
			b10.bones[3] = { 0, -1, 0, 5.0f };
			b10.bones[4] = { 1,  0, 0, 6.0f };
			b10.bones[5] = { 0,  0, 1, 127.5f };
			b12.rows[40] = { 0.0f, 0.0f, 120.5f, 0.0f };
			auto b10FpCB = MakeBuf(dev.Get(), sizeof(B10Bones), D3D11_BIND_CONSTANT_BUFFER, 0, &b10);
			auto b12FpCB = MakeBuf(dev.Get(), sizeof(B12Frame), D3D11_BIND_CONSTANT_BUFFER, 0, &b12);
			const V4 fpOrigin{ 2111.0f, 2031.0f, 7096.0f, 1.0f };
			auto b5FpCB = MakeBuf(dev.Get(), sizeof(V4), D3D11_BIND_CONSTANT_BUFFER, 0, &fpOrigin);
			auto* b10FpPtr = b10FpCB.Get();
			auto* b12FpPtr = b12FpCB.Get();
			auto* b5FpPtr = b5FpCB.Get();
			ctx->VSSetConstantBuffers(10, 1, &b10FpPtr);
			ctx->VSSetConstantBuffers(12, 1, &b12FpPtr);
			ctx->VSSetConstantBuffers(5, 1, &b5FpPtr);
			ctx->VSSetShader(capSkinnedMsnVcVS.Get(), nullptr, 0);
			ctx->GSSetShader(capSkinnedMsnVcSO.Get(), nullptr, 0);
			ctx->SOSetTargets(1, &soPtr, &zeroOff);
			ctx->DrawIndexed(3, 0, 0);
			ctx->SOSetTargets(0, nullptr, nullptr);
			ID3D11Buffer* nullCB5 = nullptr;
			ctx->VSSetConstantBuffers(5, 1, &nullCB5);
			ctx->VSSetShader(nullptr, nullptr, 0);
			ctx->GSSetShader(nullptr, nullptr, 0);
			ctx->CopyResource(soStage.Get(), soBuf.Get());
			Check(ctx->Map(soStage.Get(), 0, D3D11_MAP_READ, 0, &mr), "Map 1P skinned SO");
			const auto* capFp = static_cast<const V3*>(mr.pData);
			Require(std::abs(capFp[0].x - 2116.0f) < 1e-3f && std::abs(capFp[0].y - 2038.0f) < 1e-3f && std::abs(capFp[0].z - 7103.0f) < 1e-3f, "1P Skinned SO world-eye override mismatch");
			ctx->Unmap(soStage.Get(), 0);
			std::puts("  M2 SkinnedSO (Lighting layout + MSN+VC + 1P WorldEye) + OverflowTruncation: OK");
		}

		// Spatial smooth normal field helper: runs single-pass AccumulateNormals and returns hash SRVs.
		auto runSmoothNormals = [&](ID3D11ShaderResourceView* vertSRV, uint32_t triCount, float smoothRadius,
			ComPtr<ID3D11ShaderResourceView>& outKeysSRV, ComPtr<ID3D11ShaderResourceView>& outAccumSRV) {
			constexpr uint32_t kBuckets = 32768u;
			auto keysBuf = MakeBuf(dev.Get(), kBuckets * sizeof(uint32_t), D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, sizeof(uint32_t));
			auto accumBuf = MakeBuf(dev.Get(), kBuckets * 3u * sizeof(int32_t), D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, sizeof(int32_t));
			ComPtr<ID3D11UnorderedAccessView> keysUAV, accumUAV;
			Check(dev->CreateShaderResourceView(keysBuf.Get(), nullptr, &outKeysSRV), "keysSRV");
			Check(dev->CreateShaderResourceView(accumBuf.Get(), nullptr, &outAccumSRV), "accumSRV");
			Check(dev->CreateUnorderedAccessView(keysBuf.Get(), nullptr, &keysUAV), "keysUAV");
			Check(dev->CreateUnorderedAccessView(accumBuf.Get(), nullptr, &accumUAV), "accumUAV");

			const UINT zeros[4]{ 0u, 0u, 0u, 0u };
			ctx->ClearUnorderedAccessViewUint(keysUAV.Get(), zeros);
			ctx->ClearUnorderedAccessViewUint(accumUAV.Get(), zeros);

			const float cellSize = smoothRadius * (2.0f / 3.0f);
			ScanCB scb{ triCount, 0u, cellSize, 0u };
			auto sBuf = MakeBuf(dev.Get(), sizeof(ScanCB), D3D11_BIND_CONSTANT_BUFFER, 0, &scb);
			auto* sPtr = sBuf.Get();
			ctx->CSSetConstantBuffers(0, 1, &sPtr);

			const uint32_t groups = (triCount + 63u) / 64u;
			ID3D11UnorderedAccessView* aUavs[]{ keysUAV.Get(), accumUAV.Get() };
			ctx->CSSetShaderResources(0, 1, &vertSRV);
			ctx->CSSetUnorderedAccessViews(0, 2, aUavs, nullptr);
			ctx->CSSetShader(smoothAccumCS.Get(), nullptr, 0);
			ctx->Dispatch(groups, 1, 1);

			ID3D11UnorderedAccessView* nullUav2[2]{};
			ID3D11ShaderResourceView* nullSrv = nullptr;
			ctx->CSSetUnorderedAccessViews(0, 2, nullUav2, nullptr);
			ctx->CSSetShaderResources(0, 1, &nullSrv);
		};

		auto runEmitWithSpatialSmooth = [&](ID3D11ShaderResourceView* vSRV, ID3D11ShaderResourceView* cSRV,
			ID3D11ShaderResourceView* keysSRV, ID3D11ShaderResourceView* accumSRV,
			uint32_t triCount, uint32_t N, float normalSmoothVal, float smoothRadius, std::vector<ParticleData>& outParticles) {
			std::vector<uint32_t> dead(N);
			for (uint32_t i = 0; i < N; ++i) dead[i] = i;
			uint32_t deadCountInit = N;
			auto pBuf = MakeBuf(dev.Get(), N * sizeof(ParticleData), D3D11_BIND_UNORDERED_ACCESS, sizeof(ParticleData));
			auto dBuf = MakeBuf(dev.Get(), N * sizeof(uint32_t), D3D11_BIND_UNORDERED_ACCESS, sizeof(uint32_t), dead.data());
			auto dcBuf = MakeBuf(dev.Get(), 16u, D3D11_BIND_UNORDERED_ACCESS, 4u, &deadCountInit);
			auto pStage = MakeBuf(dev.Get(), N * sizeof(ParticleData), 0, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
			ComPtr<ID3D11UnorderedAccessView> pUAV, dUAV, dcUAV;
			Check(dev->CreateUnorderedAccessView(pBuf.Get(), nullptr, &pUAV), "pUAV");
			Check(dev->CreateUnorderedAccessView(dBuf.Get(), nullptr, &dUAV), "dUAV");
			Check(dev->CreateUnorderedAccessView(dcBuf.Get(), nullptr, &dcUAV), "dcUAV");

			EmitterData em{};
			em.direction = { 0, 0, 1 }; em.spread = 0.0f; em.lifeMin = 1.0f; em.lifeMax = 1.0f;
			em.sizeKeys[0] = { 1, 1, 1, 1 }; em.colorKeys[0] = { 1, 1, 1, 1 };
			em.speedMinMax = { 10.0f, 10.0f }; em.maxParticles = N; em.spawnCount = N;
			em.shapeScale = { 1, 1, 1 }; em.shapeType = 5u; em.shapeMode = 2u;
			PerFrameData pf{}; pf.dtTime = { 0.016f, 1.0f }; pf.frameIndex = 11u;
			MeshEmitCB mcb{};
			mcb.triangleCount = triCount; mcb.flags = 1u | 2u;
			mcb.normalSmooth = normalSmoothVal; mcb.normalSmoothRadius = smoothRadius;
			mcb.transform = { { {1,0,0,0}, {0,1,0,0}, {0,0,1,0}, {0,0,0,1} } };

			auto emCB = MakeBuf(dev.Get(), sizeof(EmitterData), D3D11_BIND_CONSTANT_BUFFER, 0, &em);
			auto pfCB = MakeBuf(dev.Get(), sizeof(PerFrameData), D3D11_BIND_CONSTANT_BUFFER, 0, &pf);
			auto meCB = MakeBuf(dev.Get(), sizeof(MeshEmitCB), D3D11_BIND_CONSTANT_BUFFER, 0, &mcb);
			ID3D11UnorderedAccessView* uavs[]{ pUAV.Get(), dUAV.Get(), dcUAV.Get() };
			ID3D11ShaderResourceView* srvs[]{ nullptr, vSRV, cSRV, keysSRV, accumSRV };
			ID3D11Buffer* cbs[]{ emCB.Get(), pfCB.Get() };
			auto* mePtr = meCB.Get();
			ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
			ctx->CSSetShaderResources(0, 5, srvs);
			ctx->CSSetConstantBuffers(0, 2, cbs);
			ctx->CSSetConstantBuffers(5, 1, &mePtr);
			ctx->CSSetShader(emitCS.Get(), nullptr, 0);
			ctx->Dispatch((N + 63u) / 64u, 1, 1);
			ID3D11UnorderedAccessView* nullUav3[3]{};
			ID3D11ShaderResourceView* nullSrv5[5]{};
			ctx->CSSetUnorderedAccessViews(0, 3, nullUav3, nullptr);
			ctx->CSSetShaderResources(0, 5, nullSrv5);
			ctx->CopyResource(pStage.Get(), pBuf.Get());
			D3D11_MAPPED_SUBRESOURCE pmr{};
			Check(ctx->Map(pStage.Get(), 0, D3D11_MAP_READ, 0, &pmr), "Map smooth particles");
			outParticles.resize(N);
			std::memcpy(outParticles.data(), pmr.pData, N * sizeof(ParticleData));
			ctx->Unmap(pStage.Get(), 0);
		};

		// M2 Smooth Test A: Low-poly 48x48x48 cube (12 triangles) with NormalSmoothRadius = 12.0 (Figure 2 wide-band fan).
		{
			constexpr float E = 24.0f;
			const V3 c[8]{
				{ -E, -E, -E }, { +E, -E, -E }, { +E, +E, -E }, { -E, +E, -E },
				{ -E, -E, +E }, { +E, -E, +E }, { +E, +E, +E }, { -E, +E, +E }
			};
			const V3 cubeVerts[36]{
				// +Z
				c[4], c[5], c[6],  c[4], c[6], c[7],
				// -Z
				c[0], c[3], c[2],  c[0], c[2], c[1],
				// +X
				c[1], c[2], c[6],  c[1], c[6], c[5],
				// -X
				c[0], c[4], c[7],  c[0], c[7], c[3],
				// +Y
				c[3], c[7], c[6],  c[3], c[6], c[2],
				// -Y
				c[0], c[1], c[5],  c[0], c[5], c[4]
			};
			auto vBuf = MakeBuf(dev.Get(), sizeof(cubeVerts), D3D11_BIND_SHADER_RESOURCE, 0, cubeVerts, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
			auto vSRV = MakeRawSRV(dev.Get(), vBuf.Get(), sizeof(cubeVerts));
			std::vector<float> cdf;
			ComPtr<ID3D11ShaderResourceView> cSRV;
			runAreaCdfOnRawBuf(vSRV.Get(), 12u, cdf, cSRV);

			ComPtr<ID3D11ShaderResourceView> keysSRV, accumSRV;
			runSmoothNormals(vSRV.Get(), 12u, 12.0f, keysSRV, accumSRV);

			std::vector<ParticleData> smoothOut, flatOut;
			runEmitWithSpatialSmooth(vSRV.Get(), cSRV.Get(), keysSRV.Get(), accumSRV.Get(), 12u, 1024u, 1.0f, 12.0f, smoothOut);
			runEmitWithSpatialSmooth(vSRV.Get(), cSRV.Get(), nullptr, nullptr, 12u, 1024u, 0.0f, 12.0f, flatOut);

			uint32_t interiorChecked = 0, edgeBandChecked = 0, edgeBandFanned = 0;
			for (const auto& p : smoothOut) {
				const float ax = std::abs(p.position.x), ay = std::abs(p.position.y), az = std::abs(p.position.z);
				if (az > 23.9f) {
					const float signZ = p.position.z > 0.0f ? 1.0f : -1.0f;
					const float maxXY = std::max(ax, ay);
					if (maxXY < 11.0f) {
						++interiorChecked;
						Require((p.velocity.z * signZ) > 9.99f, "Cube interior velocity deviated from face normal");
					} else if (maxXY > 18.0f && maxXY < 23.5f) {
						++edgeBandChecked;
						if ((p.velocity.z * signZ) < 9.95f) {
							++edgeBandFanned;
							// Must fan outward toward nearest side face.
							if (ax >= ay) Require(p.velocity.x * p.position.x > 0.0f, "Edge fan X inward");
							else Require(p.velocity.y * p.position.y > 0.0f, "Edge fan Y inward");
						}
					}
				}
			}
			Require(interiorChecked > 10u && edgeBandChecked > 20u && edgeBandFanned == edgeBandChecked,
				"Low-poly cube Figure-2 wide-band transition check failed");

			for (const auto& p : flatOut) {
				const float m = std::max({ std::abs(p.velocity.x), std::abs(p.velocity.y), std::abs(p.velocity.z) });
				Require(m > 9.99f, "Flat normal (NormalSmooth=0) produced non-orthogonal velocity");
			}
			std::printf("  SmoothTestA (48x48x48 low-poly cube R=12): interior=%u, edgeBandFanned=%u/%u, flat=100%% orthogonal OK\n",
				interiorChecked, edgeBandFanned, edgeBandChecked);
		}

		// M2 Smooth Test B: Double-sided back-to-back opposing faces guard.
		{
			const V3 dsVerts[6]{
				{ 0, 0, 0 }, { 10, 0, 0 }, { 0, 10, 0 },  // faceN = (0, 0, +1)
				{ 0, 0, 0 }, { 0, 10, 0 }, { 10, 0, 0 }   // faceN = (0, 0, -1)
			};
			auto vBuf = MakeBuf(dev.Get(), sizeof(dsVerts), D3D11_BIND_SHADER_RESOURCE, 0, dsVerts, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
			auto vSRV = MakeRawSRV(dev.Get(), vBuf.Get(), sizeof(dsVerts));
			std::vector<float> cdf;
			ComPtr<ID3D11ShaderResourceView> cSRV;
			runAreaCdfOnRawBuf(vSRV.Get(), 2u, cdf, cSRV);
			ComPtr<ID3D11ShaderResourceView> keysSRV, accumSRV;
			runSmoothNormals(vSRV.Get(), 2u, 8.0f, keysSRV, accumSRV);

			std::vector<ParticleData> dsOut;
			runEmitWithSpatialSmooth(vSRV.Get(), cSRV.Get(), keysSRV.Get(), accumSRV.Get(), 2u, 128u, 1.0f, 8.0f, dsOut);
			for (const auto& p : dsOut) {
				Require(std::isfinite(p.velocity.x) && std::isfinite(p.velocity.y) && std::isfinite(p.velocity.z), "Double-sided velocity non-finite");
				Require(std::abs(p.velocity.z) > 9.99f, "Double-sided opposing guard failed");
			}
			std::puts("  SmoothTestB (double-sided opposing guard): OK");
		}

		std::puts("PASS: mesh_emission_probe (M1 + M2 Static/Skinned SO, multi-submesh append, overflow truncation, OffscreenCached deltaTransform, SmoothNormals)");
		return 0;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAIL: %s\n", e.what());
		return 1;
	}
}
