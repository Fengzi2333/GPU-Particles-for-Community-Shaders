#pragma once

#include "Buffer.h"
#include "Feature.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>

/**
 * @brief GPU driven particle system driven entirely by INI emitter definitions.
 *
 * Particle state lives in a single structured buffer that is simulated on the GPU
 * every frame (SimulateCS.hlsl) and drawn as instanced camera facing billboards
 * (RenderVS.hlsl / RenderPS.hlsl). Between the two, CullCS.hlsl compacts the alive
 * and on screen slots into a small draw list and publishes its length as the
 * indirect draw argument, so dead and off screen slots never enter the vertex
 * shader. Only the emitter parameters cross the CPU/GPU boundary, so the slot
 * count costs nothing on the CPU side.
 *
 * @note Frustum culling (CullCS.hlsl and the culled RenderVS variant) is currently
 *       disabled in GPUParticles.cpp (see the note in Draw()); the members below are
 *       kept so the pass can be restored as a block.
 *
 * Emitters are content rather than settings: each one is a file in
 * Data\SKSE\Plugins\GPUParticles\Emitters\*.ini, which keeps authoring them free of
 * any code change and independent of the Community Shaders settings file.
 */
struct GPUParticles : Feature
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

	virtual inline std::string GetName() override { return "GPU Particles"; }
	virtual inline std::string GetShortName() override { return "GPUParticles"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kOther; }
	virtual bool IsCore() const override { return false; }

	/** @brief Returns a description and key feature list for the UI summary. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { "Adds a config driven GPU particle system. Emitters are declared in INI files under Data\\SKSE\\Plugins\\GPUParticles\\Emitters, simulated on the GPU and drawn as camera facing billboards. No code change is needed to add or tune an emitter.",
			{ "Simulation and rendering both run on the GPU",
				"Emitters are plain INI files, one per emitter",
				"Optional DDS sprite, with a procedural fallback",
				"Soft particles fade into the scene depth",
				"Colour and size follow four point curves",
				"Additive blending, so no per frame sorting is required",
				"Emitters can follow the player for easy testing" } };
	}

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
		// Only .x is read: the float4 keeps every key on its own 16 byte constant
		// buffer row, which is what lets the shader index into the array.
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
	static_assert(sizeof(EmitterData) == 240, "EmitterData must stay 240 bytes, see GPUParticles.hlsli");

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
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrameData);

	/**
	 * @brief How the sprites composite into the frame, from [Emitter] BlendMode.
	 * @details Only the two order independent modes exist: both can be drawn in any
	 * order, which is what keeps this feature free of a particle sort. Straight alpha
	 * blending (src.a * src + (1 - src.a) * dst) does need a back to front sort and is
	 * therefore deliberately absent - an INI asking for it is warned about rather than
	 * silently served as additive, see docs/particle-emission-pool.md section 14.
	 */
	enum class BlendMode
	{
		/** src + dst. The default, and what a fire or a spark wants. */
		Additive,
		/**
		 * @brief src + dst * (1 - src.a), with the sprite premultiplied in the shader.
		 * @details The mode smoke, dust, blood and fog want: a bright sprite still
		 * brightens, a dark one darkens instead of adding a grey box, and the opacity
		 * comes from the alpha channel rather than from the colour.
		 */
		Premultiplied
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
		EmitterCentre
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

	/** @brief CPU side view of one INI emitter. */
	struct EmitterDefinition
	{
		std::string name;
		/**
		 * @brief File name of the INI this definition was parsed from.
		 * @details Shown in the settings panel so several emitters can be told apart
		 * when they all carry the same [Emitter] Name, which the shipped default.ini
		 * does. Empty for a definition that was not loaded from a file.
		 */
		std::string fileName;
		/** @brief How the sprites composite; see BlendMode. */
		BlendMode blendMode = BlendMode::Additive;
		/** @brief Whether scene geometry hides this emitter's particles; see DepthTest. */
		DepthTest depthTest = DepthTest::Inherit;
		/** DDS path relative to the game Data folder, empty when the emitter has none. */
		std::string texturePath;
		uint32_t maxParticles = 4096;
		float spawnRate = 0.0f;
		float lifeMin = 1.0f;
		float lifeMax = 2.0f;
		/** Depth fade distance in world units; 0 draws a hard edge. */
		float softness = 0.0f;
		/** Fade out particles nearer than this to the camera; 0 disables it. */
		float softenNearFade = 0.0f;
		float3 position = float3(0.0f, 0.0f, 0.0f);
		float radius = 0.0f;
		float3 direction = float3(0.0f, 0.0f, 1.0f);
		float spread = 0.0f;
		float3 gravity = float3(0.0f, 0.0f, 0.0f);
		float speedMin = 0.0f;
		float speedMax = 0.0f;
		/**
		 * @brief Billboard size in world units at t = 0, 1/3, 2/3 and 1.
		 * @details An INI that only carries SizeStart / SizeEnd is expanded so
		 * that keys[0] == keys[1] and keys[2] == keys[3], which reproduces the
		 * old two stop blend exactly.
		 */
		float sizeKeys[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		/** @brief RGBA tint at t = 0, 1/3, 2/3 and 1. */
		float4 colorKeys[4] = {
			float4(1.0f, 1.0f, 1.0f, 1.0f),
			float4(1.0f, 1.0f, 1.0f, 1.0f),
			float4(1.0f, 1.0f, 1.0f, 0.0f),
			float4(1.0f, 1.0f, 1.0f, 0.0f)
		};
	/** @brief Distance mode: particles per world unit travelled, 0 turns it off. */
	float spawnRateDistance = 0.0f;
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
	/** @brief Burst mode: seconds between two bursts. */
	float burstInterval = 1.0f;
	/** @brief Burst mode: how many bursts may fire, -1 fires forever. */
	int32_t burstCycles = -1;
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

	};

	/**
	 * @brief User settings, serialized into the Community Shaders settings file.
	 * @details Deliberately restricted to scalars: the emitter content itself lives
	 * in INI files, and scalars keep the JSON round trip free of custom converters.
	 */
	struct Settings
	{
		bool Enabled = true;
		/**
		 * @brief Drop dead and off screen particles before the draw.
		 * @details Runs CullCS.hlsl between the simulation and the draw so only the
		 * survivors reach the vertex shader. Turning it off restores the previous
		 * behaviour of drawing every slot, which is what makes the two paths
		 * directly comparable in game.
		 */
		bool FrustumCulling = true;
		/** Global size multiplier applied on top of the emitter size curve. */
		float Scale = 1.0f;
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
		 * @brief Position the two injection modes of DebugProjectionMode project instead of
		 *        the particle's own.
		 * @details Three floats rather than one float3 so the settings file keeps holding
		 * nothing but JSON scalars, the same rule the rest of this struct follows. The
		 * panel's preset buttons fill it from the camera, the player or the last GPU
		 * readback, which are the three values worth comparing against.
		 */
		float InjectX = 0.0f;
		float InjectY = 0.0f;
		float InjectZ = 0.0f;
	};

	Settings settings;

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
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	virtual void SetupResources() override;
	virtual void Reset() override;
	virtual void ClearShaderCache() override;
	/** @brief Reads every emitter INI once all game data has loaded. */
	virtual void DataLoaded() override;
	/**
	 * @brief Simulates and draws every emitter for the current frame.
	 * @details Called from Deferred::DeferredPasses(), i.e. after the deferred
	 * composite has already filled the main render target, exactly like
	 * Effects11::DrawVolumetricRays(). Drawing this during Prepass would write
	 * the main render target before the composite runs, which leaves every
	 * other object in the frame black.
	 */
	void Draw();

	/** @brief Reloads every emitter INI from disk, replacing the current list. */
	void LoadEmitters();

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

private:
	/** @brief Recreates the structured buffer holding all particle state. */
	void CreateParticleBuffer();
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
	 */
	float3 ResolveWorldOrigin(const EmitterDefinition& a_definition) const;
	/**
	 * @brief Fills the GPU emitter parameters for the given definition.
	 * @details a_worldOrigin and the definition's previousWorldPosition are both
	 * absolute world space; the consumers (RenderVS.hlsl, CullCS.hlsl) subtract
	 * PerFrameData::cameraPosAdjust, see docs/particle-emission-pool.md section 4.2.
	 */
	EmitterData BuildEmitterData(const EmitterDefinition& a_definition, const float3& a_worldOrigin, uint32_t a_emitterIndex, uint32_t a_slotBase, uint32_t a_spawnCount) const;
	/**
	 * @brief Particles the rate modes (rate over time, rate over distance) owe this frame.
	 * @details Step 2 of docs/particle-emission-pool.md section 10, i.e. the accumulator
	 * of section 5.1: both rates add into one persistent remainder on the definition,
	 * the integer part is what gets emitted and the fraction carries over to the next
	 * frame - which is what lets a rate below one particle per frame still emit instead
	 * of rounding away to nothing every frame. The per frame cap clips the integer part
	 * only (section 5.4).
	 *
	 * @param a_definition     Emitter state, updated in place.
	 * @param a_deltaTime      Seconds since the previous frame.
	 * @param a_travelDistance World units the emission origin moved since the previous
	 *                         frame: the distance mode's input.
	 * @param a_totalSlots     The emitter's quota, the hard ceiling on what it may spawn.
	 */
	uint32_t ComputeSpawnCount(EmitterDefinition& a_definition, float a_deltaTime, float a_travelDistance, uint32_t a_totalSlots) const;
	/**
	 * @brief Particles a burst owes this frame, 0 when no burst is due.
	 * @details Step 2 of docs/particle-emission-pool.md section 10, burst mode (section
	 * 7.2). A burst is a discrete event - a muzzle flash, an eruption, a footfall - so
	 * the result is deliberately NOT subject to maxSpawnPerFrame, which exists to tame
	 * the continuous rates; the caller clamps the frame's total to the emitter's quota,
	 * which is the real ceiling.
	 */
	uint32_t UpdateBurst(EmitterDefinition& a_definition, float a_deltaTime) const;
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

	/** @brief Loads the DDS declared by the emitter that is currently simulated. */
	void LoadEmitterTexture();

	/**
	 * @brief Texture of the emitter that is currently simulated.
	 * @details Null when that emitter declares no texture or the load failed, in
	 * which case the pixel shader draws the procedural radial sprite instead.
	 */
	winrt::com_ptr<ID3D11ShaderResourceView> particleTexture;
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
	eastl::unique_ptr<ConstantBuffer> emitterCB;
	eastl::unique_ptr<ConstantBuffer> perFrameCB;
	winrt::com_ptr<ID3D11BlendState> additiveBlendState;
	/**
	 * @brief ONE / INV_SRC_ALPHA, the blend half of GPUParticles::BlendMode::Premultiplied
	 *        (the shader half of it is renderPSPremultiplied).
	 */
	winrt::com_ptr<ID3D11BlendState> premultipliedBlendState;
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
	 * @brief Slots the ParticlePos readback copies per emitter, i.e. the width of its window.
	 * @details 32 slots * 48 bytes = 1536 bytes per emitter, copied into a staging mirror that
	 * is created once with the pool (see CreateParticleBuffer) instead of walking all of it.
	 * The window sits at the END of the emitter's range on purpose: EmitCS.hlsl pops the
	 * freelist from the top, so slotBase + quota - 1 is the slot the emitter is currently
	 * filling and local slot 0 is the one that has been free longest. A window at the start of
	 * the range would be empty exactly when the emitter is busy.
	 */
	static constexpr uint32_t kProbeSlots = 32;
	winrt::com_ptr<ID3D11VertexShader> renderVS;
	/** @brief RenderVS.hlsl compiled with GPUPARTICLES_VISIBLE_LIST, draws the compact list. */
	winrt::com_ptr<ID3D11VertexShader> renderVSCulled;
	winrt::com_ptr<ID3D11PixelShader> renderPS;
	/**
	 * @brief RenderPS.hlsl compiled with GPUPARTICLES_PREMULTIPLIED, one file so the two
	 *        sprite paths cannot drift apart.
	 */
	winrt::com_ptr<ID3D11PixelShader> renderPSPremultiplied;
	winrt::com_ptr<ID3D11ComputeShader> simulateCS;
	/** @brief EmitCS.hlsl, refills the slots the simulation retired this frame. */
	winrt::com_ptr<ID3D11ComputeShader> emitCS;
	winrt::com_ptr<ID3D11ComputeShader> cullCS;
	eastl::vector<EmitterDefinition> emitters;
	uint32_t frameIndex = 0;
	/**
	 * @brief Camera position Draw() uploaded this frame (PerFrameData::cameraPosAdjust).
	 * @details Kept so the settings panel can show the exact value the draw used instead of
	 * querying the camera again while it renders: DrawSettings() runs after Draw() for the
	 * same frame, and a second query could differ from what the vertex shader actually saw -
	 * which is precisely the class of mistake the readout exists to catch.
	 */
	float3 lastCameraPos = float3(0.0f, 0.0f, 0.0f);
	/**
	 * @brief Slot count the particle and visible list buffers were last created with.
	 * @details Settings::ParticleCapacity can change at any time (the settings slider, a hand
	 * edited settings file, a settings reload) while the buffers keep their old size, so
	 * Draw() compares this against GetParticleCapacity() and rebuilds them when the two
	 * disagree. It is also the real slot count the dispatch is clamped to, which is what
	 * keeps the simulation inside the UAV even if a rebuild failed.
	 */
	uint32_t bufferCapacity = 0;
	/** @brief Slot count the simulation advanced this frame; shown in the settings UI. */
	uint32_t lastActiveParticles = 0;
	/**
	 * @brief Visible list length the culling pass published, read back from the GPU.
	 * @details Keeps its previous value while frustum culling is off, because the pass that
	 * produces it does not run then; the settings UI only reads it while culling is on.
	 */
	uint32_t visibleParticleCount = 0;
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
};
