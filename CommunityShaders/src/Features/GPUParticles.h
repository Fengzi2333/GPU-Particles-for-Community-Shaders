#pragma once

#include "Buffer.h"
#include "Feature.h"
#include "GPUParticlesDrawGate.h"
#include "GPUParticlesCross.h"
#include "GPUParticlesContactPipeline.h"
#include "GPUParticlesNativeInputs.h"
#include "GPUParticlesRibbon.h"
#include "GPUParticlesMeshConfig.h"
#include "GPUParticlesMeshLoader.h"
#include "GPUParticlesMeshEmission.h"
#include "GPUParticlesMeshSceneCapture.h"

struct GPUParticlesMeshMainRuntime;
namespace GPUParticlesMesh::Integration { class PointLedger; }
namespace GPUParticlesSunShadow { struct Runtime; }
#include "GPUParticlesFrameLifecycle.h"
#include "GPUParticlesAPI.h"
#include "GPUParticlesRuntimeKernel.h"
#include "GPUParticlesBinderCore.h"
#include "GPUParticlesBatching.h"
#include "GPUParticlesDepthCollision.h"
#include "GPUParticlesBufferHelpers.h"
#include "GPUParticlesMaterial.h"
#include "GPUParticlesVolumeRenderer.h"
#include "GPUParticlesTransmittance.h"
#include "GPUParticlesTransmittanceDiagnostic.h"
#include "GPUParticlesTransmittanceConsumer.h"
#include "ParticleLightingFrame.h"
#include "GPUParticlesLightProxy.h"
#include "OverlayFeature.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/**
 * @brief Four unsigned 32 bit values, mirroring HLSL's uint4.
 * @details The project has float2 / float3 / float4 (DirectX::SimpleMath) but no
 * unsigned counterpart, and two of the structures below need one: the emitter block's
 * render group bookkeeping and the render data's slot parameters. DirectXMath's
 * XMUINT4 is four uint32_t in a row - sixteen bytes, four byte aligned - which is
 * exactly what a StructuredBuffer element and a constant buffer row expect.
 */
using uint4 = DirectX::XMUINT4;

/**
 * @brief GPU driven particle system driven entirely by INI emitter definitions.
 *
 * Particle state lives in a single structured buffer that is simulated on the GPU
 * every frame (SimulateCS.hlsl) and drawn as instanced camera facing billboards
 * (RenderVS.hlsl / RenderPS.hlsl). Only the emitter parameters cross the CPU/GPU
 * boundary, so the slot count costs nothing on the CPU side.
 *
 * @note Frustum culling (CullCS.hlsl and the culled RenderVS variant) is deliberately
 *       disabled: the engine / Community Shaders already cull off screen particles, and
 *       enabling the pass again showed no benefit plus an unexplained profiler
 *       interaction, so the whole culled path is kept commented. See
 *       docs/design/culling-indirect.md section 20.16 before restoring it.
 *
 * Emitters are content rather than settings: each one is a file in
 * Data\SKSE\Plugins\GPUParticles\Emitters\*.ini, which keeps authoring them free of
 * any code change and independent of the Community Shaders settings file.
 */
struct GPUParticles : OverlayFeature
{
public:
	/**
	 * @brief Particle buffer capacity a fresh install starts from.
	 * @details 1048576 slots * 64 bytes = 64 MiB, which is cheap on a modern card and
	 * leaves plenty of headroom to stress test the culling path. The live value is user
	 * facing through Settings::ParticleCapacity, see GetParticleCapacity().
	 */
	static constexpr uint32_t kDefaultParticleCapacity = 1048576;
	/** @brief Lower bound of the particle buffer capacity; keeps the dispatch non zero. */
	static constexpr uint32_t kMinParticleCapacity = 1024;
	/** @brief Upper bound of the particle buffer capacity; 4194304 * 64 bytes = 256 MiB. */
	static constexpr uint32_t kMaxParticleCapacity = 4194304;
	/** Must match the [numthreads] declaration in SimulateCS.hlsl and CullCS.hlsl. */
	static constexpr uint32_t kThreadGroupSize = 64;
	/**
	 * @brief Must match the [numthreads] declaration in the sort shaders.
	 * @details The sort passes are separate from the simulation ones: the histogram and
	 * the scatter want a wide group so the atomics on the per bin counters spread out,
	 * and the scan pass is a single workgroup of exactly this many threads.
	 */
	static constexpr uint32_t kSortThreadGroupSize = 256;
	/**
	 * @brief Number of distance bins the counting sort uses.
	 * @details Must match GPUPARTICLES_SORT_BIN_COUNT in SortCommon.hlsli. 32768 bins
	 * resolve the distance to one part in 128, which is finer than a sprite is thick.
	 */
	static constexpr uint32_t kSortBinCount = 32768;
	/**
	 * @brief Hard ceiling on sorted VisiblePrimitive entries per render group.
	 * @details Matches GPUPARTICLES_MAX_SORT_PRIMITIVES in SortCommon.hlsli and keeps
	 * multi-primitive emitters (e.g. CrossBillboard per-plane expansion) bounded.
	 */
	static constexpr uint32_t kMaxSortPrimitives = 16777216u;
	/** @brief EmitterData::textureIndex value that means "draw the procedural sprite". */
	static constexpr uint32_t kNoTexture = 0xFFFFFFFFu;
	/**
	 * @brief Fall back for EmitterDefinition::maxSpawnPerFrame.
	 * @details 64 particles per frame is roughly 3840/s at 60 fps, which leaves the
	 * emitters that ship untouched while a frame spike (a stall, a load, a
	 * breakpoint) can no longer dump a whole quota into one frame. An emitter
	 * overrides it through its INI; see docs/particle-emission-pool.md section 5.4.
	 */
	static constexpr uint32_t kDefaultMaxSpawnPerFrame = 64;
	/**
	 * @brief Number of uints in the DrawInstancedIndirect argument block.
	 * @details VertexCountPerInstance, InstanceCount, StartVertexLocation and
	 * StartInstanceLocation, in that order.
	 */
	static constexpr uint32_t kDrawArgsCount = 4;
	/** @brief Index of InstanceCount inside the indirect argument block. */
	static constexpr uint32_t kInstanceCountIndex = 1;
	/**
	 * @brief Node picker limits: rows kept, and how deep the scan walks.
	 * @details A player skeleton plus its attachments is a few hundred nodes and the picker is
	 * a flat list, so both are capped: a scan that stopped at the cap says so in the panel
	 * instead of silently showing a prefix.
	 */
	static constexpr size_t kMaxScannedNodes = 600;
	static constexpr int kMaxScanDepth = 8;

	virtual inline std::string GetName() override { return "GPU Particles"; }
	virtual inline std::string GetShortName() override { return "GPUParticles"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kOther; }
	virtual bool IsCore() const override { return false; }

	/** @brief Returns a description and key feature list for the UI summary. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { "Adds a config-driven GPU particle system. Emitters are declared in INI files under Data\\SKSE\\Plugins\\GPUParticles\\Emitters, simulated on the GPU and drawn across Billboard, Cross-Billboard, Ribbon, Mesh, and Froxel Volume modes.",
			{ "Simulation and rendering run on the GPU",
				"Emitters are plain INI files, one per emitter",
				"Billboard, Cross-Billboard, Ribbon, Mesh, and Froxel Volume render modes",
				"Scene lighting, directional/local shadows, IBL, SSGI bounce, and transmittance shadows",
				"Procedural, point-cloud, and static/scene Mesh surface emission",
				"Depth occlusion, soft particles, depth sorting, and native surface collision",
				"Node attachment for weapons, actors, and world objects" } };
	}

	/** @brief Whether current enabled content needs production point-shadow snapshots. */
	bool NeedsPointShadows() const;
	/** @brief Existing non-Mesh demand owns shared shadow storage independently of Mesh. */
	bool NeedsLegacyPointShadows() const;
	/** @brief Admitted PBR demand before the current frame's Early update; no Frame Ready dependency. */
	bool NeedsMeshPointShadows() const;
	/** @brief Authorize real snapshot current/retired plus candidate Mesh bytes before GPU creation. */
	bool AdmitMeshPointShadowSnapshot(uint64_t residentBytes, uint64_t candidateBytes) noexcept;
	/** @brief Release old frozen refs; failed=true also forbids this frame's later Mesh point publication. */
	void InvalidateMeshPointShadowPublication(bool failed) noexcept;

	/**
	 * @brief Per emitter parameters uploaded to the GPU.
	 * @details Mirrors EmitterData in GPUParticles.hlsli. A float3 followed by a
	 * float packs into one 16 byte row on both sides, which is what the HLSL
	 * constant buffer packing rules produce.
	 */
	struct EmitterData
	{
		float3 position;     // emission origin, world space
		float radius;        // spawn sphere radius
		float3 direction;    // main emission direction, world space
		float spread;        // 0 = straight along direction, 1 = full hemisphere
		float3 gravity;      // constant world space acceleration
		float spawnRate;     // particles per second, time mode rate (see EmitCS.hlsl)
		float lifeMin;       // minimum lifetime in seconds
		float lifeMax;       // maximum lifetime in seconds
		float softness;      // depth fade distance in world units, 0 = hard edge
		float softenNearFade; // fade out anything nearer than this, 0 = disabled
		// Four point size curve, in world units, sampled at t = 0, 1/3, 2/3 and 1.
		// .x is the size curve stop; sizeKeys[0].y is the effective birth size jitter
		// range in [0.0, 0.99] (0.0 = disabled / fixed 1.0, 0.25 = default 0.75..1.25).
		// The float4 keeps every key on its own 16 byte constant buffer row.
		float4 sizeKeys[4];
		// Four point RGBA tint curve, sampled at the same four stops.
		float4 colorKeys[4];
		float2 speedMinMax;  // initial speed range, x = min, y = max
		uint maxParticles;   // per emitter quota: pool slots this emitter owns
		uint textureIndex;   // particle texture slot, kNoTexture = procedural sprite
		// Appended by the emission and pool rework, see
		// docs/particle-emission-pool.md section 3.1. Appending rather than
		// reordering keeps every offset asserted below valid, and both the HLSL
		// constant buffer packing rules and this struct's natural layout place
		// these fields on the same offsets, which is what the asserts lock down.
		float3 prevPosition;     // previous frame's emission origin, world space
		float spawnRateDistance; // distance mode: particles per world unit travelled
		uint slotBase;           // first pool slot this emitter owns (hard partition)
		uint maxSpawnPerFrame;   // hard cap on the particles spawned in a single frame
		uint spawnCount;         // particles EmitCS.hlsl should spawn this frame
		uint emitterIndex;       // index into the per emitter freelist heads
		// Shape block, appended for the data driven emitter shape work. Offsets are
		// asserted below; GPUParticles.hlsli mirrors this order field for field.
		float3 halfExtents;  // Box half extents in the emitter's local frame
		float shapeHeight;   // Cone / Cylinder height along +Z
		float3 shapeScale;   // local scale applied to point cloud entries
		float shapeJitter;   // volume jitter radius around point cloud entries
		uint shapeType;      // ShapeType numeric value
		uint shapeMode;      // kShapeModeVolume / Surface / Sequential bits
		float surfaceBias;   // surface probability when both mode bits are set
		uint pointCount;     // point cloud entries; 0 means fall back to a sphere
		// Render group bookkeeping, appended last so every offset asserted below
		// stays valid. x is the first entry this emitter owns inside its render
		// group's sorted list; the sort passes offset their array accesses with it,
		// which is what lets several emitters share one histogram and one set of
		// per bin counters, and therefore lets a whole group be sorted as one list.
		uint4 groupParams;
	};
	STATIC_ASSERT_ALIGNAS_16(EmitterData);
	// That macro only checks the total size, while the shader cares about the
	// offsets, so pin those too. GPUParticles.hlsli packs every float4 onto its
	// own 16 byte constant buffer row; a field that is inserted, removed or
	// reordered without mirroring the change in the HLSL struct fails here
	// instead of silently shifting every value the shader reads.
	static_assert(offsetof(EmitterData, sizeKeys) == 64, "sizeKeys must sit at offset 64, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, colorKeys) == 128, "colorKeys must sit at offset 128, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, speedMinMax) == 192, "speedMinMax must sit at offset 192, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, textureIndex) == 204, "textureIndex must sit at offset 204, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, prevPosition) == 208, "prevPosition must sit at offset 208, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, slotBase) == 224, "slotBase must sit at offset 224, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, spawnCount) == 232, "spawnCount must sit at offset 232, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, emitterIndex) == 236, "emitterIndex must sit at offset 236, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, halfExtents) == 240, "halfExtents must sit at offset 240, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, shapeHeight) == 252, "shapeHeight must sit at offset 252, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, shapeScale) == 256, "shapeScale must sit at offset 256, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, shapeJitter) == 268, "shapeJitter must sit at offset 268, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, shapeType) == 272, "shapeType must sit at offset 272, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, shapeMode) == 276, "shapeMode must sit at offset 276, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, surfaceBias) == 280, "surfaceBias must sit at offset 280, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, pointCount) == 284, "pointCount must sit at offset 284, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterData, groupParams) == 288, "groupParams must sit at offset 288, see GPUParticles.hlsli");
	static_assert(sizeof(EmitterData) == 304, "EmitterData must stay 304 bytes, see GPUParticles.hlsli");

	/**
	 * @brief Per emitter data the render path reads, one entry per emitter.
	 * @details Mirrors EmitterRenderData in GPUParticles.hlsli. The render path
	 * draws several emitters in one call, so the vertex and the pixel shader can no
	 * longer read a per emitter constant buffer: they look the emitter up here by
	 * the particle's emitterIndex instead.
	 *
	 * Every member is a float4 or a uint4 on purpose. A float3 would be twelve
	 * bytes in a structured buffer and sixteen in a constant buffer, and the two
	 * would silently disagree; with only sixteen byte members this struct has the
	 * same layout either way, which is what keeps it verifiable.
	 */
	struct EmitterRenderData
	{
		float4 sizeKeys[4];  // four point size curve, in world units
		float4 colorKeys[4]; // four point RGBA tint curve
		float4 position;     // emission origin, world space
		float4 softParams;   // x = softness, y = softenNearFade
		uint4 slotParams;    // x = sprite index in the texture array (the slice the shader samples), y = emitter index, z = pool slot base, w = quota
		float4 uvScale;      // x, y = the sprite's size relative to the texture array slice
		/**
		 * @brief The lighting of this emitter, read by the pixel shader.
		 * @details x = the lit amount (0 = the sprite is self lit, which is what the
		 * feature did before the scene lighting existed; 1 = the scene's lighting is the
		 * only thing that decides the colour). y = the shadow strength (0 = the shadow
		 * map is not read at all, 1 = the shadow is taken at full strength). z/w are reserved.
		 * The lit amount is [Appearance] Lit; emission is resolved once into materialEmission.
		 * Shadow strength is decided per frame from the published volumetric shadow input.
		 */
		float4 lightParams;
		float4 materialBaseOpacity;      // offset 208: linear RGB, opacity constant
		float4 materialEmission;         // offset 224: linear RGB, emission strength
		float4 materialParams;           // offset 240: reference tau, numeric source flags (bits 0..5), additivity [0..1], reserved
		uint4 materialTextureIndices;    // offset 256: base, opacity, optical depth, emission
	};
	STATIC_ASSERT_ALIGNAS_16(EmitterRenderData);
	static_assert(offsetof(EmitterRenderData, sizeKeys) == 0, "sizeKeys must sit at offset 0, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterRenderData, colorKeys) == 64, "colorKeys must sit at offset 64, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterRenderData, position) == 128, "position must sit at offset 128, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterRenderData, softParams) == 144, "softParams must sit at offset 144, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterRenderData, slotParams) == 160, "slotParams must sit at offset 160, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterRenderData, uvScale) == 176, "uvScale must sit at offset 176, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterRenderData, lightParams) == 192, "lightParams must sit at offset 192, see GPUParticles.hlsli");
	static_assert(offsetof(EmitterRenderData, materialBaseOpacity) == 208);
	static_assert(offsetof(EmitterRenderData, materialEmission) == 224);
	static_assert(offsetof(EmitterRenderData, materialParams) == 240);
	static_assert(offsetof(EmitterRenderData, materialTextureIndices) == 256);
	static_assert(sizeof(EmitterRenderData) == 272, "EmitterRenderData must stay 272 bytes, see GPUParticles.hlsli");

	/**
	 * @brief Per particle state written by the simulation and read by the renderer.
	 * @details Mirrors ParticleData in GPUParticles.hlsli. Structured buffers use the
	 * tight HLSL layout, so a bare float3 occupies 12 bytes here.
	 */
	struct ParticleData
	{
		float3 position;
		float life;
		float3 velocity;
		float maxLife;
		float size;
		float3 color;
		uint emitterIndex;
		float3 padding;
	};
	STATIC_ASSERT_ALIGNAS_16(ParticleData);

	static constexpr uint32_t kDefaultDynamicSuperblocks = 256u;
	static constexpr uint32_t kDefaultDynamicCrossSuperblocks = 16u;
	static constexpr uint32_t kDefaultDynamicMeshSuperblocks = 4u;
	static constexpr uint32_t kMaxDynamicInstances = 256u;

	struct alignas(16) ClearSlabData
	{
		uint32_t slotBase = 0;
		uint32_t quota = 0;
		uint32_t deadCountIndex = 0;
		uint32_t resetDeadCount = 0;
	};
	static_assert(sizeof(ClearSlabData) == 16);

	struct alignas(16) EmitBatchedCBData
	{
		uint32_t totalSpawns = 0;
		uint32_t prefixCount = 0;
		uint32_t frameIndex = 0;
		float deltaTime = 0.0f;
	};
	static_assert(sizeof(EmitBatchedCBData) == 16);

	using SimulateBatchedCBData = GPUParticlesBatch::SimulateBatchedCBData;

	/** @brief Per frame constants. Mirrors the PerFrameCB block in SimulateCS.hlsl. */
	struct PerFrameData
	{
		float2 deltaTimeAndTime;
		uint frameIndex;
		uint padding0;
		/**
		 * @brief Absolute world space position of the camera this frame's draw subtracts.
		 * @details The consumers (RenderVS.hlsl, CullCS.hlsl) subtract it from a
		 * particle's absolute world position to reach the camera relative space
		 * CameraView / CameraViewProj consume (section 4.2). It is normally filled from
		 * Util::GetEyePosition() (== shadowState->posAdjust.getEye(), the camera the
		 * engine is rendering with) rather than from the Globals::game::frameBufferCached
		 * snapshot or shader register(b12): the per frame cache is captured by the
		 * Map/Unmap hook and can still hold whichever pass uploaded the engine's per
		 * frame buffer last, and register(b12) is not guaranteed bound at the vertex
		 * stage, so either one pointing at the wrong camera used to drag particles along
		 * with the camera in third person and TFC. Which of those three sources actually
		 * lands here is selectable per frame while the panel's Camera Origin probe is
		 * set (Settings::CameraOriginProbe, docs/particle-emission-pool.md section 17);
		 * the probe is the only thing that changes it away from the shipping eye. Only
		 * xyz are read, w stays 0.
		 */
		float4 cameraPosAdjust;
		/**
		 * @brief Draw time probe position, projected instead of the particle's own by the two
		 *        injection modes of DebugProjectionMode. Zero, and unread, when the probe is off.
		 * @details Uploaded after the emission and simulation passes have run, and read only by
		 * RenderVS.hlsl, so it cannot reach the particle buffer: the panel's ParticlePos readout
		 * stays exactly what the simulation produced, which is what makes the comparison against
		 * "where it draws" meaningful (docs/particle-emission-pool.md section 17). The four
		 * shaders that mirror this block keep it in step; only the vertex shader reads it.
		 */
		float4 debugParticlePos;
		/**
		 * @brief View rotation this draw projects with, copied verbatim from the engine's live
		 *        per frame buffer.
		 * @details Self contained on purpose (docs/issues/camera-space-saga.md section 39.11): the
		 * block carries what the engine is using right now, so the particle projection cannot
		 * depend on what register(b12) happens to hold when the draw runs, and nothing here is
		 * derived. The previous round derived two of its sources - inverting a matrix that already
		 * is an inverse, and rebuilding the projection from the wrong frustum fields - and both
		 * were indistinguishable from a wrong camera.
		 */
		float4x4 cameraView;
		/** @brief Projection this draw projects with; see cameraView. */
		float4x4 cameraProj;
		/**
		 * @brief The engine's own pre-multiplied view-projection, copied verbatim.
		 * @details Uploaded so the shader can project through one matrix instead of two
		 * (GPUParticles::kPerFrameFlagTerrainViewProj) - that is what the terrain geometry draw
		 * does - and so RenderPS.hlsl's fog probe reads ours instead of register(b12). The
		 * diagnostic also prints it next to the product of the two matrices above, which is what
		 * says whether a difference lives in the pair or in the multiply.
		 */
		float4x4 cameraViewProj;
		/**
		 * @brief Inverse of cameraView, copied verbatim from the engine's buffer.
		 * @details The shipping path consumes it as well as the DebugProjectionMode::InverseViewFirst
		 * probe: the quad is expanded in view space, so the pixel's own world position - and with it
		 * the spherical normal the sprite is lit with - is the view space offset turned back into
		 * world space with this matrix. It is uploaded because the whole point of this block is that
		 * the particle path reads no shared register: a probe that silently needed b12 again would
		 * reintroduce the dependency the block exists to remove.
		 */
		float4x4 cameraViewInverse;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrameData);
	// Pin the offsets the four shaders that mirror this block depend on. The HLSL copies split
	// this struct into two cbuffers (one per register), so an inserted field silently shifts
	// every matrix the vertex shader reads - which is the one failure mode this block cannot
	// afford now that it carries the projection itself.
	static_assert(offsetof(PerFrameData, cameraPosAdjust) == 16, "cameraPosAdjust must stay at offset 16");
	static_assert(offsetof(PerFrameData, debugParticlePos) == 32, "debugParticlePos must stay at offset 32");
	static_assert(offsetof(PerFrameData, cameraView) == 48, "cameraView must stay at offset 48, see GPUParticles.hlsli");
	static_assert(offsetof(PerFrameData, cameraProj) == 112, "cameraProj must stay at offset 112, see GPUParticles.hlsli");
	static_assert(offsetof(PerFrameData, cameraViewProj) == 176, "cameraViewProj must stay at offset 176, see GPUParticles.hlsli");
	static_assert(offsetof(PerFrameData, cameraViewInverse) == 240, "cameraViewInverse must stay at offset 240, see GPUParticles.hlsli");
	static_assert(sizeof(PerFrameData) == 304, "PerFrameData must stay 304 bytes, see GPUParticles.hlsli");
	/**
	 * @brief Bit inside PerFrameData::padding0 that makes the vertex shader project with the single
	 *        pre-multiplied cameraViewProj instead of the cameraView / cameraProj pair.
	 * @details Bit 0 is the soft particle UV probe and bits 1-4 are the projection probe, so the
	 * selector rides in bit 5 of the same spare dword the other two use - see
	 * GPUParticles::MatrixSource. Read by RenderVS.hlsl alone.
	 */
	static constexpr uint32_t kPerFrameFlagTerrainViewProj = 1u << 5;

	/** @brief Effective compositing mode; Alpha, Premultiplied and Premult are INI aliases. */
	enum class BlendMode
	{
		/** Premultiplied source + dst; order independent. */
		Additive,
		/** Premultiplied source + dst * (1 - src.a); sorted back to front. */
		Alpha,
		/** Mesh-only opt-in: nearest-surface depth and full opaque coverage. */
		Opaque
	};

	/**
	 * @brief Whether scene geometry occludes this emitter, from [Emitter] DepthTest.
	 * @details The occlusion pass is the hardware depth test against the main depth buffer,
	 * not a pixel shader discard, so this is each emitter's door into that state:
	 *
	 *   Inherit  follow Settings::DepthOcclusion, the panel's master toggle. An INI that
	 *            says nothing lands here, which is what keeps the master toggle meaningful.
	 *   On       occlude even when the master toggle is off.
	 *   Off      never occlude, even when the master toggle is on: a light shaft, a glow, or
	 *            any marker that is meant to be seen through geometry.
	 *
	 * An unrecognised value is reported at load time and read as Inherit, the same rule
	 * BlendMode and RenderMode follow. See docs/particle-emission-pool.md section 16.3.
	 */
	enum class DepthTest
	{
		Inherit,
		On,
		Off
	};

	/**
	 * @brief Comparison the occlusion depth state is built with.
	 * @details TEMPORARY PROBE (docs/particle-emission-pool.md section 16.4). The main depth
	 * buffer is a non reversed Z buffer, so LESS_EQUAL is the derived value - the comparison
	 * the depth texture is linearized for in SharedData::GetScreenDepth. The opposite reading
	 * is kept only so one game session can settle it by observation, because a comparison
	 * pointing the wrong way makes whole emitters disappear rather than look subtly wrong.
	 */
	enum class DepthFunc
	{
		/** D3D11_COMPARISON_LESS_EQUAL: nearer geometry stores the smaller depth. */
		LessEqual,
		/** D3D11_COMPARISON_GREATER_EQUAL: the probe for the opposite reading. */
		GreaterEqual
	};

	/**
	 * @brief The emitters that are drawn together, in one call.
	 * @details All Alpha emitters with the same effective depth state share one
	 * histogram and one list, regardless of the INI spelling or geometry shape.
	 * Additive Mesh uses the same draw description for a single unsorted emitter.
	 * Opaque Mesh uses its native surface path and is never part of these groups.
	 */
	struct RenderGroup
	{
		/** Whether the group's draw tests against the scene depth buffer. */
		bool occlude = false;
		/** The emitters of the group, by index into the emitters vector. */
		std::vector<uint32_t> emitters;
		/** Unified batched sort spans (static non-Ribbon + dynamic instances). */
		std::vector<GPUParticlesBatch::SortWorkSpan> batchedSpans;
		struct DynamicRibbonSpan { uint32_t dense = 0, entryStart = 0, entries = 0, globalInstanceId = 0; };
		std::vector<DynamicRibbonSpan> dynamicRibbonSpans;
		/** Total number of entries the group's sort has to cover. */
		uint32_t totalEntries = 0;
		uint32_t planeBudget = 1;
		uint64_t effectivePlanes = 0;
		bool hasCross = false;
		bool hasRibbon = false;
		bool hasMesh = false;
		bool hasDynamic = false;
		uint64_t meshTriangles = 0;
	};

	/** @brief Which screen position the soft particle fade samples the scene depth with. */
	enum class SoftParticleUV
	{
		/**
		 * @brief The rasterizer's own positionCS.xy, i.e. the depth texel coordinate.
		 * @details The derived path: the pass sets a full screen viewport on the main render
		 * target, so the coordinate the pixel shader receives is the one the depth texture is
		 * laid out in, with no NDC -> UV -> dynamic resolution chain in between.
		 */
		PositionCS,
		/**
		 * @brief The vertex shader's FrameBuffer::ViewToUV screen UV.
		 * @details TEMPORARY PROBE: this chain shipped wrong (PLAN.md section 31.9 #1: Softness
		 * barely moved the result and a bright spot shaped like the player showed up in the
		 * middle of a particle cluster). Kept only so one game session can compare the two.
		 */
		ViewToUV
	};

	/**
	 * @brief How RenderVS.hlsl turns a particle's absolute world position into the view
	 *        position it projects: the shipping path plus four probes.
	 * @details TEMPORARY PROBE (docs/particle-emission-pool.md section 17). The whole
	 * conversion is one line in the vertex shader, and its four possible faults - a wrong
	 * camera position, a subtraction that points the wrong way, a matrix that already
	 * carries the translation, and a particle buffer that holds something else entirely -
	 * all look identical from the outside, because every one of them ends in a cloud that
	 * moves with the camera. Selecting one mode per frame separates them in a single game
	 * session: the injected position (Settings::InjectX/Y/Z) travels in the per frame block,
	 * never in the particle buffer, so the simulation's own output is left intact and the
	 * panel can put "what the simulation produced" and "what gets drawn" side by side.
	 */
	enum class DebugProjectionMode
	{
		/** The shipping path: viewPos = WorldToView(particle.position - cameraPosAdjust). */
		Off,
		/**
		 * @brief Inject: project the entered position as an absolute world position.
		 * @details Answers "is the data wrong?": a cloud that still orbits with the camera
		 * while a fixed world position is projected is not a data problem.
		 */
		AbsolutePosition,
		/**
		 * @brief Inject: project the entered position as an already camera relative offset.
		 * @details The probe for "CameraView consumes the absolute position and subtracts
		 * the camera itself". Entering (0, 0, 500) parks the cloud 500 units in front of
		 * the camera wherever the camera is; entering (0, 0, 0) puts it on the eye.
		 */
		CameraRelativeOffset,
		/** Probe: no subtraction at all, i.e. the absolute position goes straight in. */
		NoCameraSubtract,
		/** Probe: the subtraction points the other way (camera - position). */
		CameraMinusWorld,
		/**
		 * @brief Probe: keep the subtraction but drop the CameraView rotation.
		 * @details The camera relative position is projected as if it were already view
		 * space, so the rotation is the only thing removed from the shipping expression.
		 * The reading is what a rotation can and cannot cause: a cloud that stops
		 * swinging with the camera has a rotation problem, one that keeps swinging (or
		 * collapses to a point / leaves the screen, because the position is no longer in
		 * the space CameraProj expects) does not.
		 */
		NoViewRotation,
		/**
		 * @brief Probe: apply the CameraView rotation a second time.
		 * @details The other half of the same question the mode above asks. If the
		 * shipping expression is already short one transform the frame looks wrong with
		 * one rotation and right with two. Both variants are deliberately crude: a
		 * matrix that carries a translation is NOT undone by applying it twice, so this
		 * is a yes/no, not a correction.
		 */
		ViewTwice,
		/**
		 * @brief Probe: apply CameraViewInverse (register b12, c28) before the shipping chain.
		 * @details The "the missing step is an unproject" candidate, made executable rather
		 * than argued: whatever CameraViewInverse does to the position is visible in the
		 * same frame, next to the shipping draw, at the same viewpoint.
		 */
		InverseViewFirst,
		/**
		 * @brief Probe: keep the camera facing quad but shrink it to a dot per particle.
		 * @details Answers "is the visible mass where the particle centres are?". The quad
		 * is kept (a zero sized triangle rasterises nothing at all, which would show empty
		 * sky instead of the centres) and only its extent is reduced, so the cloud becomes
		 * a sparse set of dots at the exact projected positions. A cloud whose centre of
		 * mass is NOT the dots' position is displaced by its sprite extent, not by its
		 * projection.
		 */
		NoBillboard,
		/**
		 * @brief Probe: expand the quad along the world axes instead of the view axes.
		 * @details The sprite stops facing the camera and its corners are displaced before
		 * the camera transform. Same question as the mode above, asked from the other side:
		 * if the offsets that make up the sprite's size are what moves the cloud, this
		 * changes the result; if the cloud only ever moves with the camera, they are not.
		 */
		WorldAxisBillboard,
		/**
		 * @brief Probe: pin every particle of the emitter onto the emission source itself.
		 * @details Uses emitter.position (the same absolute world point EmitCS.hlsl
		 * spawns from, re-published before every draw), so the whole cloud is asked to
		 * draw at one known world point. If that point does not land on the emitter in
		 * the world, the projection is wrong for a position that cannot itself be wrong.
		 */
		EmitterCentre,
		/**
		 * @brief Probe: swap the LATERAL rows and columns of the uploaded view matrix.
		 * @details The measured pixel and the measured depth of one fragment pinned the fault down
		 * to a specific place (docs/issues/camera-space-saga.md section 39.14): the depth came out
		 * bit exact while the lateral direction was rotated by a frame dependent angle, which is
		 * only possible if the matrix's z row is right and its two lateral rows are not the rows of
		 * the same rotation. A row/column packing disagreement between what the CPU writes into
		 * GPUParticles_CameraView and how HLSL reads it looks exactly like that, because the z row
		 * survives a partial permutation while the lateral ones do not.
		 *
		 * This mode applies the swap in the shader rather than on the CPU so the same frame can be
		 * compared against the unswapped path - the point is to prove or kill the hypothesis in one
		 * reading, not to guess which side is wrong.
		 */
		TransposeLateral
	};

	/**
	 * @brief Which camera position RenderVS.hlsl subtracts from a particle's absolute world
	 *        position: the shipping source plus the two candidates it replaced.
	 * @details TEMPORARY PROBE (docs/particle-emission-pool.md section 17). Section 28 chose
	 * Util::GetEyePosition() over Globals::game::frameBufferCached.GetCameraPosAdjust() because
	 * the per frame cache is filled by the Map/Unmap hook and can still hold whichever pass
	 * uploaded the engine's per frame buffer last. Both are per frame values derived from the
	 * camera, and a cloud displaced by their difference moves with the camera while the terrain
	 * (which uses register b12) does not - which is the reported symptom. Selecting the source
	 * per frame turns "which of these three is the right one" into a side by side comparison
	 * in one session instead of three rebuilds.
	 */
	enum class CameraOriginSource
	{
		/** Util::GetEyePosition(): shadowState->posAdjust.getEye(), the shipping source. */
		Eye,
		/**
		 * @brief Globals::game::frameBufferCached.GetCameraPosAdjust(): the CPU snapshot of the
		 *        engine's per frame block, i.e. the register(b12) CameraPosAdjust the engine's
		 *        own passes read.
		 * @details The value section 27 shipped first and section 28 replaced. Because it is
		 * read straight out of the cache this costs nothing per frame - unlike the true
		 * register(b12) readback in the log line, which stalls the pipeline and therefore only
		 * runs on diagnostic frames.
		 */
		EngineFrameBuffer,
		/**
		 * @brief RE::Main::WorldRootCamera()->world.translate: the camera object's own
		 *        translation column, independent of both constant buffers.
		 * @details The third opinion in the DIAG line, and the one source that cannot be a
		 * buffer snapshot of any kind.
		 */
		CameraObject
	};

	/**
	 * @brief Which expression the vertex shader projects a particle with; see PerFrameData.
	 * @details TEMPORARY PROBE (docs/issues/camera-space-saga.md section 39.11). Two rounds of
	 * derivation are behind this enum, and both were wrong, so the rule now is that nothing is
	 * derived at all: the matrices are copied live out of the engine's per frame buffer, and this
	 * switch only chooses which of the two expressions in that block the shader evaluates -
	 * `mul(cameraProj, mul(cameraView, p))` against the engine's own `mul(cameraViewProj, p)`.
	 *
	 * What the first round got wrong, kept here so it is not repeated: it sourced the matrices from
	 * the Map/Unmap *snapshot* rather than the live buffer, it inverted `CameraProjUnjitteredInverse`
	 * even though that value already *is* an inverse (its diagonal is the reciprocal of the
	 * projection's), and it rebuilt a projection from `fRight - fLeft` / `fTop - fBottom`, which are
	 * not the aspect ratio and the field of view. All three produced a wrong projection that looked
	 * exactly like a wrong camera, and the first of them silently degenerated so that nothing could
	 * be drawn at all.
	 */
	enum class MatrixSource
	{
		/**
		 * @brief The live engine block's `cameraView` and `cameraProj`, multiplied in the shader.
		 * @details The reference: two matrices as the engine stored them, no inverse, no rebuild, no
		 * normalisation, and read at draw time rather than from a snapshot.
		 */
		CachedPair,
		/**
		 * @brief The live engine block's `cameraViewProj`, i.e. the one matrix the terrain uses.
		 * @details The engine pre-multiplied it, so this isolates "the pair or its source is wrong"
		 * from "multiplying the pair in the shader is wrong" - see
		 * GPUParticles::kPerFrameFlagTerrainViewProj.
		 */
		TerrainViewProj
	};

	/**
	 * @brief Where a node attachment looks its NiAVObject up.
	 * @details The engine's own particle systems (the "B class" pipeline) are child nodes of an
	 * object, so their emitter origin follows that node's world transform for free. This is the
	 * same idea implemented per frame from the node instead of from the parent chain the engine
	 * walks, and the four sources are the roots reachable without a picker of our own. Camera
	 * exists as the control case: a cloud that is glued to a world object but slides when only
	 * the camera rotates is a projection problem, while a cloud glued to the camera itself is
	 * behaving exactly as asked.
	 */
	enum class NodeSource
	{
		Player,          ///< The player character's 3D root: skeleton, weapons, attached objects.
		CrosshairTarget, ///< Whatever the crosshair pick sits on this frame.
		ConsoleSelected, ///< The reference selected in the console (its 3D root).
		Camera,          ///< The world root camera itself; the "is this camera space" control.
		Count
	};

	/**
	 * @brief Which point of an attached node the emitter spawns from.
	 * @details A node's pivot is not necessarily the visual object: a furniture root such as
	 * EnchantingWorkStation sits at the use point on the floor, while its mesh reaches up to the
	 * tabletop. NodeOrigin is the engine's own parent/child semantics; BoundsCentre is the centre
	 * of the node's world bounding sphere, which is what "attach to the visible object" means.
	 * Both are logged next to the reference's own position, so the three can be compared without
	 * trusting anything this feature uploads.
	 */
	enum class AttachAnchor
	{
		NodeOrigin,   ///< world.translate, the pivot (matches how an engine child node behaves)
		BoundsCentre, ///< worldBound.center, the visual middle of the node's geometry
		Count
	};

	/**
	 * @brief One emitter -> engine node attachment, in the form the settings file keeps.
	 * @details Only *how to find* the node is stored, never the node itself: a pointer cannot
	 * be serialized and the source reference may not exist next session (a crosshair target is
	 * gone as soon as the player looks away), so an attachment that cannot be resolved says so
	 * in the panel instead of silently pointing at nothing.
	 */
	struct NodeAttachmentSpec
	{
		/** @brief Key: the EmitterDefinition::fileName this attachment belongs to. */
		std::string emitterFile;
		/** @brief NodeSource as an int, for the scalar-oriented settings file. */
		int source = static_cast<int>(NodeSource::ConsoleSelected);
		/** @brief Child indices from the source root to the node; robust against unnamed nodes. */
		std::vector<uint32_t> path;
		/** @brief Human readable label, e.g. "console: StoneWall (NiNode)", display only. */
		std::string label;
		/** @brief Rotate the emission direction by the node's world rotation. */
		bool rotateDirection = false;
		/** @brief AttachAnchor as an int: which point of the node the emitter spawns from. */
		int anchor = static_cast<int>(AttachAnchor::NodeOrigin);
	};

	/** @brief One row of the node picker, built by ScanNodesForGui(). */
	struct ScannedNode
	{
		std::string label;
		std::string name;
		std::string type;
		std::vector<uint32_t> path;
		float3 worldPosition = float3(0.0f, 0.0f, 0.0f);
		int depth = 0;
	};

	/**
	 * @brief Where a particle is spawned from, from [Shape] Type.
	 * @details A data driven list rather than a closed enum in the parser: the numeric
	 * value is what EmitCS.hlsl switches on, and the INI names are resolved through one
	 * table (kShapeKinds), so adding a shape never touches the [Shape] parser itself.
	 * Mesh is reserved: its value exists so a future importer can claim it, but no
	 * sampler implements it yet.
	 */
	enum class ShapeType : uint32_t
	{
		Sphere = 0,
		Box = 1,
		Cone = 2,
		Cylinder = 3,
		PointCloud = 4,
		Mesh = 5
	};

	/** @brief Shape sampling mode bit: sample inside the shape's volume. */
	static constexpr uint32_t kShapeModeVolume = 1u;
	/** @brief Shape sampling mode bit: sample on the shape's surface. */
	static constexpr uint32_t kShapeModeSurface = 2u;
	/**
	 * @brief Shape sampling mode bit: walk point cloud entries by spawn index.
	 * @details Without it a point cloud is sampled uniformly at random (with replacement),
	 * which is what a dense firework wants. With it particle j uses entry
	 * j % pointCount, so a burst whose Count equals the point count reproduces the cloud
	 * exactly once instead of leaving random gaps.
	 */
	static constexpr uint32_t kShapeModeSequential = 4u;

	/** @brief Source for ShapeType::Mesh: offline File (via MeshLoader) or runtime Scene SO. */
	enum class MeshShapeSource : uint32_t
	{
		File = 0,
		Scene = 1
	};

	/**
	 * @brief One emitter's [Shape] block, in the form the settings and the GPU use.
	 * @details Values are authored in the emitter's local frame: position is the shape's
	 * anchor, direction is its +Z axis, and the shape-specific fields are laid out along
	 * the derived basis. Nothing here special cases a particular emitter; the same struct
	 * serves every entry in the list.
	 */
	struct ShapeDefinition
	{
		ShapeType type = ShapeType::Sphere;
		/** Volume / Surface bit mask; both bits set samples either per particle. */
		uint32_t mode = kShapeModeVolume;
		/** Probability of a surface sample when both bits are set; 0..1. */
		float surfaceBias = 0.5f;
		/** Local scale applied to point cloud / mesh shape positions. */
		float3 scale = float3(1.0f, 1.0f, 1.0f);
		/** Volume jitter radius added around point cloud / mesh surface entries. */
		float jitter = 0.0f;
		/** Box half extents in the emitter's local frame. */
		float3 halfExtents = float3(0.0f, 0.0f, 0.0f);
		/** Cone / Cylinder height along +Z. */
		float height = 0.0f;
		/** Cone half angle in degrees; when set it derives radius from height. */
		float angle = 0.0f;
		/** Point cloud CSV or Mesh (.nif/.obj) path, relative to the game Data folder. */
		std::string cloudPath;
		/** Entries in the resolved cloud; 0 means "none, fall back to a sphere". */
		uint32_t pointCount = 0;
		/** Non-owning: the point cloud cache owns the buffer (see pointClouds). */
		Buffer* pointCloud = nullptr;
		std::span<const GPUParticlesContact::Vec3> contactPoints;
		/** Mesh emission source (File vs Scene), surface-normal velocity toggle, normal smoothing (0..1), and triangle budget. */
		MeshShapeSource meshSource = MeshShapeSource::File;
		bool meshUseSurfaceNormal = false;
		float meshNormalSmooth = 1.0f;
		float meshNormalSmoothRadius = 8.0f;
		uint32_t meshMaxTriangles = GPUParticlesMeshEmission::kMaxTriangles;
		enum class HostRotationMode : uint8_t
		{
			Auto = 0,
			On = 1,
			Off = 2
		};
		float3 rotationDegrees = float3(0.0f, 0.0f, 0.0f);
		bool hasRotation = false;
		HostRotationMode inheritHostRotation = HostRotationMode::Auto;
	};

	/** @brief CPU side view of one INI emitter. */
	GPUParticlesVolume::Renderer volumeRenderer;
	/** @brief Session-only visibility experiments and last CPU Draw attempt; never serialized. */
	GPUParticlesVolume::VisibilityTests volumeVisibilityTests;
	GPUParticlesVolume::VisibilityAttempt volumeVisibilityAttempt;

	enum class RenderMode { Billboard, Volume, CrossBillboard, Ribbon, Mesh };
	struct EmitterDefinition
	{
		RenderMode renderMode = RenderMode::Billboard;
		GPUParticlesMesh::Config mesh;
		bool meshNodeWarning = false;
		GPUParticlesMesh::MeshMaterialMap meshMaterials;
		std::map<std::string, GPUParticlesMesh::Surface> meshSurfaces;
		std::map<std::string, uint32_t> meshSurfaceAuthored;
		std::map<std::string, GPUParticlesMaterial::Definition> meshMaterialInputs;
		std::map<std::string, uint32_t> meshMaterialAuthored;
		std::optional<GPUParticlesMesh::Asset::MaterialSource> meshFallback;
		GPUParticlesCross::Config cross;
		GPUParticlesContact::Config contact;
		uint32_t contactBase = UINT32_MAX, contactInput = UINT32_MAX;
		GPUParticlesRibbon::Config ribbon;
		uint32_t ribbonDense = UINT32_MAX;
		uint32_t crossAuxiliaryBase = 0;
		bool crossNodeWarning = false;
		bool crossArithmeticWarning = false;
		/** Static density rendering; failed assets never become billboards. */
		bool volume = false;
		struct VolumeShadingConfig
		{
			float shadowStrength = 1.0f;
			float scatteringG = 0.45f;
			float ambientOcclusion = 1.0f;
			uint32_t maxSteps = 48;
			float multiScatter = 0.25f;
		} volumeShading;
		/** Resolved emitter opt-in for solar transmittance production, independent of receiving. */
		bool castShadows = false;
		/** Opt-in F3: emit clustered point lights from simulated particles. */
		struct SceneLightConfig
		{
			bool emitLight = false;
			float radius = 150.0f;
			float radiusScale = 4.0f;
			float intensity = 1.0f;
			float3 colorTint = float3(1.0f, 1.0f, 1.0f);
			uint32_t maxCount = 16;
			uint32_t stride = 0;
			bool useInverseSquare = false;
			bool fadeInOut = true;
			float maxDistance = 4096.0f;
			bool useColorCurve = true;
			float lightSize = 0.35f;
			float fadeZoneOverride = 0.0f;
			float sizeBiasOverride = 0.0f;
			uint32_t receiveParticleLights = 0u; // 0 = OtherEmitters, 1 = All, 2 = Off
			uint32_t emitLightChannel = 0x02u;   // 8-bit light channel bitmask (bit 1 default particle channel)
			uint32_t receiveLightMask = 0x03u;   // 8-bit accepted channel mask (0x01 = engine, 0x02 = default particle, 0x04..0x80 = custom)
			uint32_t lightCacheMode = 0u;        // 0 = Auto, 1 = FrustumProxy, 2 = VertexDirect, 3 = LocalAtlas
			float dirWrap = 0.0f;                // 0 = isotropic, >0..1 = directional wrap for camera-facing sprites
		} sceneLight;

		static float PackLightControlPayload(
			uint32_t policy, uint32_t cacheMode, bool emitsLight, bool isMesh, bool authoredLit,
			uint32_t receiveChannelMask, uint32_t localAtlasSlotPlusOne = 0u) noexcept
		{
			const uint32_t payload =
				(policy & 3u) |
				((cacheMode & 3u) << 2u) |
				(emitsLight ? (1u << 4u) : 0u) |
				(isMesh ? (1u << 5u) : 0u) |
				(authoredLit ? (1u << 6u) : 0u) |
				((receiveChannelMask & 0xFFu) << 8u) |
				((localAtlasSlotPlusOne & 0x7Fu) << 16u);
			return std::bit_cast<float>(0x3F800000u | (payload & 0x007FFFFFu));
		}

		static uint32_t PackReceiverPolicyAndMask(uint32_t policy, uint32_t receiveChannelMask) noexcept
		{
			return (policy & 3u) | ((receiveChannelMask & 0xFFu) << 8u) | (1u << 16u);
		}
		std::string volumeAsset;
		std::string name;
		/**
		 * @brief File name of the INI this definition was parsed from.
		 * @details Shown in the settings panel so several emitters can be told apart
		 * when they all carry the same [Emitter] Name, which the shipped default.ini
		 * does. Empty for a definition that was not loaded from a file.
		 */
		std::string fileName;
		/**
		 * @brief Folder the INI this definition was parsed from lives in.
		 * @details The last fallback when an asset reference names a file that is not under
		 * the game's Data folder: an emitter that ships its own art next to its INI is
		 * addressed without a path, which is what an author writing "Texture = fire.dds"
		 * expects. Empty when the definition did not come from a file.
		 */
		std::filesystem::path iniFolder;
		/** @brief How the sprites composite; see BlendMode. */
		BlendMode blendMode = BlendMode::Additive;
		/** @brief Continuous additivity in [0, 1] (1 = pure additive, 0 = premultiplied alpha). */
		float additivity = 1.0f;
		/** @brief Whether scene geometry hides this emitter's particles; see DepthTest. */
		DepthTest depthTest = DepthTest::Inherit;
		/** DDS path relative to the game Data folder, empty when the emitter has none. */
		std::string texturePath;
		GPUParticlesMaterial::Definition material;
		std::array<uint32_t, 4> materialTextureIndices{ kNoTexture, kNoTexture, kNoTexture, kNoTexture };
		/**
		 * @brief Index of this emitter's entry in the texture registry.
		 * @details A real per emitter index rather than "0 means the first emitter owns
		 * the only texture": every emitter is treated the same, several emitters can
		 * share one entry, and the index is the slice of the texture array the
		 * grouped draw samples.
		 */
		uint32_t textureIndex = kNoTexture;
		/**
		 * @brief The sprite's size relative to the slice of the texture array it lives in.
		 * @details One when the sprite fills its slice, which is the usual case. A sprite
		 * smaller than the array's slice is padded into the slice's corner, and the
		 * pixel shader scales the UV down by this factor so that only the sprite's
		 * own pixels are sampled.
		 */
		float2 uvScale = float2(1.0f, 1.0f);
		/**
		 * @brief First entry this emitter owns inside its render group's sorted list.
		 * @details The render group is the set of emitters that share one draw call,
		 * and the group's list holds their particles back to front. An emitter's
		 * particles occupy the range [groupEntryBase, groupEntryBase + quota) of
		 * that list, which is what the sort passes offset their accesses with
		 * (docs/design/depth-sorting.md).
		 *
		 * Runtime state rather than INI content: BuildRenderGroups() recomputes it
		 * whenever the emitter list or the quotas change.
		 */
		uint32_t groupEntryBase = 0;
		uint32_t maxParticles = 4096;
		float spawnRate = 0.0f;
		float lifeMin = 1.0f;
		float lifeMax = 2.0f;
		/** Depth fade distance in world units; 0 draws a hard edge. */
		float softness = 0.0f;
		/** Fade out particles nearer than this to the camera; 0 disables it. */
		float softenNearFade = 0.0f;
		/**
		 * @brief How much of the scene's lighting this emitter receives, 0 to 1.
		 * @details 0 (the default) leaves the sprite self lit, which is what the
		 * feature did before the scene lighting existed, so an emitter that does not
		 * ask for it looks exactly as it always did. 1 makes the scene's lighting the
		 * only thing that decides the colour, and anything in between is the linear
		 * blend of the two.
		 *
		 * The value comes from the emitter's own [Appearance] Lit key; see
		 * docs/design/particle-lighting.md.
		 */
		float litAmount = 0.0f;
		float3 position = float3(0.0f, 0.0f, 0.0f);
		float radius = 0.0f;
		float3 direction = float3(0.0f, 0.0f, 1.0f);
		float spread = 0.0f;
		/** @brief Data driven emission volume; see ShapeDefinition. */
		ShapeDefinition shape;
		float3 gravity = float3(0.0f, 0.0f, 0.0f);
		float drag = 0.0f;
		float axialAccel = 0.0f;
		float turbulenceStrength = 0.0f;
		float turbulenceFreq = 0.02f;
		float windScale = 0.0f;
		float effectiveAirDrag = 0.0f;
		float speedMin = 0.0f;
		float speedMax = 0.0f;
		/**
		 * @brief Billboard size in world units at t = 0, 1/3, 2/3 and 1.
		 * @details An INI that only carries SizeStart / SizeEnd is expanded so
		 * that keys[0] == keys[1] and keys[2] == keys[3], which reproduces the
		 * old two stop blend exactly.
		 */
		float sizeKeys[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		/** @brief Per-particle birth size randomisation (1.0 +/- sizeJitterRange). Controlled by [Appearance] SizeJitter, default true. */
		bool sizeJitter = true;
		/** @brief Half-width of per-particle birth size jitter around 1.0 (0.25 -> 0.75..1.25). Controlled by [Appearance] SizeJitterRange. */
		float sizeJitterRange = 0.25f;
		/** @brief RGBA tint at t = 0, 1/3, 2/3 and 1. */
		float4 colorKeys[4] = {
			float4(1.0f, 1.0f, 1.0f, 1.0f),
			float4(1.0f, 1.0f, 1.0f, 1.0f),
			float4(1.0f, 1.0f, 1.0f, 0.0f),
			float4(1.0f, 1.0f, 1.0f, 0.0f)
		};
	/** @brief Distance mode: particles per world unit travelled, 0 turns it off. */
	float spawnRateDistance = 0.0f;
	/** @brief Area mode: particles per second per square world unit, 0 turns it off. */
	float spawnRateArea = 0.0f;
	/** @brief Hard cap on the particles this emitter may spawn in a single frame. */
	uint32_t maxSpawnPerFrame = kDefaultMaxSpawnPerFrame;
	/**
	 * @brief Previous frame's world space origin, the anchor for sub frame
	 *        interpolation and for the distance mode.
	 * @details Runtime state rather than INI content. It lives on the definition
	 * because LoadEmitters() rebuilds this list, which is exactly when it should be
	 * forgotten; Draw() refreshes it every frame while the emitter is simulated.
	 */
	float3 previousWorldPosition = float3(0.0f, 0.0f, 0.0f);
	/** @brief Burst mode: particles per burst, 0 disables bursts. */
	uint32_t burstCount = 0;
	enum class VelocitySourceMode : uint8_t
	{
		Auto = 0,
		Actor = 1,
		NodeDelta = 2
	};

	enum class VelocityLaunchMode : uint8_t
	{
		Direction = 0,
		Radial = 1,
		ShapeNormal = 2,
		RadialCenter = 3
	};

	enum class SimulationSpace : uint32_t
	{
		World = 0,
		Local = 1
	};

	GPUParticlesNativeInputs::TriggerSpec triggerEvent{};
	float sourceVelocityScale = 0.0f;
	VelocitySourceMode velocitySource = VelocitySourceMode::Auto;
	VelocityLaunchMode velocityMode = VelocityLaunchMode::Direction;
	SimulationSpace simulationSpace = SimulationSpace::World;
	float hostFollowWeight = 0.0f;
	float hostFollowFalloff = 0.0f;
	float hostFollowMaxStep = 256.0f;
	float4 previousHostRotation = float4(0.0f, 0.0f, 0.0f, 1.0f);
	bool hasPreviousHostRotation = false;
	float3 smoothedNodeVelocity = float3(0.0f, 0.0f, 0.0f);
	const void* lastNodeIdentity = nullptr;
	/** @brief Burst mode: seconds between two bursts. */
	float burstInterval = 1.0f;
	/** @brief Burst mode: how many bursts may fire, -1 fires forever. */
	int32_t burstCycles = -1;
	enum class BurstSpreadMode : uint8_t
	{
		Path = 0,
		Point = 1
	};
	BurstSpreadMode burstSpreadMode = BurstSpreadMode::Path;
	/**
	 * @brief Remainder accumulator, carries the fractional particle count over.
	 * @details A rate below one particle per frame would otherwise round down to
	 * nothing on every frame; see docs/particle-emission-pool.md section 5.1.
	 */
	float emissionAccumulator = 0.0f;
	/** @brief Seconds left until the next burst fires. */
	float burstTimer = 0.0f;
	/** @brief Bursts fired so far, checked against burstCycles. */
	int32_t burstsFired = 0;
	/**
	 * @brief Bursts an external trigger has asked this emitter for, not served yet.
	 * @details The event driven half of burst mode (docs/particle-emission-pool.md
	 * section 7.4). Runtime state, never read from INI: TriggerBurstByName() and its
	 * siblings increment it, and Draw() turns it into spawns and clears it. It is a
	 * count rather than a flag so three swings in one frame still produce three bursts,
	 * and it is deliberately NOT gated by burstCycles: an event driven burst must not be
	 * held back by the automatic schedule's counter.
	 */
	uint32_t pendingManualBursts = 0;
	GPUParticlesNativeInputs::ContactBursts nativeContactBursts;
	bool ribbonSourceRebound = false;
	/** @brief False until the first frame has recorded a previous world origin. */
	bool emitterInitialized = false;
	/** @brief Particles this emitter spawned on the last simulated frame. Panel only. */
	uint32_t lastSpawnCount = 0;
	/**
	 * @brief Live particles in this emitter's pool range, read back from the GPU.
	 * @details quota - deadCount[i], i.e. the exact freelist occupancy rather than an
	 * estimate. Only refreshed while the settings panel is open, because it costs a
	 * staging readback; see GPUParticles::deadCountStaging.
	 */
	uint32_t lastAliveCount = 0;
	/**
	 * @brief Position of a representative live particle, read back from the GPU. Panel only.
	 * @details The one number the panel could not show before: the render side has been
	 * verified end to end, so a cloud that still moves with the camera had to be either the
	 * particle buffer's contents or the projection, and this is the buffer's side of that
	 * comparison (docs/particle-emission-pool.md section 17). Absolute world space, exactly
	 * as SimulateCS.hlsl left it, so it can be put next to ResolveWorldOrigin() directly.
	 * Filled by Draw() while the settings panel is open; probeParticleValid says whether a
	 * live slot was found at all, because an emitter with nothing alive has no position to
	 * report and a stale one would read as a real number.
	 */
	float3 probeParticlePosition = float3(0.0f, 0.0f, 0.0f);
	/** @brief False when the last readback found no live slot in the probe window. */
	bool probeParticleValid = false;
	/**
	 * @brief Live slots the last readback saw in the probe window described by kProbeSlots.
	 * @details The window only covers the newest slots of the emitter's range, so this is not
	 * the emitter's live count (lastAliveCount is); it is here so "the window was empty" and
	 * "the emitter is empty" can be told apart.
	 */
	uint32_t probeAliveInWindow = 0;
	/**
	 * @brief First pool slot this emitter owns, i.e. the prefix sum of the quotas of
	 *        every earlier emitter (docs/particle-emission-pool.md section 10, step 3).
	 *        Runtime state filled by LoadEmitters(); never read from INI.
	 */
	uint32_t slotBase = 0;
	/**
	 * @brief Slots this emitter actually owns in the shared pool: its requested
	 *        maxParticles truncated so all quotas still fit ParticleCapacity, first
	 *        come first served. Runtime state filled by LoadEmitters(); 0 means the
	 *        emitter was starved by the pool.
	 */
	uint32_t quota = 0;

		/**
		 * @brief Node whose world transform this emitter's origin follows; null = INI/player.
		 * @details Set by ApplyAttachments() from Settings::Attachments, so it survives the
		 * LoadEmitters() rebuild that a capacity change or a settings reload triggers. The
		 * attachment moves the *emission origin* only: particles already alive keep their
		 * absolute world positions, which is the engine's own "world space" particle mode
		 * (BSParticleShaderProperty::useWorldSpace) rather than its node space mode.
		 */
		RE::NiPointer<RE::NiAVObject> attachNode;
		RE::ObjectRefHandle attachOwner;
		const RE::NiAVObject* attachRootIdentity = nullptr; // identity only; never dereferenced
		/** @brief Label of attachNode for the panel; empty when not attached. */
		std::string attachLabel;
		/** @brief NodeSource the attachment was resolved from, for the panel readout. */
		int attachSource = static_cast<int>(NodeSource::ConsoleSelected);
		/** @brief Rotate the emission direction by the node's world rotation. */
		bool attachRotateDirection = false;
		/** @brief Which point of attachNode the origin follows; see AttachAnchor. */
		int attachAnchor = static_cast<int>(AttachAnchor::NodeOrigin);

	};

	/**
	 * @brief User settings, serialized into the Community Shaders settings file.
	 * @details Deliberately restricted to scalars: the emitter content itself lives
	 * in INI files, and scalars keep the JSON round trip free of custom converters.
	 */
	struct Settings
	{
		bool Enabled = true;
		uint64_t MeshGpuPeakBytes = 512ull * 1024 * 1024;
		uint64_t MeshTrianglesPerGroup = 1048576;
		uint64_t MeshCpuPeakBytes = 512ull * 1024 * 1024;
		uint64_t MeshFileBytes = 128ull * 1024 * 1024;
		uint64_t MeshVertices = 1048576, MeshTriangles = 1048576;
		uint64_t MeshMaterials = 1024, MeshSubmeshes = 1024;
		uint64_t MeshHierarchyDepth = 64, MeshLineBytes = 1048576;
		uint64_t MeshPolygonWork = 64000000;
		/** @brief Opt-in sunlight-only L4 scene shadows, independent of session diagnostics. */
		bool DirectionalTransmittance = false;
		/** @brief Opt-in F3: inject GPU particle point lights into LightLimitFix clustered lighting. */
		bool EnableParticleSceneLighting = true;
		/** @brief Global cap on GPU particle lights injected per frame into LightLimitFix. */
		uint32_t MaxParticleSceneLights = 64;
		/** @brief Temporal reprojection smoothing weight for SceneProxy3D (0 = off, up to 0.90). */
		float SceneProxyTemporalWeight = 0.75f;
		/** @brief Opt-in particle-center diffuse gather from the main view's SSGI inputs. */
		bool EnableScreenSpaceBounce = false;
		/** @brief Session-only debug view isolating pure T5 screen-space bounce light. */
		bool DebugVisualizeBounce = false;
		/** @brief Contribute transparent particle motion to the native CS motion target. */
		bool TransparentMotionVectors = false;
		/** @brief Session-only debug overlay visualizing native kMOTION_VECTOR XY displacements. */
		bool DebugVisualizeMotionVectors = false;
		/**
		 * @brief Kept for the settings file only: no frustum cull runs.
		 * @details The engine / Community Shaders already remove off screen particles,
		 * and the hardware depth test hides whatever is behind geometry, so a per
		 * particle cull pass bought nothing and is disabled
		 * (docs/design/culling-indirect.md section 20.16). The field stays so an old
		 * settings file still round trips; the default is false so a fresh install does
		 * not claim a behaviour that is not implemented.
		 */
		bool FrustumCulling = false;
		/** Global size multiplier applied on top of the emitter size curve. */
		float Scale = 1.0f;
		/**
		 * @brief Where the material's colour comes from: the sprite's own RGB or the emitter's
		 *        colour key.
		 * @details GLOBAL, and the only switch of its kind: every emitter follows it, and
		 * there is no per emitter override and no second configuration.
		 *
		 * Off (the default) = the emitter's colour. The sprite's own RGB is dropped and the
		 * emitter's colour key is the only colour in the material. The emitter's colour is
		 * its [Appearance] Color0..3 curve, which the vertex shader scales by the particle's
		 * own colour, so the whole emitter shares one colour ramp.
		 *
		 * On = the sprite's own RGB. The emitter's RGB is dropped instead, and the sprite is
		 * drawn in the colour the DDS carries.
		 *
		 * Either way the sprite's alpha is the coverage and the emitter's alpha still
		 * applies: it is the lifetime and the fade, not the colour. An emitter without a
		 * sprite (no Texture in its INI) always uses the emitter's colour - the procedural
		 * fallback is a white radial falloff and has no colour of its own.
		 *
		 * The switch travels to the shader in the per frame block's spare dword (see
		 * kPerFrameFlagUseTextureColor), so the GPU layout does not change.
		 */
		bool UseTextureColor = false;
		/**
		 * @brief Master switch for depth occlusion: do scene objects hide particles?
		 * @details The default every emitter without an explicit [Emitter] DepthTest follows,
		 * so one toggle answers "do I want this at all" without editing content. The work is
		 * done by the hardware depth test against the main depth buffer, which clips a
		 * particle per pixel against whatever geometry covers it (docs/particle-emission-pool.md
		 * section 16.3). Turning it off restores the pre occlusion look, where particles are
		 * always drawn over the scene.
		 */
		bool DepthOcclusion = true;
		/**
		 * @brief Which comparison the occlusion depth state uses; see DepthFunc.
		 * @details TEMPORARY PROBE (docs/particle-emission-pool.md section 16.4). Stored as the
		 * underlying int rather than as DepthFunc so the settings file stays a plain JSON
		 * scalar, the same idiom Upscaling::Settings::upscaleMethod uses.
		 */
		int DepthFuncMode = static_cast<int>(DepthFunc::LessEqual);
		/**
		 * @brief Which UV the soft particle fade samples the scene depth with.
		 * @details TEMPORARY PROBE (docs/particle-emission-pool.md section 16.4): PositionCS is
		 * the derived path and the default, ViewToUV is the vertex shader chain that shipped
		 * wrong. Kept side by side so one game session can compare them, then the loser is
		 * deleted. Also an int, for the same settings file reason as DepthFuncMode.
		 */
		int SoftParticleUVPath = static_cast<int>(SoftParticleUV::PositionCS);
		/** Move the emission origin with the player so a fresh install is visible. */
		bool FollowPlayer = true;
		/**
		 * @brief Sort the particles of an emitter back to front before drawing them.
		 * @details The alpha and premultiplied blend modes need it: they blend with the
		 * sprite's own alpha, so a sprite drawn after one that is behind it would
		 * composite against the wrong thing. Turning it off makes those emitters draw
		 * additively instead, which is wrong but order independent and therefore at
		 * least stable (docs/design/depth-sorting.md).
		 */
		bool DepthSort = true;
		/**
		 * @brief World space offset added to the emission origin in either FollowPlayer
		 * branch: the player's reference position while FollowPlayer is on, the INI
		 * Shape/Position while it is off.
		 */
		float FollowOffsetX = 0.0f;
		float FollowOffsetY = 0.0f;
		float FollowOffsetZ = 64.0f;
		/**
		 * @brief Slot count of the particle buffer, i.e. the hard cap on live particles.
		 * @details Sizes the particle, visible list and indirect argument buffers, so it is
		 * read whenever those are created: at device init, and again from Draw() whenever it
		 * notices that the buffers still have the previous size (see bufferCapacity). That is
		 * what lets a changed value take effect on the next frame instead of needing a
		 * restart, no matter where it came from: the slider, a hand edited settings file or a
		 * settings reload. An emitter that declares more particles than this is clamped down
		 * to it, which makes this the knob to raise when an emitter looks truncated.
		 */
		uint32_t ParticleCapacity = kDefaultParticleCapacity;
		/**
		 * @brief Which projection RenderVS.hlsl uses for this draw; see DebugProjectionMode.
		 * @details TEMPORARY PROBE (docs/particle-emission-pool.md section 17). Off is the
		 * shipping path, so a settings file that has never seen this key behaves exactly as
		 * before. Stored as the underlying int for the same settings-file reason
		 * DepthFuncMode and SoftParticleUVPath are.
		 */
		int ProjectionProbe = static_cast<int>(DebugProjectionMode::Off);
		/**
		 * @brief Which camera position RenderVS.hlsl subtracts this frame; see
		 *        CameraOriginSource.
		 * @details TEMPORARY PROBE (docs/particle-emission-pool.md section 17). Eye is the
		 * shipping source, so a settings file that has never seen this key behaves exactly
		 * as before. Unlike the projection mode above this one is consumed by Draw() on the
		 * CPU: it decides which value goes into PerFrameData::cameraPosAdjust, so the whole
		 * draw (vertex shader, and the CPU side prediction that mirrors it) follows it. Named
		 * ...Probe rather than after the enum because a member of that name would hide the
		 * enum inside this class scope.
		 */
		int CameraOriginProbe = static_cast<int>(CameraOriginSource::Eye);
		/**
		 * @brief Which source fills PerFrameData::cameraView / cameraProj this frame; see
		 *        MatrixSource.
		 * @details TEMPORARY PROBE (docs/issues/camera-space-saga.md section 39.9). Unlike the
		 * projection and camera origin probes this one is invisible to the shader: Draw() resolves
		 * it on the CPU and uploads the resulting matrices, so switching it changes the whole draw
		 * (and any CPU side prediction built from the same block) at once. Stored as the
		 * underlying int for the same settings-file reason the probes above are.
		 */
		int MatrixSourceProbe = static_cast<int>(MatrixSource::CachedPair);
		/**
		 * @brief Position the two injection modes of DebugProjectionMode project instead of
		 *        the particle's own.
		 * @details Three floats rather than one float3 so the settings file keeps holding
		 * nothing but JSON scalars, the same rule the rest of this struct follows. The
		 * panel's preset buttons fill it from the camera, the player or the last GPU
		 * readback, which are the three values worth comparing against.
		 */
		/**
		 * @brief TEMPORARY probe: make the particle pixel shader output solid magenta.
		 * @details The shader-side counter to a screenshot argument: if the thing on screen turns
		 * magenta, it came out of RenderPS; if a magenta shape appears elsewhere, the thing being
		 * watched is a different draw. Session only, like the source override.
		 */
		bool DebugTintMagenta = false;
		float InjectX = 0.0f;
		float InjectY = 0.0f;
		float InjectZ = 0.0f;
		/**
		 * @brief Emitter -> engine node attachments, keyed by emitter file name.
		 * @details The test the panel sets up: attach an emitter's spawn origin to a real
		 * NiAVObject and the cloud has to stay glued to that object while the camera moves.
		 * Stored here rather than on the definition because LoadEmitters() rebuilds the
		 * definitions (capacity change, Reload Emitters, settings reload) and an attachment
		 * must not disappear behind that. Only the lookup is serialized - source, index path,
		 * label - never the node pointer, so an attachment whose source reference is gone
		 * resolves to nothing and the panel says "unresolved" instead of attaching elsewhere.
		 */
		/** @brief Bounded Tier-1 dynamic SurfaceContact (CPU TES::Pick) particle slot budget (0..1024). */
		uint32_t DynamicSurfaceBounceSlots = 256u;
		/** @brief Overflow policy when Tier-1 dynamic contact slots saturate (0=Reject, 1=DowngradeToGpu, 2=PreemptLowestPriority). */
		int DynamicCollisionOverflowPolicy = 2;
		std::vector<NodeAttachmentSpec> Attachments;
	};

	/**
	 * @brief What the pixel shader draws instead of the material; see MaterialDiagnostics.
	 * @details The views are diagnostics: they replace the material with the sprite's own
	 * colour or with its coverage, so a dark rim can be told apart into "the sprite's own
	 * colour is dark here" and "the coverage is low here".
	 */
	enum class MaterialView : int
	{
		/** @brief The material: the shipping path. */
		Normal = 0,
		/** @brief The sprite's own colour, recovered from the premultiplied sample. */
		SampledRGB = 1,
		/** @brief The sprite's coverage, as grey. */
		SampledAlpha = 2,
	};

	/**
	 * @brief What the material stage diagnostic shows; see MaterialStageDiagnostics.
	 * @details The material is a chain of stages - the sample, the colour key, the soft
	 * and near fade, the fog - and every stage after the sample multiplies the material
	 * by a factor. This enum says which of the two things the diagnostic draws:
	 *
	 *   - StraightColour: the stage's own colour, recovered from the premultiplied value.
	 *   - LocalError: the stage against the expectation of THAT stage, i.e. the stage
	 *     applied its own factor to the value it actually received.
	 *   - CumulativeError: the stage against the expectation of the WHOLE chain from
	 *     the sample. It also sees a mistake made in an EARLIER stage, which the local
	 *     one cannot.
	 */
	enum class MaterialStageDiagnosticMode : int
	{
		/** @brief The stage diagnostic is off: the material is drawn normally. */
		Off = 0,
		/** @brief The stage's own colour. */
		StraightColour = 1,
		/** @brief The stage against its own stage-local expectation. */
		LocalError = 2,
		/** @brief The stage against the expectation of the whole chain from the sample. */
		CumulativeError = 3,
	};

	/**
	 * @brief The material stage a stage diagnostic observes.
	 * @details The fade stage is a RECONSTRUCTION: the production path applies the soft
	 * and near fade and the fog as one accumulated factor, so there is no "after the
	 * fade" value in the shipping path. The diagnostic rebuilds it - the colour key
	 * result times the fade factor - and the panel says so.
	 */
	enum class MaterialStage : int
	{
		/** @brief The sample, as it was fetched. */
		Sample = 0,
		/** @brief After the colour key (the tint). */
		Tint = 1,
		/** @brief After the soft and near fade. A reconstruction. */
		Fade = 2,
		/** @brief After the fog: the final material the shipping path produced. */
		Fog = 3,
	};

	/**
	 * @brief What the material stage diagnostic starts from.
	 * @details The fixed input replaces the sprite's own colour with a constant, while
	 * keeping the sprite's REAL sampled alpha - so the shape of the sprite does not
	 * change and whatever the stage chain does to the colour is visible directly.
	 */
	enum class MaterialStageInput : int
	{
		/** @brief The sprite's own colour. */
		Real = 0,
		/** @brief A fixed colour, with the sprite's real alpha. */
		Fixed = 1,
	};

	/**
	 * @brief Why the directional shadow cannot be read this frame.
	 * @details The shadow needs three things and every one of them may be missing:
	 * the volumetric shadow feature has to be loaded (it is the feature that produces
	 * the variance shadow map), the map itself has to be there (the feature publishes
	 * one only when the engine rendered a shadow map) and the directional shadow data
	 * (the cascade splits and the light space projections) has to exist.
	 *
	 * The shadow diagnostic draws magenta when the shadow is not there, and the panel
	 * says WHICH of the three is missing - so "there is no shadow" is an answer and
	 * not a dead end.
	 */
	enum class ShadowAvailability : int
	{
		/** @brief Everything the shadow needs is there. */
		Available = 0,
		/** @brief The volumetric shadow feature is not loaded. */
		NoFeature = 1,
		/** @brief The volumetric shadow feature published no shadow map this frame. */
		NoMap = 2,
		/** @brief The directional shadow data is missing. */
		NoLightData = 3,
	};

	/**
	 * @brief What the shadow diagnostic shows; see ShadowDiagnostics.
	 * @details The scene's directional shadow is not one number: the production helper
	 * picks a cascade from the camera's own view depth, fades the result out with
	 * the distance and clamps the light space position before it samples the map.
	 * This enum says which of those questions the diagnostic answers:
	 *
	 *   - Visibility: the shadow the production returned, as grey. Black is fully
	 *     occluded, white fully lit.
	 *   - Cascade: which cascade the production sampled, and whether the point is
	 *     past the last one at all.
	 *   - Coverage: whether the shadow map's footprint reaches the point at all.
	 *   - Raw VSM: the shadow map's own reading, with the production's cascade
	 *     selection, mip and blend but WITHOUT the distance fade.
	 *   - Distance fade: the fade's contribution - 1 means the map's reading is
	 *     used as it is, 0 means it is discarded and the shadow is fully lit.
	 *
	 * The five are mutually exclusive with the material diagnostics and with each
	 * other: one of them is drawn at a time.
	 */
	enum class ShadowDiagnosticMode : int
	{
		/** @brief The shadow diagnostic is off: the material is drawn normally. */
		Off = 0,
		/** @brief The shadow the production returned, as grey. */
		Visibility = 1,
		/** @brief Which cascade the production sampled, and the range it sampled in. */
		Cascade = 2,
		/** @brief Whether the shadow map covers the particle's centre at all. */
		Coverage = 3,
		/**
		 * @brief The shadow map's own reading, without the distance fade.
		 * @details The production's shadow is lerp(1, raw, fadeFactor); this view
		 * shows the raw factor, and the distance fade view shows the other one.
		 */
		RawVSM = 4,
		/** @brief The distance fade's contribution: 1 = no fade, 0 = fully faded. */
		Fade = 5,
	};

	/**
	 * @brief The shadow diagnostics: what the pixel shader draws instead of the material.
	 * @details Session only, on purpose, and for the same reason the material
	 * diagnostics are (see MaterialDiagnostics): a diagnostic left switched on is a
	 * diagnostic that is still changing the picture, and it must not leak into the
	 * next session.
	 *
	 * The shadow value the visibility view shows is the production's own: the shader
	 * calls the production lighting gather and reads its shadow term. The diagnostic
	 * does not compute a second shadow.
	 */
	struct ShadowDiagnostics
	{
		/**
		 * @brief Which view the diagnostic draws; see ShadowDiagnosticMode.
		 * @details Off by default. While this is not Off the material diagnostics are
		 * IGNORED, so a material switch left switched on cannot quietly change what
		 * the shadow diagnostic shows.
		 */
		int mode = static_cast<int>(ShadowDiagnosticMode::Off);
	};

	/**
	 * @brief Words in the fixed world anchor probe's payload: seven float4s.
	 * @details The probe writes one float4 per line of the panel's readout (see
	 * ShadowAnchorProbe.hlsl), so the layout is the shader's, not the CPU's: the
	 * numbers are read back as raw floats and never reinterpreted.
	 */
	static constexpr uint32_t kAnchorProbeWords = 7;

	/**
	 * @brief How many frames pass between two fixed world anchor probe runs.
	 * @details The anchor is a fixed world point, so its numbers change only when the
	 * camera turns: a probe that ran every frame would cost a GPU copy and a read
	 * back every frame for numbers that do not move. Ten frames is about six
	 * measurements a second, which is more than enough to follow a turn.
	 */
	static constexpr uint32_t kAnchorProbeInterval = 10;

	/**
	 * @brief Where the anchor's world position comes from.
	 * @details The anchor answers "what does the production do at ONE point", and the
	 * point has to be chosen on purpose:
	 *
	 *   - EyeForward: the eye plus the camera's forward direction times the anchor
	 *     distance - a fixed world point, captured once.
	 *   - EmitterOrigin: the emitter's resolved world origin at the moment of the
	 *     press, i.e. the centre of the cloud that emitter really spawns. Also a
	 *     fixed world point: the emitter may move afterwards, the anchor does not.
	 *   - EmitterNode: the emitter's resolved engine node, which the anchor FOLLOWS.
	 *     This is the one source that moves on its own.
	 *
	 * None means "no anchor at all". A CAPTURED anchor whose source is None is a
	 * fixed point that was released from its node: it keeps its last position.
	 */
	enum class ShadowAnchorSource : int
	{
		None = 0,         ///< No anchor, or an anchor released from its node.
		EyeForward = 1,   ///< A fixed world point in front of the eye.
		EmitterOrigin = 2,///< A fixed world point at an emitter's resolved origin.
		EmitterNode = 3,  ///< Bound to an emitter's engine node, and following it.
	};

	/**
	 * @brief The fixed world anchor: one world point, measured while the camera rotates.
	 * @details The shadow diagnostic answers per particle, and a particle MOVES: it is
	 * simulated, it is spawned and it dies. A number that changes when the camera turns
	 * is therefore ambiguous - the point may have changed with it. The anchor removes
	 * that ambiguity: it is a world position captured once, and the probe measures the
	 * production's own shadow terms AT THAT POSITION while the camera only rotates.
	 *
	 * It is session only, like the other diagnostics, and it is never serialized.
	 *
	 * The numbers come out of the GPU through a dedicated one pixel pass
	 * (ShadowAnchorProbe.hlsl) and an asynchronous staging read back, so the shipping
	 * particle draw is untouched: no UAV is bound to it, and no Map waits for the GPU
	 * (docs/issues/performance.md).
	 */
	struct ShadowAnchorDiagnostics
	{
		/** @brief Whether the anchor is measured at all. Off by default. */
		bool enabled = false;
		/** @brief Whether an anchor has been captured. */
		bool captured = false;
		/**
		 * @brief The captured anchor, absolute world position, in the render space the
		 * particles live in.
		 * @details Captured as the eye plus the camera's own forward direction times
		 * anchorDistance, so it is a fixed world point: rotating the camera does not
		 * move it. MOVING the camera does, because the render space is rebased around
		 * the player - which is why the protocol is "capture, then rotate only".
		 */
		float3 anchorWorld = float3(0.0f, 0.0f, 0.0f);
		/** @brief How far in front of the eye the capture puts the anchor. */
		float anchorDistance = 2000.0f;
		/** @brief Whether the last read back produced numbers. */
		bool haveValues = false;
		/** @brief The frame the numbers in values were read on. */
		uint32_t valuesFrame = 0;
		/** @brief Producer records captured when this completed sample was submitted. */
		uint32_t mapFrame = 0;
		uint32_t lightFrame = 0;
		float3 sampleWorld{};
		/** @brief The numbers themselves, as the probe wrote them; see kAnchorProbeWords. */
		float4 values[kAnchorProbeWords]{};
		/**
		 * @brief Where the anchor's position comes from; see ShadowAnchorSource.
		 * @details The position itself is anchorWorld; this says what put it there, so
		 * the panel can name the origin instead of only printing three coordinates.
		 */
		int source = static_cast<int>(ShadowAnchorSource::None);
		/**
		 * @brief The emitter the anchor is bound to, or -1 when it is not bound.
		 * @details An INDEX, never a pointer: the emitter list is rebuilt when the
		 * emitters are reloaded, and an index into a rebuilt list can only name a
		 * different emitter - it can never dangle. Every use clamps it to the list.
		 */
		int emitterIndex = -1;
		/**
		 * @brief Human readable name of the origin, display only.
		 * @details The emitter's name and file, or the node's label. It is kept as text
		 * so the panel can still say what the anchor was bound to after the node is
		 * gone.
		 */
		std::string sourceLabel;
		/**
		 * @brief The file name of the bound emitter, for the follow check.
		 * @details The emitter list is rebuilt when the emitters are reloaded, and the
		 * ORDER of that list is not guaranteed to survive it. The index alone could
		 * therefore end up naming a different emitter after a reload, and the anchor
		 * would silently follow somebody else's node. The file name is what
		 * identifies an emitter across a rebuild, so it is checked as well.
		 */
		std::string emitterFile;
		/**
		 * @brief Whether the anchor follows its node right now.
		 * @details Only meaningful while the source is EmitterNode. False there means
		 * the anchor is FROZEN: it keeps the position it had, which is what makes it
		 * possible to measure a point while the camera only turns.
		 */
		bool following = false;
		/**
		 * @brief Whether the bound node resolved on the last update.
		 * @details False means the node is gone. The anchor then keeps its last
		 * position and the panel says so; it never falls back to the player or to
		 * the origin, because a silent jump would make the numbers mean a different
		 * point than the one on screen.
		 */
		bool nodeValid = false;
		/**
		 * @brief Whether the shadow input the probe measured was there at all.
		 * @details The probe can only publish a shadow when the shadow map and
		 * the directional shadow data are both there. A null shadow map reads
		 * as zero moments, which the bound reads as FULLY OCCLUDED, so a
		 * measurement taken without the input would publish the map's absence
		 * as a shadow. The panel says "unavailable" instead.
		 */
		ShadowAvailability inputAvailability = ShadowAvailability::NoFeature;
		/**
		 * @brief The shadow map view the probe actually read.
		 * @details The POINTER is the identity: it says WHICH view the numbers
		 * came from, which the existence of a member texture cannot. The
		 * particle pass and the probe read the same slot, and that slot is
		 * filled with the view the particles read - not with a member's view
		 * that may be a different resource altogether.
		 */
		const void* inputView = nullptr;
		/** @brief The mip range of that view: the first mip and how many it has. */
		uint32_t inputMostDetailedMip = 0;
		uint32_t inputMipLevels = 0;
		/** @brief The view's dimension, so the panel can name it. */
		uint32_t inputViewDimension = 0;
		/**
		 * @brief The volumetric shadow map's generation when the numbers were
		 * measured.
		 * @details The producer's own counter: it says how many times the map
		 * has been rebuilt, which is what tells a fresh map from a stale one.
		 */
		uint64_t inputGeneration = 0;
		/**
		 * @brief The anchor's identity revision.
		 * @details It changes whenever the anchor is placed again, bound to a
		 * node, jumped back onto its node or cleared - the things that make it
		 * a DIFFERENT point. It does NOT change while the anchor follows its
		 * node: a point that travels is still the same point, and what changes
		 * then is WHERE it is, which the sample itself says.
		 *
		 * A measurement belongs to the revision it was taken at, so a sample
		 * of an old point can never be shown as the new point's measurement.
		 */
		uint64_t revision = 0;
	};

	/**
	 * @brief The material diagnostics: what the pixel shader does with the sprite.
	 * @details Session only, on purpose. These switches exist to isolate where a sprite's
	 * dark rim comes from - the sprite's own colour, its coverage, the fade, the fog or
	 * the blend - and they change what is on screen while they are on. They are NOT part
	 * of Settings and are never written to the settings file, so a diagnostic left
	 * switched on cannot leak into the next session (docs/issues/blending-modes.md).
	 *
	 * They travel to the shader in the per frame block's spare dword (see
	 * kPerFrameFlagDiag*), so the GPU layout does not change.
	 */
	struct MaterialDiagnostics
	{
		/**
		 * @brief How many times the texture's alpha is applied to the COLOUR.
		 * @details 0 = the colour is not multiplied by the texture's alpha at all, 1 = the
		 * shipping path (the colour arrives premultiplied), 2 = the texture's alpha is
		 * applied a second time, which is what the old straight alpha path did and what
		 * darkened a sprite's rim.
		 *
		 * The coverage is NOT touched by this: it is the colour that is multiplied, so the
		 * comparison isolates the darkening instead of changing the shape of the sprite as
		 * well.
		 */
		int alphaCount = 1;
		/**
		 * @brief The texture's alpha is ignored: the coverage becomes one.
		 * @details The colour becomes the sprite's own colour, recovered from the
		 * premultiplied sample. The colour of a fully transparent pixel is not in that
		 * representation, so it cannot be recovered - the sprite reads black there.
		 */
		bool ignoreAlpha = false;
		/**
		 * @brief The colour the DDS provides is discarded; the emitter's colour only.
		 * @details The sprite arrives premultiplied, and in that representation white IS
		 * the coverage - so "throw the DDS's RGB away" and "replace the sprite's colour
		 * with white" are the same operation, and this switch (historically named
		 * whiteRGB, still named that in the code) implements itself as
		 * sample.rgb = sample.a. The panel calls it "Ignore DDS RGB (use emitter colour
		 * only)".
		 *
		 * The coverage is NOT touched, so the shape of the sprite does not change; the
		 * emitter's colour key then decides the colour, and the fade, the fog and the
		 * blend are the usual ones.
		 *
		 * This is the comparison that tells a dark rim caused by the sprite's own colour
		 * from one caused by its coverage. It is applied before the alpha count, so
		 * that white plus a count of two reproduces the double multiply exactly.
		 */
		bool whiteRGB = false;
		/** @brief The output carries the straight colour instead of the premultiplied one. */
		bool straightOutput = false;
		/** @brief The emitter's colour key is not applied. */
		bool bypassColorKey = false;
		/** @brief The soft particle fade and the near fade are not applied. */
		bool bypassFade = false;
		/** @brief The exponential height fog is not applied. */
		bool bypassFog = false;
		/**
		 * @brief What the shader draws instead of the material; see MaterialView.
		 * @details 0 = the material (the shipping path), 1 = the sprite's own colour,
		 * 2 = the sprite's coverage as grey.
		 *
		 * A view is drawn with the emitter's OWN blend mode, like any other sprite: under
		 * Additive it is added to the background and reads brighter, under Alpha it
		 * replaces the background where its alpha is one. The panel says so.
		 */
		int view = static_cast<int>(MaterialView::Normal);
		/**
		 * @brief What the material stage diagnostic shows; see MaterialStageDiagnosticMode.
		 * @details Off by default. While this is not Off the legacy switches above are
		 * IGNORED: the two groups are mutually exclusive, so a legacy switch left
		 * switched on cannot quietly change the baseline the stage diagnostic measures.
		 * The panel disables them while a stage diagnostic is running.
		 */
		int stageDiagnosticMode = static_cast<int>(MaterialStageDiagnosticMode::Off);
		/**
		 * @brief The material stage the diagnostic observes; see MaterialStage.
		 * @details The panel does not offer the fade stage for the local error: the
		 * fade stage's value is a reconstruction, so the local comparison there would
		 * compare the reconstruction with itself. The cumulative comparison is the
		 * meaningful one at that stage.
		 */
		int stageDiagnosticStage = static_cast<int>(MaterialStage::Sample);
		/** @brief What the diagnostic starts from; see MaterialStageInput. */
		int stageDiagnosticInput = static_cast<int>(MaterialStageInput::Real);
		/**
		 * @brief The fixed colour: 0 white, 1 red, 2 green, 3 blue.
		 * @details Only used when the input is Fixed. The colour is a constant, so a
		 * darkening that shows up with it belongs to the stage chain and not to the
		 * sprite's own pixels.
		 */
		int stageDiagnosticFixedRGB = 0;
	};

	/**
	 * @brief The stage a stage diagnostic may observe in the given mode.
	 * @details The sample is the SOURCE of the material chain, so there is nothing to
	 * compare it against: an error verdict for it would be the sample compared with
	 * itself, which always agrees and therefore proves nothing. The error modes
	 * therefore start at the colour key, and the sample is only offered by the straight
	 * colour view.
	 *
	 * The fade stage is a reconstruction (see MaterialStage), so the stage-local
	 * comparison there would compare the reconstruction with itself; the local mode
	 * therefore does not offer it either, and the whole-chain error is the meaningful
	 * one there.
	 *
	 * The panel and the flag packing both go through this function, so the two cannot
	 * disagree about what a mode offers. The shader refuses the sample in the error
	 * modes as well (see MaterialDiagnostics.hlsli), so an inconsistent flag
	 * combination cannot produce a verdict either.
	 *
	 * @param a_mode A MaterialStageDiagnosticMode.
	 * @param a_stage A MaterialStage.
	 * @return The stage to use instead of a_stage.
	 */
	static int NormalizeStageDiagnosticStage(int a_mode, int a_stage)
	{
		const bool errorMode = a_mode == static_cast<int>(MaterialStageDiagnosticMode::LocalError)
			|| a_mode == static_cast<int>(MaterialStageDiagnosticMode::CumulativeError);
		if (!errorMode)
			return a_stage;
		if (a_stage == static_cast<int>(MaterialStage::Sample))
			return static_cast<int>(MaterialStage::Tint);
		if (a_mode == static_cast<int>(MaterialStageDiagnosticMode::LocalError)
			&& a_stage == static_cast<int>(MaterialStage::Fade))
			return static_cast<int>(MaterialStage::Fog);
		return a_stage;
	}

	Settings settings;

	/**
	 * @brief The material diagnostics; session only, never serialized.
	 * @details See MaterialDiagnostics. Kept out of Settings on purpose, so the settings
	 * file cannot carry a diagnostic into the next session.
	 */
	MaterialDiagnostics materialDiagnostics;

	/**
	 * @brief The shadow diagnostics; session only, never serialized.
	 * @details See ShadowDiagnostics. Kept out of Settings for the same reason the
	 * material diagnostics are, and kept out of the material diagnostics themselves
	 * because the two groups are mutually exclusive: only one diagnostic may change
	 * the picture at a time.
	 */
	ShadowDiagnostics shadowDiagnostics;

	/**
	 * @brief The fixed world anchor; session only, never serialized.
	 * @details See ShadowAnchorDiagnostics. It is a readout, not a switch that changes
	 * the picture, so it does not take part in the diagnostics' mutual exclusion - but
	 * it only produces numbers while a shadow diagnostic is running, because the
	 * numbers are the shadow's.
	 */
	ShadowAnchorDiagnostics shadowAnchorDiagnostics;

	/**
	 * @brief Effective particle buffer capacity, clamped to the supported range.
	 * @details A hand edited settings file can carry any integer, so every consumer reads
	 * the capacity through here instead of off Settings::ParticleCapacity directly.
	 */
	uint32_t GetParticleCapacity() const
	{
		return std::clamp(settings.ParticleCapacity, kMinParticleCapacity, kMaxParticleCapacity);
	}

	virtual void DrawSettings() override;
	/**
	 * @brief Draws the two probe crosshairs of the attachment test.
	 * @details One cross comes from the engine's own NiCamera::WorldPtToScreenPt3 (a code path
	 * that never sees our upload), the other from the matrices this feature hands the shader.
	 * Both project the SAME world point (the attached node's anchor), so a screenshot shows
	 * which of the two describes what the renderer does, without reading a log.
	 */
	virtual void DrawOverlay() override;
	/** @brief Draw the always visible anchor sample and its availability status. */
	void DrawShadowAnchorReadout();
	/** @brief The crosshairs only exist while an emitter is attached. */
	virtual bool IsOverlayVisible() const override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	virtual void SetupResources() override;
	virtual void Reset() override;
	virtual void ClearShaderCache() override;
	void SyncSceneMeshEmissionTargets();
	void BeginSceneMeshCaptureWindow(bool a_firstPerson);
	void EndSceneMeshCaptureWindow();
	void OnSceneMeshSetupGeometry(const RE::BSShader* a_shader, RE::BSRenderPass* a_pass);
	void ClearPendingSceneMeshCapture();
	void OnSceneMeshDrawIndexed(ID3D11DeviceContext* a_context, void (*a_origDraw)(ID3D11DeviceContext*, UINT, UINT, INT), UINT a_count, UINT a_start, INT a_base);
	/** @brief Reads every emitter INI once all game data has loaded. */
	virtual void DataLoaded() override;
	/**
	 * @brief Installs the post processing entry point, if this feature may own it.
	 * @details The engine call site the draw needs is a single call instruction,
	 *          and two features patching the same call instruction means one of
	 *          them silently stops running. The ownership is therefore explicit:
	 *          when the upscaling feature is loaded it owns that call site and
	 *          calls into this feature instead (Features/Upscaling.cpp), and when
	 *          it is not, this feature takes the call site for itself - unless
	 *          another feature already owns it, in which case the particles keep
	 *          being drawn at the end of the deferred pass.
	 */
	virtual void PostPostLoad() override;
	/**
	 * @brief Simulates and draws every emitter for the current frame.
	 * @details Called from Deferred::DeferredPasses(), i.e. after the deferred
	 * composite has already filled the main render target, exactly like
	 * Effects11::DrawVolumetricRays(). Drawing this during Prepass would write
	 * the main render target before the composite runs, which leaves every
	 * other object in the frame black.
	 *
	 *          The drawing itself happens in the post processing pass (see
	 *          DrawForPostProcess()); what happens here is the capture of the
	 *          viewport the scene was rasterised with, which the post processing
	 *          pass needs because it runs with the viewport of whatever the
	 *          engine did last - the volumetric lighting pass runs at half
	 *          resolution - and a full screen viewport maps NDC differently from
	 *          the one the scene was drawn with.
	 *
	 *          When no post processing entry point is available, the particles
	 *          are drawn right here instead, which is where they were drawn
	 *          before the post processing pass existed.
	 */
	void OnDeferredPassEnded();

	/**
	 * @brief Draws the particles in the post processing pass, after the scene AO.
	 * @details Called from the engine's post processing entry point, before the
	 *          local upscale and before the HDR tone mapping. The scene's ambient
	 *          occlusion and its fog are composited into the colour buffer before
	 *          that point and read the BACKGROUND geometry's depth, so particles
	 *          that were already in the colour buffer inherit the background's
	 *          occlusion contour and the background's fog. Drawing here keeps the
	 *          particles out of that composite and still leaves them in front of
	 *          the tone mapping.
	 *
	 *          The draw goes into the main render target, which is the target the
	 *          upscale and the post processing chain actually read. The
	 *          a_target argument is only used to check that: if the post
	 *          processing pass does not read the main render target, the draw is
	 *          skipped rather than put into a target nobody looks at.
	 *
	 * @param a_target The render target the post processing pass was given.
	 */
	void DrawForPostProcess(RE::RENDER_TARGET a_target);

	/**
	 * @brief The workhorse: the emission and simulation passes, the depth sort
	 *        and the draw itself.
	 */
	void Draw();

	/** @brief Submits the unique core update before scene drawing; no camera matrices required. */
	void EarlyPrepass() override;
	/** @brief Prepares current Early casters only when the real main sun producer requests them. */
	std::shared_ptr<GPUParticlesSunShadow::Runtime> PrepareMeshSunShadowFrame() noexcept;
	/** @brief Revalidates a borrowed producer window, including particle and Mesh generations. */
	bool MeshSunShadowFrameCurrent(const GPUParticlesSunShadow::Runtime& frame) const;
	/** @brief Optional CPU-only receipt for the real Utility shadow-mask source binding. */
	void ObserveMeshSunShadowSource() noexcept;
	/** @brief Requests matched SSGI inputs for an opted-in main view. */
	void Prepass() override;
	/** @brief Injects GPU-simulated particle point lights into LightLimitFix::lights without CPU readback. */
	void InjectClusteredLights(
		ID3D11UnorderedAccessView* a_lightsUAV,
		ID3D11UnorderedAccessView* a_totalCountUAV,
		uint32_t a_cpuLightCount,
		uint32_t a_maxLights,
		const RE::NiPoint3& a_eyePosition,
		uint32_t a_frame,
		uint32_t& a_outMaxClusteredLights) noexcept;

	/** @brief Freezes Opaque native geometry and receiver depth before existing shadow/fog production. */
	void OnSceneDepthPrepassBegin();
	void OnPerFrameUnmapped(ID3D11DeviceContext* context, uint32_t frame, ID3D11Buffer* buffer, const void* frameBufferData, size_t frameBufferSize) noexcept;
	void OnSceneDepthPrepassEnded();
	/** @brief Starts a current-frame native shadow receipt only from already published Mesh receiver depths. */
	void PrepareMeshSceneShadowReceiver();
	/** @brief Borrowed frozen Off coverage/depth for Terrain Blending's exact early receiver publication. */
	bool QueryMeshOffPrepassDepth(uint32_t frame, ID3D11ShaderResourceView*& depth, ID3D11ShaderResourceView*& coverage) const noexcept;
	/** @brief Submits the frozen Opaque source into CS eight-MRT surface targets before scene consumers. */
	void DrawDeferredMeshSurfaces();
	/** @brief Allows depth consumers to defer only their history commit for a prepared current Off surface window. */
	bool HasDeferredMeshOffDepth(uint32_t frame) const;

	/** @brief Held read-only pool view, not a GPU completion or material/atlas readiness proof. */
	struct FrameState
	{
		uint32_t frame = 0;
		uint64_t generation = 0;
		GPUParticlesFrame::Phase phase = GPUParticlesFrame::Phase::Early;
		bool advanced = false;
		uint32_t slotCount = 0;
		winrt::com_ptr<ID3D11ShaderResourceView> particles;
	};
	/** @brief Render-thread-only freshness query, not a GPU fence; Early-only users reject late fallback. */
	bool QueryFrameState(uint32_t a_frame, bool a_requireEarly, FrameState& a_result) const;

	/** @brief Camera-independent physical views; requery identity each render-thread use. */
	struct PhysicalInputs
	{
		uint32_t frame = 0;
		uint64_t particleGeneration = 0, materialGeneration = 0;
		GPUParticlesVolume::Assets::Snapshot assets;
		winrt::com_ptr<ID3D11ShaderResourceView> materials, preparedTextures;
		std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 4> materialTextures;
		uint32_t emitterCount = 0;
		bool useTextureColor = false;
	};
	/** @brief Early frame identity for physical consumers, including history-only Ribbon with no main pool. */
	bool QueryPhysicalFrame(uint32_t a_frame, FrameState& a_result) const;
	/** @brief Rejects stale/late-only/failed preparation, clearing the caller's result. */
	bool QueryPhysicalInputs(uint32_t a_frame, PhysicalInputs& a_result) const;
	/** @brief Validates a previously held identity, including particle generation against owner ABA. */
	bool IsPhysicalInputsCurrent(const PhysicalInputs& inputs) const;

	/** @brief Session-only diagnostic request; scene production remains independent. */
	void RequestTransmittance(GPUParticlesTransmittance::Mode mode);
	/** @brief Binds a strictly current scene field or explicitly neutral VS/PS/CS slots. */
	void BindTransmittanceForScene();
	GPUParticlesTransmittance::Consumer transmittanceConsumer;
	/** @brief Strict current-global-frame borrowed field, valid only within this render-thread pass. */
	GPUParticlesTransmittance::Field QueryTransmittance(uint32_t frame) const;
	/** @brief Builds a read-only adapter from actual current core, physical and sun/matrix identities. */
	bool BuildTransmittanceInput(GPUParticlesTransmittance::Input& result, bool includeMetadata = true) const;
	/** @brief Offers current world geometry to the shared surface producer, without a camera draw or sort. */
	void BuildTransmittanceSurfaceDraws(GPUParticlesTransmittance::Input& input);
	/** @brief Returns true if any loaded emitter currently routes to L4 transmittance. */
	bool HasConfiguredTransmittanceCasters() const noexcept;
	/** @brief Consumer-only Early production; never advances simulation. */
	void ProduceTransmittance();
	/** @brief Ends L4 publication on pool/definition invalidation. */
	void InvalidateTransmittance();
	/** @brief Releases L4 device resources after ending borrowed passes. */
	void ResetTransmittance();
	/** @brief Explicit L4 shader retry path used by the feature cache clear. */
	void ClearTransmittanceShaders();
	GPUParticlesTransmittance::Producer transmittance;
	GPUParticlesTransmittance::Mode transmittanceMode = GPUParticlesTransmittance::Mode::Off;
	GPUParticlesTransmittance::Configuration transmittanceConfiguration;
	/** @brief Observes Utility shadowmask bindings for the one-shot native sun shadow probe. */
	void ObserveMeshSunShadowUtilityBeforeDraw(ID3D11DeviceContext* context, uint32_t srvSlot,
		ID3D11ShaderResourceView* mainShadowSRV, ID3D11ShaderResourceView* sceneDepthSRV,
		ID3D11Buffer* b0, ID3D11Buffer* b2, ID3D11Buffer* b12) noexcept;
	/** @brief Captures the Utility shadowmask render target for the one-shot native sun shadow probe. */
	void ObserveMeshSunShadowUtilityAfterDraw(ID3D11DeviceContext* context) noexcept;

	/** @brief Session-only controls and pure CPU submission facts; never queries an old Field. */
	void DrawTransmittanceSettings();
	void DrawTransmittanceDiagnostics();
	/** @brief Independent late diagnostic, admitted/deduplicated by the outer post-process hook. */
	void DrawTransmittanceDiagnostic(ID3D11RenderTargetView* target);
	GPUParticlesTransmittance::Diagnostic transmittanceDiagnostic;
	GPUParticlesTransmittance::SubmissionHistory transmittanceHistory;
	int transmittanceCascade = 0, transmittanceLayer = 0;
	float transmittanceTravelDepth = 1;
	static_assert(GPUParticlesTransmittance::MaximumSlots == kMaxParticleCapacity);

	/**
	 * @brief Reloads every emitter INI from disk, replacing the current list.
	 * @param a_reloadAssets True also drops and re-reads the texture / point cloud
	 *        caches. False keeps them, which is what a capacity change wants: the
	 *        definitions are rebuilt but the same files are still valid, and reloading
	 *        every DDS and cloud on a slider drag would hitch for no reason.
	 */
	void LoadEmitters(bool a_reloadAssets = true);

	/**
	 * @brief Asks the named emitter for one burst, served on the next frame.
	 * @details The event driven half of burst mode (docs/particle-emission-pool.md
	 * section 7.4): a swing, a cast or a footfall calls one of these instead of waiting
	 * out [Burst] Interval, and the emitter answers on the next Draw() through the same
	 * path an automatic burst takes. Matched against [Emitter] Name, not the file name.
	 *
	 * @note CPU side only, and game thread only: it writes the emitter list that Draw()
	 *       also walks. Nothing here touches the D3D state.
	 * @return Number of emitters the request was recorded on, 0 when nothing matched.
	 */
	uint32_t TriggerBurstByName(const std::string& a_name);
	/** @brief Asks the emitter at a_index in load order for one burst; see the above. */
	uint32_t TriggerBurstByIndex(size_t a_index);
	/** @brief Asks every loaded emitter for one burst; see TriggerBurstByName(). */
	uint32_t TriggerAllBursts();

	/**
	 * @brief Captures the fixed world anchor: the eye plus the camera's own forward
	 *        direction times the anchor distance.
	 * @details The point is fixed in the world, so rotating the camera does not move
	 * it - which is the whole point: the shadow's numbers then change only because
	 * the camera's own matrices changed, not because the point did.
	 *
	 * The direction comes out of the view matrix the particle draw actually used
	 * this frame (lastPerFrame.cameraViewInverse), not out of a camera object, so the
	 * anchor is placed by the same matrix the production projects with.
	 */
	void CaptureShadowAnchor();

	/**
	 * @brief Runs the fixed world anchor probe and reads its numbers back.
	 * @details Two steps, deliberately apart:
	 *
	 *   1. the probe pass: one pixel into a one pixel target, publishing the
	 *      production's shadow terms for the anchor into a UAV, and a copy of that
	 *      UAV into a staging buffer;
	 *   2. the read back: the staging buffer is mapped with DO_NOT_WAIT, so a copy
	 *      that has not reached the GPU yet is skipped instead of waited for.
	 *
	 * A blocking Map here would stall the CPU on the GPU every time the probe ran
	 * (docs/issues/performance.md), and the probe's pixel shader writes to a UAV,
	 * which would cost the particle pass its early-Z rejection if it were bound
	 * there - so the probe is a pass of its own, long after the sprites are drawn.
	 */
	void RunShadowAnchorProbe();

	/**
	 * @brief Maps the probe's staging buffer without blocking and stores the numbers.
	 * @details S_FALSE means the copy has not reached the GPU yet: the numbers are
	 * simply not there this frame and the next attempt reads them. Any other
	 * failure switches the probe off, because a read back that cannot work is not
	 * worth retrying every frame.
	 */
	void ReadBackShadowAnchor();

	/**
	 * @brief Moves the anchor onto its node, when it is bound to one and following.
	 * @details Idempotent and cheap: it reads the node's own world transform on the
	 * CPU - no GPU read back, no stall - and writes the anchor's position. It is
	 * called before the probe uploads the anchor and before the overlay draws the
	 * marker, so both see the same position.
	 *
	 * A node that cannot be resolved leaves the anchor exactly where it was and
	 * clears nodeValid. It never falls back to the player or to the origin: a
	 * silent jump would make the numbers describe a point nobody can see.
	 */
	void UpdateShadowAnchorFollow();

	/**
	 * @brief Puts the anchor at the selected emitter's resolved world origin.
	 * @details The same ResolveWorldOrigin() the draw uses this frame, so the anchor
	 * is the point the cloud is really emitted from - not the INI position and not
	 * the player's reference position, but whatever the emitter actually resolves to.
	 *
	 * The result is a FIXED world point: an emitter that follows the player keeps
	 * moving, the anchor does not. Bind to the node instead to follow it.
	 */
	void PlaceShadowAnchorAtEmitterOrigin();

	/**
	 * @brief Binds the anchor to the selected emitter's resolved engine node.
	 * @details The anchor then follows that node (see UpdateShadowAnchorFollow()).
	 * An emitter whose attachment did not resolve cannot be bound: the anchor keeps
	 * the source it had instead of silently moving to the INI or the player source.
	 */
	void BindShadowAnchorToEmitterNode();

	/**
	 * @brief Stops the follow and keeps the anchor's current position.
	 * @details The binding is kept, so the panel can still say which node the
	 * anchor was on and the follow can be resumed. Freezing is how a point that
	 * moves is measured while the camera only turns.
	 */
	void FreezeShadowAnchor();

	/**
	 * @brief Starts following the bound node again.
	 * @details The anchor jumps back onto the node's current position, which is
	 * where it was when it was frozen.
	 */
	void ResumeShadowAnchorFollow();

	/**
	 * @brief Drops the node binding; the anchor stays a fixed point where it is.
	 * @details The position is kept, so the numbers that were measured at it stay
	 * meaningful; only the binding and the following are gone.
	 */
	void ReleaseShadowAnchorFollow();
	void OnSceneReset();
	void OnMainMenuOpened();
	void GameLoaded() override;
	void LoadBindings();
	void UpdateBinderForFrame(float a_simDt, bool a_paused);
	void OnBinderClear();
	void EnqueueBinderObjectLoaded(RE::FormID a_formID, bool a_loaded);
	void EnqueueBinderEquipActor(uint32_t a_rawHandle);
	void EnqueueBinderMagicEffectApply(uint32_t a_targetHandle, RE::FormID a_magicEffectId);
	void EnqueueBinderProjectileLaunch(uint32_t a_projHandle, RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned);
	void EnqueueBinderProjectileImpact(uint32_t a_projHandle, RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned);
	void EnqueueBinderHazard(uint32_t a_hazardHandle, RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned);
	void EnqueueBinderExplosion(RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned);
	void OnBinderAnimEvent(uint32_t a_rawHandle, std::string_view a_eventTag, bool a_isPlayer);
	bool IsControlPlaneReady() const noexcept;
	uint64_t ApiSpawnInstance(const GPUParticlesSpawnDesc* a_desc) noexcept;
	bool ApiSetDynamicOverrides(uint64_t a_token, const GPUParticlesDynamicOverrides* a_overrides) noexcept;
	bool ApiTriggerBurst(uint64_t a_token, uint32_t a_count) noexcept;
	bool ApiStopInstance(uint64_t a_token, bool a_drain) noexcept;
	bool PapyrusPlayOneShot(std::string_view a_preset, RE::TESObjectREFR* a_target, std::string_view a_nodeName, float a_duration);
	bool PapyrusPlayOneShotAtPosition(std::string_view a_preset, float a_x, float a_y, float a_z, float a_duration);
	bool PapyrusAttach(std::string_view a_preset, RE::TESObjectREFR* a_target, std::string_view a_nodeName, std::string_view a_tag);
	bool PapyrusDetach(RE::TESObjectREFR* a_target, std::string_view a_tag, bool a_drain);
	bool PapyrusTriggerBurst(RE::TESObjectREFR* a_target, std::string_view a_tag, int32_t a_count);
	static const GPUParticlesAPI_v1* GetAPI() noexcept;
	static bool RegisterPapyrusFunctions(RE::BSScript::IVirtualMachine* a_vm);

private:
	void RetireMeshSunShadowDiagnostics() noexcept;
	void InvalidateMeshSunShadowCapture(const char* why) noexcept;
	void RunMeshSunShadowProducerAudit() noexcept;
	void FinishMeshSunShadowCapture() noexcept;
	void EnsureUpdatedForFrame(GPUParticlesFrame::Phase a_phase);
	bool PrepareParticleUpdate();
	void CreateUpdateShaders();
	bool updateShaderCompilationAttempted = false;
	void SynchronizePausedSources();
	void MarkStaticSourcesDiscontinuous(bool a_cancelInFlightContact = true) noexcept;
	GPUParticlesFrame::Lifecycle frameLifecycle;
	std::optional<uint32_t> earlyConsumersFrame;
	std::shared_ptr<GPUParticlesSunShadow::Runtime> meshSunShadow;
	PerFrameData updateTiming{};
	uint32_t updatedSlotCount = 0;
	bool sourcesWerePaused = false;
	bool updatePanelVisible = false;
	static constexpr float kWorldWindBaseSpeed = 350.0f;
	float3 frameWorldWind = float3(0.0f, 0.0f, 0.0f);
	float3 SampleFrameWorldWind(bool a_paused) const noexcept;

	/** @brief Recreates the structured buffer holding all particle state. */
	void CreateParticleBuffer();
	/**
	 * @brief Recreates the buffers the depth sort works in.
	 * @details Sized to the largest render group, because the sort runs on one group
	 * at a time and a group holds the particles of every emitter that shares its
	 * draw. Called from SetupResources() and from Draw() whenever the groups changed
	 * size, so it follows the same rule as the particle buffer itself: created once
	 * per size, never per frame (see Reset()).
	 */
	void CreateSortResources();
	/**
	 * @brief Whether the sort buffers can serve this frame's groups.
	 * @details Asks for the capacity the biggest group needs and for the views
	 * the sort passes bind, so a rebuild that failed half way through cannot
	 * leave a group drawn from a list that is too short or from a buffer whose
	 * view is missing.
	 *
	 * @param a_maxEntries The biggest group of this frame, in entries.
	 * @return True when the sort can run.
	 */
	bool SortResourcesUsable(uint32_t a_maxEntries) const;
	/**
	 * @brief Sorts the particles of one render group back to front.
	 * @details Runs the four sort passes for the whole group and leaves the sorted
	 * list in sortSortedSlotBuffer. The group is sorted as ONE list: the emitters
	 * share the histogram and the per bin counters, so their particles interleave
	 * by depth instead of one emitter's whole block being drawn over the other's
	 * (docs/design/depth-sorting.md).
	 */
	void SortRenderGroup(const RenderGroup& a_group);
	/**
	 * @brief Whether this emitter's sprites are tested against the scene depth.
	 * @details The per emitter decision: [Emitter] DepthTest = On / Off override the
	 * panel's master toggle, Inherit follows it. The answer decides which depth
	 * state the draw binds, and therefore which render group the emitter belongs to.
	 */
	static constexpr bool IsUnifiedSortedEmitter(const EmitterDefinition& a_definition) noexcept
	{
		return !a_definition.volume && (a_definition.blendMode == BlendMode::Alpha || a_definition.blendMode == BlendMode::Additive);
	}
	uint32_t DynamicInstanceBase() const noexcept
	{
		return static_cast<uint32_t>(emitters.size());
	}
	uint32_t DynamicInstanceCapacity() const noexcept
	{
		return dynamicSuperblocks > 0 ? kMaxDynamicInstances : 0u;
	}
	uint32_t TotalInstanceTableRows() const noexcept
	{
		return DynamicInstanceBase() + DynamicInstanceCapacity();
	}
	bool EmitterOccluded(const EmitterDefinition& a_definition) const;
	/**
	 * @brief Rebuilds the render groups from the current emitters.
	 * @details Alpha emitters group by effective depth state, not by the INI spelling.
	 * Additive is order independent and keeps its per-emitter draw.
	 */
	/** @brief Returns the number of VisiblePrimitive sort entries this emitter consumes. */
	uint32_t EmitterSortEntryCount(const EmitterDefinition& a_definition) const;
	void BuildRenderGroups();
	/**
	 * @brief Fills the per emitter render data and uploads it.
	 * @details The render path reads the emitters out of a structured buffer indexed
	 * by the particle's emitterIndex, because the grouped draw has no per emitter
	 * constant buffer to bind.
	 *
	 * @param a_shadowStrength The fraction of the directional shadow's reading that is
	 * applied to the lit emitters, 0 to 1. It is 0 while the shadow map or the
	 * directional shadow data is not there, so the shadow is not read at all then.
	 */
	void UploadEmitterRenderData(const ParticleLighting::Frame& frame);
	/** @brief Constructs material/curve fields without light, camera or render targets. */
	void BuildEmitterRenderData();
	/** @brief Prepares physical consumers after core publication; never fails the core update. */
	void PreparePhysicalInputs();
	/**
	 * @brief Recreates the compact draw list and the indirect draw arguments.
	 * @details Both are fixed size, so this only runs from SetupResources: once at
	 * device init and again whenever the render targets are recreated. Doing it per
	 * frame is what dropped the frame rate before (see Reset()).
	 */
	void CreateCullingResources();
	/** @brief Compiles the simulation, culling, vertex and pixel shaders. */
	void CreateShaders();
	/** @brief Parses a single emitter INI. */
	bool LoadEmitterIni(const std::filesystem::path& a_path, EmitterDefinition& a_definition);
	/**
	 * @brief Resolves the emitter's emission origin in absolute world space.
	 * @details The INI Shape/Position, or the player's own reference position
	 * (player->GetPosition()) while FollowPlayer is on. Draw() needs the same value
	 * in order to keep EmitterDefinition::previousWorldPosition in step with what it
	 * uploads, so both callers share this instead of duplicating the follow logic.
	 *
	 * A third branch short circuits both of those: while the panel's source override is
	 * on (GPUParticles::sourceOverride) the origin is the probe triplet as is, which is
	 * the channel the three preset buttons write (section 17.9).
	 *
	 * An attached node wins over all of the above: while EmitterDefinition::attachNode is
	 * set, the origin is that node's `world.translate`, i.e. the same value the engine's own
	 * particle systems inherit from the node they hang under. That is what makes the panel's
	 * attachment test meaningful - the cloud must then follow a world object rather than the
	 * emitter configuration.
	 */
	float3 ResolveWorldOrigin(const EmitterDefinition& a_definition) const;
	/**
	 * @brief Resolves every Settings::Attachments entry into its EmitterDefinition.
	 * @details Called at the end of LoadEmitters() and after the panel edits an attachment,
	 * so both the rebuild path and the interactive path end up with the same state. An
	 * attachment whose source root or index path no longer resolves clears the definition's
	 * attachNode and leaves the spec in place, which is what lets the panel report it as
	 * unresolved rather than silently dropping it.
	 */
	void ApplyAttachments();
	/**
	 * @brief Prints the whole attachment table and every emitter's resolved state.
	 * @details The panel shows one emitter at a time, so a stray attachment on another
	 * emitter is invisible there; this puts the table and the resolved state side by side
	 * in the log, which is what makes "only the emitter I picked followed the node" a
	 * readable line rather than something to be reproduced in game.
	 * @param a_reason What triggered the print, for the log line.
	 */
	void LogAttachmentTable(const char* a_reason);
	/** @brief Root NiAVObject of a node source, or nullptr when that source is unavailable. */
	static RE::NiAVObject* GetSourceRoot(int a_source, RE::ObjectRefHandle* a_owner = nullptr);
	/** @brief Walks a child index path from a_root; nullptr when any step is out of range. */
	static RE::NiAVObject* FollowNodePath(RE::NiAVObject* a_root, const std::vector<uint32_t>& a_path);
	/** @brief Human readable name of a node source, for the panel and the log. */
	static const char* NodeSourceName(int a_source);
	/**
	 * @brief Absolute world position of a node source's reference, or false when unavailable.
	 * @details Independent of the node transform: this is TESObjectREFR::data.location, i.e. the
	 * engine's own placement of the object, which is what makes it usable as a cross check when
	 * a node pivot is suspected of not meaning what it appears to mean.
	 */
	static bool GetSourceRefPosition(int a_source, float3& a_out);
	/** @brief Rebuilds scannedNodes from the requested source, for the panel's picker. */
	void ScanNodesForGui(int a_source);
	/** @brief Recursive half of ScanNodesForGui. */
	void WalkScannedNodes(RE::NiAVObject* a_object, std::vector<uint32_t>& a_path, int a_depth);
	/** @brief Attaches the emitter selected in the panel to the node selected in the list. */
	void AttachSelectedEmitter();
	/** @brief Removes the attachment of the emitter selected in the panel. */
	void DetachSelectedEmitter();
	/**
	 * @brief Fills the GPU emitter parameters for the given definition.
	 * @details a_worldOrigin and the definition's previousWorldPosition are both
	 * absolute world space; the consumers (RenderVS.hlsl, CullCS.hlsl) subtract
	 * PerFrameData::cameraPosAdjust, see docs/particle-emission-pool.md section 4.2.
	 */
	struct EmissionScheduleResult
	{
		uint32_t rateCount = 0;
		uint64_t uncappedRateCount = 0;
		uint32_t autoBurst = 0;
		uint64_t manualBurst = 0;
		uint32_t burstSpawnCount = 0;
		uint32_t pointBurstCount = 0;
		float burstTime = 1.0f;
		uint32_t totalSpawnCount = 0;
	};
	static EmissionScheduleResult AdvanceEmissionSchedule(
		const EmitterDefinition& a_definition,
		GPUParticlesKernel::EmissionClockState& a_clock,
		float a_deltaTime,
		float a_travelDistance,
		float a_surfaceArea,
		float a_rateScale,
		uint32_t a_logicalQuota,
		uint64_t a_manualBurstParticles) noexcept;
	EmitterData BuildEmitterData(const EmitterDefinition& a_definition, const float3& a_worldOrigin, uint32_t a_emitterIndex, uint32_t a_slotBase, uint32_t a_spawnCount) const;
	/**
	 * @brief Fills a_frame's matrices and camera position, i.e. everything the draw projects with.
	 * @details Reads the engine's per frame buffer live and copies the matrices verbatim - no
	 * inverse, no rebuild, no normalisation - because every derived variant tried before this one
	 * was wrong in its own way (docs/issues/camera-space-saga.md section 39.11). a_frame's
	 * padding0 selector bit decides whether the shader projects with the pair or with the engine's
	 * own pre-multiplied product; both are uploaded either way, so switching costs nothing.
	 *
	 * @param a_frame                  Block to fill; padding0's other bits are preserved.
	 * @param a_cameraPosAdjustOut     Receives the position the shader subtracts.
	 * @param a_cameraPosAdjustEngineOut Receives the engine buffer's own CameraPosAdjust, for the
	 *                                 diagnostic that compares the two.
	 * @param a_sourceOut              Receives the source that was selected.
	 * @return True when a usable camera was found. False means neither the CPU side mirror
	 *         nor a read back produced one: the block then carries no matrices, and the
	 *         caller must not upload it as it stands, because zero matrices would be
	 *         reported as this frame's valid ones.
	 */
	bool ResolveCameraMatrices(PerFrameData& a_frame, float3& a_cameraPosAdjustOut, float3& a_cameraPosAdjustEngineOut, MatrixSource& a_sourceOut);
	/**
	 * @brief Drops the particle probe results, because they describe slots of a buffer
	 *        that has just been rebuilt.
	 * @details The pool and the emitters are the two things a probe reading describes, so
	 * this runs when either of them is rebuilt. It does NOT run on a frame that carries no
	 * measurement: the last reading stays until then (docs/issues/performance.md).
	 */
	void InvalidateParticleProbes();
	float ResolveEmissionSurfaceArea(const EmitterDefinition& a_definition, size_t a_emitterIndex) const;
	/**
	 * @brief Slot count of the pool the loaded emitters occupy.
	 * @details Step 3 of docs/particle-emission-pool.md section 10: the sum of every
	 * emitter's requested MaxParticles, clamped to ParticleCapacity. The requests are
	 * INI content and do not change with the capacity, so this tracks ParticleCapacity
	 * in both directions - which is what lets Draw() notice a shrink or a grow and
	 * rebuild the pool. The FCFS quotas sum to the same number once LoadEmitters has
	 * run, so CreateParticleBuffer() still sizes the buffers from it.
	 */
	uint32_t ComputeTotalSlots() const;
	/**
	 * @brief (Re)builds occludeDepthStates for the current Settings::DepthFuncMode.
	 * @details Lazy, the same way Draw() compiles its shaders lazily: SetupResources() builds
	 * them for the initial value and Draw() calls this again when the panel's comparison probe
	 * moved. A no op when they already match, so the per frame path is one integer compare.
	 */
	void EnsureDepthStates();

	/**
	 * @brief Resolves every emitter's texturePath into the shared texture array.
	 * @details One slice per unique path, so N emitters sharing a DDS load it once.
	 * Called after LoadEmitters() parsed the definitions, and again after a device reset
	 * (the array is a device object). A path that fails to load leaves that emitter with
	 * kNoTexture, i.e. the procedural sprite, and does not affect the others.
	 *
	 * Every slice of a texture array has the same size and the same format, so the
	 * sprites are normalised: they are decoded to 8 bit RGBA, resized to the largest
	 * width and height among them and given a full mip chain. See
	 * docs/design/depth-sorting.md section 6 for why the sprites share one array.
	 */
	void LoadEmitterTextures();
	/** @brief Drops the texture array and clears every definition's resolved slice. */
	void ClearEmitterTextures();
	/**
	 * @brief Builds the one transparent pixel the array holds when no sprite is usable.
	 * @details The pixel shader always samples the array, so the array has to exist even
	 * when every emitter fell back to the procedural sprite. The slice number of such an
	 * emitter is kNoTexture, and the shader branches on it before it samples, so the
	 * placeholder is never read.
	 */
	void CreatePlaceholderTextureArray();

	/**
	 * @brief Loads / reuses the point cloud of every [Shape] Type = PointCloud emitter.
	 * @details Same lifetime model as the texture registry: one Buffer per unique CSV,
	 * shared by every emitter that names it. The definition keeps a non-owning pointer
	 * plus the entry count, which is what EmitCS.hlsl reads through its t0 SRV.
	 */
	void LoadPointClouds();
	/** @brief Drops the point cloud cache and clears every definition's pointer. */
	void ClearPointClouds();
	/** @brief Loads one CSV point cloud into a structured buffer; false when unusable. */
	bool LoadPointCloudFile(const std::string& a_relativePath, const std::filesystem::path& a_iniFolder, uint32_t& a_countOut, eastl::unique_ptr<Buffer>& a_bufferOut,
		std::vector<GPUParticlesContact::Vec3>* a_contactOut = nullptr, uint32_t a_contactAvailable = 0, bool a_contactOnly = false);
	/** @brief Lowercased, backslash separated key used to deduplicate asset paths. */
	static std::string NormalizeAssetPath(const std::string& a_path);

	/**
	 * @brief Every file an asset reference may resolve to, in the order they are tried.
	 * @details A content path is written relative to the game's Data folder, but three
	 * forms have to work for that to be true in practice:
	 *
	 *   1. "textures\\fire.dds"      -> <game>\\Data\\textures\\fire.dds
	 *   2. "Data\\textures\\fire.dds"-> the same file; the redundant prefix is stripped
	 *   3. "C:\\abs\\fire.dds"       -> an absolute path, used as it is
	 *
	 * On top of that the file is looked for next to the INI that named it, so an emitter
	 * folder that ships its own art does not need a path that reaches out of it. A path
	 * that walks out of its folder is refused rather than resolved.
	 *
	 * The list is a list of attempts, not a list of answers: the caller opens each entry
	 * in turn and takes the first one that opens, because whether a file exists is
	 * exactly the question the caller is trying to answer.
	 *
	 * @param a_reference The path as written in the INI.
	 * @param a_iniFolder Folder of the INI that named it; the last fallback.
	 * @return The candidates, empty when the reference is unusable.
	 */
	std::vector<std::filesystem::path> ResolveAssetCandidates(const std::string& a_reference, const std::filesystem::path& a_iniFolder) const;

	/**
	 * @brief Folders the emitter INI files may live in, in the order they are tried.
	 * @details The same two forms as the asset paths: the game's own Data folder, taken
	 * from the running executable, and the game root relative form Community Shaders
	 * uses for its own resources. The first one that is a directory wins.
	 */
	std::vector<std::filesystem::path> ResolveEmitterDirectories() const;

	/**
	 * @brief One loaded DDS, shared by every emitter that declares the same path.
	 * @details The sprite itself lives in the texture array (emitterTextureArray); this
	 * entry only remembers which file the slice was taken from.
	 */
	struct EmitterTexture
	{
		std::string path;
	};
	/** @brief DDS registry; an emitter's textureIndex is an index into this vector. */
	std::vector<EmitterTexture> emitterTextures;
	/** @brief normalized path -> index into emitterTextures. */
	std::unordered_map<std::string, uint32_t> textureIndexByPath;
	/**
	 * @brief Every emitter's sprite, one slice per distinct texture file.
	 * @details The grouped draw renders several emitters at once and each of them may
	 * have its own sprite, so the sprites have to be reachable from one binding: a
	 * texture array with one slice per distinct file. The emitters that name the same
	 * file share a slice, exactly as they shared a texture before.
	 */
	eastl::unique_ptr<Texture2D> emitterTextureArray;
	/** @brief Rebuilds four usage-specific Independent DDS pools and all slice indices. */
	void LoadMaterialTextures();
	std::array<eastl::unique_ptr<Texture2D>, 4> materialTextureArrays;
	/** Mesh caster optical-depth slices are admitted after, and cannot resize, the legacy arrays. */
	eastl::unique_ptr<Texture2D> meshShadowOpticalDepthArray;

	/** @brief One loaded point cloud, shared by every emitter that names the CSV. */
	struct PointCloudAsset
	{
		eastl::unique_ptr<Buffer> buffer;
		uint32_t count = 0;
		std::vector<GPUParticlesContact::Vec3> contactPoints;
	};
	/** @brief normalized path -> point cloud. */
	std::unordered_map<std::string, PointCloudAsset> pointClouds;

	struct NativeContactRuntime
	{
		using Work = GPUParticlesContact::Work;
		std::vector<GPUParticlesContact::Particle> particles;
		std::shared_ptr<Work> pending, ready, building, recycled;
		GPUParticlesContact::Scene scene;
		uint64_t revision = 1, pool = 0;
		bool resetRanges = false, attempted = false, published = false, allocationFailed = false;
		uint32_t publishedSlots = 0;
		struct SampleWindow { uint32_t frame = 0; bool sampled = false; };
		std::array<SampleWindow, 2> sampleWindows{};
		bool ShouldSample(uint32_t frame, bool publishedBatch) noexcept
		{
			auto& window = sampleWindows[publishedBatch ? 0u : 1u];
			if (window.sampled && frame - window.frame < 60u) return false;
			window = { frame, true };
			return true;
		}
		winrt::com_ptr<ID3D11Device> device;
		std::unique_ptr<Buffer> rows;
		std::unique_ptr<ConstantBuffer> constants;
		eastl::unique_ptr<Buffer> spansBuffer;
		uint32_t spansCapacity = 0;
		eastl::unique_ptr<Buffer> chunksBuffer;
		uint32_t chunksCapacity = 0;
		std::array<std::vector<GPUParticlesContact::ContactPublishSpan>, 3> pendingPublishSpans;
		std::vector<uint64_t> dynamicContactInitializedTokens;
		struct DynamicContactMotionState
		{
			uint64_t token = 0;
			float3 prevOrigin{};
			const void* nodeIdentity = nullptr;
			bool initialized = false;
		};
		std::vector<DynamicContactMotionState> dynamicContactMotion;
		bool contactPoseDirty = false;
		bool contactPosePublishedLastFrame = false;
		std::vector<uint32_t> publishedContactFollowIds;
		std::vector<uint32_t> lastPublishedContactFollowIds;
		float accumulatedDt = 0.0f;
		std::array<winrt::com_ptr<ID3D11ComputeShader>, 4> publishShaders;
	};
	std::unique_ptr<NativeContactRuntime> nativeContact;
	uint32_t nativeContactSlots = 0, nativeContactEmitters = 0, tier1ContactSlots = 0;
	uint32_t TotalContactSlots() const noexcept { return nativeContactSlots + tier1ContactSlots; }
	bool nativeContactSuspended = false;
	void ObserveNativeContactPause(bool paused) noexcept;
	void InvalidateNativeContact(bool clearRanges) noexcept;
	void RetireNativeContact() noexcept;
	std::atomic<bool> shaderCacheClearRequested{ false };
	void ApplyShaderCacheClear();
	bool PrepareNativeContactFrame(float dt, bool paused);
	void FinishNativeContactFrame();
	bool DispatchNativeContactBatch(uint32_t variant, std::span<const GPUParticlesContact::ContactPublishSpan> spans, bool anyData);
	void AdvanceDynamicContactInstances(float dt, const GPUParticlesNativeInputs::Inputs::Update* a_native = nullptr);
	void StepNativeContactBackend(float a_deltaTime, const GPUParticlesNativeInputs::Inputs::Update& a_native);
	void AdvanceNativeContactEmitter(EmitterDefinition&, uint32_t emitterIndex, uint32_t variant, float dt,
		GPUParticlesNativeInputs::Velocity inheritedVelocity, GPUParticlesNativeInputs::SourceTicket nativeSource);
	/** @brief Uses the same resolved emitter owner as the live source, never a new target selection. */
	RE::ObjectRefHandle NativeEmitterSource(const EmitterDefinition& definition) const;
	struct alignas(16) EmitSubFrameCBData
	{
		uint32_t burstSpawnCount = 0;
		float burstTime = 1.0f;
		uint32_t pad[2]{};
	};
	static_assert(sizeof(EmitSubFrameCBData) == 16);
	std::unique_ptr<ConstantBuffer> nativeBirthVelocityBuffer;
	bool nativeBirthVelocityAttempted = false;
	std::unique_ptr<ConstantBuffer> emitSubFrameBuffer;
	bool emitSubFrameAttempted = false;

	struct RibbonFlow
	{
		GPUParticlesRibbon::History history;
		GPUParticlesRibbon::EmitterData data;
		uint64_t sequence = 0, sourceIdentity = 0;
		double phase = 0;
		bool sourceValid = false, resetNeeded = true, wasPaused = false;
		uint32_t bindingKind = UINT32_MAX;
		int bindingAnchor = -1, bindingSource = -1;
		RE::NiPointer<RE::NiAVObject> sourceNode;
		winrt::com_ptr<ID3D11ShaderResourceView> streamInput;
		winrt::com_ptr<ID3D11UnorderedAccessView> streamOutput;
	};
	static_assert(sizeof(RibbonFlow) <= 256 + 192, "Ribbon CPU state exceeds frozen per-flow budget");
	struct RibbonRuntime
	{
		bool available = false, pending = true;
		uint64_t resourceGeneration = 0, mainGeneration = 0, allocatedBytes = 0;
		uint32_t frame = UINT32_MAX;
		std::vector<RibbonFlow> flows;
		static constexpr uint32_t kMaxDynamicRibbonFlows = 16u;
		struct DynamicRibbonBinding
		{
			uint64_t token = 0;
			uint32_t presetEmitterIndex = UINT32_MAX;
			uint32_t globalInstanceId = UINT32_MAX;
			uint32_t slotBase = 0;
			uint32_t quota = 0;
			uint32_t groupEntryBase = 0;
			uint32_t historyBase = 0, historyCapacity = 0;
			uint32_t chainBase = 0, chainCapacity = 0;
			uint32_t endpointBase = 0, segmentBase = 0, maxSubdivisions = 1;
			bool active = false;
		};
		uint32_t staticFlowCount = 0;
		uint32_t endpointCount = 0;
		std::vector<DynamicRibbonBinding> dynamicBindings;
		std::unique_ptr<Buffer> history, slots, receipts, streams, endpoints, segments, counters, emitters;
		std::unique_ptr<ConstantBuffer> constants;
		winrt::com_ptr<ID3D11ComputeShader> emit, chain, reset, prepare, segment;
	} ribbonRuntime;
	uint64_t ribbonIdentityCounter = 0;
	struct alignas(16) RibbonDrawData { uint32_t entries, planes, resourceLow, resourceHigh, frame, mainLow, mainHigh, flags; };
	using RibbonSortOutput = GPUParticlesRibbon::SortOutput;
	static_assert(sizeof(RibbonDrawData)==32 && offsetof(RibbonDrawData,entries)==0 && offsetof(RibbonDrawData,planes)==4 && offsetof(RibbonDrawData,resourceLow)==8 && offsetof(RibbonDrawData,resourceHigh)==12 && offsetof(RibbonDrawData,frame)==16 && offsetof(RibbonDrawData,mainLow)==20 && offsetof(RibbonDrawData,mainHigh)==24 && offsetof(RibbonDrawData,flags)==28);
	struct RibbonPointData { float irradianceRed, irradianceGreen, irradianceBlue; uint32_t validEpoch; };
	static_assert(sizeof(RibbonPointData)==16 && offsetof(RibbonPointData,irradianceRed)==0 && offsetof(RibbonPointData,irradianceGreen)==4 && offsetof(RibbonPointData,irradianceBlue)==8 && offsetof(RibbonPointData,validEpoch)==12);
	struct RibbonDrawPlan { uint32_t entries=0, planes=1, dense=UINT32_MAX; std::unique_ptr<ConstantBuffer> constants, crossConstants; };
	struct RibbonConsumer {
		bool attempted=false, available=false, ready=false, pointReady=false;
		uint32_t pointCount=0, frame=UINT32_MAX, constantCount=0;
		uint64_t generation=0, mainGeneration=0;
		std::unique_ptr<Buffer> points;
		winrt::com_ptr<ID3D11VertexShader> vertex, sortedVertex, crossVertex;
		winrt::com_ptr<ID3D11PixelShader> pixel[2];  // regular and clip-probe
		winrt::com_ptr<ID3D11ComputeShader> sort;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		winrt::com_ptr<ID3D11RasterizerState> rasterizer;
		std::vector<std::unique_ptr<ConstantBuffer>> emitters, configurations, outputs;
		std::vector<RibbonDrawPlan> draws;
	} ribbonConsumer;
	/** @brief Creates only optional consumer resources, isolating failures from the old renderer. */
	void PrepareRibbonConsumerResources();
	/** @brief Prepares every Ribbon and legacy emitter constant before the first submission. */
	bool PrepareRibbonDraws();
	/** @brief Binds a pre-uploaded draw identity without mapping, allocating or advancing sources. */
	bool BindRibbonDraw(uint32_t entries,uint32_t planes,uint32_t dense,uint32_t& instances);
	/** @brief Revokes Ribbon publication; explicit invalidation permits a matching private rebuild. */
	void InvalidateRibbon(bool allowRebuild);
	/** @brief Builds only actual Ribbon partitions, isolating allocation and shader failures. */
	void PrepareRibbonResources();
	/** @brief Resolves source availability and full node pose without origin/static fallback. */
	GPUParticlesRibbon::Source TryResolveRibbonSource(EmitterDefinition&, RibbonFlow&);
	/** @brief Advances historical sources and freezes chain source inputs once in Early. */
	void AdvanceRibbonSources(float deltaTime, bool paused);
	/** @brief Prepares ordered chain receipts before the unchanged main-pool Emit dispatch. */
	bool BeginRibbonBirths(EmitterDefinition&, uint64_t requested, uint32_t& spawnCount);
	/** @brief Consumes receipts only after main simulation has completed. */
	void FinishRibbonChain(EmitterDefinition&);
	bool BeginDynamicRibbonBirths(uint32_t dense, uint32_t maxSamples, uint64_t requested, uint32_t& spawnCount);
	void FinishDynamicRibbonChain(uint32_t dense);
	/** @brief Builds and publishes camera-independent endpoints and bounded segment references. */
	void PublishRibbonFrame(bool advanced);
	struct RibbonFrameState
	{
		uint32_t frame = 0;
		uint64_t resourceGeneration = 0, mainGeneration = 0;
		winrt::com_ptr<ID3D11ShaderResourceView> endpoints, segments, emitters;
	};
	/** @brief Queries CPU submission identity; device quarantine remains gated by stream.valid. */
	bool QueryRibbonFrameState(uint32_t frame, RibbonFrameState& result) const;
	/** Cross resources are rebuilt only with the main pool; unavailable Cross never becomes Billboard. */
	eastl::unique_ptr<Buffer> crossStateBuffer, crossProbeStaging, crossEmitterBuffer;
	eastl::unique_ptr<ConstantBuffer> crossEmitterCB;
	struct CrossDrawConstants
	{
		uint32_t entries = 0, planes = 0;
		eastl::unique_ptr<ConstantBuffer> buffer;
	};
	std::vector<CrossDrawConstants> crossDrawConstants;
	std::vector<GPUParticlesCross::EmitterData> crossSnapshot;
	std::shared_ptr<GPUParticlesMeshMainRuntime> meshRuntime;
	uint64_t meshMainGeneration = 0, meshConfigurationGeneration = 0;
	bool meshDataLoaded = false;
	/** @brief Queue owned Mesh requests against the engine Data resolver root. */
	void QueueMeshAssets();
	/** @brief Resolve all requests and transactionally admit a matched Mesh plan before births. */
	void PrepareMeshResources();
	/** @brief Upload full Mesh poses once in the existing Early frame transaction. */
	void PrepareMeshFrame();
	/** @brief Called only after the point producer's exact same-frame upload. */
	void PublishMeshPointInputs(ID3D11Buffer* constants, std::span<ID3D11ShaderResourceView* const, 9> views, ID3D11SamplerState* sampler, uint32_t frame);
	/** @brief Actual admitted triangle materials, including slot PBR under a global Unlit default. */
	bool MeshWantsPointLighting() const;
	/** @brief Validated legacy-only center-output prefix; Mesh PS evaluates frozen lights directly. */
	uint32_t LegacyPointSlotCount() const;
	/** @brief The original non-Mesh consumers determine baseline ownership of shared inputs. */
	bool LegacyWantsPointLighting() const;
	/** @brief Clear same-frame publication before any producer failure or replacement. */
	void RevokeMeshPointInputs();
	/** @brief Reuses the native window's same-generation point upload without repeating legacy compute. */
	bool TryReuseMeshPointInputs(ParticleLighting::Frame& frame, ID3D11ShaderResourceView*& result) const;
	/** @brief Budget candidate shared inputs against all current/retired Mesh resources. */
	bool AdmitMeshPointAllocation(uint64_t bytes, uint64_t cpuBytes = 0);
	/** @brief True only for an admitted emitter and the exact current main/frame identity. */
	bool MeshReady(uint32_t emitterIndex) const;
	/** @brief Draw a mixed transparent list without advancing simulation; Opaque uses the native surface window. */
	bool DrawMeshGroup(const RenderGroup& group, bool sorted, ParticleLighting::Frame& lightingFrame);
	/** @brief Reuses frozen Cross/Ribbon metadata with an exact bridge or legacy fallback draw identity. */
	bool BindMeshLegacyGeometry(const RenderGroup& group, uint32_t& instances);
	/** @brief Freeze mixed groups and private sort CBs atomically; rollback keeps the native plan without allocating. */
	bool PrepareMeshGroups();
	/** @brief Publish final mixed bases into pre-created CBs without mutating legacy-only rollback packets. */
	bool PrepareMeshSortPackets();
	ID3D11Buffer* MeshSortEmitterCB(uint32_t emitterIndex) const;
	ID3D11Buffer* MeshSortRibbonOutputCB(uint32_t emitterIndex) const;
	uint32_t crossResourceGeneration = 0;
	uint64_t crossSnapshotGeneration = 0;
	bool crossAvailable = false, crossSnapshotValid = false, crossShaderCompilationAttempted = false;
	/** @brief Lazily compiles only the opt-in Cross variants, independently of baseline failures. */
	void CreateCrossShaders();
	winrt::com_ptr<ID3D11ComputeShader> crossEmitCS, crossSimulateCS;
	winrt::com_ptr<ID3D11ComputeShader> emitBatchedCrossCS, simulateBatchedCrossCS;
	winrt::com_ptr<ID3D11ComputeShader> emitBatchedMeshCS, simulateBatchedMeshCS;
	winrt::com_ptr<ID3D11VertexShader> crossRenderVS, crossRenderVSSorted;
	uint32_t crossEmitterCapacity = 0;
	winrt::com_ptr<ID3D11RasterizerState> crossRasterizer;
	/** @brief Creates the compact auxiliary partition as part of the main pool transaction. */
	void CreateCrossResources();
	/** @brief Resolves one same-update orientation/configuration snapshot for compute and draw. */
	void BuildCrossSnapshot();
	/** @brief Shared same-generation readiness predicate for update, grouping, upload and draw. */
	bool CrossReady() const;
	/** @brief Uploads the last simulation snapshot; never resolves nodes from menu draws. */
	bool UploadCrossSnapshot(bool disableDisplayOnFailure = true);
	/** @brief Prepares every Cross draw upload transaction before any group is marked consumed. */
	bool PrepareCrossDraws();
	/** @brief Binds prepared plane expansion without allocation or Map; false never truncates a draw. */
	bool BindCrossDraw(uint32_t entries, uint32_t planes, uint32_t& instances);
	/** @brief Optional existing-panel readback: aggregates invalid live auxiliary states in its sampled window. */
	void DiagnoseCrossState(EmitterDefinition& definition, const ParticleData* particles, uint32_t firstSlot, uint32_t count);
	eastl::unique_ptr<Buffer> particleBuffer;
	/**
	 * @brief Per emitter freelist of free pool slots, partitioned exactly like the
	 *        slot ranges: region [slotBase, slotBase + quota) holds the local indices
	 *        of that emitter's free slots.
	 * @details One buffer serves every emitter because the regions line up with the
	 * slot ranges; see docs/particle-emission-pool.md section 3.4. EmitCS.hlsl pops
	 * from it, SimulateCS.hlsl pushes back onto it one frame later, which is what
	 * keeps the two passes from fighting over a slot.
	 */
	eastl::unique_ptr<Buffer> deadListBuffer;
	/**
	 * @brief One stack pointer per emitter into deadListBuffer.
	 * @details deadCountBuffer[i] counts the free entries in emitter i's region and
	 * is where the next push lands, so it starts at that emitter's quota.
	 */
	eastl::unique_ptr<Buffer> deadCountBuffer;
	/**
	 * @brief Compact list of slot indices that survived CullCS.hlsl.
	 * @details Holds one uint per particle slot and is never read through the SRV
	 * while the culling pass has its UAV bound.
	 */
	eastl::unique_ptr<Buffer> visibleListBuffer;
	/**
	 * @brief Indirect draw arguments, see kDrawArgsCount.
	 * @details InstanceCount is windowed onto its own raw UAV, which is what lets
	 * the culling pass publish the list length without a CPU readback.
	 */
	eastl::unique_ptr<Buffer> indirectArgsBuffer;
	/**
	 * @brief Single-element counter the culling pass increments with InterlockedAdd to
	 *        publish the visible list length. CopySubresourceRegion then moves it into
	 *        the indirect argument block, because DRAWINDIRECT_ARGS cannot carry a UAV.
	 */
	eastl::unique_ptr<Buffer> countBuffer;
	/**
	 * @brief Staging mirror of countBuffer, so the CPU can read the visible list length
	 *        back through Map instead of guessing it.
	 * @details Only D3D11_USAGE_STAGING can be opened with D3D11_MAP_READ, and its
	 * descriptor has to mirror countBuffer (structured, one uint32) for CopyResource to
	 * accept the pair. It is only filled on the frames the settings panel is open, because
	 * a readback stalls the pipeline for the rest of that frame.
	 */
	eastl::unique_ptr<Buffer> countStagingBuffer;
	/**
	 * @brief Staging mirror of deadCountBuffer, i.e. one live count per emitter.
	 * @details Filled while the settings panel is open, and only then: the panel shows
	 * how many particles each emitter actually keeps alive, which is the number that
	 * makes pool starvation visible (docs/particle-emission-pool.md section 14.5). It is
	 * also why the model is not forbidden here - reading the freelist occupancy is the
	 * cheapest possible readback (4 bytes per emitter) compared to walking the particle
	 * buffer. The panel is a menu, so the stall lands where it cannot be felt.
	 */
	eastl::unique_ptr<Buffer> deadCountStaging;
	/**
	 * @brief Emitter count deadCountStaging was built for.
	 * @details The staging buffer has to mirror deadCountBuffer, which is sized by the
	 * emitter count, so it is recreated when that count changes and never per frame
	 * (see the Reset() note about per frame resource creation).
	 */
	uint32_t deadCountStagingCapacity = 0;
	/**
	 * @brief Staging mirror the ParticlePos readout reads an emitter's newest slots through.
	 * @details kProbeSlots structured slots, mirrored by CopySubresourceRegion out of the
	 * middle of the particle buffer: the region [slotBase + quota - kProbeSlots, slotBase +
	 * quota) is where the emitter's freshest particles are (EmitCS.hlsl pops the freelist from
	 * the top), so the readout reports a particle that is actually part of the visible cloud
	 * instead of an empty slot. Created with the pool rather than per frame for the reason
	 * Reset() gives - a frame never allocates a resource - and only filled while the settings
	 * panel is open, because Map stalls the pipeline.
	 */
	eastl::unique_ptr<Buffer> particleProbeStaging;
	/**
	 * @brief Clip probe written by RenderPS.hlsl and read back by Draw().
	 * @details Holds the view space position the VERTEX shader computed for one fragment, so the CPU
	 * prediction and the GPU result can be compared field by field with no inversion and no
	 * assumption about how the engine linearises depth - both of which made the earlier, indirect
	 * probes inconclusive. Layout and the reason for a byte address buffer are in RenderPS.hlsl.
	 */
	eastl::unique_ptr<Buffer> clipProbeBuffer;
	/** @brief Staging mirror of clipProbeBuffer; see kClipProbeWords. */
	eastl::unique_ptr<Buffer> clipProbeStaging;
	/**
	 * @brief Flag buffer RenderPS.hlsl stores 1 into when any fragment ran.
	 * @details A separate resource rather than a slice of the payload buffer because Buffer owns one
	 * UAV per object, so two views over one resource would overwrite each other. It also keeps "no
	 * fragment ran" distinguishable from "a fragment ran and published zeroes".
	 */
	eastl::unique_ptr<Buffer> clipProbeFlagBuffer;
	/** @brief Staging mirror of clipProbeFlagBuffer, so both are read back in one frame. */
	eastl::unique_ptr<Buffer> clipProbeFlagStaging;
	/**
	 * @brief The fixed world anchor probe's payload buffer; see kAnchorProbeWords.
	 * @details Written by the probe's pixel shader through its UAV and read back
	 * through anchorProbeStaging. DEFAULT usage on purpose: it is the GPU that writes
	 * it, and a DEFAULT buffer can be the source of a CopyResource into a staging
	 * mirror (a DYNAMIC buffer cannot be copied out of).
	 */
	eastl::unique_ptr<Buffer> anchorProbeBuffer;
	/** @brief Staging mirror of anchorProbeBuffer, mapped with DO_NOT_WAIT. */
	eastl::unique_ptr<Buffer> anchorProbeStaging;
	/**
	 * @brief The one pixel render target the anchor probe draws into.
	 * @details The probe's pixel shader has to have a target, but nothing reads it:
	 * the numbers leave through the UAV. One pixel, so the probe costs nothing.
	 */
	eastl::unique_ptr<Texture2D> anchorProbeTarget;
	/** @brief The captured anchor, uploaded to the probe; see ShadowAnchorDiagnostics. */
	eastl::unique_ptr<ConstantBuffer> anchorProbeCB;
	/** @brief Whether a copy into the staging mirror is waiting to be read. */
	bool anchorProbePending = false;
	/**
	 * @brief The frame the pending probe ran on.
	 * @details The numbers leave the GPU a frame or more after the probe ran, so
	 * the frame they are READ back on is not the frame they were MEASURED on.
	 * The panel reports the measured one.
	 */
	uint32_t anchorProbeFrame = 0;
	uint32_t anchorProbeMapFrame = 0;
	uint32_t anchorProbeLightFrame = 0;
	float3 anchorProbeWorld{};
	/** @brief Whether the read back failed and the probe was switched off. */
	bool anchorProbeFailed = false;
	eastl::unique_ptr<ConstantBuffer> emitterCB;
	eastl::unique_ptr<ConstantBuffer> perFrameCB;
	/**
	 * @brief The pool slot of each entry of the emitter being sorted.
	 * @details One entry per slot of the emitter, in the emitter's local numbering; the
	 * scatter pass copies them into sortSortedSlotBuffer.
	 */
	eastl::unique_ptr<Buffer> sortSlotBuffer;
	/**
	 * @brief The distance bin of each entry of the emitter being sorted.
	 * @details Parallel to sortSlotBuffer. Written by the build pass, read by the
	 * histogram and scatter passes.
	 */
	eastl::unique_ptr<Buffer> sortKeyBuffer;
	/**
	 * @brief The sorted list the vertex shader reads, back to front.
	 * @details One entry per slot of the emitter, holding the pool slot that belongs
	 * there. The dead slots are in it as well and collapse to nothing in the vertex
	 * shader, which is what keeps the draw's instance count the emitter's quota.
	 */
	eastl::unique_ptr<Buffer> sortSortedSlotBuffer;
	/**
	 * @brief How many entries fall into each distance bin, then the base offset of each.
	 * @details The histogram the scan pass writes and the scatter pass reads. The scan
	 * rewrites it in place, so one buffer serves both roles
	 * (docs/design/depth-sorting.md).
	 */
	eastl::unique_ptr<Buffer> sortBinBuffer;
	/**
	 * @brief How many entries of each bin the scatter pass has placed so far.
	 * @details Cleared before every scatter pass, because the bins of the previous frame
	 * would otherwise still be in it.
	 */
	eastl::unique_ptr<Buffer> sortRankBuffer;
	/**
	 * @brief Largest render group the sort buffers were sized for.
	 * @details The sort works on one render group at a time, so the buffers only have
	 * to be as large as the biggest group - the sum of the quotas of the emitters in
	 * it - and not as large as the pool (docs/design/depth-sorting.md). Draw()
	 * compares this against the current maximum and rebuilds the buffers when the
	 * two disagree.
	 */
	uint32_t sortCapacity = 0;
	/** @brief The render groups of this frame, rebuilt by BuildRenderGroups(). */
	std::vector<RenderGroup> renderGroups;
	/**
	 * @brief The per emitter render data, one entry per emitter.
	 * @details The grouped draw has no per emitter constant buffer, so the vertex and
	 * the pixel shader look the emitter up here by the particle's emitterIndex.
	 */
	eastl::unique_ptr<Buffer> emitterRenderDataBuffer;
	/**
	 * @brief CPU side staging copy of the render data.
	 * @details Holds the active static + dynamic rows uploaded into emitterRenderDataBuffer.
	 */
	eastl::vector<EmitterRenderData> emitterRenderDataScratch;
	eastl::vector<EmitterRenderData> physicalMaterialScratch;
	eastl::unique_ptr<Buffer> physicalMaterialBuffer;
	uint32_t physicalMaterialCapacity = 0;
	uint64_t physicalMaterialGeneration = 0;
	PhysicalInputs physicalInputs;
	/** @brief Number of entries the render data buffer holds; 0 when it does not exist. */
	uint32_t renderDataCapacity = 0;
	/**
	 * @brief Whether the missing depth sort has already been reported.
	 * @details The report is per session, not per frame: an emitter that asks for alpha
	 * while the sort is unavailable would otherwise write the same warning every frame.
	 */
	bool sortFallbackReported = false;
	winrt::com_ptr<ID3D11BlendState> additiveBlendState;
	/** @brief ONE / INV_SRC_ALPHA for the sorted path. The pixel shader is shared with Additive. */
	winrt::com_ptr<ID3D11BlendState> premultipliedBlendState;
	GPUParticlesSceneMotion::BlendVariants sceneMotionBlends;
	/**
	 * @brief The sprite sampler RenderPS.hlsl reads at s1.
	 * @details MIN_MAG_MIP_LINEAR with clamped addressing, i.e. the state the shader's
	 * inline sampler block used to claim. The shader cannot carry that state itself
	 * (shader model 5 gives an inline sampler a register and reads the state from the
	 * slot at runtime), so the C++ side owns it - docs/issues/texture-array.md.
	 */
	winrt::com_ptr<ID3D11SamplerState> linearClampSampler;
	/**
	 * @brief Depth states the occlusion pass picks between, indexed by Settings::DepthFuncMode.
	 * @details Both are always built together, so the per frame cost is one pointer swap
	 * instead of a device call inside the draw loop; depthStateFunc records which comparison
	 * they were built with so a settings change knows to rebuild them (EnsureDepthStates).
	 * DepthWriteMask is ZERO and the stencil is untouched: this pass is tested against the
	 * scene's depth, it must not add to it, or every effect drawn after this one - and every
	 * other particle - would be measured against a depth no geometry produced.
	 */
	winrt::com_ptr<ID3D11DepthStencilState> occludeDepthStates[2];
	/**
	 * @brief The state an emitter that is NOT occluded gets while the depth view is bound.
	 * @details Not a nicety: a null depth stencil state means the D3D11 *default* state, which
	 * has depth testing enabled and DepthWriteMask ALL. With the main depth stencil view bound
	 * that would hide every [Emitter] DepthTest = Off emitter behind geometry anyway, and it
	 * would write particle depths into the scene's buffer for the effects drawn after this
	 * pass to compare against. So the opt out path needs its own explicit "no test, no write"
	 * state; a null *view* is the only case where the null state is equivalent.
	 */
	winrt::com_ptr<ID3D11DepthStencilState> noDepthTestState;
	/** @brief Settings::DepthFuncMode value occludeDepthStates was built with, -1 before that. */
	int depthStateFunc = -1;
	/**
	 * @brief Set by Draw() once it has reported whether the occlusion pass can run.
	 * @details One line per session rather than per frame: it names the main depth stencil
	 * view, whether the two depth states exist, the comparison and soft particle UV path in
	 * use, and - the one that is not obvious from the outside - whether the deferred chain's
	 * depth SRV and that stencil view are two views of the same texture, in which case D3D11
	 * unbinds the SRV while the draw has the view bound and the soft particle fade reads a
	 * null slot for that frame (see the note in Draw()).
	 */
	bool depthDiagnosticsLogged = false;
	/**
	 * @brief Value Draw() writes into the per frame block's spare dword for RenderPS.hlsl.
	 * @details Bit 0 asks the pixel shader to sample the scene depth with the rasterizer's own
	 * positionCS instead of the vertex shader's screenUV (Settings::SoftParticleUVPath). It
	 * rides in PerFrameData::padding0, a word the simulation never reads, rather than as a new
	 * field: the block is mirrored by four shaders, and growing it for a probe that is going
	 * away would make every one of them part of the change.
	 */
	static constexpr uint32_t kPerFrameFlagSoftUVPositionCS = 1u;
	/**
	 * @brief Bit position of the projection probe inside PerFrameData::padding0.
	 * @details Bits 1-4 of the same spare dword, next to the soft particle UV flag above: the
	 * value is Settings::ProjectionProbe, i.e. a DebugProjectionMode, and RenderVS.hlsl reads
	 * it as `(GPUParticles_Flags >> shift) & mask`. It rides in that dword because that is the
	 * word the two other shaders already treat as free - the block is mirrored by four shaders,
	 * and a probe that is going away should not grow it. An out of range value is clamped on
	 * the CPU side, so a hand edited settings file cannot select a mode without a branch.
	 */
	static constexpr uint32_t kPerFrameFlagProjectionShift = 1u;
	/**
	 * @brief Number of bits kPerFrameFlagProjectionShift reserves; see DebugProjectionMode.
	 * @details 4 bits (0-15) for the eleven modes the enum now carries, and no more: the dword
	 * is shared with bit 0 and the two compute shaders declare it, so the width is bounded by
	 * the room left, not by the enum.
	 */
	static constexpr uint32_t kPerFrameFlagProjectionMask = 0xFu;
	/**
	 * @brief The material diagnostic bits inside PerFrameData::padding0.
	 * @details Bits 0-6 of that spare dword are taken - the soft particle UV probe (bit 0),
	 * the projection probe (bits 1-4), the terrain view projection selector (bit 5) and the
	 * magenta tint (bit 6) - so the diagnostics start at bit 7. The dword is read by all
	 * four shaders that mirror the block, so a few more bits in it change nothing in the
	 * GPU layout: no field is added and no buffer grows.
	 */
	static constexpr uint32_t kPerFrameFlagDiagWhiteRGB = 1u << 7;
	/** @brief The texture's alpha is ignored; see MaterialDiagnostics. */
	static constexpr uint32_t kPerFrameFlagDiagIgnoreAlpha = 1u << 8;
	/** @brief The emitter's colour key is not applied; see MaterialDiagnostics. */
	static constexpr uint32_t kPerFrameFlagDiagBypassColorKey = 1u << 9;
	/** @brief The soft particle fade and the near fade are not applied; see MaterialDiagnostics. */
	static constexpr uint32_t kPerFrameFlagDiagBypassFade = 1u << 10;
	/** @brief The exponential height fog is not applied; see MaterialDiagnostics. */
	static constexpr uint32_t kPerFrameFlagDiagBypassFog = 1u << 11;
	/** @brief The output carries the straight colour; see MaterialDiagnostics. */
	static constexpr uint32_t kPerFrameFlagDiagStraightOutput = 1u << 12;
	/**
	 * @brief Bit position of the diagnostic view inside PerFrameData::padding0.
	 * @details Two bits, holding a MaterialView: the material, the sprite's own colour or
	 * the sprite's coverage.
	 */
	static constexpr uint32_t kPerFrameFlagDiagViewShift = 13u;
	/** @brief Number of bits the diagnostic view occupies; see MaterialView. */
	static constexpr uint32_t kPerFrameFlagDiagViewMask = 0x3u;
	/**
	 * @brief Bit position of the diagnostic alpha count inside PerFrameData::padding0.
	 * @details Two bits, holding the number of times the texture's alpha is applied to the
	 * colour: none, once or twice.
	 */
	static constexpr uint32_t kPerFrameFlagDiagAlphaShift = 15u;
	/** @brief Number of bits the diagnostic alpha count occupies. */
	static constexpr uint32_t kPerFrameFlagDiagAlphaMask = 0x3u;
	/**
	 * @brief Bit position of the material stage diagnostic mode inside PerFrameData::padding0.
	 * @details Bits 17-18, above the legacy material diagnostics (which end at bit 16).
	 * The value is a MaterialStageDiagnosticMode: off, the stage's own colour, the
	 * stage-local error or the cumulative error. It rides in the same spare dword, so
	 * the GPU layout does not change.
	 */
	static constexpr uint32_t kPerFrameFlagStageDiagModeShift = 17u;
	/** @brief Number of bits the stage diagnostic mode occupies. */
	static constexpr uint32_t kPerFrameFlagStageDiagModeMask = 0x3u;
	/**
	 * @brief Bit position of the observed material stage inside PerFrameData::padding0.
	 * @details Bits 19-20, holding a MaterialStage: the sample, the colour key, the
	 * soft and near fade, or the fog.
	 */
	static constexpr uint32_t kPerFrameFlagStageDiagStageShift = 19u;
	/** @brief Number of bits the observed material stage occupies. */
	static constexpr uint32_t kPerFrameFlagStageDiagStageMask = 0x3u;
	/**
	 * @brief Bit position of the stage diagnostic input inside PerFrameData::padding0.
	 * @details Bit 21, holding a MaterialStageInput: the sprite's own colour or a fixed
	 * colour carrying the sprite's real alpha.
	 */
	static constexpr uint32_t kPerFrameFlagStageDiagInputShift = 21u;
	/** @brief Number of bits the stage diagnostic input occupies. */
	static constexpr uint32_t kPerFrameFlagStageDiagInputMask = 0x1u;
	/**
	 * @brief Bit position of the fixed colour inside PerFrameData::padding0.
	 * @details Bits 22-23: 0 white, 1 red, 2 green, 3 blue. The colour is a constant,
	 * so a darkening that shows up with it belongs to the stage chain and not to the
	 * sprite's own pixels.
	 */
	static constexpr uint32_t kPerFrameFlagStageDiagFixedShift = 22u;
	/** @brief Number of bits the fixed colour occupies. */
	static constexpr uint32_t kPerFrameFlagStageDiagFixedMask = 0x3u;
	/**
	 * @brief The material's colour comes from the sprite's own RGB; see Settings::UseTextureColor.
	 * @details Bit 24 of PerFrameData::padding0, above the material stage diagnostics (which
	 * end at bit 23). It is a shipping setting and not a diagnostic, so it is not part of the
	 * mutual exclusion of the two diagnostic groups. Read by RenderPS.hlsl alone: the
	 * selection happens there, before the material is composed.
	 */
	static constexpr uint32_t kPerFrameFlagUseTextureColor = 1u << 24;
	/**
	 * @brief Bit position of the shadow diagnostic mode inside PerFrameData::padding0.
	 * @details Bits 25-27, above the colour source flag (bit 24). The value is a
	 * ShadowDiagnosticMode: off, the shadow's visibility, the cascade selection and
	 * range, the shadow's coverage, the raw VSM reading or the distance fade's
	 * contribution. It rides in the same spare dword, so the GPU layout does not
	 * change and no buffer grows.
	 *
	 * The shadow diagnostic is a THIRD group, next to the legacy material diagnostics
	 * and the material stage diagnostics, and the three are mutually exclusive: while
	 * a shadow diagnostic is on, the material diagnostics are not packed at all.
	 */
	static constexpr uint32_t kPerFrameFlagShadowDiagModeShift = 25u;
	/** @brief Number of bits the shadow diagnostic mode occupies. */
	static constexpr uint32_t kPerFrameFlagShadowDiagModeMask = 0x7u;
	/** @brief Bit 29 of PerFrameData::padding0: isolate 1.0x T5 screen-space bounce light in pixel shaders. */
	static constexpr uint32_t kPerFrameFlagDebugIsolateBounce = 1u << 29u;
	/**
	 * @brief Slots the ParticlePos readback copies per emitter, i.e. the width of its window.
	 * @details 32 slots * 48 bytes = 1536 bytes per emitter, copied into a staging mirror that
	 * is created once with the pool (see CreateParticleBuffer) instead of walking all of it.
	 * The window sits at the END of the emitter's range on purpose: EmitCS.hlsl pops the
	 * freelist from the top, so slotBase + quota - 1 is the slot the emitter is currently
	 * filling and local slot 0 is the one that has been free longest. A window at the start of
	 * the range would be empty exactly when the emitter is busy.
	 */
	static constexpr uint32_t kProbeSlots = 32;
	/**
	 * @brief Words in the clip probe payload buffer: viewPos.xyz as raw float bits, then positionCS.w.
	 * @details Written by one 128 bit InterlockedExchange per fragment (see RenderPS.hlsl), so the four
	 * values in the log always come from the same fragment and none of them is derived. The written
	 * flag lives in a separate buffer so a legitimate payload of zeroes cannot be mistaken for "no
	 * fragment ran"; see kClipProbeFlagWords.
	 */
	static constexpr uint32_t kClipProbeWords = 4;
	/** @brief Words in the clip probe flag buffer, written with 1 by any fragment that ran. */
	static constexpr uint32_t kClipProbeFlagWords = 1;
	/** @brief One main-shader compile attempt per explicit cache/resource generation. */
	bool shaderCompilationAttempted{};
	winrt::com_ptr<ID3D11VertexShader> renderVS;
	/** @brief RenderVS.hlsl compiled with GPUPARTICLES_VISIBLE_LIST, draws the compact list. */
	winrt::com_ptr<ID3D11VertexShader> renderVSCulled;
	/**
	 * @brief RenderVS.hlsl compiled with GPUPARTICLES_SORTED_LIST, draws the depth sorted
	 *        list the sort passes build.
	 * @details Same file as the two variants above, so the billboard maths cannot drift
	 * apart between them; only the source of the slot index differs
	 * (docs/design/depth-sorting.md).
	 */
	winrt::com_ptr<ID3D11VertexShader> renderVSSorted;
	/** @brief Shared premultiplied material output; only OM's blend state changes. */
	winrt::com_ptr<ID3D11PixelShader> renderPS;
	/**
	 * @brief RenderPS.hlsl compiled with GPUPARTICLES_CLIP_PROBE: the diagnostic variant.
	 * @details The clip probe publishes a fragment's position from the PIXEL shader into a
	 * UAV, and that is not free: D3D11 runs the depth test before a shader that writes to
	 * a UAV, so the whole particle pass loses its early-Z rejection, and every fragment
	 * that overlaps the same address serialises on it. The probe is therefore a variant of
	 * its own - the shipping draw never declares the UAV at all
	 * (docs/issues/performance.md).
	 */
	winrt::com_ptr<ID3D11PixelShader> renderPSProbe;
	/** @brief Freeze shared LLF, shadow, and room inputs once per frame without launching compute lighting. */
	bool PrepareFrozenPointInputs(ParticleLighting::Frame& frame, bool wanted, bool publishMesh = false);
	struct FrozenPointInputs
	{
		bool ready = false;
		uint32_t frame = UINT32_MAX;
		uint64_t snapshotGeneration = 0;
		uint64_t shadowEpoch = 0;
		float4x4 view{}, projection{}, invViewProj{};
		float4 camera{}, depth{};
		uint32_t clusterSize[3]{};
		uint32_t clusteredCount = 0;
		uint32_t extraCount = 0;
		uint32_t roomCount = 0;
		uint32_t maxGpuClustered = 0;
		uint32_t ownerCapacity = 0;
		bool thirdPerson = false;
		ID3D11Buffer* constants = nullptr;
		ID3D11Buffer* clusterCamera = nullptr;
		std::array<ID3D11ShaderResourceView*, 9> srvs{};
		ID3D11SamplerState* sampler = nullptr;
		ParticleLighting::TermState pointVerdict{};
		ParticleLighting::TermState localShadowVerdict{};
	};
	GPUParticlesLightProxy::Manager lightProxy;
	uint32_t lightProxyDebugMode = 0u; // Session-only: 0=Off, 1=ProxyIrradianceOnly, 2=RoutingPathColors, 3=TemporalReprojection
	std::vector<uint32_t> instanceLocalAtlasSlotPlusOne;
	std::vector<GPUParticlesLightProxy::LocalAtlasSlotInput> frameLocalAtlasSlots;
	struct PointLightingResources
	{
		std::unique_ptr<Buffer> extraLights, shadows, rooms;
		std::unique_ptr<ConstantBuffer> constants;
		std::shared_ptr<GPUParticlesMesh::Integration::PointLedger> meshLedger;
		ID3D11ShaderResourceView* activeShadowMap = nullptr;
		uint32_t extraCapacity{}, roomCapacity{}, shadowCount{};
		FrozenPointInputs frozen;
	} pointLighting;

	struct ScreenSpaceBounceTransport
	{
		ID3D11ShaderResourceView* centers = nullptr;
		bool endpoints = false;
	};
	ScreenSpaceBounceTransport EvaluateScreenSpaceBounce(const ID3D11Texture2D* mainTarget, ID3D11ShaderResourceView* directCenters);
	struct ScreenSpaceBounceResources
	{
		std::array<winrt::com_ptr<ID3D11ComputeShader>, 6> shaders;
		std::array<bool, 6> attempted{};
		std::unique_ptr<ConstantBuffer> constants;
		std::unique_ptr<Buffer> centers, endpoints;
		std::array<uint32_t, 2> capacity{}, failedCapacity{};
	} screenSpaceBounce;
	struct alignas(16) SceneLightEmitterEntry
	{
		uint4 range;
		uint4 countsAndFlags;
		float4 colorAndIntensity;
		float4 radiusParams;
		float4 falloffParams;
		float4 colorKeys[4];
		float4 sizeKeys;
	};
	static_assert(sizeof(SceneLightEmitterEntry) == 160);
	struct alignas(16) SceneLightInjectCB
	{
		float4 eyePositionAndFadeStartSq;
		uint4 limits;
		float4 fadeEndAndFlags;
		float4 frustumPlanes[6];
	};
	static_assert(sizeof(SceneLightInjectCB) == 144);
	struct SceneLightInjectResources
	{
		winrt::com_ptr<ID3D11ComputeShader> shader;
		bool compilationAttempted = false;
		std::unique_ptr<ConstantBuffer> constants;
		eastl::unique_ptr<Buffer> entries;
		eastl::unique_ptr<Buffer> owners;
		uint32_t entryCapacity = 0;
		uint32_t lastFrame = 0;
		uint32_t lastCpuBase = 0;
		uint32_t lastMaxTotal = 0;
		bool valid = false;
	} sceneLightInject;
	winrt::com_ptr<ID3D11VertexShader> motionVectorDebugVS;
	winrt::com_ptr<ID3D11PixelShader> motionVectorDebugPS;
	winrt::com_ptr<ID3D11BlendState> motionVectorDebugBlend;
	winrt::com_ptr<ID3D11RasterizerState> motionVectorDebugRaster;
	winrt::com_ptr<ID3D11DepthStencilState> motionVectorDebugDepth;
	bool motionVectorDebugAttempted = false;
	winrt::com_ptr<ID3D11ComputeShader> simulateCS;
	/** @brief EmitCS.hlsl, refills the slots the simulation retired this frame. */
	winrt::com_ptr<ID3D11ComputeShader> emitCS;
	winrt::com_ptr<ID3D11ComputeShader> clearSlabCS;
	eastl::unique_ptr<ConstantBuffer> clearSlabCB;
	winrt::com_ptr<ID3D11ComputeShader> emitBatchedCS;
	winrt::com_ptr<ID3D11ComputeShader> simulateBatchedCS;
	winrt::com_ptr<ID3D11VertexShader> renderVSBatchedSlabs;
	eastl::unique_ptr<ConstantBuffer> emitBatchedCB;
	eastl::unique_ptr<ConstantBuffer> simulateBatchedCB;
	eastl::unique_ptr<Buffer> dynamicSimDataBuffer;
	eastl::unique_ptr<Buffer> dynamicEmitPrefixBuffer;
	eastl::unique_ptr<Buffer> dynamicActiveSlabsBuffer;
	eastl::unique_ptr<Buffer> dynamicFallbackDrawSlabsBuffer;
	eastl::unique_ptr<Buffer> dynamicCrossEmitPrefixBuffer;
	eastl::unique_ptr<Buffer> dynamicCrossActiveSlabsBuffer;
	eastl::unique_ptr<Buffer> dynamicMeshEmitPrefixBuffer;
	eastl::unique_ptr<Buffer> dynamicMeshActiveSlabsBuffer;
	uint32_t dynamicSimDataCapacity = 0;
	uint32_t dynamicEmitPrefixCapacity = 0;
	uint32_t dynamicActiveSlabsCapacity = 0;
	uint32_t dynamicFallbackDrawSlabsCapacity = 0;
	uint32_t dynamicCrossEmitPrefixCapacity = 0;
	uint32_t dynamicCrossActiveSlabsCapacity = 0;
	uint32_t dynamicMeshEmitPrefixCapacity = 0;
	uint32_t dynamicMeshActiveSlabsCapacity = 0;
	std::vector<GPUParticlesBatch::EmitPrefixEntry> dynamicCrossEmitPrefixScratch;
	std::vector<GPUParticlesBatch::ActiveSlabChunk> dynamicCrossActiveSlabsScratch;
	std::vector<GPUParticlesBatch::EmitPrefixEntry> dynamicMeshEmitPrefixScratch;
	std::vector<GPUParticlesBatch::ActiveSlabChunk> dynamicMeshActiveSlabsScratch;
	std::vector<GPUParticlesBatch::InstanceSimData> dynamicSimDataScratch;
	std::vector<GPUParticlesBatch::EmitPrefixEntry> dynamicEmitPrefixScratch;
	std::vector<GPUParticlesBatch::ActiveSlabChunk> dynamicActiveSlabsScratch;
	std::vector<EmitterRenderData> dynamicRenderDataScratch;
	uint32_t dynamicTotalFastSpawns = 0;
	GPUParticlesKernel::RuntimeKernel runtimeKernel{ kMaxDynamicInstances };
	mutable std::mutex binderMutex;
	std::vector<GPUParticlesBinder::BindingRule> binderRules;
	void ValidateContactBindingFeasibility() const;
	GPUParticlesBinder::BindingScheduler binderScheduler;
	struct TrackedEffectRuleKey
	{
		GPUParticlesKernel::ActiveEffectKey effectKey{};
		uint32_t ruleIndex = 0u;
		bool operator==(const TrackedEffectRuleKey& a_other) const noexcept
		{
			return ruleIndex == a_other.ruleIndex && effectKey == a_other.effectKey;
		}
	};
	struct TrackedEffectRuleKeyHash
	{
		size_t operator()(const TrackedEffectRuleKey& a_key) const noexcept
		{
			const size_t h1 = GPUParticlesKernel::ActiveEffectKeyHash{}(a_key.effectKey);
			const size_t h2 = std::hash<uint32_t>{}(a_key.ruleIndex);
			return h1 ^ (h2 + 0x9e3779b97f4a7c15ull + (h1 << 6) + (h1 >> 2));
		}
	};
	std::unordered_map<TrackedEffectRuleKey, GPUParticlesKernel::InstanceToken, TrackedEffectRuleKeyHash> binderTrackedEffects;
	std::unordered_set<std::string> binderActiveEnvTags;
	std::unordered_set<std::string> binderActiveQuestTags;
	struct PendingObjectLoadedEvent
	{
		RE::FormID formID = 0;
		bool loaded = false;
	};
	struct PendingMagicEffectApplyEvent
	{
		uint32_t targetHandle = 0;
		RE::FormID magicEffectId = 0;
	};
	struct PendingWorldFormEvent
	{
		uint32_t targetHandle = 0;
		RE::FormID baseFormId = 0;
		float worldPos[3] = { 0.0f, 0.0f, 0.0f };
		bool isPlayerOwned = false;
	};
	std::mutex binderPendingEventsMutex;
	std::vector<PendingObjectLoadedEvent> binderPendingObjectEvents;
	std::vector<uint32_t> binderPendingEquipHandles;
	std::vector<PendingMagicEffectApplyEvent> binderPendingMagicApplyEvents;
	std::vector<PendingWorldFormEvent> binderPendingProjectileLaunches;
	std::vector<PendingWorldFormEvent> binderPendingProjectileImpacts;
	std::vector<PendingWorldFormEvent> binderPendingHazards;
	std::vector<PendingWorldFormEvent> binderPendingExplosions;
	std::unordered_map<uint32_t, std::vector<GPUParticlesKernel::InstanceToken>> binderActiveProjectileTokens;
	std::unordered_map<uint32_t, std::vector<GPUParticlesKernel::InstanceToken>> binderActiveHazardTokens;
	void ReconcileActorEquipment(RE::Actor* a_actor);
	bool ScanActorMagicEffects(RE::Actor* a_actor, const RE::NiPoint3& a_playerPos, RE::FormID a_filterEffectId = 0u);
	std::atomic<bool> binderRehydrateRequested{ false };
	float binderPollAccumulator = 0.0f;
	bool binderAnimSinkAttached = false;
	std::unordered_set<uint32_t> attachedAnimActorHandles;
	void EnsureActorAnimEventSink(const RE::ObjectRefHandle& a_source);
	uint32_t dynamicSlotBase = 0;
	uint32_t dynamicSuperblocks = 0;
	uint32_t dynamicDeadCountBase = 0;
	void ExecuteClearSlab(ID3D11DeviceContext* a_context, uint32_t a_slotBase, uint32_t a_quota, uint32_t a_deadCountIndex, bool a_resetDeadCount, uint32_t a_logicalQuota = 0);
	uint32_t ComputeStaticTotalSlots() const;
	uint32_t ComputeDynamicSuperblocks(uint32_t a_staticSlots) const;
	bool ResolveDynamicHostPosition(const GPUParticlesKernel::InstanceRecord& a_rec, float3& a_outPos, RE::NiMatrix3* a_outRotation = nullptr, const void** a_outNodeIdentity = nullptr) const;
	static float4 MatrixToUnitQuat(const RE::NiMatrix3& a_matrix) noexcept
	{
		const RE::NiPoint3 xCol = a_matrix * RE::NiPoint3(1.0f, 0.0f, 0.0f);
		const RE::NiPoint3 zCol = a_matrix * RE::NiPoint3(0.0f, 0.0f, 1.0f);
		GPUParticlesCross::Quaternion hostQ{};
		if (GPUParticlesCross::NodeOrientation({ xCol.x, xCol.y, xCol.z }, { zCol.x, zCol.y, zCol.z }, hostQ)) {
			const float lenSq = hostQ.x * hostQ.x + hostQ.y * hostQ.y + hostQ.z * hostQ.z + hostQ.w * hostQ.w;
			if (std::isfinite(lenSq) && lenSq > 1e-12f) {
				const float invLen = 1.0f / std::sqrt(lenSq);
				return float4(hostQ.x * invLen, hostQ.y * invLen, hostQ.z * invLen, hostQ.w * invLen);
			}
		}
		return float4(0.0f, 0.0f, 0.0f, 1.0f);
	}
	static float3 RotateByQuatInverse(const float4& q, const float3& v) noexcept
	{
		// Conjugate of unit quaternion (qx, qy, qz, qw) is (-qx, -qy, -qz, qw).
		const float3 qv(-q.x, -q.y, -q.z);
		const float3 t(
			2.0f * (qv.y * v.z - qv.z * v.y),
			2.0f * (qv.z * v.x - qv.x * v.z),
			2.0f * (qv.x * v.y - qv.y * v.x));
		const float3 c(
			qv.y * t.z - qv.z * t.y,
			qv.z * t.x - qv.x * t.z,
			qv.x * t.y - qv.y * t.x);
		return v + t * q.w + c;
	}
	static float4 ResolveShapeOrientationQuat(
		const ShapeDefinition& a_shape,
		bool a_rotateDirection,
		const RE::NiMatrix3* a_hostRotation,
		bool& a_outHasQuat) noexcept
	{
		const bool inheritHost =
			(a_shape.inheritHostRotation == ShapeDefinition::HostRotationMode::On) ||
			(a_shape.inheritHostRotation == ShapeDefinition::HostRotationMode::Auto && a_rotateDirection);
		if (!a_shape.hasRotation && !(inheritHost && a_hostRotation)) {
			a_outHasQuat = false;
			return float4(0.0f, 0.0f, 0.0f, 0.0f);
		}

		// Local Euler (pitch=X, yaw=Y, roll=Z in degrees, intrinsic XYZ = qZ * qY * qX)
		constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
		const float hx = a_shape.rotationDegrees.x * kDegToRad * 0.5f;
		const float hy = a_shape.rotationDegrees.y * kDegToRad * 0.5f;
		const float hz = a_shape.rotationDegrees.z * kDegToRad * 0.5f;
		const float cx = std::cos(hx), sx = std::sin(hx);
		const float cy = std::cos(hy), sy = std::sin(hy);
		const float cz = std::cos(hz), sz = std::sin(hz);
		// q = (qx, qy, qz, qw)
		float4 qLocal(
			sx * cy * cz - cx * sy * sz,
			cx * sy * cz + sx * cy * sz,
			cx * cy * sz - sx * sy * cz,
			cx * cy * cz + sx * sy * sz);
		if (!a_shape.hasRotation)
			qLocal = float4(0.0f, 0.0f, 0.0f, 1.0f);

		float4 qHost(0.0f, 0.0f, 0.0f, 1.0f);
		if (inheritHost && a_hostRotation)
			qHost = MatrixToUnitQuat(*a_hostRotation);

		// q = qHost * qLocal
		float4 q(
			qHost.w * qLocal.x + qHost.x * qLocal.w + qHost.y * qLocal.z - qHost.z * qLocal.y,
			qHost.w * qLocal.y - qHost.x * qLocal.z + qHost.y * qLocal.w + qHost.z * qLocal.x,
			qHost.w * qLocal.z + qHost.x * qLocal.y - qHost.y * qLocal.x + qHost.z * qLocal.w,
			qHost.w * qLocal.w - qHost.x * qLocal.x - qHost.y * qLocal.y - qHost.z * qLocal.z);
		const float lenSq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
		if (!std::isfinite(lenSq) || lenSq <= 1e-12f) {
			a_outHasQuat = false;
			return float4(0.0f, 0.0f, 0.0f, 0.0f);
		}
		const float invLen = 1.0f / std::sqrt(lenSq);
		a_outHasQuat = true;
		return float4(q.x * invLen, q.y * invLen, q.z * invLen, q.w * invLen);
	}

	struct HostMotionResult
	{
		bool discontinuous = false;
		float3 effectivePrevPos{};
		float travelDistance = 0.0f;
		float3 nextSmoothedNodeVelocity{};
	};

	static HostMotionResult EvaluateHostMotion(
		const float3& a_worldPos,
		const float3& a_prevPos,
		bool a_hadPrevPos,
		float a_dt,
		const void* a_nodeIdentity,
		const void* a_prevNodeIdentity,
		const float3& a_prevSmoothed,
		bool a_forceDiscontinuous = false) noexcept
	{
		HostMotionResult result{};
		const float3 delta = a_worldPos - a_prevPos;
		const float dist = delta.Length();
		if (a_forceDiscontinuous || !a_hadPrevPos || a_nodeIdentity != a_prevNodeIdentity ||
			!std::isfinite(dist) || dist > 512.0f) {
			result.discontinuous = true;
			result.effectivePrevPos = a_worldPos;
			result.travelDistance = 0.0f;
			result.nextSmoothedNodeVelocity = float3(0.0f, 0.0f, 0.0f);
			return result;
		}
		result.discontinuous = false;
		result.effectivePrevPos = a_prevPos;
		result.travelDistance = dist;
		if (!std::isfinite(a_dt) || a_dt <= 1e-4f) {
			result.nextSmoothedNodeVelocity = float3(0.0f, 0.0f, 0.0f);
			return result;
		}
		float3 rawVel = delta / a_dt;
		const float rawSpeed = rawVel.Length();
		if (!std::isfinite(rawSpeed)) {
			result.nextSmoothedNodeVelocity = float3(0.0f, 0.0f, 0.0f);
			return result;
		}
		if (rawSpeed > 2000.0f)
			rawVel *= (2000.0f / rawSpeed);
		const float alpha = 1.0f - std::exp(-a_dt * 20.0f);
		const float3 next = a_prevSmoothed + (rawVel - a_prevSmoothed) * alpha;
		if (!std::isfinite(next.x) || !std::isfinite(next.y) || !std::isfinite(next.z)) {
			result.nextSmoothedNodeVelocity = float3(0.0f, 0.0f, 0.0f);
			return result;
		}
		result.nextSmoothedNodeVelocity = next;
		return result;
	}
	void PrepareAndRunDynamicBatchedUpdate(ID3D11DeviceContext* a_context, float a_simDt, bool a_paused, const std::vector<GPUParticlesKernel::PendingSlabClear>& a_clears, bool a_fullWipe, const GPUParticlesNativeInputs::Inputs::Update* a_nativeUpdate = nullptr);
	void DrawDynamicUnsortedFallback(ID3D11DeviceContext* a_context);
	void UpdateSlabMetaTable();
	ID3D11ShaderResourceView* InstancePoseSRV() const noexcept { return instancePoseBuffer ? instancePoseBuffer->srv.get() : nullptr; }
	eastl::unique_ptr<Buffer> slabMetaBuffer;
	uint32_t slabMetaCapacity = 0;
	std::vector<GPUParticlesBatch::SlabMetaEntry> slabMetaScratch;
	eastl::unique_ptr<Buffer> instancePoseBuffer;
	uint32_t instancePoseCapacity = 0;
	std::vector<GPUParticlesBatch::InstancePoseEntry> instancePoseScratch;
	bool poseTableUploadedThisFrame = false;
	GPUParticlesDepthCollision::State depthCollision;
	bool depthCollisionDemand = false;
	std::vector<GPUParticlesBatch::DynamicRenderParticipant> dynamicRenderParticipants;
	eastl::unique_ptr<Buffer> sortWorkSpanBuffer;
	uint32_t sortWorkSpanCapacity = 0;
	struct alignas(16) SortBatchedCBData
	{
		uint32_t spanCount = 0;
		uint32_t totalEntries = 0;
		uint32_t maxPrimitives = 0;
		uint32_t pad = 0;
	};
	static_assert(sizeof(SortBatchedCBData) == 16);
	eastl::unique_ptr<ConstantBuffer> sortBatchedCB;
	winrt::com_ptr<ID3D11ComputeShader> sortBuildBatchedCS;
	GPUParticlesMeshEmission::Runtime meshEmission;
	GPUParticlesMeshSceneCapture::Manager meshSceneCapture;
	std::vector<std::shared_ptr<GPUParticlesMeshEmission::Surface>> meshEmissionSurfaces;
	winrt::com_ptr<ID3D11ComputeShader> cullCS;
	/** @brief SortBuildCS.hlsl, the slot list and the distance key of each entry. */
	winrt::com_ptr<ID3D11ComputeShader> sortBuildCS;
	/** @brief SortHistogramCS.hlsl, how many entries fall into each distance bin. */
	winrt::com_ptr<ID3D11ComputeShader> sortHistogramCS;
	/** @brief SortScanCS.hlsl, the base offset of each bin. */
	winrt::com_ptr<ID3D11ComputeShader> sortScanCS;
	/** @brief SortScatterCS.hlsl, the sorted list itself. */
	winrt::com_ptr<ID3D11ComputeShader> sortScatterCS;
	/**
	 * @brief ShadowAnchorProbe.hlsl, the vertex stage of the fixed world anchor probe.
	 * @details The probe is a pass of its own: a pixel shader that writes to a UAV
	 * costs its whole pass the early-Z rejection, and the pass that has to keep its
	 * early-Z is the particle pass (docs/issues/performance.md).
	 */
	winrt::com_ptr<ID3D11VertexShader> anchorProbeVS;
	/** @brief ShadowAnchorProbe.hlsl, the pixel stage of the fixed world anchor probe. */
	winrt::com_ptr<ID3D11PixelShader> anchorProbePS;
	eastl::vector<EmitterDefinition> emitters;
	/**
	 * @brief Rows the node picker shows; rebuilt by ScanNodesForGui().
	 * @details Strings are formatted once per scan rather than per frame, because the picker
	 * can hold hundreds of rows and the panel redraws continuously.
	 */
	std::vector<ScannedNode> scannedNodes;
	/**
	 * @brief Root the current scan walked, kept alive while the list is selectable.
	 * @details The rows store index paths, not pointers, so without this the referenced ref
	 * could unload between the scan and the "Attach" press and the path would be followed
	 * through freed memory. A NiPointer keeps the root (and therefore the subtree) alive.
	 */
	RE::NiPointer<RE::NiAVObject> scannedRoot;
	/** @brief NodeSource the current list was scanned from, so a source switch rescans. */
	int scanSource = static_cast<int>(NodeSource::ConsoleSelected);
	/** @brief Index into scannedNodes, -1 while nothing is selected. */
	int scanSelection = -1;
	/** @brief Index into emitters the picker attaches / detaches. */
	int attachTargetEmitter = 0;
	/**
	 * @brief Index into emitters the anchor panel places the anchor at.
	 * @details A picker of its own, because the anchor panel and the node picker
	 * act on different things: the anchor panel names the emitter whose CLOUD the
	 * anchor is placed in, while the node picker names the emitter whose NODE the
	 * anchor can follow. Two pickers, two emitters, no shared state to misread.
	 */
	int anchorEmitterIndex = 0;
	/** @brief Whether the next attachment rotates the emission direction with the node. */
	bool attachRotateDirection = false;
	/** @brief AttachAnchor the next attachment uses; see AttachAnchor. */
	int attachAnchor = static_cast<int>(AttachAnchor::NodeOrigin);
	/** @brief Result line of the last scan or attach press, shown next to the buttons. */
	std::string scanStatus;
	uint32_t frameIndex = 0;
	double simTimeSeconds = 0.0;
	/**
	 * @brief Camera position Draw() uploaded this frame (PerFrameData::cameraPosAdjust).
	 * @details Kept so the settings panel can show the exact value the draw used instead of
	 * querying the camera again while it renders: DrawSettings() runs after Draw() for the
	 * same frame, and a second query could differ from what the vertex shader actually saw -
	 * which is precisely the class of mistake the readout exists to catch.
	 */
	float3 lastCameraPos = float3(0.0f, 0.0f, 0.0f);
	/**
	 * @brief The engine buffer's own CameraPosAdjust from the last frame that had one.
	 * @details Kept next to lastCameraPos so the diagnostic can still print the engine's
	 * own value on a frame where the camera could not be resolved and the last valid
	 * block was used instead.
	 */
	float3 lastEngineCameraPos = float3(0.0f, 0.0f, 0.0f);
	/**
	 * @brief Per frame block Draw() last uploaded, i.e. the matrices the vertex shader projects with.
	 * @details Kept for the same reason lastCameraPos is: the panel's "where the CPU predicts this
	 * lands" readouts must run through the matrices the draw actually used, and since
	 * docs/issues/camera-space-saga.md section 39.9 those are our own upload rather than the
	 * engine's register(b12) copy. Predicting with anything else would make the readout describe a
	 * draw that did not happen - which is the class of mistake the readout exists to catch. The
	 * engine's own matrices are still read back separately and printed next to these, so a
	 * divergence between the two remains a number instead of an assumption.
	 */
	PerFrameData lastPerFrame{};
	/**
	 * @brief NDC the pixel shader reported for the sprite centre (clip probe, written by the
	 *        vertex shader's pre-expansion clip position). This is the GPU's own answer to
	 *        "where did I draw it", so it can be compared with the CPU projection above.
	 */
	float2 lastProbeNdc{};
	/** @brief True once the clip probe has reported a fragment; the panel/overlay says n/a before that. */
	bool lastProbeValid = false;
	/** @brief True once lastPerFrame holds a frame's upload; the panel prints n/a before that. */
	bool lastPerFrameValid = false;
	/**
	 * @brief Whether the directional shadow could be read in the last frame's draw.
	 * @details The shadow needs three things and every one of them may be missing: the
	 * volumetric shadow feature has to be loaded, the shadow map has to have been
	 * published and the directional shadow data has to exist (see
	 * DirectionalShadowAvailable). The shadow diagnostic draws magenta when the
	 * shadow is not there, and the panel says WHICH of the three is missing - so this
	 * is the frame's answer, not a guess made when the panel is drawn.
	 */
	ShadowAvailability lastFrameShadowAvailability = ShadowAvailability::NoFeature;
	ParticleLighting::Frame lastLightingFrame;
	/**
	 * @brief Slot count the particle and visible list buffers were last created with.
	 * @details Settings::ParticleCapacity can change at any time (the settings slider, a hand
	 * edited settings file, a settings reload) while the buffers keep their old size, so
	 * Draw() compares this against GetParticleCapacity() and rebuilds them when the two
	 * disagree. It is also the real slot count the dispatch is clamped to, which is what
	 * keeps the simulation inside the UAV even if a rebuild failed.
	 */
	uint32_t bufferCapacity = 0;
	uint32_t quotaCapacity = 0;
	/**
	 * @brief Emitter count the freelist head buffer was last created with.
	 * @details The freelist holds one head per emitter, so its size follows the emitter
	 * count rather than the slot count. An emitter added without the total slot count
	 * changing - a new INI next to the old ones, an emitter whose request was traded
	 * against another - would otherwise read its head out of bounds, and D3D11 would
	 * silently hand it the last emitter's head: two emitters sharing one freelist.
	 * Draw() compares this against the loaded emitter count and rebuilds when they
	 * disagree.
	 */
	uint32_t bufferEmitterCount = 0;
	/** @brief Session-only invalidation; cleared only after the entire particle pool is recreated. */
	bool particlePoolRebuildPending = false;
	/** @brief Slot count the simulation advanced this frame; shown in the settings UI. */
	uint32_t lastActiveParticles = 0;
	/**
	 * @brief Visible list length the culling pass published, read back from the GPU.
	 * @details Unused while frustum culling is disabled (docs/design/culling-indirect.md
	 * section 20.16): the pass that produced it does not run, so nothing updates it. Kept
	 * for the block restore together with the panel row that reads it.
	 */
	uint32_t visibleParticleCount = 0;
	/**
	 * @brief Set by DrawSettings while the GPUParticles panel is on screen, consumed by the next Draw.
	 * @details The panel's own visibility signal, and the gate every expensive diagnostic
	 * runs behind: the count and particle readbacks stall the pipeline, the screen
	 * measurement copies the whole render target twice, the clip probe costs the particle
	 * pass its early-Z rejection, and the log lines format and flush every 30th frame.
	 * The request flags behind them are sticky checkboxes, so without this gate all of
	 * that kept running after the panel was closed (docs/issues/performance.md).
	 */
	bool diagnosticsPanelVisible = false;
	/**
	 * @brief Set by DrawSettings while its panel is open, consumed by the next Draw.
	 * @details The counts are a diagnostic, so the readback is skipped on every frame
	 * nobody is looking at them. DrawSettings runs while the menu renders, which is after
	 * Draw for that same frame, so the flag it sets is picked up by the next frame's Draw.
	 * That one frame delay is irrelevant for a readout.
	 */
	bool countReadbackRequested = false;
	/**
	 * @brief Set by DrawSettings while the "measure on screen" box is ticked.
	 * @details Guards the pixel diff probe (docs/particle-emission-pool.md section 17, probe I5),
	 * which resolves the main render target and copies it into a full screen staging texture -
	 * twice, once either side of the draw - so it is the one probe that can visibly hitch. It
	 * therefore runs on demand rather than whenever the diagnostics are on, and it is deliberately
	 * not serialized: a measurement is a session thing, not a setting.
	 */
	bool screenMeasureRequested = false;
	/**
	 * @brief Whether the clip probe variant of the pixel shader may be bound.
	 * @details Session only, like screenMeasureRequested above: a diagnostic must not be
	 * able to persist into a hand edited settings file. The probe measures where the GPU
	 * actually put a particle, which is what the attachment overlay's second crosshair
	 * compares against the CPU prediction. It is off by default because it costs the
	 * particle pass its early-Z rejection (see renderPSProbe).
	 */
	bool clipProbeRequested = false;
	/** @brief Session-only toggle for DrawOverlay() crosshairs and HUD coordinates. */
	bool showDebugOverlay = false;
	/**
	 * @brief Set by the panel's source preset buttons, read by ResolveWorldOrigin().
	 * @details While it is on the emission origin IS Settings::InjectX/Y/Z, verbatim and in
	 * absolute world space: neither the INI Shape/Position, nor FollowPlayer, nor the Follow
	 * offset takes part. That is the whole point - before this switch the three preset
	 * buttons only ever moved the projection probe's input, so pressing "= Player" on a
	 * source that already sat at the player changed nothing anywhere, and the panel's own
	 * "World source" line was the proof that they had not moved the source
	 * (docs/particle-emission-pool.md section 17.9).
	 *
	 * Every emitter resolves to the same point while it is on, which is what makes the
	 * readout unambiguous, and it deliberately does NOT live in Settings: a diagnostic must
	 * not be able to persist into a hand edited settings file and pin a shipping install's
	 * emitters to one stale world position. Same discipline as screenMeasureRequested above.
	 */
	bool sourceOverride = false;
	/**
	 * @brief In-progress value of the capacity slider.
	 * @details Settings::ParticleCapacity is only written once the edit settles, because the
	 * buffers are rebuilt from it and recreating up to kMaxParticleCapacity slots on every
	 * frame of a drag would stall the game. Negative means "no edit in progress", so the next
	 * frame refills the slider from the committed value.
	 */
	int capacityEditValue = -1;

	/**
	 * @brief The gate the post processing draw goes through.
	 * @details Holds the viewport the scene was rasterised with, the frame it
	 *          belongs to, and the once-per-frame latch. The logic lives in a
	 *          header of its own so the regression probe can run the real thing.
	 */
	GPUParticlesUtil::PostProcessDrawGate drawGate;
	/**
	 * @brief Why the last post processing draw did or did not happen.
	 * @details Shown in the settings panel and printed with the stage log, so
	 *          a frame that drew nothing says why.
	 */
	GPUParticlesUtil::PostProcessDrawGate::Decision lastPostProcessDecision = GPUParticlesUtil::PostProcessDrawGate::Decision::NoViewport;
	/**
	 * @brief The render target the last post processing entry point was given,
	 *        and whether the main render target the draw binds was usable.
	 * @details The engine's target is recorded for the log only. It is NOT a
	 *          condition for the draw: the particles go into the MAIN render
	 *          target, which is what the upscale and the post processing read,
	 *          and the engine's own target is the post processing's output.
	 */
	RE::RENDER_TARGET lastPostProcessTarget = RE::RENDER_TARGETS::kNONE;
	bool lastPostProcessTargetReady = false;
	/**
	 * @brief Whether the depth buffer / render target mismatch was already reported.
	 * @details The mismatch is a configuration, not an event, so it is reported
	 *          once when it appears rather than once per frame.
	 */
	bool depthIncompatibleLogged = false;
};
