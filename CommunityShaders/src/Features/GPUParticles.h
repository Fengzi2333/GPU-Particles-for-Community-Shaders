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
		 * @brief Absolute world space eye position of the active camera this frame.
		 * @details The consumers (RenderVS.hlsl, CullCS.hlsl) subtract it from a
		 * particle's absolute world position to reach the camera relative space
		 * CameraView / CameraViewProj consume (section 4.2). It is filled from
		 * Util::GetEyePosition() (== shadowState->posAdjust.getEye(), the camera the
		 * engine is rendering with) rather than from the Globals::game::frameBufferCached
		 * snapshot or shader register(b12). The per frame cache is captured by the
		 * Map/Unmap hook and can still hold whichever pass uploaded the engine's per
		 * frame buffer last, and register(b12) is not guaranteed bound at the vertex
		 * stage; either one pointing at the wrong camera used to drag particles along
		 * with the camera in third person and TFC. Only xyz are read, w stays 0.
		 */
		float4 cameraPosAdjust;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrameData);

	/** @brief CPU side view of one INI emitter. */
	struct EmitterDefinition
	{
		std::string name;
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
	/** @brief False until the first frame has recorded a previous world origin. */
	bool emitterInitialized = false;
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
	 * @brief Number of particles this frame should emit for one emitter.
	 * @details Time mode only for now: spawnRate * deltaTime, capped by the
	 * definition's maxSpawnPerFrame and by the emitter's quota. The remainder
	 * accumulator plus the distance and burst modes are step 2 of
	 * docs/particle-emission-pool.md section 10.
	 */
	uint32_t ComputeSpawnCount(const EmitterDefinition& a_definition, float a_deltaTime, uint32_t a_totalSlots) const;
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
	eastl::unique_ptr<ConstantBuffer> emitterCB;
	eastl::unique_ptr<ConstantBuffer> perFrameCB;
	winrt::com_ptr<ID3D11BlendState> additiveBlendState;
	winrt::com_ptr<ID3D11VertexShader> renderVS;
	/** @brief RenderVS.hlsl compiled with GPUPARTICLES_VISIBLE_LIST, draws the compact list. */
	winrt::com_ptr<ID3D11VertexShader> renderVSCulled;
	winrt::com_ptr<ID3D11PixelShader> renderPS;
	winrt::com_ptr<ID3D11ComputeShader> simulateCS;
	/** @brief EmitCS.hlsl, refills the slots the simulation retired this frame. */
	winrt::com_ptr<ID3D11ComputeShader> emitCS;
	winrt::com_ptr<ID3D11ComputeShader> cullCS;
	eastl::vector<EmitterDefinition> emitters;
	uint32_t frameIndex = 0;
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
	 * @brief In-progress value of the capacity slider.
	 * @details Settings::ParticleCapacity is only written once the edit settles, because the
	 * buffers are rebuilt from it and recreating up to kMaxParticleCapacity slots on every
	 * frame of a drag would stall the game. Negative means "no edit in progress", so the next
	 * frame refills the slider from the committed value.
	 */
	int capacityEditValue = -1;
};
