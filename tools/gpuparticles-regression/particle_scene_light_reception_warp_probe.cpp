#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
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
	struct alignas(16) Float4
	{
		float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
	};
	struct alignas(16) UInt4
	{
		uint32_t x = 0, y = 0, z = 0, w = 0;
	};
	struct alignas(16) Mat4
	{
		float m[16]{};
	};
	static Mat4 IdentityMat()
	{
		Mat4 out{};
		out.m[0] = out.m[5] = out.m[10] = out.m[15] = 1.0f;
		return out;
	}

	struct alignas(16) ParticleData
	{
		float position[3]{};
		float life = 0.0f;
		float velocity[3]{};
		float maxLife = 0.0f;
		float size = 1.0f;
		float color[3]{ 1.0f, 1.0f, 1.0f };
		uint32_t emitterIndex = 0u;
		float padding[3]{};
	};
	static_assert(sizeof(ParticleData) == 64);

	struct alignas(16) EmitterRenderData
	{
		Float4 sizeKeys[4]{};
		Float4 colorKeys[4]{};
		Float4 position{};
		Float4 softParams{};
		UInt4 slotParams{};
		Float4 uvScale{};
		Float4 lightParams{}; // x=lit, y=shadow, z=receivePolicy, w=isMesh
		Float4 materialBaseOpacity{};
		Float4 materialEmission{};
		Float4 materialParams{};
		UInt4 materialTextureIndices{};
	};
	static_assert(sizeof(EmitterRenderData) == 272);

	struct alignas(16) SceneLightEmitterEntry
	{
		UInt4 range{};
		UInt4 countsAndFlags{};
		Float4 colorAndIntensity{};
		Float4 radiusParams{};
		Float4 falloffParams{};
		Float4 colorKeys[4]{};
		Float4 sizeKeys{};
	};
	static_assert(sizeof(SceneLightEmitterEntry) == 160);

	struct alignas(16) SceneLightInjectCB
	{
		Float4 eyePositionAndFadeStartSq{};
		UInt4 limits{};
		Float4 fadeEndAndFlags{};
		Float4 frustumPlanes[6]{};
	};
	static_assert(sizeof(SceneLightInjectCB) == 144);

	struct alignas(16) LightData
	{
		float color[3]{};
		float fade = 0.0f;
		float radius = 0.0f;
		float invRadius = 0.0f;
		float fadeZone = 0.0f;
		float sizeBias = 0.0f;
		Float4 positionWS{};
		UInt4 roomFlags{};
		uint32_t lightFlags = 0u;
		uint32_t shadowLightIndex = 0u;
		uint32_t pad0 = 0u;
		uint32_t pad1 = 0u;
	};
	static_assert(sizeof(LightData) == 80);

	struct alignas(16) LightGrid
	{
		uint32_t offset = 0u;
		uint32_t lightCount = 0u;
		uint32_t pad0 = 0u;
		uint32_t pad1 = 0u;
	};
	static_assert(sizeof(LightGrid) == 16);

	struct alignas(16) ParticleShadow
	{
		Mat4 transform{};
		Float4 params{};
		UInt4 metadata{};
	};
	static_assert(sizeof(ParticleShadow) == 96);

	struct alignas(16) ParticleRoom
	{
		Float4 center{};
		Float4 extent{};
		Float4 axes[3]{};
		UInt4 metadata{};
	};
	static_assert(sizeof(ParticleRoom) == 96);

	struct SceneLightOwner
	{
		uint32_t emitterIndex = 0u;
		uint32_t particleSlot = 0u;
		uint32_t channelMask = 0x02u;
		uint32_t flags = 0u;
	};
	static_assert(sizeof(SceneLightOwner) == 16);

	struct alignas(16) PointLightingCB
	{
		Mat4 view{};
		Mat4 projection{};
		Float4 camera{};
		Float4 depth{};
		UInt4 cluster{};
		UInt4 counts{};
		UInt4 particleLights{};
	};
	static_assert(sizeof(PointLightingCB) == 208);

	struct alignas(16) RibbonEndpoint
	{
		float position[3]{};
		float age = 0.0f;
		float tangent[3]{};
		float normalizedLength = 0.0f;
		float arc[2]{};
		float twist = 0.0f;
		uint32_t valid = 0u;
		uint32_t emitterDense = 0u;
		uint32_t previous = 0xFFFFFFFFu;
		uint32_t next = 0xFFFFFFFFu;
		uint32_t connected = 0u;
	};
	static_assert(sizeof(RibbonEndpoint) == 64);

	struct alignas(16) RibbonEmitterData
	{
		UInt4 mode{};
		UInt4 ranges{};
		UInt4 render{};
		UInt4 generation{};
		Float4 sampling{};
		Float4 geometry{};
		float reference[3]{};
		uint32_t uvMode = 0u;
		Float4 orientation{};
		float previousSource[3]{};
		uint32_t sourceValid = 0u;
		float currentSource[3]{};
		float deltaTime = 0.0f;
		UInt4 birth{};
		UInt4 publication{};
	};
	static_assert(sizeof(RibbonEmitterData) == 192);

	struct RibbonPointResult
	{
		float irradiance[3]{};
		uint32_t validEpoch = 0u;
	};
	static_assert(sizeof(RibbonPointResult) == 16);

	struct alignas(16) FroxelCB
	{
		Mat4 inverseClip{};
		Mat4 viewProj{};
		Float4 eye{};
		Float4 viewport{};
		Float4 depthRange{};
		UInt4 control{};
		UInt4 flags{};
	};
	static_assert(sizeof(FroxelCB) == 208);

	class MultiRootInclude final : public ID3DInclude
	{
	public:
		explicit MultiRootInclude(std::vector<std::filesystem::path> roots) : roots_(std::move(roots)) {}
		HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR pFileName, LPCVOID, LPCVOID* ppData, UINT* pBytes) override
		{
			for (const auto& root : roots_) {
				std::filesystem::path p = root / pFileName;
				if (!std::filesystem::exists(p))
					continue;
				std::ifstream f(p, std::ios::binary | std::ios::ate);
				if (!f)
					continue;
				const auto sz = static_cast<size_t>(f.tellg());
				f.seekg(0);
				auto* buf = new char[sz];
				f.read(buf, static_cast<std::streamsize>(sz));
				*ppData = buf;
				*pBytes = static_cast<UINT>(sz);
				return S_OK;
			}
			return E_FAIL;
		}
		HRESULT __stdcall Close(LPCVOID pData) override
		{
			delete[] static_cast<const char*>(pData);
			return S_OK;
		}

	private:
		std::vector<std::filesystem::path> roots_;
	};

	ComPtr<ID3DBlob> CompileShaderBlob(
		const std::filesystem::path& file,
		const char* target,
		MultiRootInclude& inc,
		const std::vector<D3D_SHADER_MACRO>& macros)
	{
		std::ifstream f(file, std::ios::binary | std::ios::ate);
		if (!f) {
			std::fprintf(stderr, "Missing shader file: %s\n", file.string().c_str());
			std::abort();
		}
		const auto sz = static_cast<size_t>(f.tellg());
		f.seekg(0);
		std::string src(sz, '\0');
		f.read(src.data(), static_cast<std::streamsize>(sz));

		ComPtr<ID3DBlob> code, err;
		const HRESULT hr = D3DCompile(
			src.data(), src.size(), file.string().c_str(),
			macros.empty() ? nullptr : macros.data(), &inc,
			"main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
		if (FAILED(hr)) {
			std::fprintf(stderr, "D3DCompile failed for %s: %s\n",
				file.string().c_str(), err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown");
			std::abort();
		}
		return code;
	}

	template <class T>
	ComPtr<ID3D11Buffer> CreateStructBuf(
		ID3D11Device* dev,
		const std::vector<T>& data,
		bool uav,
		ID3D11ShaderResourceView** outSrv = nullptr,
		ID3D11UnorderedAccessView** outUav = nullptr)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = static_cast<UINT>(std::max<size_t>(1, data.size()) * sizeof(T));
		desc.StructureByteStride = sizeof(T);
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0u);
		desc.Usage = D3D11_USAGE_DEFAULT;
		D3D11_SUBRESOURCE_DATA init{ data.empty() ? nullptr : data.data(), 0, 0 };
		ComPtr<ID3D11Buffer> buf;
		assert(SUCCEEDED(dev->CreateBuffer(&desc, data.empty() ? nullptr : &init, &buf)));
		if (outSrv) {
			D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			sd.Buffer.NumElements = static_cast<UINT>(std::max<size_t>(1, data.size()));
			assert(SUCCEEDED(dev->CreateShaderResourceView(buf.Get(), &sd, outSrv)));
		}
		if (outUav && uav) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
			ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ud.Buffer.NumElements = static_cast<UINT>(std::max<size_t>(1, data.size()));
			assert(SUCCEEDED(dev->CreateUnorderedAccessView(buf.Get(), &ud, outUav)));
		}
		return buf;
	}

	template <class T>
	std::vector<T> ReadBack(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* buf, size_t count)
	{
		D3D11_BUFFER_DESC desc{};
		buf->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.MiscFlags = 0;
		desc.StructureByteStride = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Buffer> staging;
		assert(SUCCEEDED(dev->CreateBuffer(&desc, nullptr, &staging)));
		ctx->CopyResource(staging.Get(), buf);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		assert(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
		std::vector<T> out(count);
		std::memcpy(out.data(), mapped.pData, count * sizeof(T));
		ctx->Unmap(staging.Get(), 0);
		return out;
	}

	ComPtr<ID3D11Buffer> CreateCB(ID3D11Device* dev, UINT bytes, const void* initData = nullptr)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = bytes;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		desc.Usage = D3D11_USAGE_DEFAULT;
		D3D11_SUBRESOURCE_DATA init{ initData, 0, 0 };
		ComPtr<ID3D11Buffer> buf;
		assert(SUCCEEDED(dev->CreateBuffer(&desc, initData ? &init : nullptr, &buf)));
		return buf;
	}

	struct CompiledFeatureContext
	{
		std::vector<uint8_t> sharedData;
		std::vector<uint8_t> featureData;
	};

	void PopulateLinearFeatureData(ID3DBlob* blob, CompiledFeatureContext& ctxData, bool enableLL)
	{
		ctxData.sharedData.assign(4096, 0);
		ctxData.featureData.assign(16384, 0);
		ComPtr<ID3D11ShaderReflection> refl;
		assert(SUCCEEDED(D3DReflect(blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&refl))));
		D3D11_SHADER_DESC sd{};
		assert(SUCCEEDED(refl->GetDesc(&sd)));
		for (UINT i = 0; i < sd.ConstantBuffers; ++i) {
			auto* cb = refl->GetConstantBufferByIndex(i);
			D3D11_SHADER_BUFFER_DESC bd{};
			assert(SUCCEEDED(cb->GetDesc(&bd)));
			if (std::string(bd.Name).find("FeatureData") != std::string::npos) {
				for (UINT v = 0; v < bd.Variables; ++v) {
					auto* var = cb->GetVariableByIndex(v);
					D3D11_SHADER_VARIABLE_DESC vd{};
					assert(SUCCEEDED(var->GetDesc(&vd)));
					if (std::string(vd.Name).find("linearLightingSettings") != std::string::npos) {
						auto* t = var->GetType();
						auto setU = [&](const char* name, uint32_t val) {
							D3D11_SHADER_TYPE_DESC md{};
							if (auto* m = t->GetMemberTypeByName(name); m && SUCCEEDED(m->GetDesc(&md)))
								std::memcpy(ctxData.featureData.data() + vd.StartOffset + md.Offset, &val, 4);
						};
						auto setF = [&](const char* name, float val) {
							D3D11_SHADER_TYPE_DESC md{};
							if (auto* m = t->GetMemberTypeByName(name); m && SUCCEEDED(m->GetDesc(&md)))
								std::memcpy(ctxData.featureData.data() + vd.StartOffset + md.Offset, &val, 4);
						};
						setU("enableLinearLighting", enableLL ? 1u : 0u);
						setU("isDirLightLinear", 1u);
						setF("lightGamma", 1.0f);
						setF("ambientGamma", 1.0f);
						setF("colorGamma", 1.0f);
						setF("pointLightMult", 1.0f);
						setF("directionalLightMult", 1.0f);
						setF("ambientMult", 1.0f);
					}
				}
			}
		}
	}
}

int main(int argc, char** argv)
{
	if (argc < 2) {
		std::fprintf(stderr, "Usage: %s <CommunityShadersRoot>\n", argv[0]);
		return 2;
	}
	const std::filesystem::path csRoot(argv[1]);
	const std::filesystem::path gpShaders = csRoot / "features" / "GPUParticles" / "Shaders";

	MultiRootInclude inc({
		gpShaders,
		csRoot / "package" / "Shaders",
		csRoot / "features" / "IBL" / "Shaders",
		csRoot / "features" / "Skylighting" / "Shaders",
		csRoot / "features" / "Volumetric Shadows" / "Shaders",
		csRoot / "features" / "Exponential Height Fog" / "Shaders",
		csRoot / "features" / "Light Limit Fix" / "Shaders",
		csRoot / "features" / "Inverse Square Lighting" / "Shaders",
		csRoot / "features" / "Dynamic Cubemaps" / "Shaders",
		csRoot / "features" / "Screen-Space Shadows" / "Shaders",
		csRoot / "features" / "Terrain Shadows" / "Shaders",
		csRoot / "features" / "Cloud Shadows" / "Shaders"
	});

	ComPtr<ID3D11Device> dev;
	ComPtr<ID3D11DeviceContext> ctx;
	D3D_FEATURE_LEVEL fl{};
	assert(SUCCEEDED(D3D11CreateDevice(
		nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
		nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx)));
	ComPtr<ID3D11InfoQueue> infoQueue;
	assert(SUCCEEDED(dev.As(&infoQueue)));
	infoQueue->ClearStoredMessages();

	// Compile all relevant production shaders first (verifies compile hygiene too)
	const std::vector<D3D_SHADER_MACRO> csMacros{ { "COMPUTESHADER", "1" }, { nullptr, nullptr } };
	const std::vector<D3D_SHADER_MACRO> islCsMacros{ { "COMPUTESHADER", "1" }, { "INVERSE_SQUARE_LIGHTING", "1" }, { nullptr, nullptr } };
	const std::vector<D3D_SHADER_MACRO> volumeCsMacros{
		{ "COMPUTESHADER", "1" },
		{ "GPUPARTICLES_SCENE_VOLUMETRIC_FOG", "1" },
		{ "LIGHT_LIMIT_FIX", "1" },
		{ "ISL", "1" },
		{ nullptr, nullptr }
	};
	const std::vector<D3D_SHADER_MACRO> volumePSMacros{
		{ "GPUPARTICLES_SCENE_VOLUMETRIC_FOG", "1" },
		{ "LIGHT_LIMIT_FIX", "1" },
		{ "ISL", "1" },
		{ "PSHADER", "1" },
		{ nullptr, nullptr }
	};
	const std::vector<D3D_SHADER_MACRO> meshPSMacros{
		{ "PSHADER", "1" },
		{ "IBL", "1" },
		{ "INVERSE_SQUARE_LIGHTING", "1" },
		{ nullptr, nullptr }
	};

	auto injectBlob = CompileShaderBlob(gpShaders / "GPUParticles" / "LightInjectCS.hlsl", "cs_5_0", inc, csMacros);
	auto pointBlob = CompileShaderBlob(gpShaders / "GPUParticles" / "PointLightingCS.hlsl", "cs_5_0", inc, csMacros);
	auto pointIslBlob = CompileShaderBlob(gpShaders / "GPUParticles" / "PointLightingCS.hlsl", "cs_5_0", inc, islCsMacros);
	auto ribbonPointBlob = CompileShaderBlob(gpShaders / "GPUParticles" / "RibbonPointLightingCS.hlsl", "cs_5_0", inc, csMacros);
	auto froxelLightBlob = CompileShaderBlob(gpShaders / "GPUParticles" / "VolumeFroxelLightCS.hlsl", "cs_5_0", inc, volumeCsMacros);
	auto volumePsBlob = CompileShaderBlob(gpShaders / "GPUParticles" / "VolumePS.hlsl", "ps_5_0", inc, volumePSMacros);
	auto meshPsBlob = CompileShaderBlob(gpShaders / "GPUParticles" / "MeshRenderPS.hlsl", "ps_5_0", inc, meshPSMacros);

	ComPtr<ID3D11ComputeShader> injectCS, pointCS, ribbonPointCS, froxelLightCS;
	assert(SUCCEEDED(dev->CreateComputeShader(injectBlob->GetBufferPointer(), injectBlob->GetBufferSize(), nullptr, &injectCS)));
	assert(SUCCEEDED(dev->CreateComputeShader(pointBlob->GetBufferPointer(), pointBlob->GetBufferSize(), nullptr, &pointCS)));
	assert(SUCCEEDED(dev->CreateComputeShader(ribbonPointBlob->GetBufferPointer(), ribbonPointBlob->GetBufferSize(), nullptr, &ribbonPointCS)));
	assert(SUCCEEDED(dev->CreateComputeShader(froxelLightBlob->GetBufferPointer(), froxelLightBlob->GetBufferSize(), nullptr, &froxelLightCS)));
	(void)pointIslBlob;
	(void)volumePsBlob;
	(void)meshPsBlob;

	D3D11_SAMPLER_DESC sd{};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> sampler;
	assert(SUCCEEDED(dev->CreateSamplerState(&sd, &sampler)));

	// =========================================================================
	// Test 1: LightInjectCS forward age, negative sub-frame life, 1:1 owners, clamp
	// =========================================================================
	{
		std::vector<ParticleData> parts(10);
		for (uint32_t i = 0; i < 10; ++i) {
			parts[i].position[0] = 100.0f + float(i);
			parts[i].position[1] = 200.0f;
			parts[i].position[2] = 300.0f;
			parts[i].maxLife = 1.0f;
			parts[i].life = 0.25f;
			parts[i].size = 2.0f;
			parts[i].emitterIndex = 7u;
		}
		// Particle 0: negative sub-frame age compensation -> admitted at age = 0 -> red key[0]
		parts[0].life = -0.05f;
		parts[0].emitterIndex = 3u;
		// Particle 1: near end of life -> age = 0.9 -> blue key[3]
		parts[1].life = 0.95f;
		parts[1].emitterIndex = 4u;

		SceneLightEmitterEntry entry{};
		entry.range = { 0u, 10u, 1u, 0u };
		entry.countsAndFlags = { 10u, 4u /* UseColorCurve */, 0u, 0u };
		entry.colorAndIntensity = { 1.0f, 1.0f, 1.0f, 3.14159265f };
		entry.radiusParams = { 100.0f, 1.0f, 0.0f, 0.0f };
		entry.colorKeys[0] = { 1.0f, 0.0f, 0.0f, 1.0f };
		entry.colorKeys[1] = { 0.7f, 0.0f, 0.3f, 1.0f };
		entry.colorKeys[2] = { 0.3f, 0.0f, 0.7f, 1.0f };
		entry.colorKeys[3] = { 0.0f, 0.0f, 1.0f, 1.0f };
		entry.sizeKeys = { 1.0f, 1.0f, 1.0f, 1.0f };

		SceneLightInjectCB cbData{};
		cbData.eyePositionAndFadeStartSq = { 100.0f, 200.0f, 300.0f, 100000.0f };
		cbData.limits = { 1u /*cpuLightCount*/, 4u /*maxTotalLights*/, 1u, 10u };
		cbData.fadeEndAndFlags = { 200000.0f, 0.0f, 0.0f, 0.0f };
		auto cb = CreateCB(dev.Get(), sizeof(SceneLightInjectCB), &cbData);

		std::vector<LightData> outLightsInit(16);
		for (auto& l : outLightsInit) l.radius = -999.0f;
		std::vector<uint32_t> totalInit{ 1u };
		std::vector<SceneLightOwner> ownersInit(16, SceneLightOwner{ 0xDEADu, 0xBEEFu, 0u, 0u });

		ComPtr<ID3D11ShaderResourceView> pSrv, eSrv;
		ComPtr<ID3D11UnorderedAccessView> lUav, tUav, oUav;
		auto pBuf = CreateStructBuf(dev.Get(), parts, false, &pSrv);
		auto eBuf = CreateStructBuf(dev.Get(), std::vector<SceneLightEmitterEntry>{ entry }, false, &eSrv);
		auto lBuf = CreateStructBuf(dev.Get(), outLightsInit, true, nullptr, &lUav);
		auto tBuf = CreateStructBuf(dev.Get(), totalInit, true, nullptr, &tUav);
		auto oBuf = CreateStructBuf(dev.Get(), ownersInit, true, nullptr, &oUav);

		ID3D11Buffer* cbs[] = { cb.Get() };
		ID3D11ShaderResourceView* srvs[] = { pSrv.Get(), eSrv.Get() };
		ID3D11UnorderedAccessView* uavs[] = { lUav.Get(), tUav.Get(), oUav.Get() };
		ctx->CSSetShader(injectCS.Get(), nullptr, 0);
		ctx->CSSetConstantBuffers(0, 1, cbs);
		ctx->CSSetShaderResources(0, 2, srvs);
		ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
		ctx->Dispatch(1, 1, 1);

		ID3D11UnorderedAccessView* nullUavs[3]{};
		ID3D11ShaderResourceView* nullSrvs[2]{};
		ctx->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
		ctx->CSSetShaderResources(0, 2, nullSrvs);

		auto lightsOut = ReadBack<LightData>(dev.Get(), ctx.Get(), lBuf.Get(), 16);
		auto totalOut = ReadBack<uint32_t>(dev.Get(), ctx.Get(), tBuf.Get(), 1);
		auto ownersOut = ReadBack<SceneLightOwner>(dev.Get(), ctx.Get(), oBuf.Get(), 16);

		assert(totalOut[0] == 11u); // 1 + 10 atomic adds
		// Slots 1..3 filled, slot 4+ untouched (clamped by Limits.y = 4)
		assert(lightsOut[4].radius == -999.0f);
		assert(ownersOut[4].emitterIndex == 0xDEADu && ownersOut[4].particleSlot == 0xBEEFu);

		bool foundSlot0 = false, foundSlot1 = false;
		for (uint32_t i = 1; i < 4; ++i) {
			if (ownersOut[i].particleSlot == 0u) {
				foundSlot0 = true;
				assert(ownersOut[i].emitterIndex == 3u);
				// age = 0 -> pure red
				assert(lightsOut[i].color[0] > 0.9f && lightsOut[i].color[2] < 0.05f);
			} else if (ownersOut[i].particleSlot == 1u) {
				foundSlot1 = true;
				assert(ownersOut[i].emitterIndex == 4u);
				// age = 0.95 -> dominant blue (proving forward curve!)
				assert(lightsOut[i].color[2] > 0.8f && lightsOut[i].color[0] < 0.2f);
			}
		}
		assert(foundSlot0 && foundSlot1);
	}

	// =========================================================================
	// Tests 2 & 4: PointLightingCS (OtherEmitters, All, Off, Mesh=0, Clustered vs Unclustered equivalence)
	// =========================================================================
	{
		CompiledFeatureContext cf;
		PopulateLinearFeatureData(pointBlob.Get(), cf, true);
		auto sharedCB = CreateCB(dev.Get(), 4096, cf.sharedData.data());
		auto featureCB = CreateCB(dev.Get(), 16384, cf.featureData.data());
		Mat4 id = IdentityMat();
		float camData[180]{};
		std::memcpy(camData, id.m, 64);
		std::memcpy(camData + 16, id.m, 64);
		camData[169] = 1.0f;
		auto camCB = CreateCB(dev.Get(), 720, camData);

		std::vector<ParticleData> parts(6);
		// slots 0..3 at (0,0,5): 0=emitter0 Other, 1=emitter0 All, 2=emitter0 Off, 3=emitter0 Mesh(w=1)
		// slot 4: emitter0 source light at (0,0,5); slot 5: emitter1 source light at (0,0,5)
		for (uint32_t i = 0; i < 6; ++i) {
			parts[i].position[2] = 5.0f;
			parts[i].life = 0.2f;
			parts[i].maxLife = 1.0f;
			parts[i].size = 1.0f;
		}
		parts[0].emitterIndex = 0u; // Other
		parts[1].emitterIndex = 1u; // All
		parts[2].emitterIndex = 2u; // Off
		parts[3].emitterIndex = 3u; // Mesh (isMesh = 1 -> zero)
		parts[4].emitterIndex = 0u;
		parts[5].emitterIndex = 4u;

		std::vector<EmitterRenderData> erd(5);
		for (auto& r : erd) r.lightParams = { 1.0f, 1.0f, 0.0f, 0.0f };
		erd[0].lightParams.z = 0.0f; // OtherEmitters
		erd[1].lightParams.z = 1.0f; // All
		erd[2].lightParams.z = 2.0f; // Off
		erd[3].lightParams.z = 1.0f; erd[3].lightParams.w = 1.0f; // Mesh
		erd[4].lightParams.z = 0.0f;

		// Primary lights:
		// index 0 = Segment A engine light (white 0.1, 0.1, 0.1) -> cpuClustered = 1
		// index 1 = Segment C particle light from emitter 0 slot 0 (RED 10,0,0) -> distance 0 to slot 0!
		// index 2 = Segment C particle light from emitter 0 slot 4 (GREEN 0,2,0)
		// index 3 = Segment C particle light from emitter 4 slot 5 (BLUE 0,0,4)
		// index 4 = Segment C particle light from emitter 1 slot 1 (YELLOW 8,8,0) -> distance 0 to slot 1!
		std::vector<LightData> lights(5);
		for (auto& l : lights) {
			l.fade = 1.0f;
			l.radius = 50.0f;
			l.invRadius = 1.0f / 50.0f;
			l.positionWS = { 0.0f, 0.0f, 5.0f, 0.0f };
			l.lightFlags = (1u << 11); // Linear
		}
		lights[0].color[0] = lights[0].color[1] = lights[0].color[2] = 0.1f;
		lights[1].color[0] = 10.0f;
		lights[2].color[1] = 2.0f;
		lights[3].color[2] = 4.0f;
		lights[4].color[0] = 8.0f; lights[4].color[1] = 8.0f;

		// Segment B extra light: (0.05, 0.05, 0.05)
		LightData extra{};
		extra.color[0] = extra.color[1] = extra.color[2] = 0.05f;
		extra.fade = 1.0f; extra.radius = 50.0f; extra.invRadius = 1.0f / 50.0f;
		extra.positionWS = { 0.0f, 0.0f, 5.0f, 0.0f };
		extra.lightFlags = (1u << 11);

		std::vector<SceneLightOwner> owners{
			{ 0u, 0u, 0x01u, 0u }, // idx 0 (Segment A ignored for owners)
			{ 0u, 0u, 0x02u, 0u }, // idx 1: emitter 0, slot 0
			{ 0u, 4u, 0x02u, 0u }, // idx 2: emitter 0, slot 4
			{ 4u, 5u, 0x02u, 0u }, // idx 3: emitter 4, slot 5
			{ 1u, 1u, 0x02u, 0u }, // idx 4: emitter 1, slot 1
		};

		uint32_t totalCount = 5u;
		std::vector<ParticleShadow> shadows(2);
		std::vector<ParticleRoom> rooms(1);

		// All particles project to (0.5, 0.5) at z=5 inside [1, 16] with 2x2x2 clusters -> x=1,y=1,z=1 -> cell=7
		std::vector<uint32_t> list{ 0u, 1u, 2u, 3u, 4u };
		std::vector<LightGrid> gridClustered(8);
		gridClustered[7] = { 0u, 5u, 0u, 0u };
		std::vector<LightGrid> gridFallback(8);
		for (auto& g : gridFallback) g = { 0u, 256u, 0u, 0u };

		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 4; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		float zeroPix[16]{}; D3D11_SUBRESOURCE_DATA initPix{ zeroPix, 16, 0 };
		ComPtr<ID3D11Texture2D> mapTex; ComPtr<ID3D11ShaderResourceView> mapSrv;
		assert(SUCCEEDED(dev->CreateTexture2D(&td, &initPix, &mapTex)));
		assert(SUCCEEDED(dev->CreateShaderResourceView(mapTex.Get(), nullptr, &mapSrv)));

		ComPtr<ID3D11ShaderResourceView> pSrv, lSrv, lstSrv, gCSrv, gFSrv, shSrv, rmSrv, exSrv, tcSrv, owSrv, erdSrv;
		ComPtr<ID3D11UnorderedAccessView> outUav;
		auto pBuf = CreateStructBuf(dev.Get(), parts, false, &pSrv);
		auto lBuf = CreateStructBuf(dev.Get(), lights, false, &lSrv);
		auto lstBuf = CreateStructBuf(dev.Get(), list, false, &lstSrv);
		auto gCBuf = CreateStructBuf(dev.Get(), gridClustered, false, &gCSrv);
		auto gFBuf = CreateStructBuf(dev.Get(), gridFallback, false, &gFSrv);
		auto shBuf = CreateStructBuf(dev.Get(), shadows, false, &shSrv);
		auto rmBuf = CreateStructBuf(dev.Get(), rooms, false, &rmSrv);
		auto exBuf = CreateStructBuf(dev.Get(), std::vector<LightData>{ extra }, false, &exSrv);
		auto tcBuf = CreateStructBuf(dev.Get(), std::vector<uint32_t>{ totalCount }, false, &tcSrv);
		auto owBuf = CreateStructBuf(dev.Get(), owners, false, &owSrv);
		auto erdBuf = CreateStructBuf(dev.Get(), erd, false, &erdSrv);
		std::vector<Float4> outInit(6);
		auto outBuf = CreateStructBuf(dev.Get(), outInit, true, nullptr, &outUav);

		PointLightingCB pcb{};
		pcb.view = id; pcb.projection = id;
		pcb.camera = { 0.0f, 0.0f, 0.0f, 0.0f };
		pcb.depth = { 1.0f, 16.0f, 1.0f, 0.0f };
		pcb.cluster = { 2u, 2u, 2u, 1u /* cpuClustered = 1 */ };
		pcb.counts = { 2u, 1u, 6u, 77u };
		pcb.particleLights = { 5u, 5u, 0u, 1u /* extraCount = 1 */ };
		auto cb = CreateCB(dev.Get(), sizeof(PointLightingCB), &pcb);

		auto runPoint = [&](ID3D11ShaderResourceView* gridSrv) {
			ID3D11Buffer* cbs[] = { cb.Get() };
			ID3D11Buffer* shareds[] = { sharedCB.Get(), featureCB.Get() };
			ID3D11Buffer* camPtr = camCB.Get();
			ID3D11SamplerState* smp = sampler.Get();
			ID3D11ShaderResourceView* srvs[] = {
				pSrv.Get(), lSrv.Get(), lstSrv.Get(), gridSrv,
				shSrv.Get(), rmSrv.Get(), mapSrv.Get(), exSrv.Get(), tcSrv.Get(), owSrv.Get(), erdSrv.Get()
			};
			ID3D11UnorderedAccessView* uavPtr = outUav.Get();
			ctx->CSSetShader(pointCS.Get(), nullptr, 0);
			ctx->CSSetConstantBuffers(0, 1, cbs);
			ctx->CSSetConstantBuffers(5, 2, shareds);
			ctx->CSSetConstantBuffers(12, 1, &camPtr);
			ctx->CSSetSamplers(0, 1, &smp);
			ctx->CSSetShaderResources(0, 11, srvs);
			ctx->CSSetUnorderedAccessViews(0, 1, &uavPtr, nullptr);
			ctx->Dispatch(1, 1, 1);
			ID3D11UnorderedAccessView* noUav = nullptr;
			ID3D11ShaderResourceView* noSrvs[11]{};
			ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
			ctx->CSSetShaderResources(0, 11, noSrvs);
			return ReadBack<Float4>(dev.Get(), ctx.Get(), outBuf.Get(), 6);
		};

		auto resClustered = runPoint(gCSrv.Get());
		auto resFallback = runPoint(gFSrv.Get());

		const float invPi = 1.0f / 3.14159265f;
		// Slot 0 (emitter 0, OtherEmitters): receives Seg A (0.1) + Seg B (0.05) + Seg C non-emitter0 (idx 3: blue=4 + idx 4: yellow=8,8)
		assert(std::abs(resClustered[0].x - (0.1f + 0.05f + 8.0f) * invPi) < 1e-3f);
		assert(std::abs(resClustered[0].y - (0.1f + 0.05f + 8.0f) * invPi) < 1e-3f);
		assert(std::abs(resClustered[0].z - (0.1f + 0.05f + 4.0f) * invPi) < 1e-3f);

		// Slot 1 (emitter 1, All): receives Seg A (0.1) + Seg B (0.05) + idx1 (R=10) + idx2 (G=2) + idx3 (B=4), SKIPS idx4 (self slot 1!)
		assert(std::abs(resClustered[1].x - (0.1f + 0.05f + 10.0f) * invPi) < 1e-3f);
		assert(std::abs(resClustered[1].y - (0.1f + 0.05f + 2.0f) * invPi) < 1e-3f);
		assert(std::abs(resClustered[1].z - (0.1f + 0.05f + 4.0f) * invPi) < 1e-3f);

		// Slot 2 (Off): receives ONLY Seg A (0.1) + Seg B (0.05)
		assert(std::abs(resClustered[2].x - 0.15f * invPi) < 1e-4f);
		assert(std::abs(resClustered[2].y - 0.15f * invPi) < 1e-4f);
		assert(std::abs(resClustered[2].z - 0.15f * invPi) < 1e-4f);

		// Slot 3 (Mesh): zeroed
		assert(resClustered[3].x == 0.0f && resClustered[3].y == 0.0f && resClustered[3].z == 0.0f);

		// Redline 4: Clustered vs Fallback exact equivalence
		for (int s = 0; s < 4; ++s) {
			assert(std::abs(resClustered[s].x - resFallback[s].x) < 1e-5f);
			assert(std::abs(resClustered[s].y - resFallback[s].y) < 1e-5f);
			assert(std::abs(resClustered[s].z - resFallback[s].z) < 1e-5f);
		}
	}

	// =========================================================================
	// Test 3: RibbonPointLightingCS (ParticleChain slot mapping vs SourceHistory hasSlot=false)
	// =========================================================================
	{
		CompiledFeatureContext cf;
		PopulateLinearFeatureData(ribbonPointBlob.Get(), cf, true);
		auto sharedCB = CreateCB(dev.Get(), 4096, cf.sharedData.data());
		auto featureCB = CreateCB(dev.Get(), 16384, cf.featureData.data());
		Mat4 id = IdentityMat();
		float camData[180]{}; std::memcpy(camData, id.m, 64); std::memcpy(camData + 16, id.m, 64); camData[169] = 1.0f;
		auto camCB = CreateCB(dev.Get(), 720, camData);

		std::vector<RibbonEmitterData> rbs(3);
		// dense 0: SourceHistory (mode=0), emitterIndex=0, policy=All -> should NOT reject endpoint index 0 even if owner slot==0!
		rbs[0].mode.x = 0u; rbs[0].render = { 0u, 0u, 1u, 0u };
		// dense 1: ParticleChain (mode=1), render.x=1, ranges.z=10 (slotBase=10), emitterIndex=1, policy=All -> endpoint 1 maps to slot 10!
		rbs[1].mode.x = 1u; rbs[1].ranges = { 0u, 1u, 10u, 1u }; rbs[1].render = { 1u, 0u, 1u, 1u };
		// dense 2: ParticleChain (mode=1), render.x=2, ranges.z=20, emitterIndex=2, policy=Other -> blocks emitter 2 light!
		rbs[2].mode.x = 1u; rbs[2].ranges = { 0u, 1u, 20u, 1u }; rbs[2].render = { 2u, 0u, 1u, 2u };

		std::vector<RibbonEndpoint> eps(3);
		for (uint32_t i = 0; i < 3; ++i) {
			eps[i].position[2] = 5.0f; eps[i].valid = 1u; eps[i].emitterDense = i;
		}

		std::vector<EmitterRenderData> erd(3);
		erd[0].lightParams = { 1.0f, 1.0f, 1.0f, 0.0f }; // All
		erd[1].lightParams = { 1.0f, 1.0f, 1.0f, 0.0f }; // All
		erd[2].lightParams = { 1.0f, 1.0f, 0.0f, 0.0f }; // OtherEmitters

		// Light 0: owner={9, 0} (Red 4) -> slot 0 collides numerically with ep0 index 0, ep0 hasSlot=false so ep0 MUST accept!
		// Light 1: owner={1, 10} (Green 8) -> ep1 ParticleChain has slot=10, ep1 MUST reject self! ep0 and ep2 MUST accept!
		// Light 2: owner={2, 99} (Blue 2) -> ep2 has emitter 2 OtherEmitters -> MUST reject! ep0 & ep1 MUST accept!
		std::vector<LightData> lights(3);
		for (auto& l : lights) {
			l.fade = 1.0f; l.radius = 50.0f; l.invRadius = 1.0f / 50.0f;
			l.positionWS = { 0.0f, 0.0f, 5.0f, 0.0f }; l.lightFlags = (1u << 11);
		}
		lights[0].color[0] = 4.0f;
		lights[1].color[1] = 8.0f;
		lights[2].color[2] = 2.0f;

		std::vector<SceneLightOwner> owners{ { 9u, 0u, 0x02u, 0u }, { 1u, 10u, 0x02u, 0u }, { 2u, 99u, 0x02u, 0u } };
		uint32_t totalCount = 3u;
		std::vector<LightData> dummyExtra(1);
		std::vector<uint32_t> list(1);
		std::vector<LightGrid> grid(1);
		std::vector<ParticleShadow> shadows(1);
		std::vector<ParticleRoom> rooms(1);

		ComPtr<ID3D11ShaderResourceView> epSrv, lSrv, lstSrv, gSrv, shSrv, rmSrv, exSrv, tcSrv, owSrv, erdSrv, rbSrv;
		ComPtr<ID3D11UnorderedAccessView> outUav;
		auto epBuf = CreateStructBuf(dev.Get(), eps, false, &epSrv);
		auto lBuf = CreateStructBuf(dev.Get(), lights, false, &lSrv);
		auto lstBuf = CreateStructBuf(dev.Get(), list, false, &lstSrv);
		auto gBuf = CreateStructBuf(dev.Get(), grid, false, &gSrv);
		auto shBuf = CreateStructBuf(dev.Get(), shadows, false, &shSrv);
		auto rmBuf = CreateStructBuf(dev.Get(), rooms, false, &rmSrv);
		auto exBuf = CreateStructBuf(dev.Get(), dummyExtra, false, &exSrv);
		auto tcBuf = CreateStructBuf(dev.Get(), std::vector<uint32_t>{ totalCount }, false, &tcSrv);
		auto owBuf = CreateStructBuf(dev.Get(), owners, false, &owSrv);
		auto erdBuf = CreateStructBuf(dev.Get(), erd, false, &erdSrv);
		auto rbBuf = CreateStructBuf(dev.Get(), rbs, false, &rbSrv);
		auto outBuf = CreateStructBuf(dev.Get(), std::vector<RibbonPointResult>(3), true, nullptr, &outUav);

		PointLightingCB pcb{};
		pcb.view = id; pcb.projection = id;
		pcb.depth = { 1.0f, 16.0f, 1.0f, 0.0f };
		pcb.cluster = { 0u, 0u, 0u, 0u }; // wilderness cpuClustered = 0
		pcb.counts = { 0u, 1u, 3u, 77u };
		pcb.particleLights = { 3u, 3u, 0u, 0u };
		auto cb = CreateCB(dev.Get(), sizeof(PointLightingCB), &pcb);

		ID3D11Buffer* cbs[] = { cb.Get() };
		ID3D11Buffer* shareds[] = { sharedCB.Get(), featureCB.Get() };
		ID3D11Buffer* camPtr = camCB.Get();
		ID3D11SamplerState* smp = sampler.Get();
		ID3D11ShaderResourceView* srvs[] = {
			epSrv.Get(), lSrv.Get(), lstSrv.Get(), gSrv.Get(), shSrv.Get(), rmSrv.Get(),
			nullptr, exSrv.Get(), tcSrv.Get(), owSrv.Get(), erdSrv.Get(), rbSrv.Get()
		};
		ID3D11UnorderedAccessView* uavPtr = outUav.Get();
		ctx->CSSetShader(ribbonPointCS.Get(), nullptr, 0);
		ctx->CSSetConstantBuffers(0, 1, cbs);
		ctx->CSSetConstantBuffers(5, 2, shareds);
		ctx->CSSetConstantBuffers(12, 1, &camPtr);
		ctx->CSSetSamplers(0, 1, &smp);
		ctx->CSSetShaderResources(0, 12, srvs);
		ctx->CSSetUnorderedAccessViews(0, 1, &uavPtr, nullptr);
		ctx->Dispatch(1, 1, 1);

		auto rbOut = ReadBack<RibbonPointResult>(dev.Get(), ctx.Get(), outBuf.Get(), 3);
		const float invPi = 1.0f / 3.14159265f;
		assert(std::abs(rbOut[0].irradiance[0] - 4.0f * invPi) < 1e-3f && std::abs(rbOut[0].irradiance[1] - 8.0f * invPi) < 1e-3f && std::abs(rbOut[0].irradiance[2] - 2.0f * invPi) < 1e-3f);
		assert(std::abs(rbOut[1].irradiance[0] - 4.0f * invPi) < 1e-3f && rbOut[1].irradiance[1] == 0.0f && std::abs(rbOut[1].irradiance[2] - 2.0f * invPi) < 1e-3f);
		assert(std::abs(rbOut[2].irradiance[0] - 4.0f * invPi) < 1e-3f && std::abs(rbOut[2].irradiance[1] - 8.0f * invPi) < 1e-3f && rbOut[2].irradiance[2] == 0.0f);

		ID3D11UnorderedAccessView* noUav = nullptr;
		ID3D11ShaderResourceView* noSrvs[12]{};
		ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
		ctx->CSSetShaderResources(0, 12, noSrvs);
	}

	// =========================================================================
	// Test 5: VolumeFroxelLightCS zero-scene-light night + ISL + froxelFlags policy
	// =========================================================================
	{
		CompiledFeatureContext cf;
		PopulateLinearFeatureData(froxelLightBlob.Get(), cf, true);
		auto sharedCB = CreateCB(dev.Get(), 4096, cf.sharedData.data());
		auto featureCB = CreateCB(dev.Get(), 16384, cf.featureData.data());
		Mat4 id = IdentityMat();
		float camData[180]{}; std::memcpy(camData, id.m, 64); std::memcpy(camData + 16, id.m, 64); camData[169] = 1.0f;
		auto camCB = CreateCB(dev.Get(), 720, camData);

		constexpr UINT W = 160, H = 90, D = 64;
		auto makeTex3D = [&](DXGI_FORMAT fmt, const Float4* fill, ID3D11ShaderResourceView** srvOut, ID3D11UnorderedAccessView** uavOut) {
			D3D11_TEXTURE3D_DESC td{};
			td.Width = W; td.Height = H; td.Depth = D; td.MipLevels = 1; td.Format = fmt;
			td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uavOut ? D3D11_BIND_UNORDERED_ACCESS : 0u);
			std::vector<uint8_t> initBytes;
			D3D11_SUBRESOURCE_DATA init{};
			if (fill) {
				if (fmt == DXGI_FORMAT_R32G32B32A32_FLOAT) {
					std::vector<Float4> vals(size_t(W) * H * D, *fill);
					initBytes.resize(vals.size() * sizeof(Float4));
					std::memcpy(initBytes.data(), vals.data(), initBytes.size());
					init.pSysMem = initBytes.data();
					init.SysMemPitch = W * sizeof(Float4);
					init.SysMemSlicePitch = W * H * sizeof(Float4);
				} else {
					std::vector<float> vals(size_t(W) * H * D, fill->x);
					initBytes.resize(vals.size() * sizeof(float));
					std::memcpy(initBytes.data(), vals.data(), initBytes.size());
					init.pSysMem = initBytes.data();
					init.SysMemPitch = W * sizeof(float);
					init.SysMemSlicePitch = W * H * sizeof(float);
				}
			}
			ComPtr<ID3D11Texture3D> t;
			assert(SUCCEEDED(dev->CreateTexture3D(&td, fill ? &init : nullptr, &t)));
			if (srvOut) assert(SUCCEEDED(dev->CreateShaderResourceView(t.Get(), nullptr, srvOut)));
			if (uavOut) assert(SUCCEEDED(dev->CreateUnorderedAccessView(t.Get(), nullptr, uavOut)));
			return t;
		};

		Float4 albedoVal{ 1.0f, 1.0f, 1.0f, 1.0f };
		Float4 paramsVal{ 0.0f, 0.5f, 0.0f, 1.0f }; // litWeight = 1.0
		Float4 scaleVal{ 64.0f, 0.0f, 0.0f, 0.0f };
		Float4 zeroVal{ 0.0f, 0.0f, 0.0f, 0.0f };
		ComPtr<ID3D11ShaderResourceView> aSrv, eSrv, pSrv, bSrv, sSrv;
		ComPtr<ID3D11UnorderedAccessView> litUav;
		auto aTex = makeTex3D(DXGI_FORMAT_R32G32B32A32_FLOAT, &albedoVal, &aSrv, nullptr);
		auto eTex = makeTex3D(DXGI_FORMAT_R32G32B32A32_FLOAT, &zeroVal, &eSrv, nullptr);
		auto pTex = makeTex3D(DXGI_FORMAT_R32G32B32A32_FLOAT, &paramsVal, &pSrv, nullptr);
		auto bTex = makeTex3D(DXGI_FORMAT_R32G32B32A32_FLOAT, &zeroVal, &bSrv, nullptr);
		auto sTex = makeTex3D(DXGI_FORMAT_R32_FLOAT, &scaleVal, &sSrv, nullptr);
		auto litTex = makeTex3D(DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, nullptr, &litUav);

		// Perspective inverseClip so ray points +Z
		Mat4 proj{}, invClip{};
		proj.m[0] = 1.0f; proj.m[5] = 1.0f; proj.m[10] = 1000.0f / (1000.0f - 10.0f); proj.m[11] = 1.0f;
		proj.m[14] = -10.0f * 1000.0f / (1000.0f - 10.0f);
		invClip.m[0] = 1.0f; invClip.m[5] = 1.0f; invClip.m[11] = 1.0f; invClip.m[14] = 1.0f; invClip.m[15] = 0.01f;

		// Particle light near voxel depth ~ 120 along +Z
		LightData f3Light{};
		f3Light.color[0] = 10.0f; f3Light.color[1] = 4.0f; f3Light.color[2] = 0.0f;
		f3Light.fade = 1.0f; f3Light.radius = 400.0f; f3Light.invRadius = 1.0f / 400.0f;
		f3Light.fadeZone = 0.01f; f3Light.sizeBias = 100.0f;
		f3Light.positionWS = { 0.0f, 0.0f, 120.0f, 0.0f };
		f3Light.lightFlags = (1u << 11) | (1u << 10); // Linear | InverseSquare

		SceneLightOwner owner{ 0u, 0u, 0x02u, 0u };
		uint32_t totalCount = 1u;
		std::vector<LightData> dummyExtra(1);
		std::vector<uint32_t> list(1);
		std::vector<LightGrid> grid(1);
		std::vector<ParticleShadow> shadows(1);
		std::vector<ParticleRoom> rooms(1);

		ComPtr<ID3D11ShaderResourceView> lSrv, lstSrv, gSrv, shSrv, rmSrv, exSrv, tcSrv, owSrv;
		auto lBuf = CreateStructBuf(dev.Get(), std::vector<LightData>{ f3Light }, false, &lSrv);
		auto lstBuf = CreateStructBuf(dev.Get(), list, false, &lstSrv);
		auto gBuf = CreateStructBuf(dev.Get(), grid, false, &gSrv);
		auto shBuf = CreateStructBuf(dev.Get(), shadows, false, &shSrv);
		auto rmBuf = CreateStructBuf(dev.Get(), rooms, false, &rmSrv);
		auto exBuf = CreateStructBuf(dev.Get(), dummyExtra, false, &exSrv);
		auto tcBuf = CreateStructBuf(dev.Get(), std::vector<uint32_t>{ totalCount }, false, &tcSrv);
		auto owBuf = CreateStructBuf(dev.Get(), std::vector<SceneLightOwner>{ owner }, false, &owSrv);

		PointLightingCB pcb{};
		pcb.view = id; pcb.projection = proj;
		pcb.depth = { 10.0f, 1000.0f, 1.0f, 0.0f };
		pcb.cluster = { 0u, 0u, 0u, 0u }; // Zero engine lights!
		pcb.counts = { 0u, 1u, 0u, 77u };
		pcb.particleLights = { 1u, 1u, 0u, 0u };
		auto pCB = CreateCB(dev.Get(), sizeof(PointLightingCB), &pcb);

		FroxelCB fcb{};
		fcb.inverseClip = invClip; fcb.viewProj = proj;
		fcb.viewport = { 0.0f, 0.0f, float(W), float(H) };
		fcb.depthRange = { 0.0f, 1.0f, 16.0f, 8192.0f };
		fcb.control = { 1u, 1u, 0u, 1u };
		fcb.flags = { 1u, 0u, 0u, 0u }; // All

		auto runFroxel = [&](uint32_t policy) {
			fcb.flags.x = policy;
			auto fCB = CreateCB(dev.Get(), sizeof(FroxelCB), &fcb);
			ID3D11Buffer* cbs2[] = { fCB.Get() };
			ID3D11Buffer* shareds[] = { sharedCB.Get(), featureCB.Get() };
			ID3D11Buffer* pCBptr = pCB.Get();
			ID3D11Buffer* camPtr = camCB.Get();
			ID3D11SamplerState* smp = sampler.Get();
			ID3D11ShaderResourceView* mainSrvs[] = { aSrv.Get(), eSrv.Get(), pSrv.Get(), bSrv.Get(), sSrv.Get() };
			ID3D11ShaderResourceView* ptSrvs[] = {
				lSrv.Get(), lstSrv.Get(), gSrv.Get(), shSrv.Get(), rmSrv.Get(),
				nullptr, exSrv.Get(), tcSrv.Get(), owSrv.Get()
			};
			ID3D11UnorderedAccessView* uavPtr = litUav.Get();
			ctx->CSSetShader(froxelLightCS.Get(), nullptr, 0);
			ctx->CSSetConstantBuffers(2, 1, cbs2);
			ctx->CSSetConstantBuffers(5, 2, shareds);
			ctx->CSSetConstantBuffers(7, 1, &pCBptr);
			ctx->CSSetConstantBuffers(12, 1, &camPtr);
			ctx->CSSetSamplers(1, 1, &smp);
			ctx->CSSetShaderResources(0, 5, mainSrvs);
			ctx->CSSetShaderResources(60, 9, ptSrvs);
			ctx->CSSetUnorderedAccessViews(0, 1, &uavPtr, nullptr);
			ctx->Dispatch(20, 12, 16);

			ID3D11UnorderedAccessView* noUav = nullptr;
			ID3D11ShaderResourceView* noSrvs[9]{};
			ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
			ctx->CSSetShaderResources(0, 5, noSrvs);
			ctx->CSSetShaderResources(60, 9, noSrvs);

			D3D11_TEXTURE3D_DESC sd3{};
			litTex->GetDesc(&sd3);
			sd3.Usage = D3D11_USAGE_STAGING;
			sd3.BindFlags = 0;
			sd3.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			ComPtr<ID3D11Texture3D> st;
			assert(SUCCEEDED(dev->CreateTexture3D(&sd3, nullptr, &st)));
			ctx->CopyResource(st.Get(), litTex.Get());
			D3D11_MAPPED_SUBRESOURCE m{};
			assert(SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)));
			// Sample center voxel near z=120 (slice ~20)
			const uint8_t* ptr = static_cast<const uint8_t*>(m.pData) + 20 * m.DepthPitch + 45 * m.RowPitch + 80 * sizeof(Float4);
			Float4 val{};
			std::memcpy(&val, ptr, sizeof(Float4));
			ctx->Unmap(st.Get(), 0);
			return val;
		};

		auto litAll = runFroxel(1u);
		auto litOff = runFroxel(2u);
		assert(litAll.x > 1e-4f && litAll.y > 1e-4f && litAll.z == 0.0f);
		assert(litOff.x == 0.0f && litOff.y == 0.0f && litOff.z == 0.0f);
	}

	// Verify clean D3D debug layer
	UINT msgCount = static_cast<UINT>(infoQueue->GetNumStoredMessagesAllowedByRetrievalFilter());
	for (UINT i = 0; i < msgCount; ++i) {
		SIZE_T sz = 0;
		infoQueue->GetMessage(i, nullptr, &sz);
		std::vector<uint8_t> buf(sz);
		auto* m = reinterpret_cast<D3D11_MESSAGE*>(buf.data());
		if (SUCCEEDED(infoQueue->GetMessage(i, m, &sz)) && m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
			std::fprintf(stderr, "D3D debug message: %s\n", m->pDescription);
			return 1;
		}
	}

	std::printf("PARTICLE_SCENE_LIGHT_RECEPTION_WARP_PROBE=PASS\n");
	return 0;
}
