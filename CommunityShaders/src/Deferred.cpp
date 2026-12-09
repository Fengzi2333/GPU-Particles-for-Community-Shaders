#include "Deferred.h"
#include "DeferredSurfaceDecalBridge.h"

#include <DDSTextureLoader.h>

#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"

#include "Features/DynamicCubemaps.h"
#include "Features/Effects11.h"
#include "Features/GPUParticles.h"
#include "Features/GPUParticlesSunShadow.h"
#include "Features/ParticleLightState.h"
#include "Features/ParticleShadowRuntime.h"
#include "Features/IBL.h"
#include "Features/ScreenSpaceGI.h"
#include "Features/Skylighting.h"
#include "Features/SubsurfaceScattering.h"
#include "Features/TerrainBlending.h"
#include "Features/Upscaling.h"
#include "Features/CSEditor.h"

#include "Hooks.h"

Deferred::Deferred() = default;
Deferred::~Deferred() = default;

struct DepthStates
{
	ID3D11DepthStencilState* a[6][40];
};

struct BlendStates
{
	ID3D11BlendState* a[7][2][13][2];

	static BlendStates* GetSingleton()
	{
		static auto blendStates = reinterpret_cast<BlendStates*>(REL::RelocationID(524749, 411364).address());
		return blendStates;
	}
};

namespace
{
	constexpr uint64_t SurfaceCompositionShaderObjectBytes = 4096;

	ID3D11ComputeShader* CompileDeferredComposite(bool interior, bool surfaceComposition)
	{
		std::vector<std::pair<const char*, const char*>> defines;
		if (interior)
			defines.push_back({ "INTERIOR", nullptr });
		if (globals::features::dynamicCubemaps.loaded)
			defines.push_back({ "DYNAMIC_CUBEMAPS", nullptr });
		if (!interior && globals::features::skylighting.loaded)
			defines.push_back({ "SKYLIGHTING", nullptr });
		if (globals::features::screenSpaceGI.loaded)
			defines.push_back({ "SSGI", nullptr });
		if (globals::features::ibl.loaded)
			defines.push_back({ "IBL", nullptr });
		if (globals::features::terrainBlending.loaded)
			defines.push_back({ "TERRAIN_BLENDING", nullptr });
		if (surfaceComposition)
			defines.push_back({ "DEFERRED_SURFACE_COMPOSITION", nullptr });
		return static_cast<ID3D11ComputeShader*>(Util::CompileShader(
			L"Data\\Shaders\\DeferredCompositeCS.hlsl", defines, "cs_5_0"));
	}

	std::array<ID3D11DeviceChild*, 6> TargetChildren(const RE::BSGraphics::RenderTargetData& target)
	{
		return {target.texture, target.textureCopy, target.RTV, target.SRV, target.SRVCopy, target.UAV};
	}
	bool SameTarget(const RE::BSGraphics::RenderTargetData& left, const RE::BSGraphics::RenderTargetData& right)
	{
		return TargetChildren(left) == TargetChildren(right);
	}
	// Temporarily transfer the table's existing references to saved. The native AO
	// table receives its own engine references; a foreign replacement is never overwritten.
	struct NativeAOTargetScope
	{
		RE::BSGraphics::RenderTargetData& table;
		RE::BSGraphics::RenderTargetData saved, installed;
		explicit NativeAOTargetScope(RE::BSGraphics::RenderTargetData& target, const RE::BSGraphics::RenderTargetData& native) :
			table(target), saved(target), installed(native)
		{
			for (auto* child : TargetChildren(installed)) if (child) child->AddRef();
			table = installed;
			globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
		}
		~NativeAOTargetScope()
		{
			if (SameTarget(table, installed)) {
				for (auto* child : TargetChildren(installed)) if (child) child->Release();
				table = saved;
			} else {
				// The foreign owner consumed/released the installed table references.
				for (auto* child : TargetChildren(saved)) if (child) child->Release();
			}
			globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
		}
	};
}

void SetupRenderTarget(RE::RENDER_TARGET target, D3D11_TEXTURE2D_DESC texDesc, D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc, D3D11_RENDER_TARGET_VIEW_DESC rtvDesc, D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc, DXGI_FORMAT format, uint bindFlags)
{
	auto renderer = globals::game::renderer;
	auto device = globals::d3d::device;

	texDesc.BindFlags = bindFlags;
	texDesc.Format = format;
	srvDesc.Format = format;
	rtvDesc.Format = format;
	uavDesc.Format = format;

	auto& data = renderer->GetRuntimeData().renderTargets[target];

	if (data.UAV) {
		data.UAV->Release();
		data.UAV = nullptr;
	}
	if (data.RTV) {
		data.RTV->Release();
		data.RTV = nullptr;
	}
	if (data.SRVCopy) {
		data.SRVCopy->Release();
		data.SRVCopy = nullptr;
	}
	if (data.SRV) {
		data.SRV->Release();
		data.SRV = nullptr;
	}
	if (data.textureCopy) {
		data.textureCopy->Release();
		data.textureCopy = nullptr;
	}
	if (data.texture) {
		data.texture->Release();
		data.texture = nullptr;
	}

	DX::ThrowIfFailed(device->CreateTexture2D(&texDesc, nullptr, &data.texture));

	if (texDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE)
		DX::ThrowIfFailed(device->CreateShaderResourceView(data.texture, &srvDesc, &data.SRV));

	if (texDesc.BindFlags & D3D11_BIND_RENDER_TARGET)
		DX::ThrowIfFailed(device->CreateRenderTargetView(data.texture, &rtvDesc, &data.RTV));

	if (texDesc.BindFlags & D3D11_BIND_UNORDERED_ACCESS)
		DX::ThrowIfFailed(device->CreateUnorderedAccessView(data.texture, &uavDesc, &data.UAV));
}

bool Deferred::HasSurfaceCompositionTarget() const noexcept
{
	const auto* renderer = globals::game::renderer;
	return renderer && surfaceCompositionResources.Ready(renderer->GetRuntimeData().renderTargets[MASKS2],
		globals::d3d::device, globals::d3d::context);
}

bool Deferred::HasSurfaceCompositionOwnership() const noexcept
{
	return surfaceCompositionResources.HasAllocations() || (surfaceDecalBridge && surfaceDecalBridge->OwnedBytes() != 0);
}

bool Deferred::RequiresSurfaceCompositionConsumer() const noexcept
{
	const auto* renderer = globals::game::renderer;
	if (!renderer) return false;
	const auto& target = renderer->GetRuntimeData().renderTargets[MASKS2];
	if (target.texture) {
		D3D11_TEXTURE2D_DESC desc{};
		target.texture->GetDesc(&desc);
		if (desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT) return true;
	}
	if (target.SRV) {
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		target.SRV->GetDesc(&desc);
		if (desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT) return true;
	}
	return false;
}

bool Deferred::SurfaceCompositionReady() const noexcept
{
	return surfaceCompositionShadersReady && surfaceComposite && surfaceCompositeInterior && HasSurfaceCompositionTarget() &&
		surfaceDecalBridge && surfaceDecalBridge->Ready() && globals::features::subsurfaceScattering.SurfaceCompositionShadersReady();
}

uint64_t Deferred::SurfaceCompositionAllocatedBytes() const noexcept
{
	const RE::BSGraphics::RenderTargetData empty{};
	const auto* renderer = globals::game::renderer;
	const auto& target = renderer ? renderer->GetRuntimeData().renderTargets[MASKS2] : empty;
	return surfaceCompositionResources.AllocatedBytes(target) +
		(surfaceComposite ? SurfaceCompositionShaderObjectBytes : 0) +
		(surfaceCompositeInterior ? SurfaceCompositionShaderObjectBytes : 0) +
		globals::features::subsurfaceScattering.SurfaceCompositionShaderBytes() +
		(surfaceDecalBridge ? surfaceDecalBridge->OwnedBytes() : 0);
}

bool Deferred::PrepareSurfaceComposition(uint64_t maximumOwnedBytes, const D3D11_VIEWPORT& surfaceViewport, std::string& error) noexcept
{
	// Every failed pre-geometry preparation revokes the old borrowed-target lease,
	// including failures before bridge.Prepare (budget, shader, viewport, renderer).
	// Never dismantle a frame already inside the geometry/decal window.
	struct PreparationLease
	{
		std::unique_ptr<DeferredSurfaceDecalBridge::Resources>& bridge;
		uint32_t& frame;
		ID3D11ShaderResourceView*& view;
		bool beforeGeometry, accepted = false;
		~PreparationLease()
		{
			if (accepted || !beforeGeometry) return;
			frame = UINT32_MAX; view = nullptr;
			if (bridge) { std::string ignored; bridge->Release(ignored); }
		}
	} lease{surfaceDecalBridge, surfaceNativeAOFrame, surfaceNativeAOView, !deferredPass && !surfaceDecalWindow};
	try {
		error.clear();
		auto* renderer = globals::game::renderer;
		if (!renderer || !globals::d3d::device || !globals::d3d::context || !lease.beforeGeometry) {
			error = "Deferred surface composition requires the pre-geometry renderer window";
			return false;
		}
		// Mirroring cannot be proved if even one immediate draw form is unobserved.
		// Reuse the installer's complete seven-hook evidence, independently of
		// whether this frame requests native sun-shadow sampling.
		if (!surfaceShadowReceiver.HasCompleteDrawHooks()) {
			error = "Deferred surface composition requires complete native decal draw-hook coverage";
			return false;
		}
		// Cache invalidation never dismantles a frame already submitted. Retire the
		// fixed decal helpers at the next pre-geometry transaction instead.
		if (surfaceDecalCacheInvalidated) {
			if (surfaceDecalBridge && !surfaceDecalBridge->Release(error)) return false;
			surfaceNativeAOFrame = UINT32_MAX; surfaceNativeAOView = nullptr;
			surfaceDecalCacheInvalidated = false;
		}
		if (surfaceDecalBridge) surfaceDecalBridge->Poll();
		surfaceCompositionResources.Poll();
		const uint64_t resident = SurfaceCompositionAllocatedBytes();
		const uint64_t shaderCandidate = (surfaceCompositionShadersReady ? 0 : 2 * SurfaceCompositionShaderObjectBytes) +
			globals::features::subsurfaceScattering.SurfaceCompositionShaderCandidateBytes();
		if (resident > maximumOwnedBytes || shaderCandidate > maximumOwnedBytes - resident) {
			error = "Deferred surface composition shader/target overlap exceeds the owner cap";
			return false;
		}
		if (!surfaceCompositionShadersReady) {
			if (surfaceCompositionCompilationAttempted) {
				error = "Deferred surface composition compilation failed; explicit cache invalidation is required";
				return false;
			}
			surfaceCompositionCompilationAttempted = true;
			winrt::com_ptr<ID3D11ComputeShader> exterior, interior;
			exterior.attach(CompileDeferredComposite(false, true));
			interior.attach(CompileDeferredComposite(true, true));
			if (!exterior || !interior) {
				error = "Deferred surface composition shaders unavailable; original target retained";
				return false;
			}
			Util::SetResourceName(exterior.get(), "Deferred::SurfaceComposite");
			Util::SetResourceName(interior.get(), "Deferred::SurfaceCompositeInterior");
			surfaceComposite = std::move(exterior);
			surfaceCompositeInterior = std::move(interior);
			surfaceCompositionShadersReady = true;
		}
		if (!globals::features::subsurfaceScattering.PrepareSurfaceCompositionShaders(error))
			return false;
		const uint64_t shaderBytes = 2 * SurfaceCompositionShaderObjectBytes +
			globals::features::subsurfaceScattering.SurfaceCompositionShaderBytes();
		if (maximumOwnedBytes < shaderBytes) {
			error = "Deferred surface composition cap cannot retain its prepared shader objects";
			return false;
		}
		if (!surfaceDecalBridge) surfaceDecalBridge = std::make_unique<DeferredSurfaceDecalBridge::Resources>();
		surfaceDecalBridge->Poll();
		const uint64_t bridgeResident = surfaceDecalBridge->OwnedBytes();
		if (bridgeResident > maximumOwnedBytes - shaderBytes) {
			error = "Deferred decal bridge retirement exceeds the owner cap";
			return false;
		}
		auto& target = renderer->GetRuntimeData().renderTargets[MASKS2];
		if (!surfaceCompositionResources.Prepare(target, globals::d3d::device, globals::d3d::context,
			true, maximumOwnedBytes - shaderBytes - bridgeResident, error)) return false;
		const auto nativeAO = surfaceCompositionResources.NativeAO(target, globals::d3d::device, globals::d3d::context);
		D3D11_VIEWPORT viewport = surfaceViewport;
		if (!std::isfinite(viewport.TopLeftX) || !std::isfinite(viewport.TopLeftY) ||
			!std::isfinite(viewport.Width) || !std::isfinite(viewport.Height) ||
			!std::isfinite(viewport.MinDepth) || !std::isfinite(viewport.MaxDepth) ||
			viewport.Width <= 0 || viewport.Height <= 0 ||
			viewport.MinDepth != 0.0f || viewport.MaxDepth != 1.0f ||
			!surfaceTargetGeneration || surfaceTargetGeneration == UINT64_MAX) { error = "Deferred decal bridge has no available current target/viewport generation"; return false; }
		if (!surfaceViewportGeneration || std::memcmp(&surfacePreparedViewport, &viewport, sizeof(viewport)) != 0) {
			if (surfaceViewportGeneration == UINT64_MAX) { error = "Deferred surface viewport generation exhausted"; return false; }
			++surfaceViewportGeneration; surfacePreparedViewport = viewport;
		}
		DeferredSurfaceDecalBridge::Inputs bridge;
		bridge.device = globals::d3d::device; bridge.context = globals::d3d::context;
		bridge.noSunTarget = target.RTV; bridge.noSunSource = target.SRV;
		bridge.maskTarget = renderer->GetRuntimeData().renderTargets[MASKS].RTV;
		bridge.maskSource = renderer->GetRuntimeData().renderTargets[MASKS].SRV;
		bridge.nativeAOTexture = nativeAO.texture; bridge.nativeAOTarget = nativeAO.RTV; bridge.nativeAOSource = nativeAO.SRV;
		bridge.mainTarget = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].RTV;
		bridge.viewport = viewport; bridge.surfaceGeneration = surfaceCompositionResources.Generation();
		bridge.targetGeneration = surfaceTargetGeneration; bridge.viewportGeneration = surfaceViewportGeneration;
		const uint64_t targetAndShaders = surfaceCompositionResources.AllocatedBytes(target) + shaderBytes;
		if (targetAndShaders > maximumOwnedBytes) { error = "Deferred surface target leaves no decal bridge cap"; return false; }
		lease.accepted = surfaceDecalBridge->Prepare(bridge, true, maximumOwnedBytes - targetAndShaders, error);
		return lease.accepted;
	} catch (const std::exception& failure) { error = failure.what(); }
	catch (...) { error = "Deferred surface composition preparation failed"; }
	return false;
}

bool Deferred::InitialiseSurfaceCompositionAO(std::string& error) noexcept
{
	surfaceNativeAOFrame = UINT32_MAX; surfaceNativeAOView = nullptr;
	if (!surfaceDecalBridge || !surfaceDecalBridge->Ready() || !HasSurfaceCompositionTarget()) {
		error = "Deferred native AO bridge is not prepared";
		return false;
	}
	if (!surfaceDecalBridge->InitialiseNativeAO(error)) return false;
	const auto original = surfaceCompositionResources.NativeAO(globals::game::renderer->GetRuntimeData().renderTargets[MASKS2],
		globals::d3d::device, globals::d3d::context);
	if (!original.SRV) { error = "Deferred original AO lease changed"; return false; }
	surfaceNativeAOView = original.SRV; surfaceNativeAOFrame = globals::state->frameCount;
	return true;
}

ID3D11ShaderResourceView* Deferred::GetSurfaceCompositionVertexAO() const noexcept
{
	if (!globals::state || !globals::game::renderer || surfaceNativeAOFrame != globals::state->frameCount || !surfaceNativeAOView)
		return nullptr;
	const auto original = surfaceCompositionResources.NativeAO(globals::game::renderer->GetRuntimeData().renderTargets[MASKS2],
		globals::d3d::device, globals::d3d::context);
	return original.SRV == surfaceNativeAOView ? original.SRV : nullptr;
}

void Deferred::MirrorSurfaceDecalDraw(ID3D11DeviceContext* context, const DeferredSurfaceDecalBridge::DrawProof& proof,
	void (*draw)(void*), void* argument) noexcept
{
	if (!surfaceDecalWindow || !surfaceDecalBridge) return;
	std::string error;
	const auto result = surfaceDecalBridge->MirrorDraw(context, proof, draw, argument, error);
	if (result == DeferredSurfaceDecalBridge::DrawResult::Rejected && !surfaceDecalFailureLogged) {
		logger::warn("[Deferred] Native decal source endpoint unavailable: {}; diffuse solar composition neutral for this frame", error);
		surfaceDecalFailureLogged = true;
	}
}

bool Deferred::ReleaseSurfaceComposition(std::string& error) noexcept
{
	if (!globals::game::renderer) {
		error = "Deferred surface composition renderer is unavailable";
		return false;
	}
	if (deferredPass || surfaceDecalWindow) { error = "Deferred surface release outside pre-geometry window"; return false; }
	if (surfaceDecalBridge) {
		if (!surfaceDecalBridge->Release(error)) return false;
		surfaceDecalBridge->Poll();
	}
	surfaceNativeAOFrame = UINT32_MAX; surfaceNativeAOView = nullptr;
	return surfaceCompositionResources.Release(globals::game::renderer->GetRuntimeData().renderTargets[MASKS2],
		true, error);
}

void Deferred::SetupResources()
{
	shadowMatrixSnapshot = {};
	++shadowMatrixGeneration;
	auto renderer = globals::game::renderer;
	// Renderer recreation may replace the table before this callback. Never restore
	// an old backing over that new identity; the owner retires the old allocation.
	std::string surfaceReleaseError;
	surfaceNativeAOFrame = UINT32_MAX; surfaceNativeAOView = nullptr;
	if (surfaceTargetGeneration != UINT64_MAX) ++surfaceTargetGeneration;
	if (surfaceDecalBridge && !surfaceDecalBridge->Release(surfaceReleaseError))
		logger::warn("[Deferred] Decal bridge release deferred during renderer setup: {}", surfaceReleaseError);
	if (!surfaceCompositionResources.Release(renderer->GetRuntimeData().renderTargets[MASKS2],
		!deferredPass, surfaceReleaseError))
		logger::warn("[Deferred] Surface target release deferred during renderer setup: {}", surfaceReleaseError);

	{
		auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];

		D3D11_TEXTURE2D_DESC texDesc{};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};

		main.texture->GetDesc(&texDesc);
		main.SRV->GetDesc(&srvDesc);
		main.RTV->GetDesc(&rtvDesc);
		main.UAV->GetDesc(&uavDesc);

		// Available targets:
		// MAIN ONLY ALPHA
		// WATER REFLECTIONS
		// BLURFULL_BUFFER
		// LENSFLAREVIS
		// SAO DOWNSCALED
		// SAO CAMERAZ+MIP_LEVEL_0_ESRAM
		// SAO_RAWAO_DOWNSCALED
		// SAO_RAWAO_PREVIOUS_DOWNSCALDE
		// SAO_TEMP_BLUR_DOWNSCALED
		// INDIRECT
		// INDIRECT_DOWNSCALED
		// RAWINDIRECT
		// RAWINDIRECT_DOWNSCALED
		// RAWINDIRECT_PREVIOUS
		// RAWINDIRECT_PREVIOUS_DOWNSCALED
		// RAWINDIRECT_SWAP
		// VOLUMETRIC_LIGHTING_HALF_RES
		// VOLUMETRIC_LIGHTING_BLUR_HALF_RES
		// VOLUMETRIC_LIGHTING_QUARTER_RES
		// VOLUMETRIC_LIGHTING_BLUR_QUARTER_RES
		// TEMPORAL_AA_WATER_1
		// TEMPORAL_AA_WATER_2

		// Albedo
		SetupRenderTarget(ALBEDO, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Specular
		SetupRenderTarget(SPECULAR, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Reflectance
		SetupRenderTarget(REFLECTANCE, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Normal + Roughness
		SetupRenderTarget(NORMALROUGHNESS, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Masks
		SetupRenderTarget(MASKS, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Masks2 (vertexAO; fp16 to allow blending)
		SetupRenderTarget(MASKS2, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);

		// TAA water history buffers need RGBA16: alpha stores premultiplied coverage for ISWaterBlend
		SetupRenderTarget(RE::RENDER_TARGETS::kWATER_1, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		SetupRenderTarget(RE::RENDER_TARGETS::kWATER_2, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
	}

	{
		auto device = globals::d3d::device;

		D3D11_SAMPLER_DESC samplerDesc = {};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxAnisotropy = 1;
		samplerDesc.MinLOD = 0;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, &linearSampler));
		Util::SetResourceName(linearSampler, "Deferred::LinearSampler");

		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, &pointSampler));
		Util::SetResourceName(pointSampler, "Deferred::PointSampler");
	}

	// Directional shadow structured buffer (t98): CPU-written each frame, read-only on GPU.
	// One element holds the sun cascade data uploaded from BSShadowDirectionalLight.
	{
		D3D11_BUFFER_DESC sbDesc{};
		sbDesc.Usage = D3D11_USAGE_DYNAMIC;
		sbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		sbDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		sbDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		sbDesc.StructureByteStride = sizeof(DirectionalShadowLightData);
		sbDesc.ByteWidth = sizeof(DirectionalShadowLightData);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = 1;

		delete directionalShadowLights;
		directionalShadowLights = new Buffer(sbDesc, nullptr, "Deferred::DirectionalShadowLights");
		directionalShadowLights->CreateSRV(srvDesc);
	}
}

void Deferred::ReflectionsPrepasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Reflections Prepass");

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	auto state = globals::state;

	state->activeReflections = true;
	state->UpdateSharedData(false, false);

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	Feature::ForEachLoadedFeature("ReflectionsPrepass", [](Feature* feature) { feature->ReflectionsPrepass(); }, true);
}

void Deferred::EarlyPrepasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Early Prepass");

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	globals::state->UpdateSharedData(false, true);

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	// Preserve local shadow contents before any feature may reuse the engine atlas.
	ParticleShadowRuntime::Freeze();

	// Shadow maps have just been rendered — upload BSShadowDirectionalLight data to t98.
	CopyShadowLightData();

	Feature::ForEachLoadedFeature("EarlyPrepass", [](Feature* feature) { feature->EarlyPrepass(); }, true);
}

void Deferred::PrepassPasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Prepass");

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	Feature::ForEachLoadedFeature("Prepass", [](Feature* feature) { feature->Prepass(); }, true);
}

void Deferred::StartDeferred()
{
	if (!globals::state->inWorld)
		return;
	surfaceNativeAOFrame = UINT32_MAX; surfaceNativeAOView = nullptr;
	globals::state->UpdateSharedData(true, false);

	auto shadowState = globals::game::shadowState;
	auto& renderTargets = shadowState->GetRuntimeData().renderTargets;
	auto& setRenderTargetMode = shadowState->GetRuntimeData().setRenderTargetMode;
	auto& stateUpdateFlags = shadowState->GetRuntimeData().stateUpdateFlags;

	// Backup original render targets
	for (uint i = 0; i < 4; i++) {
		forwardRenderTargets[i] = renderTargets[i];
	}

	RE::RENDER_TARGET targets[8]{
		RE::RENDER_TARGET::kMAIN,
		RE::RENDER_TARGET::kMOTION_VECTOR,
		NORMALROUGHNESS,
		ALBEDO,
		SPECULAR,
		REFLECTANCE,
		MASKS,
		MASKS2
	};

	for (uint i = 2; i < 8; i++) {
		renderTargets[i] = targets[i];                                             // We must use unused targets to be indexable
		setRenderTargetMode[i] = RE::BSGraphics::SetRenderTargetMode::SRTM_CLEAR;  // Dirty from last frame, this calls ClearRenderTargetView once
	}

	stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	deferredPass = true;

	{
		auto context = globals::d3d::context;

		ID3D11Buffer* buffers[1] = { *globals::game::perFrame.get() };
		context->CSSetConstantBuffers(12, 1, buffers);
	}

	PrepassPasses();

	OverrideBlendStates();
}

void Deferred::DeferredPasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Deferred");

	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;

	{
		ID3D11Buffer* buffers[1] = { *globals::game::perFrame };
		context->CSSetConstantBuffers(12, 1, buffers);
	}

	auto specular = renderer->GetRuntimeData().renderTargets[SPECULAR];
	auto albedo = renderer->GetRuntimeData().renderTargets[ALBEDO];
	auto normalRoughness = renderer->GetRuntimeData().renderTargets[NORMALROUGHNESS];
	auto masks = renderer->GetRuntimeData().renderTargets[MASKS];
	auto masks2 = renderer->GetRuntimeData().renderTargets[MASKS2];

	auto main = renderer->GetRuntimeData().renderTargets[forwardRenderTargets[0]];
	auto normals = renderer->GetRuntimeData().renderTargets[forwardRenderTargets[2]];
	auto depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto reflectance = renderer->GetRuntimeData().renderTargets[REFLECTANCE];

	auto motionVectors = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];

	bool interior = Util::IsInterior();

	auto& skylighting = globals::features::skylighting;

	auto& ssgi = globals::features::screenSpaceGI;
	if (ssgi.loaded)
		ssgi.DrawSSGI();
	auto [ssgi_ao, ssgi_y, ssgi_cocg, ssgi_gi_spec] = ssgi.GetOutputTextures();
	bool ssgi_hq_spec = ssgi.settings.EnableExperimentalSpecularGI;

	auto dispatchCount = Util::GetScreenDispatchCount(true);

	auto& sss = globals::features::subsurfaceScattering;
	if (sss.loaded)
		sss.DrawSSS();

	auto& dynamicCubemaps = globals::features::dynamicCubemaps;
	if (dynamicCubemaps.loaded)
		dynamicCubemaps.UpdateCubemap();

	auto& ibl = globals::features::ibl;

	// t16 belongs only to the explicit extended-target consumer. Preserve the
	// original sixteen-slot binding/cleanup when no Mesh source target is installed.
	const UINT compositeResourceCount = RequiresSurfaceCompositionConsumer() ? 17u : 16u;
	// Deferred Composite
	{
		TracyD3D11Zone(globals::state->tracyCtx, "Deferred Composite");

		ID3D11ShaderResourceView* srvs[17]{
			specular.SRV,                                                                                    // t0  SpecularTexture
			albedo.SRV,                                                                                      // t1  AlbedoTexture
			normalRoughness.SRV,                                                                             // t2  NormalRoughnessTexture
			masks.SRV,                                                                                       // t3  MasksTexture
			dynamicCubemaps.loaded ? Util::GetCurrentSceneDepthSRV(false) : nullptr,                         // t4  DepthTexture (24/32-bit; HLSL type baked at compile via TERRAIN_BLENDING)
			dynamicCubemaps.loaded ? reflectance.SRV : nullptr,                                              // t5  ReflectanceTexture
			dynamicCubemaps.loaded ? dynamicCubemaps.envTexture->srv.get() : nullptr,                        // t6  EnvTexture
			dynamicCubemaps.loaded ? dynamicCubemaps.envReflectionsTexture->srv.get() : nullptr,             // t7  EnvReflectionsTexture
			dynamicCubemaps.loaded && skylighting.loaded ? skylighting.texProbeArray->srv.get() : nullptr,   // t8  SkylightingProbeArray
			masks2.SRV,                                                                                      // t9  Masks2Texture (vertexAO in .x)
			ssgi_ao,                                                                                         // t10 SsgiAoTexture
			ssgi_hq_spec ? nullptr : ssgi_y,                                                                 // t11 SsgiYTexture
			ssgi_hq_spec ? nullptr : ssgi_cocg,                                                              // t12 SsgiCoCgTexture
			ssgi_hq_spec ? ssgi_gi_spec : nullptr,                                                           // t13 SsgiSpecularTexture
			ibl.loaded ? ibl.envIBLTexture->srv.get() : nullptr,                                             // t14 EnvIBLTexture
			ibl.loaded ? ibl.skyIBLTexture->srv.get() : nullptr,                                             // t15 SkyIBLTexture
			compositeResourceCount == 17 ? GetSurfaceCompositionVertexAO() : nullptr,                        // t16 original native R16 inverse vertex AO
		};

		if (dynamicCubemaps.loaded)
			context->CSSetSamplers(0, 1, &linearSampler);

		context->CSSetShaderResources(0, compositeResourceCount, srvs);

		ID3D11UnorderedAccessView* uavs[3]{ main.UAV, normals.UAV, motionVectors.UAV };
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);

		auto shader = interior ? GetComputeMainCompositeInterior() : GetComputeMainComposite();
		context->CSSetShader(shader, nullptr, 0);

		{
			TracyD3D11Zone(globals::state->tracyCtx, "Deferred Composite - Dispatch");
			globals::profiler->BeginPass("DeferredComposite");
			context->Dispatch(dispatchCount.x, dispatchCount.y, 1);
			globals::profiler->EndPass();
		}
	}

	// Clear
	{
		ID3D11ShaderResourceView* views[17]{};
		context->CSSetShaderResources(0, compositeResourceCount, views);

		ID3D11UnorderedAccessView* uavs[3]{ nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);

		ID3D11Buffer* buffers[1] = { nullptr };
		context->CSSetConstantBuffers(12, 1, buffers);

		context->CSSetShader(nullptr, nullptr, 0);
	}

	if (dynamicCubemaps.loaded)
		dynamicCubemaps.PostDeferred();

	if (globals::features::effects11.loaded)
		globals::features::effects11.DrawVolumetricRays();

	// The particles themselves are drawn in the post processing pass, after the
	// scene's ambient occlusion and its fog have been composited: those read the
	// BACKGROUND geometry's depth, so particles that were in the colour buffer
	// before the composite inherit the background's occlusion contour and the
	// background's fog. What happens here is the capture of the viewport the scene
	// was rasterised with, which the post processing pass needs because it runs
	// with the viewport of whatever the engine did last.
	if (globals::features::gpuParticles.loaded)
		globals::features::gpuParticles.OnDeferredPassEnded();
}

void Deferred::EndDeferred()
{
	surfaceShadowReceiver.EndFrame();
	if (!globals::state->inWorld)
		return;

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	auto shadowState = globals::game::shadowState;
	auto& renderTargets = shadowState->GetRuntimeData().renderTargets;
	auto& stateUpdateFlags = shadowState->GetRuntimeData().stateUpdateFlags;

	// Do not render to our targets past this point
	for (uint i = 0; i < 4; i++) {
		renderTargets[i] = forwardRenderTargets[i];
	}

	for (uint i = 4; i < 8; i++) {
		renderTargets[i] = RE::RENDER_TARGET::kNONE;
	}

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	DeferredPasses();  // Perform deferred passes and composite forward buffers

	stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	deferredPass = false;

	ResetBlendStates();
}

void Deferred::OverrideBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	static std::once_flag setup;
	std::call_once(setup, [&]() {
		auto device = globals::d3d::device;

		for (int a = 0; a < 7; a++) {
			for (int b = 0; b < 2; b++) {
				for (int c = 0; c < 13; c++) {
					for (int d = 0; d < 2; d++) {
						forwardBlendStates[a][b][c][d] = blendStates->a[a][b][c][d];

						if (auto blendState = forwardBlendStates[a][b][c][d]) {
							D3D11_BLEND_DESC blendDesc;
							forwardBlendStates[a][b][c][d]->GetDesc(&blendDesc);

							blendDesc.IndependentBlendEnable = true;

							// Default to original blending method
							for (int i = 1; i < 8; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = blendDesc.RenderTarget[0].SrcBlend;
								blendDesc.RenderTarget[i].DestBlend = blendDesc.RenderTarget[0].DestBlend;
								blendDesc.RenderTarget[i].BlendOp = blendDesc.RenderTarget[0].BlendOp;
								blendDesc.RenderTarget[i].SrcBlendAlpha = blendDesc.RenderTarget[0].SrcBlendAlpha;
								blendDesc.RenderTarget[i].DestBlendAlpha = blendDesc.RenderTarget[0].DestBlendAlpha;
								blendDesc.RenderTarget[i].BlendOpAlpha = blendDesc.RenderTarget[0].BlendOpAlpha;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = blendDesc.RenderTarget[0].RenderTargetWriteMask;
							}

							// Normals and motion vectors must use alpha blending
							for (int i = 1; i < 3; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOp = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOpAlpha = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
							}

							DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, &deferredBlendStates[a][b][c][d]));
						} else {
							deferredBlendStates[a][b][c][d] = nullptr;
						}
					}
				}
			}
		}
	});

	// Set modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = deferredBlendStates[a][b][c][d];
				}
			}
		}
	}

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

void Deferred::ResetBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	// Restore modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = forwardBlendStates[a][b][c][d];
				}
			}
		}
	}

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

template <typename T>
void Deferred::SetShadowCascadeParameters(T& lightData, DirectionalShadowLightData& dd)
{
	const auto count = std::min(lightData.shadowmapDescriptors.size(), static_cast<uint32_t>(std::size(dd.ShadowProj)));
	for (uint32_t i = 0; i < count; i++) {
		auto proj = DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4*>(&lightData.shadowmapDescriptors[i].lightTransform));
		DirectX::XMStoreFloat4x4(&dd.ShadowProj[i], proj);

		DirectX::XMMATRIX invProj = DirectX::XMMatrixInverse(nullptr, proj);
		DirectX::XMStoreFloat4x4(&dd.InvShadowProj[i], invProj);
	}
}

bool Deferred::QueryShadowMatrices(uint32_t frame, ShadowMatrixSnapshot& result) const
{
	result = {};
	if (!globals::state || frame != globals::state->frameCount || shadowMatrixSnapshot.frame != frame ||
		!shadowMatrixSnapshot.sun || shadowMatrixSnapshot.cascadeCount != 2 || !globals::d3d::context || !directionalShadowLights ||
		!globals::game::smState || Util::IsInterior()) return false;
	auto* node = globals::game::smState->shadowSceneNode[0];
	if (!node || node->GetRuntimeData().sunShadowDirLight != shadowMatrixSnapshot.sun) return false;
	result = shadowMatrixSnapshot;
	return true;
}

void Deferred::CopyShadowLightData()
{
	shadowMatrixSnapshot = {};
	++shadowMatrixGeneration;
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "CopyShadowLightData");

	auto* shadowSceneNode = globals::game::smState->shadowSceneNode[0];
	if (!shadowSceneNode)
		return;

	auto* sunShadowLight = shadowSceneNode->GetRuntimeData().sunShadowDirLight;
	if (!sunShadowLight)
		return;

	DirectionalShadowLightData dd{};
	auto context = globals::d3d::context;

	auto& dirData = sunShadowLight->GetShadowDirectionalLightRuntimeData();
	dd.EndSplitDistances = { dirData.endSplitDistances[0], dirData.endSplitDistances[1] };
	dd.StartSplitDistances = { dirData.startSplitDistances[0], dirData.startSplitDistances[1] };

	SetShadowCascadeParameters(sunShadowLight->GetRuntimeData(), dd);

	D3D11_MAPPED_SUBRESOURCE mapped{};
	DX::ThrowIfFailed(context->Map(directionalShadowLights->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
	memcpy(mapped.pData, &dd, sizeof(DirectionalShadowLightData));
	context->Unmap(directionalShadowLights->resource.get(), 0);

	ID3D11ShaderResourceView* srv = directionalShadowLights->srv.get();
	context->PSSetShaderResources(98, 1, &srv);

	// The frame this directional shadow data was uploaded on. It is recorded by the
	// PRODUCER - the pass that writes the buffer - so it cannot be a consumer's
	// guess dressed up as one. The GPUParticles shadow diagnostic prints it next
	// to the frame it measured on, which is what tells "the data is stale" apart
	// from "the data is wrong" (docs/design/lighting-parameter-audit.md).
	if (globals::state) {
		directionalShadowLightFrame = globals::state->frameCount;
		shadowMatrixSnapshot = { dd, globals::state->frameCount,
			std::min(sunShadowLight->GetRuntimeData().shadowmapDescriptors.size(), 2u), shadowMatrixGeneration, sunShadowLight };
	}
}

void Deferred::ClearShaderCache()
{
	if (mainCompositeCS) {
		mainCompositeCS->Release();
		mainCompositeCS = nullptr;
	}
	if (mainCompositeInteriorCS) {
		mainCompositeInteriorCS->Release();
		mainCompositeInteriorCS = nullptr;
	}
	surfaceCompositionShadersReady = false;
	surfaceCompositionCompilationAttempted = false;
	surfaceDecalCacheInvalidated = true;
	// These kernels are a public-target consumer, even while SSS is unloaded.
	globals::features::subsurfaceScattering.InvalidateSurfaceCompositionShaders();
	// Preserve a type-correct consumer while an extended target is installed.
	// A failed recompile disables new source submissions, not the existing scene.
	if (!RequiresSurfaceCompositionConsumer()) {
		surfaceComposite = nullptr;
		surfaceCompositeInterior = nullptr;
	}
}

ID3D11ComputeShader* Deferred::GetComputeMainComposite()
{
	// A float4 target must never be consumed by the original UNORM declaration.
	// Its source-compatible shader remains retained across cache invalidation until
	// the pre-geometry preparation transaction can replace it safely.
	if (RequiresSurfaceCompositionConsumer())
		return surfaceComposite.get();
	if (!mainCompositeCS) {
		logger::debug("Compiling DeferredCompositeCS");
		mainCompositeCS = CompileDeferredComposite(false, false);
	}
	return mainCompositeCS;
}

ID3D11ComputeShader* Deferred::GetComputeMainCompositeInterior()
{
	if (RequiresSurfaceCompositionConsumer())
		return surfaceCompositeInterior.get();
	if (!mainCompositeInteriorCS) {
		logger::debug("Compiling DeferredCompositeCS INTERIOR");
		mainCompositeInteriorCS = CompileDeferredComposite(true, false);
	}
	return mainCompositeInteriorCS;
}

void Deferred::Hooks::Main_RenderShadowMaps::thunk()
{
	{
		GPUParticlesSunShadow::MainScope sunCaster;
		ParticleShadowRuntime::ProductionScope productionScope;
		ParticleShadowDiagnostics::WriteProducerScope writeScope(ParticleShadowDiagnostics::writeTrace, globals::state->frameCount);
		func();
	}
	globals::deferred->EarlyPrepasses();
};

void Deferred::Hooks::Main_RenderDepth::thunk(bool a1, bool a2)
{
	const auto& terrain = globals::features::terrainBlending;
	if (globals::shaderCache->IsEnabled() && !(terrain.loaded && terrain.settings.Enabled))
		globals::features::gpuParticles.OnSceneDepthPrepassBegin();
	func(a1, a2);
	// Terrain Blending owns its earlier callback, before its min(main, terrain)
	// publication. The call-site wrappers may chain in either installation order.
	if (globals::shaderCache->IsEnabled() && !(terrain.loaded && terrain.settings.Enabled))
		globals::features::gpuParticles.OnSceneDepthPrepassEnded();
}

void Deferred::Hooks::Main_RenderShadowmasks::thunk(bool a1)
{
	globals::state->BeginPerfEvent("Shadowmasks");
	globals::features::gpuParticles.PrepareMeshSceneShadowReceiver();
	auto& receiver = globals::deferred->GetSurfaceShadowReceiver();
	receiver.BeginShadowMasks(globals::d3d::context, globals::state->frameCount);
	struct Scope
	{
		DeferredSurfaceShadowReceiver::Tracker& receiver;
		~Scope()
		{
			receiver.EndShadowMasks(globals::d3d::context, globals::state->frameCount);
			globals::state->EndPerfEvent();
		}
	} scope{receiver};
	func(a1);
}

void Deferred::Hooks::Main_RenderWorld::thunk(bool a1)
{
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	state->inWorld = true;
	globals::features::gpuParticles.SyncSceneMeshEmissionTargets();
	struct SceneCaptureScope
	{
		SceneCaptureScope() { globals::features::gpuParticles.BeginSceneMeshCaptureWindow(false); }
		~SceneCaptureScope() { globals::features::gpuParticles.EndSceneMeshCaptureWindow(); }
	} sceneCaptureScope;
	func(a1);

	state->inWorld = false;
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
};

void Deferred::Hooks::Main_RenderWorld_Start::thunk(RE::BSBatchRenderer* This, uint32_t StartRange, uint32_t EndRanges, uint32_t RenderFlags, int GeometryGroup)
{
	if (globals::shaderCache->IsEnabled() && globals::state->inWorld) {
		// Here is where the first opaque objects start rendering
		globals::deferred->StartDeferred();
	}

	func(This, StartRange, EndRanges, RenderFlags, GeometryGroup);  // RenderBatches
};

void Deferred::Hooks::Main_RenderWorld_BlendedDecals::thunk(RE::BSShaderAccumulator* This, uint32_t RenderFlags)
{
	auto deferred = globals::deferred;

	if (globals::shaderCache->IsEnabled() && globals::state->inWorld) {
		auto& terrainBlending = globals::features::terrainBlending;
		// Defer terrain rendering until after everything else
		if (terrainBlending.loaded && terrainBlending.settings.Enabled) {
			terrainBlending.RenderTerrainBlendingPasses();
		}
	}

	// Mesh must populate the native surface BEFORE decals. Preserve the original
	// R16 AO role while the same native decal result is broadcast to both endpoints.
	if (deferred->deferredPass)
		globals::features::gpuParticles.DrawDeferredMeshSurfaces();
	bool decalWindow = false;
	RE::BSGraphics::RenderTargetData nativeAO{};
	std::string decalError;
	if (deferred->deferredPass && deferred->surfaceDecalBridge && deferred->GetSurfaceCompositionVertexAO()) {
		auto& target = globals::game::renderer->GetRuntimeData().renderTargets[MASKS2];
		nativeAO = deferred->surfaceCompositionResources.NativeAO(target, globals::d3d::device, globals::d3d::context);
		decalWindow = nativeAO.texture && nativeAO.RTV && nativeAO.SRV && deferred->surfaceDecalBridge->BeginDecals(decalError);
	}
	if (decalWindow) {
		NativeAOTargetScope targetScope(globals::game::renderer->GetRuntimeData().renderTargets[MASKS2], nativeAO);
		deferred->surfaceDecalWindow = true;
		struct DecalScope
		{
			Deferred& deferred;
			~DecalScope()
			{
				deferred.surfaceDecalWindow = false;
				std::string error;
				if (!deferred.surfaceDecalBridge->EndDecals(error) && !deferred.surfaceDecalFailureLogged) {
					logger::warn("[Deferred] Native decal source composition neutral: {}", error);
					deferred.surfaceDecalFailureLogged = true;
				}
			}
		} decalScope{*deferred};
		func(This, RenderFlags); // Exactly one original native decal submission.
	} else {
		if (!decalError.empty() && !deferred->surfaceDecalFailureLogged) {
			logger::warn("[Deferred] Native decal bridge unavailable: {}", decalError);
			deferred->surfaceDecalFailureLogged = true;
		}
		func(This, RenderFlags);
	}
	deferred->EndDeferred();

	// Copy depth from before water
	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;

	auto depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];

	context->CopyResource(depthCopy.texture, depth.texture);

	// After this point, water starts rendering
};

void Deferred::Hooks::BSCubeMapCamera_RenderCubemap::thunk(RE::NiAVObject* camera, int a2, bool a3, bool a4, bool a5)
{
	auto deferred = globals::deferred;
	auto state = globals::state;

	deferred->ReflectionsPrepasses();
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
	func(camera, a2, a3, a4, a5);
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
}

void Deferred::Hooks::Main_RenderFirstPersonView::thunk(bool a1, bool a2)
{
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	struct SceneCaptureScope
	{
		SceneCaptureScope() { globals::features::gpuParticles.BeginSceneMeshCaptureWindow(true); }
		~SceneCaptureScope() { globals::features::gpuParticles.EndSceneMeshCaptureWindow(); }
	} sceneCaptureScope;
	func(a1, a2);
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
}

void Deferred::Hooks::Renderer_ResetState::thunk(void* This)
{
	func(This);

	auto* const state = globals::state;
	auto* const context = globals::d3d::context;

	ID3D11Buffer* buffers[3] = { state->permutationCB->CB(), state->sharedDataCB->CB(), state->featureDataCB->CB() };
	context->PSSetConstantBuffers(4, 3, buffers);
	context->CSSetConstantBuffers(5, 2, buffers + 1);
}
