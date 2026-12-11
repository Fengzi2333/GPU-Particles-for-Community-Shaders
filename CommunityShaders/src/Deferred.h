#pragma once

#include <DirectXMath.h>
#include <memory>

#include "Buffer.h"
#include "DeferredSurfaceComposition.h"
#include "DeferredSurfaceShadowReceiver.h"
#include "RE/B/BSShadowDirectionalLight.h"
#include "Utils/VersionedRelocation.h"

#define ALBEDO RE::RENDER_TARGETS::kINDIRECT
#define SPECULAR RE::RENDER_TARGETS::kINDIRECT_DOWNSCALED
#define REFLECTANCE RE::RENDER_TARGETS::kRAWINDIRECT
#define NORMALROUGHNESS RE::RENDER_TARGETS::kRAWINDIRECT_DOWNSCALED
#define MASKS RE::RENDER_TARGETS::kRAWINDIRECT_PREVIOUS
#define MASKS2 RE::RENDER_TARGETS::kRAWINDIRECT_PREVIOUS_DOWNSCALED

namespace DeferredSurfaceDecalBridge
{
	class Resources;
	struct DrawProof;
}

class Deferred
{
public:
	/** @brief Gets the singleton instance. */
	static Deferred* GetSingleton()
	{
		static Deferred singleton;
		return &singleton;
	}

	struct alignas(16) DirectionalShadowLightData
	{
		float4x4 ShadowProj[2];
		float4x4 InvShadowProj[2];
		float2 EndSplitDistances;
		float2 StartSplitDistances;
	};
	STATIC_ASSERT_ALIGNAS_16(DirectionalShadowLightData);
	static_assert(sizeof(DirectionalShadowLightData) == 272);
	static_assert(offsetof(DirectionalShadowLightData, InvShadowProj) == 128);
	static_assert(offsetof(DirectionalShadowLightData, EndSplitDistances) == 256);
	static_assert(offsetof(DirectionalShadowLightData, StartSplitDistances) == 264);

	/** @brief Held CPU copy of exactly the two-cascade bytes successfully uploaded to t98. */
	struct ShadowMatrixSnapshot
	{
		DirectionalShadowLightData data{};
		uint32_t frame = 0, cascadeCount = 0;
		uint64_t generation = 0;
		const void* sun = nullptr;
	};
	/** @brief Render-thread query; rejects stale frame, absent/replaced sun, interior or failed producer. */
	bool QueryShadowMatrices(uint32_t frame, ShadowMatrixSnapshot& result) const;

	/** @brief Creates render targets, samplers, and the directional shadow structured buffer. */
	void SetupResources();

	/** @brief Prepares opt-in native surface composition before geometry, within the complete owner cap. */
	bool PrepareSurfaceComposition(uint64_t maximumOwnedBytes, const D3D11_VIEWPORT& surfaceViewport, std::string& error) noexcept;
	/** @brief Restores the original Masks2 target before geometry; old replacements retire asynchronously. */
	bool ReleaseSurfaceComposition(std::string& error) noexcept;
	/** @brief Reports the exact installed extended-target identity, independently of shader invalidation. */
	bool HasSurfaceCompositionTarget() const noexcept;
	/** @brief Active/retired target and decal ownership, independent of exact table identity; excludes idle consumer shader caches. */
	bool HasSurfaceCompositionOwnership() const noexcept;
	/** @brief Selects type/content-compatible consumers even when the exact submission lease was lost. */
	bool RequiresSurfaceCompositionConsumer() const noexcept;
	/** @brief True only when the target and current-generation composite shaders are prepared together. */
	bool SurfaceCompositionReady() const noexcept;
	/** @brief Complete additional target/retirement charge plus nominal opt-in composite shader objects. */
	uint64_t SurfaceCompositionAllocatedBytes() const noexcept;
	/** @brief Production evidence owner for native directional mask receivers; no background-mask inference. */
	DeferredSurfaceShadowReceiver::Tracker& GetSurfaceShadowReceiver() noexcept { return surfaceShadowReceiver; }
	/** @brief Publishes the exact original R16 AO for this frame, before Mesh replaces the endpoint output. */
	bool InitialiseSurfaceCompositionAO(std::string& error) noexcept;
	/** @brief Current-frame original native AO; null when initialization/identity is unavailable. */
	ID3D11ShaderResourceView* GetSurfaceCompositionVertexAO() const noexcept;
	/** @brief Cheap hook gate: native draws are duplicated only inside the explicit decal output window. */
	bool IsSurfaceDecalWindow() const noexcept { return surfaceDecalWindow; }
	/** @brief Mirrors a proved native decal result, never replacing or cancelling its original draw. */
	void MirrorSurfaceDecalDraw(ID3D11DeviceContext*, const DeferredSurfaceDecalBridge::DrawProof&, void (*draw)(void*), void* argument) noexcept;

	/** @brief Runs feature reflection prepasses with render targets unbound. */
	void ReflectionsPrepasses();

	/** @brief Runs early feature prepasses and uploads shadow light data after shadow map rendering. */
	void EarlyPrepasses();

	/** @brief Begins deferred rendering by binding GBuffer targets and overriding blend states. */
	void StartDeferred();

	/** @brief Replaces engine blend states with deferred-compatible variants for GBuffer output. */
	void OverrideBlendStates();

	/** @brief Restores original forward blend states after deferred pass completes. */
	void ResetBlendStates();

	/** @brief Dispatches the deferred composite compute shader and post-deferred feature passes. */
	void DeferredPasses();

	/** @brief Ends deferred rendering, restores forward targets, and triggers DeferredPasses. */
	void EndDeferred();

	/** @brief Runs feature prepasses between StartDeferred and geometry rendering. */
	void PrepassPasses();

	/** @brief Releases cached composite compute shaders, forcing recompilation on next use. */
	void ClearShaderCache();

	/**
	 * @brief Gets or compiles the exterior deferred composite compute shader.
	 * @return Cached or freshly compiled compute shader with feature-dependent defines.
	 */
	ID3D11ComputeShader* GetComputeMainComposite();

	/**
	 * @brief Gets or compiles the interior deferred composite compute shader.
	 * @return Cached or freshly compiled compute shader with INTERIOR and feature-dependent defines.
	 */
	ID3D11ComputeShader* GetComputeMainCompositeInterior();

	/**
	 * @brief Uploads directional shadow parameters from BSShadowDirectionalLight to the t98 structured buffer.
	 *
	 * Reads cascade splits and world-to-shadow projections. Called during EarlyPrepasses
	 * once shadow maps have been rendered.
	 */
	void CopyShadowLightData();

	ID3D11BlendState* deferredBlendStates[7][2][13][2];
	ID3D11BlendState* forwardBlendStates[7][2][13][2];

	RE::RENDER_TARGET forwardRenderTargets[4];

	ID3D11ComputeShader* mainCompositeCS = nullptr;
	ID3D11ComputeShader* mainCompositeInteriorCS = nullptr;

	// Directional shadow structured buffer (t98): cascade splits and projections.
	Buffer* directionalShadowLights = nullptr;

	/**
	 * @brief The frame the directional shadow data was last uploaded on, 0 if never.
	 * @details Recorded by the PRODUCER - CopyShadowLightData() - so it is the
	 * frame the buffer was written on and not a consumer's guess. The GPUParticles
	 * shadow diagnostic prints it so "the data is stale" can be told apart from
	 * "the data is wrong" (docs/design/lighting-parameter-audit.md).
	 */
	uint32_t directionalShadowLightFrame = 0;

	bool deferredPass = false;

	ID3D11SamplerState* linearSampler = nullptr;
	ID3D11SamplerState* pointSampler = nullptr;

private:
	Deferred();
	~Deferred();
	DeferredSurfaceComposition::Resources surfaceCompositionResources;
	DeferredSurfaceShadowReceiver::Tracker surfaceShadowReceiver;
	std::unique_ptr<DeferredSurfaceDecalBridge::Resources> surfaceDecalBridge;
	uint64_t surfaceTargetGeneration = 0, surfaceViewportGeneration = 0;
	D3D11_VIEWPORT surfacePreparedViewport{};
	uint32_t surfaceNativeAOFrame = UINT32_MAX;
	ID3D11ShaderResourceView* surfaceNativeAOView = nullptr; // Address token; matching owner holds the allocation.
	bool surfaceDecalWindow = false, surfaceDecalFailureLogged = false, surfaceDecalCacheInvalidated = false;
	winrt::com_ptr<ID3D11ComputeShader> surfaceComposite, surfaceCompositeInterior;
	bool surfaceCompositionShadersReady = false, surfaceCompositionCompilationAttempted = false;
	ShadowMatrixSnapshot shadowMatrixSnapshot;
	uint64_t shadowMatrixGeneration = 0;
	template <typename T>
	void SetShadowCascadeParameters(T& lightData, DirectionalShadowLightData& dd);

public:
	struct Hooks
	{
		struct Main_RenderShadowMaps
		{
			static void thunk();
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief Core z-prepass boundary, including builds without Terrain Blending. */
		struct Main_RenderDepth
		{
			static void thunk(bool a1, bool a2);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief Real native shadowmask scope, shared with frame annotations rather than a diagnostic detour. */
		struct Main_RenderShadowmasks
		{
			static void thunk(bool a1);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Main_RenderWorld
		{
			static void thunk(bool a1);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Main_RenderWorld_Start
		{
			static void thunk(RE::BSBatchRenderer* This, uint32_t StartRange, uint32_t EndRanges, uint32_t RenderFlags, int GeometryGroup);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Main_RenderWorld_BlendedDecals
		{
			static void thunk(RE::BSShaderAccumulator* This, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSCubeMapCamera_RenderCubemap
		{
			static void thunk(RE::NiAVObject* camera, int a2, bool a3, bool a4, bool a5);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Main_RenderFirstPersonView
		{
			static void thunk(bool a1, bool a2);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Renderer_ResetState
		{
			static void thunk(void* This);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief Installs all deferred rendering hooks into the game's vtables and call sites. */
		static void Install()
		{
			stl::write_vfunc<0x35, BSCubeMapCamera_RenderCubemap>(RE::VTABLE_BSCubeMapCamera[0]);

			stl::write_thunk_call<Main_RenderShadowMaps>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x2EC, 0x2EC, 0x30A));
			stl::write_thunk_call<Main_RenderDepth>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x395, 0x395, 0x3B3));

			stl::write_thunk_call<Main_RenderWorld>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x831, 0x841, 0x85E));
			stl::write_thunk_call<Main_RenderWorld_Start>(REL::RelocationID(99938, 106583).address() + REL::Relocate(0x8E, 0x84));
			stl::write_thunk_call<Main_RenderWorld_BlendedDecals>(REL::RelocationID(99938, 106583).address() + REL::Relocate(0x319, 0x308));

			stl::write_thunk_call<Main_RenderFirstPersonView>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x944, 0x954, 0x971));

			stl::detour_thunk<Main_RenderShadowmasks>(REL::RelocationID(100422, 107140));
			stl::detour_thunk<Renderer_ResetState>(REL::RelocationID(75570, 77371));

			logger::info("[Deferred] Installed hooks");
		}
	};
};
