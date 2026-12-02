#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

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

struct ClearSlabCB
{
	uint32_t slotBase;
	uint32_t quota;
	uint32_t deadCountIndex;
	uint32_t resetDeadCount;
};
static_assert(sizeof(ClearSlabCB) == 16);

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
	CheckHR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context), "D3D11CreateDevice(WARP)");

	ComPtr<ID3DBlob> csBlob;
	CheckHR(D3DReadFileToBlob(L"ClearSlabCS.cso", &csBlob), "D3DReadFileToBlob");
	ComPtr<ID3D11ComputeShader> clearCS;
	CheckHR(device->CreateComputeShader(csBlob->GetBufferPointer(), csBlob->GetBufferSize(), nullptr, &clearCS), "CreateComputeShader");

	constexpr uint32_t kTotalSlots = 512;
	constexpr uint32_t kClearBase = 128;
	constexpr uint32_t kClearQuota = 256;

	std::vector<ParticleData> initParticles(kTotalSlots);
	std::vector<uint32_t> initDeadList(kTotalSlots);
	for (uint32_t i = 0; i < kTotalSlots; ++i) {
		initParticles[i].position[0] = static_cast<float>(i + 1);
		initParticles[i].position[1] = 2.0f;
		initParticles[i].position[2] = 3.0f;
		initParticles[i].life = 1.25f;
		initParticles[i].velocity[0] = 9.0f;
		initParticles[i].maxLife = 5.0f;
		initParticles[i].size = 4.0f;
		initParticles[i].color[0] = 1.0f;
		initParticles[i].emitterIndex = 7u;
		initDeadList[i] = 999999u - i;
	}
	uint32_t initDeadCounts[4] = { 17u, 0u, 33u, 44u };

	auto makeStructured = [&](UINT stride, UINT count, const void* data, ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11UnorderedAccessView>& uav, ComPtr<ID3D11Buffer>& staging) {
		D3D11_BUFFER_DESC bd{};
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = stride;
		bd.ByteWidth = stride * count;
		D3D11_SUBRESOURCE_DATA sd{ data, 0, 0 };
		CheckHR(device->CreateBuffer(&bd, &sd, &buf), "CreateBuffer(DEFAULT)");

		D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
		ud.Format = DXGI_FORMAT_UNKNOWN;
		ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		ud.Buffer.NumElements = count;
		CheckHR(device->CreateUnorderedAccessView(buf.Get(), &ud, &uav), "CreateUAV");

		bd.Usage = D3D11_USAGE_STAGING;
		bd.BindFlags = 0;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		CheckHR(device->CreateBuffer(&bd, nullptr, &staging), "CreateBuffer(STAGING)");
	};

	ComPtr<ID3D11Buffer> pBuf, pStage, dBuf, dStage, cBuf, cStage;
	ComPtr<ID3D11UnorderedAccessView> pUav, dUav, cUav;
	makeStructured(sizeof(ParticleData), kTotalSlots, initParticles.data(), pBuf, pUav, pStage);
	makeStructured(sizeof(uint32_t), kTotalSlots, initDeadList.data(), dBuf, dUav, dStage);
	makeStructured(sizeof(uint32_t), 4, initDeadCounts, cBuf, cUav, cStage);

	ClearSlabCB cbVal{ kClearBase, kClearQuota, 1u, 1u };
	D3D11_BUFFER_DESC cbd{};
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	cbd.ByteWidth = sizeof(ClearSlabCB);
	D3D11_SUBRESOURCE_DATA csd{ &cbVal, 0, 0 };
	ComPtr<ID3D11Buffer> cb;
	CheckHR(device->CreateBuffer(&cbd, &csd, &cb), "CreateBuffer(CB)");

	ID3D11Buffer* cbs[1] = { cb.Get() };
	ID3D11UnorderedAccessView* uavs[3] = { pUav.Get(), dUav.Get(), cUav.Get() };
	context->CSSetShader(clearCS.Get(), nullptr, 0);
	context->CSSetConstantBuffers(0, 1, cbs);
	context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	context->Dispatch((kClearQuota + 63u) / 64u, 1, 1);

	context->CopyResource(pStage.Get(), pBuf.Get());
	context->CopyResource(dStage.Get(), dBuf.Get());
	context->CopyResource(cStage.Get(), cBuf.Get());

	D3D11_MAPPED_SUBRESOURCE mapP{}, mapD{}, mapC{};
	CheckHR(context->Map(pStage.Get(), 0, D3D11_MAP_READ, 0, &mapP), "Map P");
	CheckHR(context->Map(dStage.Get(), 0, D3D11_MAP_READ, 0, &mapD), "Map D");
	CheckHR(context->Map(cStage.Get(), 0, D3D11_MAP_READ, 0, &mapC), "Map C");

	const auto* outP = static_cast<const ParticleData*>(mapP.pData);
	const auto* outD = static_cast<const uint32_t*>(mapD.pData);
	const auto* outC = static_cast<const uint32_t*>(mapC.pData);

	const ParticleData zeroP{};
	for (uint32_t i = 0; i < kTotalSlots; ++i) {
		if (i >= kClearBase && i < kClearBase + kClearQuota) {
			assert(std::memcmp(&outP[i], &zeroP, sizeof(ParticleData)) == 0);
			assert(outD[i] == (i - kClearBase));
		} else {
			assert(std::memcmp(&outP[i], &initParticles[i], sizeof(ParticleData)) == 0);
			assert(outD[i] == initDeadList[i]);
		}
	}
	assert(outC[0] == 17u);
	assert(outC[1] == kClearQuota);
	assert(outC[2] == 33u);
	assert(outC[3] == 44u);

	std::printf("CLEAR_SLAB_WARP_PROBE=PASS\n");
	return 0;
}
