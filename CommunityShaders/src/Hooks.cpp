#include "Hooks.h"

#include "ShaderTools/BSShaderHooks.h"
#include "ShaderTools/LegacyGraphicsCompatibility.h"
#include "Utils/ExternalEmittance.h"
#include "Utils/VersionedRelocation.h"

#include "Deferred.h"
#include "DeferredSurfaceDecalBridge.h"
#include "DeferredSurfaceShadowReceiver.h"
#include "Feature.h"
#include "Globals.h"
#include "Menu.h"
#include "ShaderCache.h"
#include "Features/GPUParticles.h"
#include "State.h"
#include "TruePBR.h"
#include "Util.h"

#include "Features/Effects11.h"
#include "Features/GPUParticlesSunShadow.h"
#include "Features/GPUParticlesUtilityProbe.h"
#include "Features/ParticleShadowRuntime.h"
#include "Features/HDRDisplay.h"
#include "Features/InteriorSun.h"
#include "Features/LightLimitFix.h"
#include "Features/ScreenshotFeature.h"
#include "Features/Skin.h"
#include "Features/SkySync.h"
#include "Features/Upscaling.h"
#include "Features/VolumetricLighting.h"

#include <unordered_map>
#include <tuple>

namespace
{
	using ShaderBytecode = std::vector<std::uint8_t>;

	std::unordered_map<void*, std::shared_ptr<const ShaderBytecode>> ShaderBytecodeMap;
	std::mutex ShaderBytecodeMutex;
	std::mutex ShaderDumpMutex;

	DeferredSurfaceShadowReceiver::UtilityFlags SurfaceReceiverUtilityFlags() noexcept
	{
		using Flags = SIE::ShaderCache::UtilityShaderFlags;
		return {static_cast<uint32_t>(Flags::RenderDepth), static_cast<uint32_t>(Flags::RenderShadowmask),
			static_cast<uint32_t>(Flags::RenderShadowmaskSpot) | static_cast<uint32_t>(Flags::RenderShadowmaskPb) | static_cast<uint32_t>(Flags::RenderShadowmaskDpb),
			static_cast<uint32_t>(Flags::DepthWriteDecals) | static_cast<uint32_t>(Flags::DebugShadowSplit) | static_cast<uint32_t>(Flags::DebugColor) | static_cast<uint32_t>(Flags::GrayscaleMask)};
	}

	void PublishSurfaceReceiverPixelBinding(RE::BSGraphics::PixelShader* engine, RE::BSGraphics::PixelShader* selected) noexcept
	{
		using namespace DeferredSurfaceShadowReceiver;
		DrawMetadata binding;
		if (engine && selected && globals::state->currentShader) {
			binding.enginePixelEntry = engine;
			binding.enginePixelShader = reinterpret_cast<ID3D11PixelShader*>(selected->shader);
			binding.technique = reinterpret_cast<ID3D11Buffer*>(selected->constantBuffers[0].buffer);
			binding.geometry = reinterpret_cast<ID3D11Buffer*>(selected->constantBuffers[2].buffer);
			binding.canonicalDescriptor = selected->id;
			const auto type = globals::state->currentShader->shaderType.get();
			if (type == RE::BSShader::Type::Utility) {
				binding.type = ShaderType::Utility; binding.utility = SurfaceReceiverUtilityFlags();
				if (LegacyGraphicsCompatibility::IsLegacyVersion()) binding.canonicalDescriptor = LegacyGraphicsCompatibility::NormalizeLegacyUtilityDescriptor(binding.canonicalDescriptor);
			} else if (type == RE::BSShader::Type::Lighting &&
				(selected->id & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Deferred))) binding.type = ShaderType::LightingOpaque;
		}
		globals::deferred->GetSurfaceShadowReceiver().PublishNativeBinding(binding);
	}

	void NormalizeLegacyUtilityDescriptors(const RE::BSShader& a_shader, uint& a_vertexDescriptor, uint& a_pixelDescriptor)
	{
		if (a_shader.shaderType.get() != RE::BSShader::Type::Utility ||
			!LegacyGraphicsCompatibility::IsLegacyVersion()) {
			return;
		}
		a_vertexDescriptor = LegacyGraphicsCompatibility::NormalizeLegacyUtilityDescriptor(a_vertexDescriptor);
		a_pixelDescriptor = LegacyGraphicsCompatibility::NormalizeLegacyUtilityDescriptor(a_pixelDescriptor);
	}
}

void RegisterShaderBytecode(void* Shader, const void* Bytecode, size_t BytecodeLength)
{
	if (!Shader || !Bytecode || BytecodeLength == 0) {
		logger::warn("Ignoring invalid shader bytecode capture (shader {}, bytecode {}, size {})", Shader, Bytecode, BytecodeLength);
		return;
	}

	// Grab a copy since the pointer isn't going to be valid forever
	auto codeCopy = std::make_shared<ShaderBytecode>(BytecodeLength);
	memcpy(codeCopy->data(), Bytecode, BytecodeLength);
	logger::debug(fmt::runtime("Saving shader at index {:x} with {} bytes:\t{:x}"), (std::uintptr_t)Shader, BytecodeLength, (std::uintptr_t)Bytecode);
	std::scoped_lock lock(ShaderBytecodeMutex);
	ShaderBytecodeMap.insert_or_assign(Shader, std::move(codeCopy));
}

std::shared_ptr<const ShaderBytecode> GetShaderBytecode(void* Shader)
{
	logger::debug(fmt::runtime("Loading shader at index {:x}"), (std::uintptr_t)Shader);
	std::scoped_lock lock(ShaderBytecodeMutex);
	const auto entry = ShaderBytecodeMap.find(Shader);
	return entry == ShaderBytecodeMap.end() ? nullptr : entry->second;
}

template <class ShaderType>
void DumpShader(const RE::BSShader* thisClass, const ShaderType* shader, std::span<const std::uint8_t> bytecode)
{
	static_assert(std::is_same_v<ShaderType, RE::BSGraphics::VertexShader> || std::is_same_v<ShaderType, RE::BSGraphics::PixelShader>);

	constexpr auto shaderExtStr = std::is_same_v<ShaderType, RE::BSGraphics::VertexShader> ? "vs" : "ps";
	constexpr auto shaderTypeStr = std::is_same_v<ShaderType, RE::BSGraphics::VertexShader> ? "vertex" : "pixel";
	const std::string_view loaderType = thisClass->fxpFilename ? thisClass->fxpFilename : "Unknown";
	const auto dumpPath = std::format("Data\\ShaderDump\\{}\\{:X}.{}.bin", loaderType, shader->id, shaderExtStr);
	const auto directoryPath = std::format("Data\\ShaderDump\\{}", loaderType);
	logger::debug("Dumping {} shader {} with id {:x} at {}", shaderTypeStr, loaderType, shader->id, dumpPath);

	std::scoped_lock lock(ShaderDumpMutex);
	if (!std::filesystem::is_directory(directoryPath)) {
		try {
			std::filesystem::create_directories(directoryPath);
		} catch (const std::filesystem::filesystem_error& ex) {
			logger::error("Failed to create folder: {}", ex.what());
			return;
		}
	}

	if (FILE* file; fopen_s(&file, dumpPath.c_str(), "wb") == 0) {
		fwrite(bytecode.data(), 1, bytecode.size(), file);
		fclose(file);
	}
}

struct BSShader_LoadShaders
{
	static void thunk(RE::BSShader* shader, std::uintptr_t stream)
	{
		func(shader, stream);

		auto state = globals::state;
		auto shaderCache = globals::shaderCache;
		if (shaderCache->IsDiskCache() || shaderCache->IsDump()) {
			if (shaderCache->IsDiskCache()) {
				Feature::ForEachLoadedFeature("GenerateShaderPermutations", [shader](Feature* feature) {
					feature->GenerateShaderPermutations(shader);
				});
			}

			for (const auto& entry : shader->vertexShaders) {
				if (entry->shader && shaderCache->IsDump()) {
					if (const auto bytecode = GetShaderBytecode(entry->shader)) {
						DumpShader(shader, entry, std::span(*bytecode));
					} else {
						logger::warn("No captured bytecode for vertex shader {} descriptor {:X}", shader->fxpFilename ? shader->fxpFilename : "Unknown", entry->id);
					}
				}
				auto vertexShaderDesriptor = entry->id;
				auto pixelShaderDescriptor = entry->id;
				NormalizeLegacyUtilityDescriptors(*shader, vertexShaderDesriptor, pixelShaderDescriptor);
				state->ModifyShaderLookup(*shader, vertexShaderDesriptor, pixelShaderDescriptor);
				shaderCache->GetVertexShader(*shader, vertexShaderDesriptor);
			}
			for (const auto& entry : shader->pixelShaders) {
				if (entry->shader && shaderCache->IsDump()) {
					if (const auto bytecode = GetShaderBytecode(entry->shader)) {
						DumpShader(shader, entry, std::span(*bytecode));
					} else {
						logger::warn("No captured bytecode for pixel shader {} descriptor {:X}", shader->fxpFilename ? shader->fxpFilename : "Unknown", entry->id);
					}
				}
				auto vertexShaderDesriptor = entry->id;
				auto pixelShaderDescriptor = entry->id;
				NormalizeLegacyUtilityDescriptors(*shader, vertexShaderDesriptor, pixelShaderDescriptor);
				state->ModifyShaderLookup(*shader, vertexShaderDesriptor, pixelShaderDescriptor);
				shaderCache->GetPixelShader(*shader, pixelShaderDescriptor);
				state->ModifyShaderLookup(*shader, vertexShaderDesriptor, pixelShaderDescriptor, true);
				shaderCache->GetPixelShader(*shader, pixelShaderDescriptor);
			}

			if (shaderCache->IsDiskCache() && shader->shaderType.get() == RE::BSShader::Type::Effect) {
				constexpr auto sharedRuntimeUnionDescriptor =
					static_cast<std::uint32_t>(SIE::ShaderCache::EffectShaderFlags::MultBlend) |
					static_cast<std::uint32_t>(SIE::ShaderCache::EffectShaderFlags::MotionVectorsNormals);
				shaderCache->GetPixelShader(*shader, sharedRuntimeUnionDescriptor);
				shaderCache->GetPixelShader(*shader,
					sharedRuntimeUnionDescriptor |
						static_cast<std::uint32_t>(SIE::ShaderCache::EffectShaderFlags::Deferred));
			}
		}
		BSShaderHooks::hk_LoadShaders(shader, stream);
	};
	static inline REL::Relocation<decltype(thunk)> func;
};

bool Hooks::BSShader_BeginTechnique::thunk(RE::BSShader* shader, uint32_t vertexDescriptor, uint32_t pixelDescriptor, bool skipPixelShader)
{
	auto state = globals::state;
	auto shaderCache = globals::shaderCache;

	state->updateShader = true;
	state->currentShader = shader;

	state->currentVertexDescriptor = vertexDescriptor;
	state->currentPixelDescriptor = pixelDescriptor;

	state->permutationData.VertexShaderDescriptor = vertexDescriptor;
	state->permutationData.PixelShaderDescriptor = pixelDescriptor;

	state->modifiedVertexDescriptor = vertexDescriptor;
	state->modifiedPixelDescriptor = pixelDescriptor;

	NormalizeLegacyUtilityDescriptors(*shader, state->modifiedVertexDescriptor, state->modifiedPixelDescriptor);
	state->ModifyShaderLookup(*shader, state->modifiedVertexDescriptor, state->modifiedPixelDescriptor);

	// Only check against non-shader bits
	state->permutationData.PixelShaderDescriptor &= ~state->modifiedPixelDescriptor;

	bool shaderFound = func(shader, vertexDescriptor, pixelDescriptor, skipPixelShader);

	if (!shaderFound && shader->shaderType.get() != RE::BSShader::Type::Effect) {
		RE::BSGraphics::VertexShader* vertexShader = shaderCache->GetVertexShader(*shader, state->modifiedVertexDescriptor);
		RE::BSGraphics::PixelShader* pixelShader = shaderCache->GetPixelShader(*shader, state->modifiedPixelDescriptor);
		if (vertexShader == nullptr || (!skipPixelShader && pixelShader == nullptr)) {
			shaderFound = false;
		} else {
			state->settingCustomShader = true;
			globals::d3d::context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(vertexShader->shader), NULL, NULL);
			*globals::game::currentVertexShader = vertexShader;
			globals::game::stateUpdateFlags->set(RE::BSGraphics::DIRTY_VERTEX_DESC);
			if (skipPixelShader) {
				pixelShader = nullptr;
			}
			*globals::game::currentPixelShader = pixelShader;
			if (pixelShader)
				globals::d3d::context->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(pixelShader->shader), NULL, NULL);
			PublishSurfaceReceiverPixelBinding(pixelShader, pixelShader);
			state->settingCustomShader = false;
			shaderFound = true;
		}
	}

	state->lastModifiedVertexDescriptor = state->modifiedVertexDescriptor;
	state->lastModifiedPixelDescriptor = state->modifiedPixelDescriptor;

	return shaderFound;
}

namespace LightingExtensions
{
	struct BSLightingShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			globals::state->UpdateLightingShaderPermutation(pass);
			func(shader, pass, renderFlags);
			globals::features::gpuParticles.OnSceneMeshSetupGeometry(shader, pass);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace EffectExtensions
{
	struct BSEffectShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			func(shader, pass, renderFlags);
			ExternalEmittance::UpdatePermutation(pass);
			globals::state->permutationData.EffectRadius = pass->geometry->worldBound.radius;
			globals::features::gpuParticles.ClearPendingSceneMeshCapture();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace SkyExtensions
{
	struct BSSkyShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			globals::state->UpdateSkyShaderPermutation(pass);
			if (globals::features::effects11.loaded)
				globals::features::effects11.ModifySky(pass);
			func(shader, pass, renderFlags);
			globals::features::gpuParticles.ClearPendingSceneMeshCapture();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace GrassExtensions
{
	struct BSGrassShaderProperty_ctor
	{
		static RE::BSLightingShaderProperty* thunk(RE::BSLightingShaderProperty* property)
		{
			const uint64_t stackPointer = reinterpret_cast<uint64_t>(_AddressOfReturnAddress());
			const uint64_t lightingPropertyAddress = stackPointer + (REL::Module::IsAE() ? 0x68 : 0x70);
			auto* lightingProperty = *reinterpret_cast<RE::BSLightingShaderProperty**>(lightingPropertyAddress);

			RE::BSLightingShaderProperty* grassProperty = func(property);
			globals::features::truePBR.SetupGrassMaterial(lightingProperty, grassProperty);

			if (lightingProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kEffectLighting)) {
				grassProperty->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kEffectLighting, true);
			}

			return grassProperty;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGrassShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			func(shader, pass, renderFlags);
			LegacyGraphicsCompatibility::BindLegacyGrassPerGeometryToPixelShader();

			auto state = globals::state;

			state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::GrassSphereNormal);

			if (auto* shaderProperty = static_cast<RE::BSShaderProperty*>(pass->geometry->GetGeometryRuntimeData().shaderProperty.get())) {
				if (shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kEffectLighting)) {
					state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::GrassSphereNormal);
				}
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace WaterBlendHistory
{
	struct BSImagespaceShader_Render
	{
		static void thunk(void* imageSpaceShader, RE::BSTriShape* shape, RE::ImageSpaceEffectParam* param)
		{
			auto& renderTargets = globals::game::shadowState->GetRuntimeData().renderTargets;

			// Clear stale coverage left by discarded non-water pixels
			const float clearColor[4] = { 0.f, 0.f, 0.f, 0.f };
			const auto target = renderTargets[1];
			globals::d3d::context->ClearRenderTargetView(
				globals::game::renderer->GetRuntimeData().renderTargets[target].RTV,
				clearColor);

			func(imageSpaceShader, shape, param);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace WeatherExtensions
{
	struct Sky_UpdateColors
	{
		static void thunk(RE::Sky* sky, float a_delta)
		{
			func(sky, a_delta);
			if (globals::features::effects11.loaded)
				globals::features::effects11.OnSkyUpdateColors(sky);
			globals::features::skySync.OnSkyUpdateColors(sky);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Sky_SetDirectionalAmbientColors
	{
		static void thunk(Effects11::DirectionalAmbientColors& DirectionalAmbientColors, RE::NiColor* AmbientSpecularTint, float AmbientSpecularFresnel)
		{
			if (globals::features::effects11.loaded) {
				globals::features::effects11.CheckCommonData();
				if (globals::features::effects11.enableEffect) {
					// The engine passes Sky's own cube by reference, so overriding in place would
					// compound on every call Sky has not recomputed colors for.
					Effects11::DirectionalAmbientColors overridden = DirectionalAmbientColors;
					globals::features::effects11.OverrideAmbientLighting(overridden);
					func(overridden, AmbientSpecularTint, AmbientSpecularFresnel);
					return;
				}
			}
			func(DirectionalAmbientColors, AmbientSpecularTint, AmbientSpecularFresnel);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace PostProcessingExtensions
{
	struct Main_HDRTonemapBlendCinematic_Render
	{
		static void thunk(RE::ImageSpaceManager* a1, RE::ImageSpaceEffect* a2, uint32_t a3, uint32_t a4, RE::ImageSpaceShaderParam* a5)
		{
			if (!globals::state->IsMainOrLoadingMenuOpen() &&
				globals::state->HandlePostProcessing(
					static_cast<RE::RENDER_TARGET>(a3),
					static_cast<RE::RENDER_TARGET>(a4)))
				return;
			func(a1, a2, a3, a4, a5);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSParticleShader_SetupGeometry
	{
		static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
		{
			func(This, Pass, RenderFlags);
			if (globals::features::effects11.loaded)
				globals::features::effects11.ModifyParticle(Pass);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

struct IDXGISwapChain_Present
{
	static HRESULT WINAPI thunk(IDXGISwapChain* This, UINT SyncInterval, UINT Flags)
	{
		globals::state->Reset();

		HRESULT retval = globals::features::hdrDisplay.HandleSwapChainPresent(
			This,
			SyncInterval,
			Flags,
			[&](IDXGISwapChain* swapChain, UINT syncInterval, UINT presentFlags) {
				return func(swapChain, syncInterval, presentFlags);
			});

		globals::features::screenshotFeature.ProcessCaptureRequest();

		TracyD3D11Collect(globals::state->tracyCtx);

		return retval;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

decltype(&CreateDXGIFactory) ptrCreateDXGIFactory;

HRESULT WINAPI hk_CreateDXGIFactory(REFIID, void** ppFactory)
{
	return ptrCreateDXGIFactory(__uuidof(IDXGIFactory4), ppFactory);
}

decltype(&D3D11CreateDeviceAndSwapChain) ptrD3D11CreateDeviceAndSwapChain;

HRESULT WINAPI hk_D3D11CreateDeviceAndSwapChain(
	IDXGIAdapter* pAdapter,
	D3D_DRIVER_TYPE DriverType,
	HMODULE Software,
	UINT Flags,
	[[maybe_unused]] const D3D_FEATURE_LEVEL* pFeatureLevels,
	[[maybe_unused]] UINT FeatureLevels,
	UINT SDKVersion,
	DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
	IDXGISwapChain** ppSwapChain,
	ID3D11Device** ppDevice,
	D3D_FEATURE_LEVEL* pFeatureLevel,
	ID3D11DeviceContext** ppImmediateContext)
{
	DXGI_ADAPTER_DESC adapterDesc;
	pAdapter->GetDesc(&adapterDesc);
	globals::state->SetAdapterDescription(adapterDesc.Description);

	const D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_1;

	DXGI_SWAP_CHAIN_DESC modifiedDesc = *pSwapChainDesc;

	if (globals::features::hdrDisplay.loaded) {
		modifiedDesc.BufferDesc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
		modifiedDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		if (modifiedDesc.BufferCount < 2)
			modifiedDesc.BufferCount = 2;

		HDRDisplay::wasExclusiveFullscreen = !modifiedDesc.Windowed;

		logger::info("[HDR] Upgraded swap chain: R10G10B10A2_UNORM + FLIP_DISCARD");
	}

	auto ret = ptrD3D11CreateDeviceAndSwapChain(pAdapter,
		DriverType,
		Software,
		Flags,
		&featureLevel,
		1,
		SDKVersion,
		&modifiedDesc,
		ppSwapChain,
		ppDevice,
		pFeatureLevel,
		ppImmediateContext);

	return ret;
}

void Hooks::BSGraphics_SetDirtyStates::thunk(bool isCompute)
{
	func(isCompute);
	globals::state->Draw();
}

struct ID3D11Device_CreateVertexShader
{
	static HRESULT thunk(ID3D11Device* This, const void* pShaderBytecode, SIZE_T BytecodeLength, ID3D11ClassLinkage* pClassLinkage, ID3D11VertexShader** ppVertexShader)
	{
		HRESULT hr = func(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppVertexShader);

		if (SUCCEEDED(hr)) {
			Util::D3D11ShaderMetadata::Register(ppVertexShader ? *ppVertexShader : nullptr, pShaderBytecode, BytecodeLength, Util::D3D11ShaderMetadata::Stage::Vertex);
			if (globals::shaderCache->IsDump()) RegisterShaderBytecode(ppVertexShader ? *ppVertexShader : nullptr, pShaderBytecode, BytecodeLength);
		}

		return hr;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

template<Util::D3D11ShaderMetadata::Stage Stage, class Shader> struct SurfaceReceiverCreateShader
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* device, const void* bytecode, SIZE_T size, ID3D11ClassLinkage* linkage, Shader** result)
	{
		const HRESULT status = func(device, bytecode, size, linkage, result);
		if (SUCCEEDED(status)) Util::D3D11ShaderMetadata::Register(result ? *result : nullptr, bytecode, size, Stage);
		return status;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverCreateGeometryShaderWithStreamOutput
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* device, const void* bytecode, SIZE_T size, const D3D11_SO_DECLARATION_ENTRY* entries, UINT entryCount,
		const UINT* strides, UINT strideCount, UINT rasterizedStream, ID3D11ClassLinkage* linkage, ID3D11GeometryShader** result)
	{
		const HRESULT status = func(device, bytecode, size, entries, entryCount, strides, strideCount, rasterizedStream, linkage, result);
		if (SUCCEEDED(status)) Util::D3D11ShaderMetadata::Register(result ? *result : nullptr, bytecode, size, Util::D3D11ShaderMetadata::Stage::Geometry, true);
		return status;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ID3D11Device_CreatePixelShader
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* This, const void* pShaderBytecode, SIZE_T BytecodeLength, ID3D11ClassLinkage* pClassLinkage, ID3D11PixelShader** ppPixelShader)
	{
		HRESULT hr = func(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);

		if (SUCCEEDED(hr)) {
			Util::D3D11ShaderMetadata::Register(ppPixelShader ? *ppPixelShader : nullptr, pShaderBytecode, BytecodeLength, Util::D3D11ShaderMetadata::Stage::Pixel);
			GPUParticlesUtilityProbe::RegisterPixelShader(ppPixelShader ? *ppPixelShader : nullptr, pShaderBytecode, BytecodeLength);
			DeferredSurfaceShadowReceiver::RegisterPixelShader(ppPixelShader ? *ppPixelShader : nullptr, pShaderBytecode, BytecodeLength);
			if (globals::shaderCache->IsDump())
				RegisterShaderBytecode(ppPixelShader ? *ppPixelShader : nullptr, pShaderBytecode, BytecodeLength);
		}

		return hr;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

// Only the currently installed immediate context is promised, not all context objects.
// A failed Detours + vtable fallback must not leave a partially observed shadow epoch.
static bool particleShadowHooksInstalled = false;

// Production observation is independent of GPUParticlesUtilityProbe's read-only diagnostics.
// Keep this entry allocation-free and do not query D3D state while the frame lease is inactive.
static void ObserveSurfaceShadowReceiverDraw(ID3D11DeviceContext* context,
	DeferredSurfaceShadowReceiver::DrawKind kind, UINT elements, UINT instances = 1) noexcept
{
	if (instances && (elements || kind == DeferredSurfaceShadowReceiver::DrawKind::Auto ||
		kind == DeferredSurfaceShadowReceiver::DrawKind::Indirect || kind == DeferredSurfaceShadowReceiver::DrawKind::IndexedIndirect))
		GPUParticlesSunShadow::BeforeDraw(context);
	auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
	if (!receiver.Active()) return;
	auto* pixel = globals::game::currentPixelShader ? *globals::game::currentPixelShader : nullptr;
	auto draw = receiver.NativeDraw(pixel, kind, elements, instances);
	if (draw.type == DeferredSurfaceShadowReceiver::ShaderType::LightingOpaque && !globals::deferred->deferredPass)
		draw.type = DeferredSurfaceShadowReceiver::ShaderType::Other;
	receiver.ObserveDraw(context, globals::state->frameCount, draw);
}

static bool SurfaceDecalStageWriteFree(ID3D11DeviceChild* shader, Util::D3D11ShaderMetadata::Stage expected, bool required) noexcept
{
	if (!shader) return !required;
	Util::D3D11ShaderMetadata::Record metadata;
	return Util::D3D11ShaderMetadata::Query(shader, metadata) && metadata.stage == expected && metadata.writeFree && !metadata.streamOutput;
}
template<class Original, class... Args>
static void MirrorSurfaceDecalNativeDraw(ID3D11DeviceContext* context, const Original& original, Args... arguments) noexcept
{
	if (!globals::deferred->IsSurfaceDecalWindow()) return;
	using namespace Util::D3D11ShaderMetadata;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel;
	Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex;
	Microsoft::WRL::ComPtr<ID3D11HullShader> hull;
	Microsoft::WRL::ComPtr<ID3D11DomainShader> domain;
	Microsoft::WRL::ComPtr<ID3D11GeometryShader> geometry;
	UINT pixelClasses = 0, vertexClasses = 0, hullClasses = 0, domainClasses = 0, geometryClasses = 0;
	context->PSGetShader(&pixel, nullptr, &pixelClasses); context->VSGetShader(&vertex, nullptr, &vertexClasses);
	context->HSGetShader(&hull, nullptr, &hullClasses); context->DSGetShader(&domain, nullptr, &domainClasses);
	context->GSGetShader(&geometry, nullptr, &geometryClasses);
	Record pixelMetadata;
	DeferredSurfaceDecalBridge::DrawProof proof;
	if (!pixelClasses && Query(pixel.Get(), pixelMetadata) && pixelMetadata.stage == Stage::Pixel) {
		proof.pixelShader = pixel.Get(); proof.pixelBytecode = pixelMetadata.bytecode->GetBufferPointer(); proof.pixelBytecodeSize = pixelMetadata.bytecode->GetBufferSize();
	}
	proof.nonPixelSideEffectsAbsent = !vertexClasses && !hullClasses && !domainClasses && !geometryClasses &&
		SurfaceDecalStageWriteFree(vertex.Get(), Stage::Vertex, true) && SurfaceDecalStageWriteFree(hull.Get(), Stage::Hull, false) &&
		SurfaceDecalStageWriteFree(domain.Get(), Stage::Domain, false) && SurfaceDecalStageWriteFree(geometry.Get(), Stage::Geometry, false);
	struct Payload { const Original* draw; std::tuple<ID3D11DeviceContext*, Args...> arguments; } payload{ &original, {context, arguments...} };
	globals::deferred->MirrorSurfaceDecalDraw(context, proof, +[](void* value) {
		auto& call = *static_cast<Payload*>(value);
		std::apply([&](auto... args) { (*call.draw)(args...); }, call.arguments);
	}, &payload);
}

struct UtilityProbeDraw
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, UINT count, UINT start)
	{
		GPUParticlesUtilityProbe::BeforeDraw(context);
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::BeforeDraw(context);
		ObserveSurfaceShadowReceiverDraw(context, DeferredSurfaceShadowReceiver::DrawKind::Direct, count);
		MirrorSurfaceDecalNativeDraw(context, func, count, start);
		func(context, count, start);
		GPUParticlesUtilityProbe::AfterDraw(context);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct UtilityProbeDrawIndexed
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, UINT count, UINT start, INT base)
	{
		GPUParticlesUtilityProbe::BeforeDraw(context);
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::BeforeDraw(context);
		ObserveSurfaceShadowReceiverDraw(context, DeferredSurfaceShadowReceiver::DrawKind::Indexed, count);
		MirrorSurfaceDecalNativeDraw(context, func, count, start, base);
		func(context, count, start, base);
		globals::features::gpuParticles.OnSceneMeshDrawIndexed(
			context, +[](ID3D11DeviceContext* c, UINT n, UINT s, INT b) { UtilityProbeDrawIndexed::func(c, n, s, b); }, count, start, base);
		GPUParticlesUtilityProbe::AfterDraw(context);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct UtilityProbeDrawInstanced
{
 static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* c, UINT a, UINT b, UINT d, UINT e) { GPUParticlesUtilityProbe::BeforeDraw(c); if (particleShadowHooksInstalled) ParticleShadowRuntime::BeforeDraw(c); ObserveSurfaceShadowReceiverDraw(c, DeferredSurfaceShadowReceiver::DrawKind::Instanced, a, b); MirrorSurfaceDecalNativeDraw(c, func, a, b, d, e); func(c,a,b,d,e); GPUParticlesUtilityProbe::AfterDraw(c); }
 static inline REL::Relocation<decltype(thunk)> func;
};
struct UtilityProbeDrawIndexedInstanced
{
 static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* c, UINT a, UINT b, UINT d, INT e, UINT f) { GPUParticlesUtilityProbe::BeforeDraw(c); if (particleShadowHooksInstalled) ParticleShadowRuntime::BeforeDraw(c); ObserveSurfaceShadowReceiverDraw(c, DeferredSurfaceShadowReceiver::DrawKind::IndexedInstanced, a, b); MirrorSurfaceDecalNativeDraw(c, func, a, b, d, e, f); func(c,a,b,d,e,f); GPUParticlesUtilityProbe::AfterDraw(c); }
 static inline REL::Relocation<decltype(thunk)> func;
};
struct UtilityProbeDrawAuto
{
 static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* c) { GPUParticlesUtilityProbe::BeforeDraw(c); if (particleShadowHooksInstalled) ParticleShadowRuntime::BeforeDraw(c); ObserveSurfaceShadowReceiverDraw(c, DeferredSurfaceShadowReceiver::DrawKind::Auto, 0); MirrorSurfaceDecalNativeDraw(c, func); func(c); GPUParticlesUtilityProbe::AfterDraw(c); }
 static inline REL::Relocation<decltype(thunk)> func;
};
template<int Tag> struct UtilityProbeDrawIndirect
{
 static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* c, ID3D11Buffer* b, UINT offset) { GPUParticlesUtilityProbe::BeforeDraw(c); if (particleShadowHooksInstalled) ParticleShadowRuntime::BeforeDraw(c); ObserveSurfaceShadowReceiverDraw(c, Tag == 39 ? DeferredSurfaceShadowReceiver::DrawKind::IndexedIndirect : DeferredSurfaceShadowReceiver::DrawKind::Indirect, 0); MirrorSurfaceDecalNativeDraw(c, func, b, offset); func(c,b,offset); GPUParticlesUtilityProbe::AfterDraw(c); }
 static inline REL::Relocation<decltype(thunk)> func;
};

static void ObserveSurfaceReceiverWrite(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource = UINT(-1)) noexcept
{
	GPUParticlesSunShadow::ObserveWrite(context, resource, subresource);
	auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
	if (receiver.Active()) receiver.ObserveWrite(context, globals::state->frameCount, resource);
}
static void ObserveSurfaceReceiverViewWrite(ID3D11DeviceContext* context, ID3D11View* view, bool invalidateSun = true) noexcept
{
	if (invalidateSun) GPUParticlesSunShadow::ObserveViewWrite(context, view);
	auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
	if (!receiver.Active()) return;
	Microsoft::WRL::ComPtr<ID3D11Resource> resource;
	if (view) view->GetResource(&resource);
	receiver.ObserveWrite(context, globals::state->frameCount, resource.Get());
}
struct SurfaceReceiverClearRenderTarget
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11RenderTargetView* view, const FLOAT colour[4])
	{
		func(context, view, colour);
		auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
		if (receiver.Active()) receiver.ObserveClearRenderTarget(context, globals::state->frameCount, view, colour);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
template<class Value> struct SurfaceReceiverClearUnorderedAccess
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11UnorderedAccessView* view, const Value values[4])
	{
		ObserveSurfaceReceiverViewWrite(context, view); func(context, view, values);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverDispatch
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, UINT x, UINT y, UINT z)
	{
		auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
		if (receiver.Active() && x && y && z) receiver.ObserveDispatch(context, globals::state->frameCount);
		func(context, x, y, z);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverDispatchIndirect
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Buffer* arguments, UINT offset)
	{
		auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
		if (receiver.Active()) receiver.ObserveDispatch(context, globals::state->frameCount);
		func(context, arguments, offset);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverCopyStructureCount
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Buffer* destination, UINT offset, ID3D11UnorderedAccessView* source)
	{
		ObserveSurfaceReceiverWrite(context, destination); func(context, destination, offset, source);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverGenerateMips
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11ShaderResourceView* view)
	{
		ObserveSurfaceReceiverViewWrite(context, view); func(context, view);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
static Microsoft::WRL::ComPtr<ID3D11Buffer> surfaceReceiverMappedCamera;
static ID3D11DeviceContext* surfaceReceiverMapContext = nullptr;
static uint32_t surfaceReceiverMapFrame = 0;
struct SurfaceReceiverTechniqueMapWitness
{
	Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
	ID3D11DeviceContext* context = nullptr;
	uint32_t frame = 0;
	uint64_t addressIdentity = 0;
};
static std::array<SurfaceReceiverTechniqueMapWitness, 16> surfaceReceiverTechniqueMaps;
static uint64_t SurfaceReceiverMapIdentity(const void* address) noexcept
{
	// An identity token only: never retained/reinterpreted as a mapped data pointer.
	uint64_t value = reinterpret_cast<uintptr_t>(address);
	value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
	value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
	return value ^ (value >> 31);
}
struct SurfaceReceiverMap
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
	{
		const HRESULT result = func(context, resource, subresource, type, flags, mapped);
		if (SUCCEEDED(result) && type != D3D11_MAP_READ) {
			auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
			if (receiver.Active()) {
				receiver.ObserveMapWrite(context, globals::state->frameCount, resource);
				auto* pixel = globals::game::currentPixelShader ? *globals::game::currentPixelShader : nullptr;
				if (subresource == 0 && pixel && resource == reinterpret_cast<ID3D11Buffer*>(pixel->constantBuffers[0].buffer)) {
					SurfaceReceiverTechniqueMapWitness* witness = nullptr;
					for (auto& entry : surfaceReceiverTechniqueMaps) if (!entry.buffer || entry.buffer.Get() == resource) { witness = &entry; break; }
					if (!witness) receiver.Invalidate();
					else {
						witness->buffer = reinterpret_cast<ID3D11Buffer*>(pixel->constantBuffers[0].buffer);
						witness->context = context; witness->frame = globals::state->frameCount;
						witness->addressIdentity = SurfaceReceiverMapIdentity(mapped ? mapped->pData : nullptr);
					}
				}
			}
			if (subresource == 0 && resource == *globals::game::perFrame.get()) {
				// Resource identity only. No mapped address is retained by this feature.
				surfaceReceiverMappedCamera = *globals::game::perFrame.get();
				surfaceReceiverMapContext = context; surfaceReceiverMapFrame = globals::state->frameCount;
			}
		}
		return result;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverUnmap
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource)
	{
		const bool camera = subresource == 0 && surfaceReceiverMappedCamera.Get() == resource && surfaceReceiverMapContext == context;
		auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
		for (auto& witness : surfaceReceiverTechniqueMaps) {
			if (subresource != 0 || witness.buffer.Get() != resource || witness.context != context) continue;
			auto* pixel = globals::game::currentPixelShader ? *globals::game::currentPixelShader : nullptr;
			if (receiver.Active() && pixel && reinterpret_cast<ID3D11Buffer*>(pixel->constantBuffers[0].buffer) == resource &&
				pixel->constantBuffers[0].data && SurfaceReceiverMapIdentity(pixel->constantBuffers[0].data) == witness.addressIdentity) {
				D3D11_BUFFER_DESC description{}; witness.buffer->GetDesc(&description);
				receiver.PublishTechniqueUpload(context, witness.frame, pixel, witness.buffer.Get(), pixel->constantBuffers[0].data, description.ByteWidth);
			} else if (receiver.Active()) receiver.Invalidate();
			witness = {};
		}
		func(context, resource, subresource);
		if (camera) {
			// Globals' existing Map/Unmap chain has copied the upload before its Unmap returns.
			globals::deferred->GetSurfaceShadowReceiver().PublishCameraUpload(context, surfaceReceiverMapFrame,
				surfaceReceiverMappedCamera.Get(), &globals::game::frameBufferCached.data, sizeof(globals::FrameBuffer));
			globals::features::gpuParticles.OnPerFrameUnmapped(context, surfaceReceiverMapFrame,
				surfaceReceiverMappedCamera.Get(), &globals::game::frameBufferCached.data, sizeof(globals::FrameBuffer));
			surfaceReceiverMappedCamera.Reset(); surfaceReceiverMapContext = nullptr;
		}
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverCopySubresourceRegion1
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext1* context, ID3D11Resource* destination, UINT subresource, UINT x, UINT y, UINT z, ID3D11Resource* source, UINT sourceSubresource, const D3D11_BOX* box, UINT flags)
	{
		GPUParticlesSunShadow::BeforeCopy(context, source, sourceSubresource);
		ObserveSurfaceReceiverWrite(context, destination, subresource); func(context, destination, subresource, x, y, z, source, sourceSubresource, box, flags);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverUpdateSubresource1
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext1* context, ID3D11Resource* destination, UINT subresource, const D3D11_BOX* box, const void* data, UINT rowPitch, UINT depthPitch, UINT flags)
	{
		ObserveSurfaceReceiverWrite(context, destination, subresource); func(context, destination, subresource, box, data, rowPitch, depthPitch, flags);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverDiscardResource
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext1* context, ID3D11Resource* resource)
	{
		ObserveSurfaceReceiverWrite(context, resource); func(context, resource);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverDiscardView
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext1* context, ID3D11View* view)
	{
		ObserveSurfaceReceiverViewWrite(context, view); func(context, view);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverClearView
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext1* context, ID3D11View* view, const FLOAT colour[4], const D3D11_RECT* rectangles, UINT count)
	{
		ObserveSurfaceReceiverViewWrite(context, view); func(context, view, colour, rectangles, count);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverDiscardView1
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext1* context, ID3D11View* view, const D3D11_RECT* rectangles, UINT count)
	{
		ObserveSurfaceReceiverViewWrite(context, view); func(context, view, rectangles, count);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
struct SurfaceReceiverSwapContextState
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext1* context, ID3DDeviceContextState* state, ID3DDeviceContextState** previous)
	{
		auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
		if (receiver.Active()) receiver.UnknownCommands(context, globals::state->frameCount);
		GPUParticlesSunShadow::ObserveWrite(context, nullptr);
		func(context, state, previous);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ParticleShadowClearDepthStencilView
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, UINT flags, FLOAT depth, UINT8 stencil)
	{
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::BeforeClear(context, view, flags);
		if (flags & D3D11_CLEAR_DEPTH) ObserveSurfaceReceiverViewWrite(context, view, false);
		func(context, view, flags, depth, stencil);
		GPUParticlesSunShadow::ObserveClear(context, view, flags, depth);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ParticleShadowCopySubresourceRegion
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT destinationSubresource, UINT destinationX, UINT destinationY, UINT destinationZ, ID3D11Resource* source, UINT sourceSubresource, const D3D11_BOX* sourceBox)
	{
		GPUParticlesSunShadow::BeforeCopy(context, source, sourceSubresource);
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::BeforeWrite(context, destination);
		ObserveSurfaceReceiverWrite(context, destination, destinationSubresource);
		func(context, destination, destinationSubresource, destinationX, destinationY, destinationZ, source, sourceSubresource, sourceBox);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ParticleShadowCopyResource
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Resource* destination, ID3D11Resource* source)
	{
		GPUParticlesSunShadow::BeforeCopy(context, source);
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::BeforeWrite(context, destination);
		ObserveSurfaceReceiverWrite(context, destination);
		func(context, destination, source);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ParticleShadowUpdateSubresource
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT destinationSubresource, const D3D11_BOX* destinationBox, const void* sourceData, UINT sourceRowPitch, UINT sourceDepthPitch)
	{
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::BeforeWrite(context, destination);
		ObserveSurfaceReceiverWrite(context, destination, destinationSubresource);
		func(context, destination, destinationSubresource, destinationBox, sourceData, sourceRowPitch, sourceDepthPitch);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ParticleShadowResolveSubresource
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT destinationSubresource, ID3D11Resource* source, UINT sourceSubresource, DXGI_FORMAT format)
	{
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::BeforeWrite(context, destination);
		ObserveSurfaceReceiverWrite(context, destination, destinationSubresource);
		func(context, destination, destinationSubresource, source, sourceSubresource, format);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ParticleShadowExecuteCommandList
{
	static void STDMETHODCALLTYPE thunk(ID3D11DeviceContext* context, ID3D11CommandList* commands, BOOL restoreContextState)
	{
		if (particleShadowHooksInstalled)
			ParticleShadowRuntime::UnknownCommands(context);
		auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
		if (receiver.Active()) receiver.UnknownCommands(context, globals::state->frameCount);
		GPUParticlesSunShadow::ObserveWrite(context, nullptr);
		func(context, commands, restoreContextState);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct ID3D11Device_CreateSamplerState
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* This, D3D11_SAMPLER_DESC* pSamplerDesc, ID3D11SamplerState** ppSamplerState)
	{
		// Limit Anisotropy to 8x for performance
		D3D11_SAMPLER_DESC descCopy = *pSamplerDesc;  // make a copy, pSamplerDesc is supposed to be immutable
		descCopy.MaxAnisotropy = std::min(descCopy.MaxAnisotropy, 8u);
		return func(This, &descCopy, ppSamplerState);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSShaderRenderTargets_Create
{
	/**
	 * @brief Calls the original render target creation function and reinitializes global rendering state.
	 *
	 * Invokes the original function, then reinitializes global state and performs necessary setup for rendering targets.
	 */
	static inline Util::GameSetting iNumFocusShadow{ "Number of Focus Shadows (INI)",
		"Controls the number of focus shadows.",
		static_cast<uintptr_t>(0), 4, 0, 4 };

	static void thunk()
	{
		Util::SetGameSettingValue<std::int32_t>("iNumFocusShadow:Display", iNumFocusShadow, 0);
		func();
		globals::ReInit();
		globals::state->Setup();
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSInputDeviceManager_PollInputDevices
{
	static void thunk(RE::BSTEventSource<RE::InputEvent*>* a_dispatcher, RE::InputEvent* const* a_events)
	{
		// Reflex sleep/cap runs here by design: this executes before rendering work for the frame.
		// UpdateReflex() enforces "once per frame" internally in case this hook is hit multiple times.
		globals::features::upscaling.streamline.UpdateReflex();

		bool blockedDevice = true;

		auto menu = globals::menu;

		if (a_events) {
			if (auto* inputManager = RE::BSInputDeviceManager::GetSingleton()) {
				if (const auto* mouse = inputManager->GetMouse())
					menu->RecordDirectInputWheelDelta(mouse->GetRuntimeData().dInputNextState.z);
			}
			menu->ProcessInputEvents(a_events);

			if (*a_events) {
				if (auto device = (*a_events)->GetDevice()) {
					// Block all devices except gamepad when menu is open
					blockedDevice = (device != RE::INPUT_DEVICES::INPUT_DEVICE::kGamepad);
				}
			}
		}

		if (blockedDevice && menu->ShouldSwallowInput()) {  //the menu is open, eat all keypresses
			// During active flying preview, let input reach the game for movement/camera
			if (menu->IsPreviewFlying()) {
				func(a_dispatcher, a_events);
				return;
			}
			constexpr RE::InputEvent* const dummy[] = { nullptr };
			func(a_dispatcher, dummy);
			return;
		}

		func(a_dispatcher, a_events);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

namespace Hooks
{
	struct BSGraphics_Renderer_Init_InitD3D
	{
		static void thunk()
		{
			logger::info("Calling original Init3D");

			func();

			logger::info("Accessing render device information");
			globals::ReInit();

			logger::info("Detouring virtual function tables");
			// InstallSwapChainPresentHooks installs SwapChainPresentBottom (suppression) and OMSetBlendState first.
			// IDXGISwapChain_Present is installed last so it sits at the top of the Detours chain and fires first.
			HDRDisplay::InstallSwapChainPresentHooks(globals::d3d::swapChain);
			stl::detour_vfunc<8, IDXGISwapChain_Present>(globals::d3d::swapChain);

			// Production shader metadata is never gated by IsDump; the old dump map still is.
			stl::detour_vfunc<12, ID3D11Device_CreateVertexShader>(globals::d3d::device);
			stl::detour_vfunc<13, SurfaceReceiverCreateShader<Util::D3D11ShaderMetadata::Stage::Geometry, ID3D11GeometryShader>>(globals::d3d::device);
			stl::detour_vfunc<14, SurfaceReceiverCreateGeometryShaderWithStreamOutput>(globals::d3d::device);
			stl::detour_vfunc<15, ID3D11Device_CreatePixelShader>(globals::d3d::device);
			stl::detour_vfunc<16, SurfaceReceiverCreateShader<Util::D3D11ShaderMetadata::Stage::Hull, ID3D11HullShader>>(globals::d3d::device);
			stl::detour_vfunc<17, SurfaceReceiverCreateShader<Util::D3D11ShaderMetadata::Stage::Domain, ID3D11DomainShader>>(globals::d3d::device);
			particleShadowHooksInstalled = false;
			GPUParticlesSunShadow::SetHooksInstalled(false);
			globals::deferred->GetSurfaceShadowReceiver().SetDrawHooksInstalled(false);
			globals::deferred->GetSurfaceShadowReceiver().SetWriteHooksInstalled(false);
			ParticleShadowRuntime::PublishHookMask(0);
			stl::detour_vfunc<12, UtilityProbeDrawIndexed>(globals::d3d::context);
			stl::detour_vfunc<13, UtilityProbeDraw>(globals::d3d::context);
			stl::detour_vfunc<20, UtilityProbeDrawIndexedInstanced>(globals::d3d::context);
			stl::detour_vfunc<21, UtilityProbeDrawInstanced>(globals::d3d::context);
			stl::detour_vfunc<38, UtilityProbeDrawAuto>(globals::d3d::context);
			stl::detour_vfunc<39, UtilityProbeDrawIndirect<39>>(globals::d3d::context);
			stl::detour_vfunc<40, UtilityProbeDrawIndirect<40>>(globals::d3d::context);
			globals::deferred->GetSurfaceShadowReceiver().SetDrawHooksInstalled(
				UtilityProbeDrawIndexed::func.address() && UtilityProbeDraw::func.address() &&
				UtilityProbeDrawIndexedInstanced::func.address() && UtilityProbeDrawInstanced::func.address() &&
				UtilityProbeDrawAuto::func.address() && UtilityProbeDrawIndirect<39>::func.address() &&
				UtilityProbeDrawIndirect<40>::func.address());
			stl::detour_vfunc<46, ParticleShadowCopySubresourceRegion>(globals::d3d::context);
			stl::detour_vfunc<47, ParticleShadowCopyResource>(globals::d3d::context);
			stl::detour_vfunc<48, ParticleShadowUpdateSubresource>(globals::d3d::context);
			stl::detour_vfunc<53, ParticleShadowClearDepthStencilView>(globals::d3d::context);
			stl::detour_vfunc<57, ParticleShadowResolveSubresource>(globals::d3d::context);
			stl::detour_vfunc<58, ParticleShadowExecuteCommandList>(globals::d3d::context);
			stl::detour_vfunc<41, SurfaceReceiverDispatch>(globals::d3d::context);
			stl::detour_vfunc<42, SurfaceReceiverDispatchIndirect>(globals::d3d::context);
			stl::detour_vfunc<49, SurfaceReceiverCopyStructureCount>(globals::d3d::context);
			stl::detour_vfunc<50, SurfaceReceiverClearRenderTarget>(globals::d3d::context);
			stl::detour_vfunc<51, SurfaceReceiverClearUnorderedAccess<UINT>>(globals::d3d::context);
			stl::detour_vfunc<52, SurfaceReceiverClearUnorderedAccess<FLOAT>>(globals::d3d::context);
			stl::detour_vfunc<54, SurfaceReceiverGenerateMips>(globals::d3d::context);
			Microsoft::WRL::ComPtr<ID3D11DeviceContext1> receiverContext1;
			const HRESULT receiverContext1Status = globals::d3d::context->QueryInterface(IID_PPV_ARGS(&receiverContext1));
			bool receiverExtendedWrites = receiverContext1Status == E_NOINTERFACE;
			if (SUCCEEDED(receiverContext1Status)) {
				stl::detour_vfunc<115, SurfaceReceiverCopySubresourceRegion1>(receiverContext1.Get());
				stl::detour_vfunc<116, SurfaceReceiverUpdateSubresource1>(receiverContext1.Get());
				stl::detour_vfunc<117, SurfaceReceiverDiscardResource>(receiverContext1.Get());
				stl::detour_vfunc<118, SurfaceReceiverDiscardView>(receiverContext1.Get());
				stl::detour_vfunc<131, SurfaceReceiverSwapContextState>(receiverContext1.Get());
				stl::detour_vfunc<132, SurfaceReceiverClearView>(receiverContext1.Get());
				stl::detour_vfunc<133, SurfaceReceiverDiscardView1>(receiverContext1.Get());
				receiverExtendedWrites = SurfaceReceiverCopySubresourceRegion1::func.address() && SurfaceReceiverUpdateSubresource1::func.address() &&
					SurfaceReceiverDiscardResource::func.address() && SurfaceReceiverDiscardView::func.address() &&
					SurfaceReceiverSwapContextState::func.address() && SurfaceReceiverClearView::func.address() && SurfaceReceiverDiscardView1::func.address();
			}
			// Context2 tiled writes cannot address admitted non-tiled resources. Device3 CPU
			// texture writes likewise require CPU-accessible layouts excluded by the lease.
			particleShadowHooksInstalled =
				UtilityProbeDrawIndexed::func.address() && UtilityProbeDraw::func.address() &&
				UtilityProbeDrawIndexedInstanced::func.address() && UtilityProbeDrawInstanced::func.address() &&
				UtilityProbeDrawAuto::func.address() && UtilityProbeDrawIndirect<39>::func.address() &&
				UtilityProbeDrawIndirect<40>::func.address() && ParticleShadowCopySubresourceRegion::func.address() &&
				ParticleShadowCopyResource::func.address() && ParticleShadowUpdateSubresource::func.address() &&
				ParticleShadowClearDepthStencilView::func.address() && ParticleShadowResolveSubresource::func.address() &&
				ParticleShadowExecuteCommandList::func.address();
			ParticleShadowRuntime::PublishHookMask(
				(uint32_t{ !!UtilityProbeDrawIndexed::func.address() } << 0) |
				(uint32_t{ !!UtilityProbeDraw::func.address() } << 1) |
				(uint32_t{ !!UtilityProbeDrawIndexedInstanced::func.address() } << 2) |
				(uint32_t{ !!UtilityProbeDrawInstanced::func.address() } << 3) |
				(uint32_t{ !!UtilityProbeDrawAuto::func.address() } << 4) |
				(uint32_t{ !!UtilityProbeDrawIndirect<39>::func.address() } << 5) |
				(uint32_t{ !!UtilityProbeDrawIndirect<40>::func.address() } << 6) |
				(uint32_t{ !!ParticleShadowCopySubresourceRegion::func.address() } << 7) |
				(uint32_t{ !!ParticleShadowCopyResource::func.address() } << 8) |
				(uint32_t{ !!ParticleShadowUpdateSubresource::func.address() } << 9) |
				(uint32_t{ !!ParticleShadowClearDepthStencilView::func.address() } << 10) |
				(uint32_t{ !!ParticleShadowResolveSubresource::func.address() } << 11) |
				(uint32_t{ !!ParticleShadowExecuteCommandList::func.address() } << 12));
			GPUParticlesSunShadow::SetHooksInstalled(particleShadowHooksInstalled && receiverExtendedWrites);
			if (particleShadowHooksInstalled)
				logger::info("[ParticleShadow] base draw/write hooks installed for current immediate context (no all-context coverage claim)");
			else
				logger::error("[ParticleShadow] incomplete immediate-context hook coverage; shadow callbacks disabled");

			stl::detour_vfunc<23, ID3D11Device_CreateSamplerState>(globals::d3d::device);

			globals::InstallD3DHooks(globals::d3d::context);
			stl::detour_vfunc<14, SurfaceReceiverMap>(globals::d3d::context);
			stl::detour_vfunc<15, SurfaceReceiverUnmap>(globals::d3d::context);
			globals::deferred->GetSurfaceShadowReceiver().SetWriteHooksInstalled(receiverExtendedWrites &&
				SurfaceReceiverMap::func.address() && SurfaceReceiverUnmap::func.address() &&
				ParticleShadowCopySubresourceRegion::func.address() && ParticleShadowCopyResource::func.address() &&
				ParticleShadowUpdateSubresource::func.address() && ParticleShadowClearDepthStencilView::func.address() &&
				ParticleShadowResolveSubresource::func.address() && ParticleShadowExecuteCommandList::func.address() &&
				SurfaceReceiverDispatch::func.address() && SurfaceReceiverDispatchIndirect::func.address() &&
				SurfaceReceiverCopyStructureCount::func.address() && SurfaceReceiverClearRenderTarget::func.address() &&
				SurfaceReceiverClearUnorderedAccess<UINT>::func.address() && SurfaceReceiverClearUnorderedAccess<FLOAT>::func.address() &&
				SurfaceReceiverGenerateMips::func.address());

			globals::menu->Init();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct WndProcHandler_Hook
	{
		static LRESULT thunk(HWND a_hwnd, UINT a_msg, WPARAM a_wParam, LPARAM a_lParam)
		{
			auto menu = globals::menu;
			if ((a_msg == WM_KILLFOCUS || a_msg == WM_SETFOCUS) && menu->initialized) {
				menu->focusChanged = true;
			}
			if (a_msg == WM_CLOSE) {
				globals::OnGameWindowClose();
			}
			return func(a_hwnd, a_msg, a_wParam, a_lParam);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct RegisterClassA_Hook
	{
		static ATOM thunk(WNDCLASSA* a_wndClass)
		{
			WndProcHandler_Hook::func = reinterpret_cast<uintptr_t>(a_wndClass->lpfnWndProc);
			a_wndClass->lpfnWndProc = &WndProcHandler_Hook::thunk;

			return func(a_wndClass);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Disable scene TAA for the duration of the menu interface render, then restore it.
	struct MenuManagerDrawInterfaceStart
	{
		static void thunk(int64_t a1)
		{
			const bool temporal = Util::GetTemporal();
			Util::SetTemporal(false);
			func(a1);
			Util::SetTemporal(temporal);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_Main
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			// Modify in place and restore so chained hooks keep a stable pointer.
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, *a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// kSNOW / kSNOW_SWAP are created at R8G8B8A8_UNORM by vanilla; the snow shader
	// writes accumulated wetness/sparkle values that exceed the 8-bit range and
	// quantize into visible banding on tessellated snow. Promote to fp16 for headroom.
	struct CreateRenderTarget_Snow
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			a_properties->format.set(RE::BSGraphics::Format::kR16G16B16A16_FLOAT);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_SnowSwap
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			a_properties->format.set(RE::BSGraphics::Format::kR16G16B16A16_FLOAT);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// kNORMAL_TAAMASK_SSRMASK and its swap need UAV bind because DeferredCompositeCS
	// writes vanilla-encoded normals through UAV1 (`normals.UAV` in Deferred::DeferredPasses),
	// which feeds the post-pass vanilla SSAO chain (ISSAORawAO -> ISSAOComposite). Without
	// these hooks the UAV is null, the CS write is silently dropped, and vanilla SSAO reads
	// uninitialized data and produces hard wedge-shaped shadow artifacts.
	struct CreateRenderTarget_Normals
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, *a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_NormalsSwap
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, *a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_MotionVectors
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, *a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_RefractionNormals
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			a_properties->copyable = true;
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_UnderwaterMask
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			a_properties->copyable = true;
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShader__BeginTechnique_SetVertexShader
	{
		static void thunk(RE::BSGraphics::Renderer*, RE::BSGraphics::VertexShader* a_vertexShader)
		{
			auto state = globals::state;
			auto shaderCache = globals::shaderCache;

			if (!state->settingCustomShader) {
				if (shaderCache->IsEnabled()) {
					auto currentShader = state->currentShader;
					auto type = currentShader->shaderType.get();
					if (state->ShaderEnabled(type)) {
						RE::BSGraphics::VertexShader* vertexShader = shaderCache->GetVertexShader(*currentShader, state->modifiedVertexDescriptor);
						if (vertexShader) {
							globals::d3d::context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(vertexShader->shader), NULL, NULL);
							*globals::game::currentVertexShader = a_vertexShader;
							globals::game::stateUpdateFlags->set(RE::BSGraphics::DIRTY_VERTEX_DESC);
							return;
						}
					}
				}
			}

			globals::game::stateUpdateFlags->set(RE::BSGraphics::DIRTY_VERTEX_DESC);

			*globals::game::currentVertexShader = a_vertexShader;
			globals::d3d::context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(a_vertexShader->shader), NULL, NULL);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShader__BeginTechnique_SetPixelShader
	{
		static void thunk(RE::BSGraphics::Renderer*, RE::BSGraphics::PixelShader* a_pixelShader)
		{
			auto state = globals::state;
			auto shaderCache = globals::shaderCache;

			if (!state->settingCustomShader) {
				if (shaderCache->IsEnabled()) {
					auto currentShader = state->currentShader;
					auto type = currentShader->shaderType.get();
					if (state->ShaderEnabled(type)) {
						RE::BSGraphics::PixelShader* pixelShader = shaderCache->GetPixelShader(*currentShader, state->modifiedPixelDescriptor);
						if (pixelShader) {
							globals::d3d::context->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(pixelShader->shader), NULL, NULL);
							*globals::game::currentPixelShader = a_pixelShader;
							PublishSurfaceReceiverPixelBinding(a_pixelShader, pixelShader);
							return;
						}
					}
				}
			}

			*globals::game::currentPixelShader = a_pixelShader;

			if (a_pixelShader)
				globals::d3d::context->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(a_pixelShader->shader), NULL, NULL);
			PublishSurfaceReceiverPixelBinding(a_pixelShader, a_pixelShader);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateDepthStencil_PrecipitationMask
	{
		static void thunk(RE::BSGraphics::Renderer* This, uint32_t a_target, RE::BSGraphics::DepthStencilTargetProperties* a_properties)
		{
			a_properties->use16BitsDepth = true;
			a_properties->stencil = false;
			func(This, a_target, a_properties);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateCubemapRenderTarget_Reflections
	{
		static void thunk(RE::BSGraphics::Renderer* This, uint32_t a_target, RE::BSGraphics::CubeMapRenderTargetProperties* a_properties)
		{
			a_properties->height = 256;
			a_properties->width = 256;
			func(This, a_target, a_properties);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateDepthStencil_Reflections
	{
		static void thunk(RE::BSGraphics::Renderer* This, uint32_t a_target, RE::BSGraphics::DepthStencilTargetProperties* a_properties)
		{
			a_properties->height = 256;
			a_properties->width = 256;
			func(This, a_target, a_properties);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Sky Reflection Fix
	struct TESWaterReflections_Update_Actor_GetLOSPosition
	{
		static RE::NiPoint3* thunk(RE::PlayerCharacter* a_player, RE::NiPoint3* a_target, int unk1, float unk2)
		{
			auto ret = func(a_player, a_target, unk1, unk2);

			auto camera = RE::PlayerCamera::GetSingleton();
			ret->x = camera->cameraRoot->world.translate.x;
			ret->y = camera->cameraRoot->world.translate.y;
			ret->z = camera->cameraRoot->world.translate.z;

			return ret;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

#ifdef TRACY_ENABLE
	struct Main_Update
	{
		static void thunk(RE::Main* a_this, float a2)
		{
			func(a_this, a2);
			FrameMark;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
#endif

	namespace CSShadersSupport
	{
		RE::BSImagespaceShader* CurrentlyDispatchedShader = nullptr;
		RE::BSComputeShader* CurrentlyDispatchedComputeShader = nullptr;
		uint32_t CurrentComputeShaderTechniqueId = 0;

		struct BSImagespaceShader_DispatchComputeShader
		{
			static void thunk(RE::BSImagespaceShader* shader, uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ)
			{
				CurrentlyDispatchedShader = shader;
				func(shader, threadGroupCountX, threadGroupCountY, threadGroupCountZ);
				CurrentlyDispatchedShader = nullptr;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSComputeShader_Dispatch
		{
			static void thunk(RE::BSComputeShader* shader, uint32_t techniqueId, uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ)
			{
				CurrentlyDispatchedComputeShader = shader;
				CurrentComputeShaderTechniqueId = techniqueId;
				func(shader, techniqueId, threadGroupCountX, threadGroupCountY, threadGroupCountZ);
				CurrentlyDispatchedComputeShader = nullptr;
				CurrentComputeShaderTechniqueId = 0;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Renderer_DispatchCSShader
		{
			static void thunk(RE::BSGraphics::Renderer* renderer, RE::BSGraphics::ComputeShader* shader, uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ)
			{
				auto state = globals::state;
				auto shaderCache = globals::shaderCache;
				auto& vl = globals::features::volumetricLighting;

				if (state->ShaderEnabled(RE::BSShader::Type::ImageSpace)) {
					RE::BSImagespaceShader* isShader = CurrentlyDispatchedShader;
					uint32_t techniqueId = CurrentComputeShaderTechniqueId;
					if (vl.loaded) {
						if (CurrentlyDispatchedShader == nullptr) {
							techniqueId = 0;
							if (CurrentlyDispatchedComputeShader->name == "ISVolumetricLightingGenerateCS"sv) {
								isShader = vl.GetOrCreateGenerateCS(CurrentlyDispatchedComputeShader);
							} else if (CurrentlyDispatchedComputeShader->name == "ISVolumetricLightingRaymarchCS"sv) {
								isShader = vl.GetOrCreateRaymarchCS(CurrentlyDispatchedComputeShader);
							}
						} else if (CurrentlyDispatchedComputeShader->name == "ISVolumetricLightingBlurHCS"sv) {
							techniqueId = 0;
							isShader = vl.GetOrCreateBlurHCS(CurrentlyDispatchedComputeShader);
							vl.SetDimensionsCB();
							vl.SetGroupCountsHCS(threadGroupCountX, threadGroupCountY);
						} else if (CurrentlyDispatchedComputeShader->name == "ISVolumetricLightingBlurVCS"sv) {
							techniqueId = 0;
							isShader = vl.GetOrCreateBlurVCS(CurrentlyDispatchedComputeShader);
							vl.SetDimensionsCB();
							vl.SetGroupCountsVCS(threadGroupCountX, threadGroupCountY);
						}
					}
					if (isShader != nullptr) {
						if (auto* computeShader = shaderCache->GetComputeShader(*isShader, techniqueId)) {
							shader = computeShader;
						}
					}
				}
				GPUParticlesTransmittance::ConsumerBindings consumerBindings(globals::d3d::context, globals::features::gpuParticles.transmittanceConsumer,
					[](void*) { globals::features::gpuParticles.BindTransmittanceForScene(); });
				globals::features::gpuParticles.BindTransmittanceForScene();
				func(renderer, shader, threadGroupCountX, threadGroupCountY, threadGroupCountZ);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void PatchMemory(uintptr_t Address, const uint8_t* Data, size_t Size)
	{
		DWORD d = 0;
		VirtualProtect(reinterpret_cast<LPVOID>(Address), Size, PAGE_EXECUTE_READWRITE, &d);

		for (uintptr_t i = Address; i < (Address + Size); i++) {
			*reinterpret_cast<volatile uint8_t*>(i) = *Data++;
		}

		VirtualProtect(reinterpret_cast<LPVOID>(Address), Size, d, &d);
		FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<LPVOID>(Address), Size);
	}

	void PatchMemory(uintptr_t Address, std::initializer_list<uint8_t> Data)
	{
		PatchMemory(Address, Data.begin(), Data.size());
	}

	struct BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights
	{
		static void thunk(RE::BSGraphics::PixelShader* PixelShader, RE::BSRenderPass* Pass, DirectX::XMMATRIX& Transform, uint32_t LightCount, uint32_t ShadowLightCount, float WorldScale, uint32_t)
		{
			if (globals::features::lightLimitFix.loaded)
				globals::features::lightLimitFix.BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights(Pass);
			else
				func(PixelShader, Pass, Transform, LightCount, ShadowLightCount, WorldScale, 0);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSImageSpace_Init_IBLF
	{
		static void thunk(char* a1,
			void* a2,
			void* a3,
			void* a4,
			void* a5,
			void* a6,
			void* a7)
		{
			auto* enableIBLF = reinterpret_cast<bool*>(REL::RelocationID(513510, 391362).address());
			*enableIBLF = false;

			func(a1, a2, a3, a4, a5, a6, a7);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/**
	 * @brief Installs hooks, detours, and memory patches for graphics, input, and rendering subsystems.
	 *
	 * Sets up function hooks and virtual method overrides for shader management, input polling, rendering pipeline stages, compute shader dispatch, material setup, batch rendering, and window procedure handling. Applies memory patches to adjust render pass cache sizes and offsets. Installs additional update hooks for frame timing and Reflex frame pacing where applicable.
	 */
	void Install()
	{
		logger::info("Hooking BSImageSpace::Init::IBLF");
		stl::detour_thunk<BSImageSpace_Init_IBLF>(REL::RelocationID(100480, 107198));

		// This input hook also drives per-frame Reflex update (see BSInputDeviceManager_PollInputDevices::thunk).
		logger::info("Hooking BSInputDeviceManager::PollInputDevices");
		stl::write_thunk_call<BSInputDeviceManager_PollInputDevices>(REL::RelocationID(67315, 68617).address() + REL::Relocate(0x7B, 0x7B));

		logger::info("Hooking BSShader::LoadShaders");
		stl::detour_thunk<BSShader_LoadShaders>(REL::RelocationID(101339, 108326));

		logger::info("Hooking BSShader::BeginTechnique");
		stl::detour_thunk<BSShader_BeginTechnique>(REL::RelocationID(101341, 108328));

		stl::write_thunk_call<BSShader__BeginTechnique_SetVertexShader>(REL::RelocationID(101341, 108328).address() + REL::Relocate(0xC3, 0xD5));
		stl::write_thunk_call<BSShader__BeginTechnique_SetPixelShader>(REL::RelocationID(101341, 108328).address() + REL::Relocate(0xD7, 0xEB));

		logger::info("Hooking BSGraphics::SetDirtyStates");
		stl::detour_thunk<BSGraphics_SetDirtyStates>(REL::RelocationID(75580, 77386));

		logger::info("Hooking BSGraphics::Renderer::InitD3D");
		stl::write_thunk_call<BSGraphics_Renderer_Init_InitD3D>(REL::RelocationID(75595, 77226).address() + REL::Relocate(0x50, 0x2BC));

		logger::info("Hooking WndProcHandler");
		stl::write_thunk_call<RegisterClassA_Hook, 6>(REL::VariantID(75591, 77226, 0xDC4B90).address() + REL::VariantOffset(0x8E, 0x15C, 0x99).offset());

		logger::info("Hooking BSShaderRenderTargets::Create");
		stl::detour_thunk<BSShaderRenderTargets_Create>(REL::RelocationID(100458, 107175));

		logger::info("Hooking BSShaderRenderTargets::Create::CreateRenderTarget(s)");
		stl::write_thunk_call<CreateRenderTarget_Main>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x3F0, 0x3F3));
		stl::write_thunk_call<CreateRenderTarget_Snow>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x406, 0x409));
		stl::write_thunk_call<CreateRenderTarget_SnowSwap>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x41C, 0x41F));
		stl::write_thunk_call<CreateRenderTarget_Normals>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x458, 0x45B));
		stl::write_thunk_call<CreateRenderTarget_NormalsSwap>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x46B, 0x46E));
		stl::write_thunk_call<CreateRenderTarget_MotionVectors>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x4F0, 0x4EF));

		stl::write_thunk_call<CreateRenderTarget_RefractionNormals>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x503, 0x502));
		stl::write_thunk_call<CreateRenderTarget_UnderwaterMask>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0xB19, 0xB19));

		stl::write_thunk_call<CreateDepthStencil_PrecipitationMask>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x1245, 0x123B));
		stl::write_thunk_call<CreateCubemapRenderTarget_Reflections>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0xA25, 0xA25));
		stl::write_thunk_call<CreateDepthStencil_Reflections>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0xA59, 0xA59));

#ifdef TRACY_ENABLE
		stl::write_thunk_call<Main_Update>(REL::RelocationID(35551, 36544).address() + REL::Relocate(0x11F, 0x160));
#endif

		logger::info("Hooking BSImagespaceShader");
		stl::detour_thunk<CSShadersSupport::BSImagespaceShader_DispatchComputeShader>(REL::RelocationID(100952, 107734));
		stl::write_vfunc<0x1, WaterBlendHistory::BSImagespaceShader_Render>(RE::VTABLE_BSImagespaceShaderISWaterBlend[3]);

		LegacyGraphicsCompatibility::Install();

		logger::info("Hooking BSComputeShader");
		stl::write_vfunc<0x02, CSShadersSupport::BSComputeShader_Dispatch>(RE::VTABLE_BSComputeShader[0]);

		logger::info("Hooking Renderer::DispatchCSShader");
		stl::detour_thunk<CSShadersSupport::Renderer_DispatchCSShader>(REL::RelocationID(75532, 77329));

		logger::info("Hooking TESWaterReflections::Update_Actor::GetLOSPosition for Sky Reflection Fix");
		stl::write_thunk_call<TESWaterReflections_Update_Actor_GetLOSPosition>(REL::RelocationID(31373, 32160).address() + REL::Relocate(0x1AD, 0x1CA));

		logger::info("Hooking weather extensions");
		stl::detour_thunk<WeatherExtensions::Sky_UpdateColors>(REL::RelocationID(25686, 26233));
		stl::detour_thunk<WeatherExtensions::Sky_SetDirectionalAmbientColors>(REL::RelocationID(98989, 105643));

		logger::info("Hooking MenuManager::DrawInterfaceStart for menu TAA");
		stl::detour_thunk<MenuManagerDrawInterfaceStart>(REL::RelocationID(79947, 82084));

		logger::info("Installing SetupGeometry hooks");
		stl::write_vfunc<0x6, LightingExtensions::BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
		stl::write_vfunc<0x6, EffectExtensions::BSEffectShader_SetupGeometry>(RE::VTABLE_BSEffectShader[0]);
		stl::write_vfunc<0x6, SkyExtensions::BSSkyShader_SetupGeometry>(RE::VTABLE_BSSkyShader[0]);
		stl::write_thunk_call<GrassExtensions::BSGrassShaderProperty_ctor>(REL::RelocationID(15214, 15383).address() + Util::VersionedRelocation::Select(0x45B, 0x4F5, 0x4FD));
		stl::write_vfunc<0x6, GrassExtensions::BSGrassShader_SetupGeometry>(RE::VTABLE_BSGrassShader[0]);
		stl::write_vfunc<0x6, PostProcessingExtensions::BSParticleShader_SetupGeometry>(RE::VTABLE_BSParticleShader[0]);

		logger::info("Installing post-processing hooks");
		stl::write_thunk_call<PostProcessingExtensions::Main_HDRTonemapBlendCinematic_Render>(REL::RelocationID(99023, 105674).address() + REL::Relocate(0x1EA, 0x178));
		if (REL::Module::IsSE())
			stl::write_thunk_call<PostProcessingExtensions::Main_HDRTonemapBlendCinematic_Render>(REL::RelocationID(99023, 105674).address() + REL::Relocate(0x230, 0x178));

		// Patch render space in BSLightingShader::SetupGeometry to always use world space
		// The variable updateEyePosition is set to 1 when not skinned. By patching to be 0 it will always use world space
		// We offset from the base address of the containing function to the start of the patch
		{
			logger::info("Patching BSLightingShader::SetupGeometry::updateEyePosition");
			auto setupGeometryUpdateRenderSpace = REL::RelocationID(100565, 107300).address();

			if (REL::Module::IsAE()) {
				std::uint8_t patch[] = { 0x41, 0x83, 0xE7, 0x00 };  // and r15d, 0
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x71, patch, sizeof(patch));
			} else {
				std::uint8_t patch1[] = { 0x83, 0xE0, 0x00 };  // and eax, 0
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x73, patch1, sizeof(patch1));

				std::uint8_t patch2[] = { 0x45, 0x31, 0xC9 };  // xor r9d, r9d (zeros r9d)
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x36D, patch2, sizeof(patch2));

				std::uint8_t patch3[] = { 0x45, 0x31, 0xC0 };  // xor r8d, r8d (zeros r8d)
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x378, patch3, sizeof(patch3));
			}
		}

		stl::write_thunk_call<BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights>(REL::RelocationID(100565, 107300).address() + Util::VersionedRelocation::Select(0x523, 0xB0E, 0xB30));
	}

	void InstallEarlyHooks()
	{
		if (!globals::features::upscaling.loaded) {
			logger::info("Hooking D3D11CreateDeviceAndSwapChain");
			*(uintptr_t*)&ptrD3D11CreateDeviceAndSwapChain = SKSE::PatchIAT(hk_D3D11CreateDeviceAndSwapChain, "d3d11.dll", "D3D11CreateDeviceAndSwapChain");
		}

		logger::info("Hooking CreateDXGIFactory");
		*(uintptr_t*)&ptrCreateDXGIFactory = SKSE::PatchIAT(hk_CreateDXGIFactory, "dxgi.dll", "CreateDXGIFactory");
	}
}
