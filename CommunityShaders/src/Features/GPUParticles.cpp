#include "GPUParticles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Effects11/D3D11StateBackup.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	GPUParticles::Settings,
	Enabled,
	FrustumCulling,
	Scale,
	FollowPlayer,
	FollowOffsetX,
	FollowOffsetY,
	FollowOffsetZ,
	ParticleCapacity)

namespace
{
	/** @brief Folder scanned for emitter definitions, relative to the game root. */
	constexpr const wchar_t* kEmitterDirectory = L"Data\\SKSE\\Plugins\\GPUParticles\\Emitters";

#if 0 // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 30 probe)
	/**
	 * @brief Copies the upper-left 3x3 block of a row-major, 4-float-stride matrix,
	 *        dividing each row by its own length so only the rotation survives.
	 * @details Used by the section 30.4 probe. worldToCam already carries the
	 *          projection scale (its row lengths are the projection diagonal), while
	 *          FrameBuffer::CameraView is a pure rotation, so the two blocks are only
	 *          comparable after both are row-normalised.
	 */
	void NormalizeRows3x3(const float* a_src, float a_out[3][3])
	{
		for (int row = 0; row < 3; ++row) {
			const float x = a_src[row * 4 + 0];
			const float y = a_src[row * 4 + 1];
			const float z = a_src[row * 4 + 2];
			const float len = std::sqrt(x * x + y * y + z * z);
			const float inv = len > 1e-8f ? 1.0f / len : 0.0f;
			a_out[row][0] = x * inv;
			a_out[row][1] = y * inv;
			a_out[row][2] = z * inv;
		}
	}
#endif // TEMP DISABLED: debug instrumentation

	/** @brief Reads a float from an INI section, falling back when absent or malformed. */
	float GetIniFloat(CSimpleIniA& a_ini, const char* a_section, const char* a_key, float a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		if (!value)
			return a_default;

		char* end = nullptr;
		const float parsed = std::strtof(value, &end);
		return end == value ? a_default : parsed;
	}

	/** @brief Reads an unsigned integer from an INI section, falling back when absent or malformed. */
	uint32_t GetIniUInt(CSimpleIniA& a_ini, const char* a_section, const char* a_key, uint32_t a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		if (!value)
			return a_default;

		char* end = nullptr;
		const long parsed = std::strtol(value, &end, 10);
		return (end == value || parsed < 0) ? a_default : static_cast<uint32_t>(parsed);
	}

	/** @brief Reads a string from an INI section, falling back when absent. */
	std::string GetIniString(CSimpleIniA& a_ini, const char* a_section, const char* a_key, const char* a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		return value ? std::string(value) : std::string(a_default);
	}

	/** @brief Parses "x, y, z" into a vector, leaving the target untouched on failure. */
	bool ParseFloat3(const char* a_value, float3& a_out)
	{
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;
		if (std::sscanf(a_value, "%f , %f , %f", &x, &y, &z) != 3)
			return false;

		a_out = float3(x, y, z);
		return true;
	}

	/** @brief Parses "r, g, b[, a]" with 0-255 components into a normalized colour. */
	bool ParseColor(const char* a_value, float4& a_out)
	{
		float r = 255.0f;
		float g = 255.0f;
		float b = 255.0f;
		float a = 255.0f;
		const int parsed = std::sscanf(a_value, "%f , %f , %f , %f", &r, &g, &b, &a);
		if (parsed < 3)
			return false;

		a_out = float4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
		return true;
	}
}

void GPUParticles::LoadEmitters()
{
	emitters.clear();

	const std::filesystem::path emitterDirectory{ kEmitterDirectory };

	std::error_code ec;
	if (!std::filesystem::exists(emitterDirectory, ec)) {
		logger::warn("[GPU Particles] Emitter folder '{}' not found, no emitters loaded", emitterDirectory.string());
		return;
	}

	// The pool is handed out first come, first served, so the load order has to be
	// deterministic. directory_iterator returns entries in an unspecified order, which
	// would make the truncation depend on the filesystem, so collect the paths first
	// and sort them by filename (docs/particle-emission-pool.md section 10, step 3).
	eastl::vector<std::filesystem::path> emitterPaths;
	try {
		for (const auto& entry : std::filesystem::directory_iterator(emitterDirectory)) {
			if (!entry.is_regular_file() || entry.path().extension() != L".ini")
				continue;

			emitterPaths.push_back(entry.path());
		}
	} catch (const std::filesystem::filesystem_error& e) {
		logger::warn("[GPU Particles] Emitter scan error: {}", e.what());
	}

	std::sort(emitterPaths.begin(), emitterPaths.end(), [](const std::filesystem::path& a_lhs, const std::filesystem::path& a_rhs) {
		return a_lhs.filename().native() < a_rhs.filename().native();
	});

	for (const auto& path : emitterPaths) {
		EmitterDefinition definition;
		if (LoadEmitterIni(path, definition))
			emitters.push_back(std::move(definition));
	}

	// First come, first served: walk the emitters in load order and give each one as
	// many slots as it asked for, up to whatever the shared pool has left. An emitter
	// that cannot get its full request is truncated and logged; one that gets nothing
	// stays in the list with quota 0 so its settings still show, but is skipped by the
	// draw (docs/particle-emission-pool.md section 10, step 3).
	const uint32_t capacity = GetParticleCapacity();
	uint32_t nextSlot = 0;
	for (auto& emitter : emitters) {
		const uint32_t requested = emitter.maxParticles;
		const uint32_t available = nextSlot < capacity ? capacity - nextSlot : 0u;
		emitter.slotBase = nextSlot;
		emitter.quota = std::min(requested, available);
		nextSlot += emitter.quota;

		if (emitter.quota < requested) {
			logger::warn("[GPU Particles] Emitter '{}' asked for {} particle(s) but the pool only had {} left (ParticleCapacity {}); truncating to {}",
				emitter.name, requested, available, capacity, emitter.quota);
		}
	}

	logger::info("[GPU Particles] Loaded {} emitter(s) from '{}', occupying {} pool slot(s)", emitters.size(), emitterDirectory.string(), nextSlot);

	// The texture belongs to the emitter that is simulated, so it is resolved
	// here rather than in SetupResources, which runs before the emitters exist.
	LoadEmitterTexture();
	logger::info("[GPU Particles] SetupResources done");
}

/**
 * @brief Loads the texture of the emitter that is currently simulated.
 * @details Community Shaders loads its own DDS assets through a Data relative
 * path (DynamicCubemaps::SetupResources and WaterEffects::SetupResources both
 * do this), which also keeps the read inside whatever the load order mounted
 * over Data. A missing file is not an error: the pixel shader keeps using the
 * procedural sprite as long as EmitterData::textureIndex stays kNoTexture.
 */
void GPUParticles::LoadEmitterTexture()
{
	// The SRV is what keeps the texture alive, so dropping it releases the
	// texture of the previous emitter as well.
	particleTexture = nullptr;

	if (emitters.empty())
		return;

	auto* device = globals::d3d::device;
	if (!device)
		return;

	const std::string& relativePath = emitters.front().texturePath;
	if (relativePath.empty())
		return;

	// Emitter asset paths are ASCII in practice, so widening byte by byte is
	// enough here and avoids a conversion helper for the common case.
	const std::filesystem::path path = std::filesystem::path(L"Data") / std::wstring(relativePath.begin(), relativePath.end());

	ID3D11Texture2D* texture = nullptr;
	ID3D11ShaderResourceView* srv = nullptr;
	if (FAILED(Util::LoadTextureFromFile(device, path, &texture, &srv))) {
		logger::warn("[GPU Particles] Could not load texture '{}' for emitter '{}', using the procedural sprite instead",
			relativePath, emitters.front().name);
		return;
	}

	texture->Release();
	particleTexture.attach(srv);

	logger::info("[GPU Particles] Emitter '{}' uses texture '{}'", emitters.front().name, relativePath);
}

bool GPUParticles::LoadEmitterIni(const std::filesystem::path& a_path, EmitterDefinition& a_definition)
{
	CSimpleIniA ini;
	ini.SetUnicode();
	if (ini.LoadFile(a_path.c_str()) < 0) {
		logger::warn("[GPU Particles] Could not read emitter '{}'", a_path.string());
		return false;
	}

	EmitterDefinition parsed;
	const std::string fileName = a_path.stem().string();
	parsed.name = GetIniString(ini, "Emitter", "Name", fileName.c_str());
	parsed.texturePath = GetIniString(ini, "Emitter", "Texture", "");
	// The slot count is only a request here: LoadEmitters() truncates it to whatever
	// the shared pool has left, in load order (docs/particle-emission-pool.md
	// section 10, step 3). The clamp to ParticleCapacity happens there, where every
	// emitter is known, instead of per file.
	parsed.maxParticles = GetIniUInt(ini, "Emitter", "MaxParticles", parsed.maxParticles);
	parsed.spawnRate = GetIniFloat(ini, "Emission", "SpawnRate", parsed.spawnRate);

	parsed.lifeMin = GetIniFloat(ini, "Life", "LifeMin", parsed.lifeMin);
	parsed.lifeMax = GetIniFloat(ini, "Life", "LifeMax", parsed.lifeMax);

	parsed.radius = std::max(GetIniFloat(ini, "Shape", "Radius", parsed.radius), 0.0f);

	parsed.speedMin = GetIniFloat(ini, "Velocity", "SpeedMin", parsed.speedMin);
	parsed.speedMax = GetIniFloat(ini, "Velocity", "SpeedMax", parsed.speedMax);
	parsed.spread = std::clamp(GetIniFloat(ini, "Velocity", "Spread", parsed.spread), 0.0f, 1.0f);

	// Size and colour curves. The two stop keys are read first and expanded into
	// the four curve slots, so an INI that only knows SizeStart / SizeEnd behaves
	// exactly as it did before. Explicit Size0..3 / Color0..3 keys then override
	// whichever slots they name.
	const float sizeStart = GetIniFloat(ini, "Appearance", "SizeStart", parsed.sizeKeys[0]);
	const float sizeEnd = GetIniFloat(ini, "Appearance", "SizeEnd", parsed.sizeKeys[3]);
	parsed.sizeKeys[0] = sizeStart;
	parsed.sizeKeys[1] = sizeStart;
	parsed.sizeKeys[2] = sizeEnd;
	parsed.sizeKeys[3] = sizeEnd;

	for (uint32_t i = 0; i < 4; i++) {
		const std::string key = "Size" + std::to_string(i);
		parsed.sizeKeys[i] = GetIniFloat(ini, "Appearance", key.c_str(), parsed.sizeKeys[i]);
	}
	// Soft particles. Both default to 0, which keeps an INI that predates them
	// on the old hard edged look.
	parsed.softness = std::max(GetIniFloat(ini, "Appearance", "Softness", parsed.softness), 0.0f);
	parsed.softenNearFade = std::max(GetIniFloat(ini, "Appearance", "SoftenNearFade", parsed.softenNearFade), 0.0f);

	if (const char* value = ini.GetValue("Shape", "Position"))
		ParseFloat3(value, parsed.position);
	if (const char* value = ini.GetValue("Velocity", "Direction"))
		ParseFloat3(value, parsed.direction);
	if (const char* value = ini.GetValue("Forces", "Gravity"))
		ParseFloat3(value, parsed.gravity);
	float4 colorStart = parsed.colorKeys[0];
	float4 colorEnd = parsed.colorKeys[3];
	if (const char* value = ini.GetValue("Appearance", "ColorStart"))
		ParseColor(value, colorStart);
	if (const char* value = ini.GetValue("Appearance", "ColorEnd"))
		ParseColor(value, colorEnd);
	parsed.colorKeys[0] = colorStart;
	parsed.colorKeys[1] = colorStart;
	parsed.colorKeys[2] = colorEnd;
	parsed.colorKeys[3] = colorEnd;

	for (uint32_t i = 0; i < 4; i++) {
		const std::string key = "Color" + std::to_string(i);
		if (const char* value = ini.GetValue("Appearance", key.c_str()))
			ParseColor(value, parsed.colorKeys[i]);
	}

	// An inverted range would otherwise turn into a negative lifetime, which the
	// simulation reads as "already dead" and respawns every frame.
	if (parsed.lifeMax < parsed.lifeMin)
		std::swap(parsed.lifeMax, parsed.lifeMin);
	if (parsed.speedMax < parsed.speedMin)
		std::swap(parsed.speedMax, parsed.speedMin);

	// A degenerate direction would collapse the whole emitter onto one point.
	if (parsed.direction.LengthSquared() < 1e-6f)
		parsed.direction = float3(0.0f, 0.0f, 1.0f);

	logger::info("[GPU Particles] Emitter '{}' ({} particles) loaded from '{}'", parsed.name, parsed.maxParticles, a_path.filename().string());

	a_definition = std::move(parsed);
	return true;
}

/**
 * @brief Resolves the emitter's emission origin in absolute world space.
 * @details The INI Shape/Position, or the player's reference position while FollowPlayer
 * is on, plus the Follow offset in either case. World space is where the origin has to
 * live: both the sub frame interpolation and the distance mode compare two frames of it,
 * and the camera relative space the renderer consumes moves every frame the camera does
 * (docs/particle-emission-pool.md section 4.2). The offset is applied in both branches on
 * purpose, so toggling FollowPlayer off does not silently drop it back to the bare INI
 * position.
 *
 * @note FollowPlayer uses TESObjectREFR::data.location (player->GetPosition()), the
 * reference's own absolute world position, exactly like the INI Shape/Position it
 * replaces. Get3D()->world.translate is deliberately NOT used: in first person Get3D()
 * returns the first person camera rig, so the origin would collapse onto the eye
 * (invisible), while in third person it sits on the body node only a metre from the
 * camera and reads as camera bound.
 */
float3 GPUParticles::ResolveWorldOrigin(const EmitterDefinition& a_definition) const
{
	// The offset is resolved once and added to both branches: with FollowPlayer on it
	// nudges the emitter off the player's reference position, with it off it nudges it
	// off the INI Shape/Position. Keeping it here (rather than inside the FollowPlayer
	// branch) is what stops the offset from collapsing to zero on the toggle.
	const float3 offset(settings.FollowOffsetX, settings.FollowOffsetY, settings.FollowOffsetZ);

	float3 worldOrigin = a_definition.position + offset;
	if (settings.FollowPlayer) {
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			const auto playerPosition = player->GetPosition();
			worldOrigin = float3(playerPosition.x, playerPosition.y, playerPosition.z) + offset;
		}
	}

	return worldOrigin;
}

/**
 * @brief Number of particles this frame should emit for one emitter.
 * @details Step 1 implements time mode only (docs/particle-emission-pool.md section
 * 10): the plain spawnRate * deltaTime product, truncated to a whole count. The
 * remainder accumulator, the distance mode and the bursts follow in step 2.
 */
uint32_t GPUParticles::ComputeSpawnCount(const EmitterDefinition& a_definition, float a_deltaTime, uint32_t a_totalSlots) const
{
	if (a_totalSlots == 0 || a_deltaTime <= 0.0f || a_definition.spawnRate <= 0.0f)
		return 0;

	const uint32_t requested = static_cast<uint32_t>(a_definition.spawnRate * a_deltaTime);
	// A stalled frame can make the product arbitrarily large, so the per frame cap
	// keeps one bad frame from dumping a whole quota at once. Truncating instead of
	// queueing is deliberate, see section 5.4.
	const uint32_t capped = std::min(requested, a_definition.maxSpawnPerFrame);
	// The quota is a hard ceiling: more than the emitter owns cannot be spawned.
	return std::min(capped, a_totalSlots);
}

/**
 * @brief Slot count of the pool the loaded emitters occupy.
 * @details Step 3 of docs/particle-emission-pool.md section 10: the pool is the sum of
 * every emitter's requested MaxParticles, clamped to ParticleCapacity. The requests are
 * INI content and do not change with the capacity, so this value tracks ParticleCapacity
 * in both directions - which is what lets Draw() notice a shrink or a grow and rebuild
 * the pool. The FCFS quotas sum to the same number once LoadEmitters() has run, so
 * CreateParticleBuffer() can safely size the buffers from it. See section 12.5 for the
 * shrink crash this guards against.
 */
uint32_t GPUParticles::ComputeTotalSlots() const
{
	uint32_t total = 0;
	for (const auto& emitter : emitters)
		total += emitter.maxParticles;

	return std::min(total, GetParticleCapacity());
}


GPUParticles::EmitterData GPUParticles::BuildEmitterData(const EmitterDefinition& a_definition, const float3& a_worldOrigin, uint32_t a_emitterIndex, uint32_t a_slotBase, uint32_t a_spawnCount) const
{
	// Particle positions stay in absolute world space from here through EmitCS.hlsl and
	// SimulateCS.hlsl; only the consumers, RenderVS.hlsl and CullCS.hlsl, subtract the
	// camera position to reach the camera relative space CameraView consumes. That
	// position is our own per frame constant (PerFrameData::cameraPosAdjust,
	// register(b1)), filled from Util::GetEyePosition() rather than
	// FrameBuffer::CameraPosAdjust out of register(b12) or the frameBufferCached
	// snapshot: neither of those reliably holds the active camera's position when this
	// draw runs (register(b12) is not guaranteed bound for the vertex stage and the
	// cache can lag behind the last per frame upload). The origin therefore arrives here
	// in absolute world space - the INI Shape/Position, or the player's reference
	// position while FollowPlayer is on, resolved by ResolveWorldOrigin() - and is
	// uploaded as is. Keeping the whole simulation in world space is what keeps a moving
	// camera from dragging the particles with it (docs/particle-emission-pool.md
	// section 4.2).
	const float3 worldOrigin = a_worldOrigin;

	// One shot diagnostic (docs/PLAN.md section 23.1): a single run shows the world
	// space origin the emission interpolates from, the camera the shaders subtract, the
	// camera relative origin the pipeline actually consumes, and the pool slot range
	// this emitter owns. render is the number that decides whether the source sits on
	// the player or collapses onto the camera: a metre or so means the player, a few
	// centimetres means the eye.
	static bool loggedOriginSpace = false;
	if (!loggedOriginSpace) {
		loggedOriginSpace = true;
		// The eye position is the value now uploaded to PerFrameData::cameraPosAdjust, so
		// it is what RenderVS.hlsl (and CullCS.hlsl) subtract; the frame buffer cache is
		// logged next to it because the two disagreeing under third person / TFC is
		// exactly the failure this diagnostic exists to expose (docs/PLAN.md section
		// 28.1). render is the number that decides whether the source sits on the player
		// or collapses onto the camera: a metre or so means the player, a few centimetres
		// means the eye.
		const RE::NiPoint3 eye = Util::GetEyePosition();
		const auto& cached = globals::game::frameBufferCached.GetCameraPosAdjust();
		const float3 renderOrigin = worldOrigin - float3(eye.x, eye.y, eye.z);

		logger::info("[GPU Particles] Origin: followPlayer={} world=({}, {}, {}) eye=({}, {}, {}) cachedCamera=({}, {}, {}) render=({}, {}, {}) previous=({}, {}, {}) spawnCount={} slotBase={}",
			settings.FollowPlayer,
			worldOrigin.x, worldOrigin.y, worldOrigin.z,
			eye.x, eye.y, eye.z,
			cached.x, cached.y, cached.z,
			renderOrigin.x, renderOrigin.y, renderOrigin.z,
			a_definition.previousWorldPosition.x, a_definition.previousWorldPosition.y, a_definition.previousWorldPosition.z,
			a_spawnCount, a_slotBase);
	}

	EmitterData data{};
	data.position = a_worldOrigin;
	data.radius = a_definition.radius;
	data.direction = a_definition.direction;
	data.spread = a_definition.spread;
	data.gravity = a_definition.gravity;
	data.spawnRate = a_definition.spawnRate;
	data.lifeMin = a_definition.lifeMin;
	data.lifeMax = a_definition.lifeMax;
	data.softness = a_definition.softness;
	data.softenNearFade = a_definition.softenNearFade;
	for (uint32_t i = 0; i < 4; i++) {
		// The shader only reads .x of each size key, and the global scale is
		// applied here so the INI stays in plain world units.
		data.sizeKeys[i] = float4(a_definition.sizeKeys[i] * settings.Scale, 0.0f, 0.0f, 0.0f);
		data.colorKeys[i] = a_definition.colorKeys[i];
	}
	data.speedMinMax = float2(a_definition.speedMin, a_definition.speedMax);
	// The GPU only cares about the slots this emitter actually owns, which is the
	// quota the first come, first served pass in LoadEmitters() assigned, not the raw
	// INI request. SimulateCS.hlsl uses it as the upper bound of this emitter's slot
	// range, so a starved emitter cannot spill into the next one's region.
	data.maxParticles = a_definition.quota;
	// Pool bookkeeping. The CPU owns the slot ranges and this frame's spawn count,
	// the shaders only read them back off this block: slotBase and emitterIndex
	// address the emitter's slice of the pool and of the freelist, while
	// maxSpawnPerFrame and spawnCount bound what EmitCS.hlsl spawns.
	data.prevPosition = a_definition.previousWorldPosition;
	data.spawnRateDistance = a_definition.spawnRateDistance;
	data.slotBase = a_slotBase;
	data.maxSpawnPerFrame = a_definition.maxSpawnPerFrame;
	data.spawnCount = a_spawnCount;
	data.emitterIndex = a_emitterIndex;
	// One texture is uploaded for the whole pass (the first emitter's), so index 0
	// identifies it and every other emitter degrades to the procedural sprite
	// (kNoTexture). Per emitter textures would need a texture array, which is
	// deferred (docs/particle-emission-pool.md section 0, D3).
	data.textureIndex = (a_emitterIndex == 0 && particleTexture) ? 0u : kNoTexture;
	return data;
}

void GPUParticles::DrawSettings()
{
	// The particle counts at the bottom are read back from the GPU, which costs a stall,
	// so the readback is only requested while this panel is on screen; Draw() consumes the
	// flag on the next frame. DrawSettings runs while the menu renders, which is after Draw
	// for the same frame, hence the one frame delay.
	countReadbackRequested = true;

	ImGui::Checkbox("Enabled", &settings.Enabled);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Simulate and draw the loaded emitters.");

//	ImGui::Checkbox("Frustum Culling", &settings.FrustumCulling);
//	if (ImGui::IsItemHovered())
//		ImGui::SetTooltip("Drop dead and off screen particles before the draw, so only the survivors reach the vertex shader. Turn it off to compare against the previous full range draw.");
	// Frustum culling is disabled for now (see Draw()): the engine already prunes off
	// screen particles, so the CullCS pass is redundant. The toggle is kept, commented,
	// so the culling path can be restored as a block.

	ImGui::SliderFloat("Scale", &settings.Scale, 0.1f, 4.0f, "%.2f");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Global size multiplier applied on top of each emitter's own size curve.");

	// Capacity sizes a GPU buffer, so it is not enough to write the value back: the buffers
	// only change size when they are recreated, which Draw() does as soon as the committed
	// value stops matching the size they were built with. The edit is therefore staged in
	// capacityEditValue and only committed once it settles, because rebuilding up to 256 MiB
	// of buffer on every frame of a drag would stall the game.
	if (capacityEditValue < 0)
		capacityEditValue = static_cast<int>(GetParticleCapacity());
	ImGui::SliderInt("Particle Capacity", &capacityEditValue, static_cast<int>(kMinParticleCapacity), static_cast<int>(kMaxParticleCapacity), "%d slots");
	if (ImGui::IsItemDeactivatedAfterEdit()) {
		settings.ParticleCapacity = static_cast<uint32_t>(capacityEditValue);
		capacityEditValue = -1;
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Slot count of the particle buffer, which caps how many particles an emitter can keep alive. The buffers are rebuilt as soon as the edit settles, so no restart is needed. Ctrl+click the slider to type an exact value, or edit ParticleCapacity in the Community Shaders settings file.");

	ImGui::Checkbox("Follow Player", &settings.FollowPlayer);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Move the emission origin with the player, which makes a new emitter visible right away.");

	// The offset applies to the emission origin whether or not FollowPlayer is on, so the
	// sliders stay visible and unindented regardless of the checkbox above.
	ImGui::SliderFloat("Offset X", &settings.FollowOffsetX, -500000.0f, 500000.0f, "%.0f");
	ImGui::SliderFloat("Offset Y", &settings.FollowOffsetY, -500000.0f, 500000.0f, "%.0f");
	ImGui::SliderFloat("Offset Z", &settings.FollowOffsetZ, -500000.0f, 500000.0f, "%.0f");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("World space offset added to the emission origin (the player while Follow Player is on, otherwise the INI Shape/Position).");

	ImGui::Separator();

	ImGui::Text("Emitters loaded: %d", static_cast<int>(emitters.size()));
	for (const auto& emitter : emitters) {
		ImGui::BulletText("%s (%u particles, %s)", emitter.name.c_str(), emitter.maxParticles,
			emitter.texturePath.empty() ? "procedural sprite" : emitter.texturePath.c_str());
	}

	if (emitters.size() > 1) {
		ImGui::TextWrapped("Only the first emitter is simulated for now. The remaining definitions are listed so the INI schema can be authored ahead of multi emitter support.");
	}

//	// Particle counts. The first is the slot count the CPU asked the simulation to advance,
//	// the second is the survivor count the culling pass published and the CPU read back
//	// from the GPU (see countStagingBuffer). With culling off there is no survivor list, so
//	// the draw covers every slot and the two numbers are the same.
	ImGui::SeparatorText("Particle Counts");
	ImGui::Text("Simulated slots: %u", lastActiveParticles);
//	if (settings.FrustumCulling)
//		ImGui::Text("Visible after cull: %u", visibleParticleCount);
//	else
//		ImGui::Text("Visible after cull: %u (culling off, every slot is drawn)", lastActiveParticles);

	if (ImGui::Button("Reload Emitters"))
		LoadEmitters();
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Re-read Data\\SKSE\\Plugins\\GPUParticles\\Emitters without restarting the game.");
}

void GPUParticles::LoadSettings(json& o_json)
{
	settings = o_json;
}

void GPUParticles::SaveSettings(json& o_json)
{
	o_json = settings;
}

void GPUParticles::RestoreDefaultSettings()
{
	settings = {};
}

void GPUParticles::SetupResources()
{
	logger::info("[GPU Particles] SetupResources begin");
	CreateParticleBuffer();
//	try {
//		CreateCullingResources();
//	} catch (const std::exception& e) {
//		logger::error("[GPU Particles] Culling resources failed ({}); drawing every slot instead", e.what());
//		visibleListBuffer = nullptr;
//		indirectArgsBuffer = nullptr;
//		countBuffer = nullptr;
//		countStagingBuffer = nullptr;
//	}
	CreateShaders();

	emitterCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<EmitterData>(), "GPUParticles::EmitterCB");
	perFrameCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<PerFrameData>(), "GPUParticles::PerFrameCB");

	// Additive blending is order independent, which is what lets this first version
	// skip sorting the particles back to front. Alpha blending would need a GPU
	// sort before it could composite correctly.
	D3D11_BLEND_DESC blendDesc{};
	blendDesc.RenderTarget[0].BlendEnable = TRUE;
	blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
	blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	DX::ThrowIfFailed(globals::d3d::device->CreateBlendState(&blendDesc, additiveBlendState.put()));

	// On startup this runs before DataLoaded has parsed the emitters and does
	// nothing. After a device reset the emitters are already known, so the
	// texture is recreated here.
	LoadEmitterTexture();
	logger::info("[GPU Particles] SetupResources done");
}

void GPUParticles::Reset()
{
	// Called every frame by State::Reset(), which the IDXGISwapChain::Present hook
	// (Hooks.cpp) drives for every loaded feature. This feature owns no transient or
	// resolution dependent resources: the particle buffer and its freelist, the draw list,
	// the indirect draw arguments, both constant buffers, the additive blend state,
	// the emitter texture and the shaders are all fixed size and are (re)created by
	// SetupResources(), plus by Draw() when the committed capacity changes. CS calls
	// SetupResources() once during device init and again whenever the render targets
	// are recreated
	// (BSShaderRenderTargets::Create -> State::Setup -> ForEachLoadedFeature
	// "SetupResources"), so rebuilding them here is both unnecessary and harmful:
	// destroying and recreating the particle buffer plus recompiling the six HLSL
	// shaders every single frame dropped the frame rate from ~57 to ~13 fps.
}

void GPUParticles::ClearShaderCache()
{
	// Only drop the compiled shaders here. Draw() recompiles them lazily on the next
	// frame that actually needs them, which matches how the other features treat
	// their shader cache and keeps the caller (disk cache clearing, file watcher)
	// from paying for five HLSL compiles inline.
	renderVS = nullptr;
	renderVSCulled = nullptr;
	renderPS = nullptr;
	simulateCS = nullptr;
	emitCS = nullptr;
	cullCS = nullptr;
}

void GPUParticles::DataLoaded()
{
	LoadEmitters();
}

void GPUParticles::CreateParticleBuffer()
{
	// Read once per recreation so the buffers and their views agree on the size, and
	// so a settings or emitter change cannot leave them out of step part way through
	// the function.
	const uint32_t totalSlots = ComputeTotalSlots();
	// One freelist head per emitter, see docs/particle-emission-pool.md section 3.4.
	const uint32_t emitterCount = std::max<uint32_t>(1u, static_cast<uint32_t>(emitters.size()));

	if (totalSlots == 0) {
		// Nothing to simulate: the emitter list is empty, or every emitter was
		// truncated to nothing. Dropping the buffers keeps Draw() from dispatching
		// into a zero sized UAV.
		particleBuffer = nullptr;
		deadListBuffer = nullptr;
		deadCountBuffer = nullptr;
		bufferCapacity = 0;
		return;
	}

	D3D11_BUFFER_DESC bufferDesc{};
	bufferDesc.Usage = D3D11_USAGE_DEFAULT;
	bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bufferDesc.StructureByteStride = sizeof(ParticleData);
	bufferDesc.ByteWidth = static_cast<UINT>(sizeof(ParticleData) * totalSlots);

	// D3D11 leaves a freshly created buffer uninitialised and the simulation reads
	// maxLife == 0 as "this slot is not alive". Seeding the buffer with zeroes
	// therefore keeps the first frame from integrating garbage positions.
	eastl::vector<ParticleData> initialState(totalSlots);
	memset(initialState.data(), 0, sizeof(ParticleData) * totalSlots);

	D3D11_SUBRESOURCE_DATA initialData{};
	initialData.pSysMem = initialState.data();

	particleBuffer = eastl::make_unique<Buffer>(bufferDesc, &initialData, "GPUParticles::Particles");

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = DXGI_FORMAT_UNKNOWN;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	srvDesc.Buffer.FirstElement = 0;
	srvDesc.Buffer.NumElements = totalSlots;
	particleBuffer->CreateSRV(srvDesc);

	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
	uavDesc.Format = DXGI_FORMAT_UNKNOWN;
	uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	uavDesc.Buffer.FirstElement = 0;
	uavDesc.Buffer.NumElements = totalSlots;
	// No D3D11_BUFFER_UAV_FLAG_APPEND: the emission and simulation passes exchange
	// slots through the freelist below with explicit InterlockedAdd indices, which
	// append/consume counters would not leave them free to do.
	uavDesc.Buffer.Flags = 0;
	particleBuffer->CreateUAV(uavDesc);

	// Freelist. Its regions line up with the slot ranges exactly, so a single buffer
	// covers every emitter: emitter i owns [slotBase_i, slotBase_i + quota_i) and the
	// entries hold local indices, which is why EmitCS.hlsl turns an entry back into a
	// pool slot through slotBase + entry. Seeding region i with 0..quota_i-1 therefore
	// starts every slot of every emitter out free. (Writing the global slot instead
	// would work for a single emitter but lets later emitters overwrite the slots of
	// earlier ones - see docs/particle-emission-pool.md section 12.2.)
	eastl::vector<uint32_t> initialDeadList(totalSlots);
	for (const auto& emitter : emitters) {
		for (uint32_t local = 0; local < emitter.quota; local++)
			initialDeadList[emitter.slotBase + local] = local;
	}

	D3D11_SUBRESOURCE_DATA deadListData{};
	deadListData.pSysMem = initialDeadList.data();

	// Hand-filled descriptor: Buffer.h's StructuredBufferDesc(UINT, bool) overload is
	// built for CPU writable, SRV only dynamic buffers and cannot produce a UAV, see
	// the note in CreateCullingResources(). Same shape as the particle buffer above.
	D3D11_BUFFER_DESC deadListDesc{};
	deadListDesc.Usage = D3D11_USAGE_DEFAULT;
	deadListDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	deadListDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	deadListDesc.StructureByteStride = sizeof(uint32_t);
	deadListDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * totalSlots);
	deadListBuffer = eastl::make_unique<Buffer>(deadListDesc, &deadListData, "GPUParticles::DeadList");

	D3D11_UNORDERED_ACCESS_VIEW_DESC deadListUavDesc{};
	deadListUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	deadListUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	deadListUavDesc.Buffer.FirstElement = 0;
	deadListUavDesc.Buffer.NumElements = totalSlots;
	deadListUavDesc.Buffer.Flags = 0;
	deadListBuffer->CreateUAV(deadListUavDesc);

	// Stack pointers into the freelist, one per emitter: head_i == quota_i means every
	// slot of that emitter is still free, so every emitter start out full.
	eastl::vector<uint32_t> initialDeadCount(emitterCount, 0);
	for (size_t i = 0; i < emitters.size(); i++)
		initialDeadCount[i] = emitters[i].quota;

	D3D11_SUBRESOURCE_DATA deadCountData{};
	deadCountData.pSysMem = initialDeadCount.data();

	D3D11_BUFFER_DESC deadCountDesc{};
	deadCountDesc.Usage = D3D11_USAGE_DEFAULT;
	deadCountDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	deadCountDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	deadCountDesc.StructureByteStride = sizeof(uint32_t);
	deadCountDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * emitterCount);
	deadCountBuffer = eastl::make_unique<Buffer>(deadCountDesc, &deadCountData, "GPUParticles::DeadCount");

	D3D11_UNORDERED_ACCESS_VIEW_DESC deadCountUavDesc{};
	deadCountUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	deadCountUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	deadCountUavDesc.Buffer.FirstElement = 0;
	deadCountUavDesc.Buffer.NumElements = emitterCount;
	deadCountUavDesc.Buffer.Flags = 0;
	deadCountBuffer->CreateUAV(deadCountUavDesc);

	// Only record the size once the buffers and their views exist, so a failed creation
	// leaves the previous size in place and Draw() retries the rebuild on the next frame.
	bufferCapacity = totalSlots;
}

void GPUParticles::CreateCullingResources()
{
	// Sized to match CreateParticleBuffer so any slot index CullCS.hlsl writes is a valid
	// entry in the compact list.
	const uint32_t capacity = GetParticleCapacity();

	// Compact draw list: one uint per slot, written by CullCS.hlsl and read back by
	// RenderVS.hlsl on the culled path. The buffer is never cleared: the culling
	// pass only ever publishes the entries it filled this frame, and the draw is
	// told how many of them there are.
	// Hand-filled on purpose: Buffer.h's StructuredBufferDesc(UINT, bool) overload is
	// built for CPU-writable, SRV-only dynamic buffers and only adds
	// D3D11_BIND_UNORDERED_ACCESS when cpu_access is false - while unconditionally
	// setting CPUAccessFlags, which is itself illegal for D3D11_USAGE_DEFAULT. Either
	// way it cannot produce a buffer this pass needs, so the flags are spelled out
	// here instead. Same shape as CreateParticleBuffer above.
	D3D11_BUFFER_DESC visibleDesc{};
	visibleDesc.Usage = D3D11_USAGE_DEFAULT;
	visibleDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	visibleDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	visibleDesc.StructureByteStride = sizeof(uint32_t);
	visibleDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * capacity);
	visibleListBuffer = eastl::make_unique<Buffer>(visibleDesc, nullptr, "GPUParticles::VisibleList");

	D3D11_SHADER_RESOURCE_VIEW_DESC visibleSrvDesc{};
	visibleSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
	visibleSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	visibleSrvDesc.Buffer.FirstElement = 0;
	visibleSrvDesc.Buffer.NumElements = capacity;
	visibleListBuffer->CreateSRV(visibleSrvDesc);

	D3D11_UNORDERED_ACCESS_VIEW_DESC visibleUavDesc{};
	visibleUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	visibleUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	visibleUavDesc.Buffer.FirstElement = 0;
	visibleUavDesc.Buffer.NumElements = capacity;
	visibleUavDesc.Buffer.Flags = 0;
	visibleListBuffer->CreateUAV(visibleUavDesc);
	logger::info("[GPU Particles] Culling: visible list ready");

	// Indirect draw arguments, laid out as kDrawArgsCount describes. The vertex
	// count is the quad's four corners and never changes, so it is seeded once
	// here; only the instance count is rewritten every frame.
	const uint32_t initialArgs[kDrawArgsCount] = { 4u, 0u, 0u, 0u };
	D3D11_SUBRESOURCE_DATA initialArgsData{};
	initialArgsData.pSysMem = initialArgs;

	D3D11_BUFFER_DESC argsDesc{};
	argsDesc.Usage = D3D11_USAGE_DEFAULT;
	argsDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	argsDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * kDrawArgsCount);
	// DRAWINDIRECT_ARGS cannot be combined with a raw or structured view, so this
	// buffer never gets a UAV. The culling pass writes the visible count to a separate
	// counter buffer instead; CopySubresourceRegion moves it into the instance slot.
	argsDesc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;

	indirectArgsBuffer = eastl::make_unique<Buffer>(argsDesc, &initialArgsData, "GPUParticles::IndirectArgs");

	// Single-element counter the culling pass increments with InterlockedAdd. A plain
	// structured buffer has no DRAWINDIRECT_ARGS restriction, so it can carry a UAV.
	D3D11_BUFFER_DESC countDesc{};
	countDesc.Usage = D3D11_USAGE_DEFAULT;
	countDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	countDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	countDesc.StructureByteStride = sizeof(uint32_t);
	countDesc.ByteWidth = sizeof(uint32_t);
	countBuffer = eastl::make_unique<Buffer>(countDesc, nullptr, "GPUParticles::Count");

	D3D11_UNORDERED_ACCESS_VIEW_DESC countUavDesc{};
	countUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	countUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	countUavDesc.Buffer.FirstElement = 0;
	countUavDesc.Buffer.NumElements = 1;
	countUavDesc.Buffer.Flags = 0;
	countBuffer->CreateUAV(countUavDesc);

	// Staging mirror of the counter, so the visible list length can be read back on the
	// CPU. Its descriptor mirrors countBuffer, which is what CopyResource requires of the
	// pair, and D3D11_USAGE_STAGING plus D3D11_CPU_ACCESS_READ is the only combination Map
	// can open with D3D11_MAP_READ.
	D3D11_BUFFER_DESC countStagingDesc{};
	countStagingDesc.Usage = D3D11_USAGE_STAGING;
	countStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	countStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	countStagingDesc.StructureByteStride = sizeof(uint32_t);
	countStagingDesc.ByteWidth = sizeof(uint32_t);
	countStagingBuffer = eastl::make_unique<Buffer>(countStagingDesc, nullptr, "GPUParticles::CountStaging");

	logger::info("[GPU Particles] Culling: args ready");
}

void GPUParticles::CreateShaders()
{
	try {
//	// RenderVS.hlsl is compiled twice: once for the fallback path that draws every
//	// slot, and once with the compacted list indirection that CullCS.hlsl feeds.
//	// Both variants stay in one file so the billboard maths cannot drift apart.
//	const std::vector<std::pair<const char*, const char*>> culledDefines{ { "GPUPARTICLES_VISIBLE_LIST", "1" } };

	renderVS.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", {}, "vs_5_0")));
//	renderVSCulled.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", culledDefines, "vs_5_0")));
	renderPS.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderPS.hlsl", {}, "ps_5_0")));
	simulateCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateCS.hlsl", {}, "cs_5_0")));
	emitCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitCS.hlsl", {}, "cs_5_0")));
//	cullCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\CullCS.hlsl", {}, "cs_5_0")));

	if (!renderVS || !renderPS || !simulateCS || !emitCS)
		logger::error("[GPU Particles] One or more shaders failed to compile, the feature will not draw");
//	// Only the culling pass is lost here, so the draw simply falls back to the full
//	// slot range instead of dropping the whole feature.
//	if (!renderVSCulled || !cullCS)
//		logger::warn("[GPU Particles] Culling shaders failed to compile, drawing every slot instead");
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] Shader compilation threw ({}); the feature will not draw", e.what());
		renderVS = nullptr;
		renderVSCulled = nullptr;
		renderPS = nullptr;
		simulateCS = nullptr;
		emitCS = nullptr;
		cullCS = nullptr;
	}
}

void GPUParticles::Draw()
{
	// Runs after the deferred composite (see Deferred::DeferredPasses), so the main
	// render target already holds the shaded scene and the additive particles can be
	// layered straight on top of it.
	if (!loaded || !settings.Enabled)
		return;

	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	if (!context || !renderer)
		return;

	// The pool buffers are created in one place (CreateParticleBuffer), so this is the
	// only spot that decides when they are out of date: they are sized from the slot
	// range the loaded emitters occupy, and that range moves when ParticleCapacity
	// changes (the slider settled, a hand edited settings file was reloaded, a settings
	// profile was applied) or when an emitter's requested MaxParticles changes.
	// Reloading the emitters re-clamps every INI slot count against the new capacity,
	// which is what lets raising it also un-truncate an emitter that asks for more
	// particles.
	if (bufferCapacity != ComputeTotalSlots()) {
		// Re-run the FCFS allocation first: it re-reads ParticleCapacity and hands every
		// emitter a fresh quota, so the slot ranges the buffers are rebuilt from match the
		// new capacity. Rebuilding against the stale quotas would write the freelist out
		// of bounds when the capacity shrank (the buffers would already be sized to the
		// smaller total) - the crash fixed in docs/particle-emission-pool.md section 12.5.
		LoadEmitters();
		try {
			CreateParticleBuffer();
		} catch (const std::exception& e) {
			logger::error("[GPU Particles] Particle buffer rebuild failed ({}); keeping the previous buffer", e.what());
		}
//		// The culling buffers are optional, so a failure here only drops that pass.
//		try {
//			CreateCullingResources();
//		} catch (const std::exception& e) {
//			logger::error("[GPU Particles] Culling resources failed ({}); drawing every slot instead", e.what());
//			visibleListBuffer = nullptr;
//			indirectArgsBuffer = nullptr;
//			countBuffer = nullptr;
//			countStagingBuffer = nullptr;
//		}
	}

	if (emitters.empty() || !particleBuffer || !deadListBuffer || !deadCountBuffer || !emitterCB || !perFrameCB)
		return;

	// ClearShaderCache() only releases the shader pointers, so compile them here, on
	// the frame that actually needs them, instead of in a frame that never draws.
	if (!renderVS || !renderPS || !simulateCS || !emitCS)
		CreateShaders();

	if (!renderVS || !renderPS || !simulateCS || !emitCS || !additiveBlendState)
		return;

//	// The culled path needs the extra shader, both culling buffers and the user's
//	// consent. Anything missing falls back to drawing the full slot range, which is
//	// also the A/B comparison the settings toggle offers.
//	const bool cullParticles = settings.FrustumCulling && cullCS && renderVSCulled &&
//	                           visibleListBuffer && indirectArgsBuffer && countBuffer;
	// Frustum culling is disabled for now: the engine already prunes off screen particles,
	// so the CullCS pass is redundant. Everything that used to gate on cullParticles
	// (the cull pass, the culled draw path, the two extra shader compiles and the
	// culling buffers) is commented out and can be restored as a block; the original
	// gate is kept, commented, just above.

	auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	if (!main.RTV || !main.texture)
		return;

	// Step 3 of docs/particle-emission-pool.md section 10: every loaded emitter owns
	// its own slot range, so the pool is sized by the sum of the quotas (see
	// ComputeTotalSlots). Clamping to bufferCapacity repeats what the buffers already
	// hold, and keeps a failed rebuild from dispatching outside the UAV.
	const uint32_t totalSlots = std::min(ComputeTotalSlots(), bufferCapacity);
	if (totalSlots == 0)
		return;

	// Publishes the slot count the settings UI shows, and consumes the readback request
	// DrawSettings left on the previous frame. Both are bookkeeping for that readout only:
	// the draw itself never depends on either.
	lastActiveParticles = totalSlots;
//	const bool readbackCounts = countReadbackRequested;
	countReadbackRequested = false;

	// The emission state below is per emitter (LoadEmitters partitioned the pool in
	// load order and the loops further down walk that same order), so only the frame
	// level input is resolved here.
	const float deltaTime = globals::game::deltaTime ? *globals::game::deltaTime : 0.0f;

#if 0 // TEMP DISABLED: debug instrumentation (docs/PLAN.md sections 30-31, DIAG / DIAGM / DIAGB)
	// TEMP DIAGNOSTIC (docs/PLAN.md section 30 A/B probe; drop once the source anchor is
	// settled). Throttled to every 30th frame and logged once before and once after the
	// SetCameraData call below, so one frame shows both sides of that call:
	//   world  ResolveWorldOrigin(): the absolute world source the sim interpolates
	//   eye    Util::GetEyePosition(): what RenderVS / CullCS subtract (PerFrameCB, b1)
	//   cached frameBufferCached.GetCameraPosAdjust(): the last per-frame upload the Map /
	//          Unmap hook saw, i.e. the register(b12) CameraPosAdjust snapshot
	//   cam    WorldRootCamera()->world.translate: the camera the engine renders with
	//   player player->GetPosition(): the FollowPlayer emission reference
	// Reading: if eye tracks cam (metres off the player) the subtract is right and the
	// residual lives in the b12 matrices; if eye tracks player, or sits between player and
	// cam, the subtract itself is the bug.
	// A second line (DIAGM) dumps the register(b12) CameraView / CameraProj matrices next to
	// the main camera's own worldToCam rotation, for the same before / after pair, so one
	// frame also shows whether SetCameraData moves those matrices (docs/PLAN.md section 30.3).
	const bool diagFrame = (frameIndex % 30) == 0;
	auto diagLog = [&](const char* a_tag) {
		if (!diagFrame)
			return;
		const RE::NiPoint3 eye = Util::GetEyePosition();
		const auto& cached = globals::game::frameBufferCached.GetCameraPosAdjust();
		RE::NiCamera* cam = RE::Main::WorldRootCamera();
		const RE::NiPoint3 camPos = cam ? cam->world.translate : RE::NiPoint3{};
		const RE::NiPoint3 playerPos = globals::game::player ? globals::game::player->GetPosition() : RE::NiPoint3{};
		const float3 renderOrigin = worldOrigin - float3(eye.x, eye.y, eye.z);
		logger::info(
			"[GPU Particles] DIAG[{}] follow={} world=({}, {}, {}) eye=({}, {}, {}) cached=({}, {}, {}) cam=({}, {}, {}) player=({}, {}, {}) render=({}, {}, {}) dEyeCam={} dEyePlayer={} dCamPlayer={}",
			a_tag, settings.FollowPlayer,
			worldOrigin.x, worldOrigin.y, worldOrigin.z,
			eye.x, eye.y, eye.z,
			cached.x, cached.y, cached.z,
			camPos.x, camPos.y, camPos.z,
			playerPos.x, playerPos.y, playerPos.z,
			renderOrigin.x, renderOrigin.y, renderOrigin.z,
			eye.GetDistance(camPos), eye.GetDistance(playerPos), camPos.GetDistance(playerPos));

		// Matrix probe, take two (docs/PLAN.md section 30.4). The first version compared
		// worldToCam's 3x3 against the cached CameraView 3x3 and read the inevitable
		// mismatch as "b12 is stale". worldToCam carries the projection scale, so its row
		// lengths are the projection diagonal; comparing it row for row against a
		// pure-rotation matrix compares different units. Both blocks are printed
		// row-normalised here, so camW2Crot and cacheB12rot are directly comparable.
		if (cam) {
			const float* w2c = &cam->GetRuntimeData().worldToCam[0][0];
			const float* cacheView = reinterpret_cast<const float*>(&globals::game::frameBufferCached.GetCameraView());
			float camRot[3][3];
			float cacheRot[3][3];
			NormalizeRows3x3(w2c, camRot);
			NormalizeRows3x3(cacheView, cacheRot);
			logger::info(
				"[GPU Particles] DIAGM[{}] camW2Crot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}] cacheB12rot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}]",
				a_tag,
				camRot[0][0], camRot[0][1], camRot[0][2], camRot[1][0], camRot[1][1], camRot[1][2], camRot[2][0], camRot[2][1], camRot[2][2],
				cacheRot[0][0], cacheRot[0][1], cacheRot[0][2], cacheRot[1][0], cacheRot[1][1], cacheRot[1][2], cacheRot[2][0], cacheRot[2][1], cacheRot[2][2]);
		}

		// Matrix probe, take three: read the register(b12) buffer the vertex shader is
		// actually bound to, instead of the CPU snapshot above. The snapshot only shows
		// what the Map / Unmap hook last saw, so it cannot prove what the VS reads at
		// Draw() time. Fetch the slot-12 binding straight from the context, copy the
		// engine per-frame buffer into a staging mirror and print its rotation
		// row-normalised, so gpuB12rot lines up with camW2Crot (docs/PLAN.md section 30.4).
		// The same read now also prints the CameraProj diagonal, the last unverified
		// register(b12) block, against the main camera's own projection scale (section 31).
		{
			ID3D11Buffer* enginePerFrame = *globals::game::perFrame.get();
			ID3D11Buffer* vsSlot12 = nullptr;
			ID3D11Buffer* csSlot12 = nullptr;
			context->VSGetConstantBuffers(12, 1, &vsSlot12);
			context->CSGetConstantBuffers(12, 1, &csSlot12);

			globals::FrameBuffer gpuFrame{};
			bool gpuRead = false;
			if (enginePerFrame) {
				D3D11_BUFFER_DESC perFrameDesc{};
				enginePerFrame->GetDesc(&perFrameDesc);

				// The engine per-frame buffer is dynamic, so it rejects D3D11_MAP_READ
				// directly; copy it into a staging mirror that Map can open read-only.
				// CopyResource needs matching sizes, so the mirror copies ByteWidth.
				D3D11_BUFFER_DESC stagingDesc{};
				stagingDesc.Usage = D3D11_USAGE_STAGING;
				stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				stagingDesc.ByteWidth = perFrameDesc.ByteWidth;
				ID3D11Buffer* staging = nullptr;
				if (stagingDesc.ByteWidth > 0 &&
					SUCCEEDED(globals::d3d::device->CreateBuffer(&stagingDesc, nullptr, &staging)) && staging) {
					context->CopyResource(staging, enginePerFrame);
					D3D11_MAPPED_SUBRESOURCE mapped{};
					if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
						std::memcpy(&gpuFrame, mapped.pData, std::min<size_t>(perFrameDesc.ByteWidth, sizeof(globals::FrameBuffer)));
						context->Unmap(staging, 0);
						gpuRead = true;
					}
					staging->Release();
				}
			}

			float gpuRot[3][3] = {};
			const float* gpuViewFlat = reinterpret_cast<const float*>(&gpuFrame.CameraView);
			if (gpuRead)
				NormalizeRows3x3(reinterpret_cast<const float*>(&gpuFrame.CameraView), gpuRot);

			// Projection probe (docs/PLAN.md section 31): the remaining unverified
			// register(b12) block. Print the diagonal of the GPU side CameraProj next to
			// the CPU snapshot's and the main camera's own projection scale. The main
			// camera's projection scale is worldToCam's row lengths (section 30.3: its 3x3
			// is the pure rotation CameraView, so the row lengths are the projection
			// diagonal). A perspective projection has [0][0] == f / aspect and [1][1] == f,
			// so if gpuProjDiag tracks camProjScale the b12 CameraProj is the main camera's
			// and the stale projection theory is dead; if it tracks a shadow / other camera
			// instead, the projection really is stale and the draw needs its own copy.
			float gpuProjDiag[4] = {};
			float cacheProjDiag[4] = {};
			float camProjScale[3] = {};
			if (gpuRead) {
				const float* gpuProjFlat = reinterpret_cast<const float*>(&gpuFrame.CameraProj);
				for (int i = 0; i < 4; ++i)
					gpuProjDiag[i] = gpuProjFlat[i * 5];
			}
			{
				const float* cacheProjFlat = reinterpret_cast<const float*>(&globals::game::frameBufferCached.GetCameraProj());
				for (int i = 0; i < 4; ++i)
					cacheProjDiag[i] = cacheProjFlat[i * 5];
			}
			if (cam) {
				const float* w2c = &cam->GetRuntimeData().worldToCam[0][0];
				for (int row = 0; row < 3; ++row) {
					const float x = w2c[row * 4 + 0];
					const float y = w2c[row * 4 + 1];
					const float z = w2c[row * 4 + 2];
					camProjScale[row] = std::sqrt(x * x + y * y + z * z);
				}
			}

			logger::info(
				"[GPU Particles] DIAGB[{}] perFramePtr={} vsSlot12={} csSlot12={} vsIsEngine={} csIsEngine={} gpuRead={} gpuPosAdjust=({:.4f},{:.4f},{:.4f}) viewT=({:.4f},{:.4f},{:.4f},{:.4f}) gpuB12rot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}] gpuProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) cacheProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) camProjScale=({:.6f},{:.6f},{:.6f})",
				a_tag,
				static_cast<const void*>(enginePerFrame), static_cast<const void*>(vsSlot12), static_cast<const void*>(csSlot12),
				enginePerFrame && vsSlot12 == enginePerFrame, enginePerFrame && csSlot12 == enginePerFrame, gpuRead,
				gpuFrame.CameraPosAdjust.x, gpuFrame.CameraPosAdjust.y, gpuFrame.CameraPosAdjust.z,
				gpuViewFlat[12], gpuViewFlat[13], gpuViewFlat[14], gpuViewFlat[15],
				gpuRot[0][0], gpuRot[0][1], gpuRot[0][2], gpuRot[1][0], gpuRot[1][1], gpuRot[1][2], gpuRot[2][0], gpuRot[2][1], gpuRot[2][2],
				gpuProjDiag[0], gpuProjDiag[1], gpuProjDiag[2], gpuProjDiag[3],
				cacheProjDiag[0], cacheProjDiag[1], cacheProjDiag[2], cacheProjDiag[3],
				camProjScale[0], camProjScale[1], camProjScale[2]);
		}
	};
	diagLog("before");
#endif // TEMP DISABLED: DIAG / DIAGM / DIAGB

	// The draw runs at the end of the deferred pass, after water / cubemap / shadow
	// passes have re-uploaded the engine per frame buffer with their own cameras.
	// Those leave the register(b12) CameraView / CameraProj pointing at the wrong
	// camera, so a particle absolute world position is projected with a stale
	// orientation and drags along with the camera in third person and TFC.
	// Re-establish the active camera the same way TerrainBlending.cpp does before its
	// pass, so the b12 matrices and the shadow state posAdjust (Util::GetEyePosition())
	// both describe the main camera again (docs/PLAN.md section 30).
	globals::game::graphicsState->SetCameraData(RE::Main::WorldRootCamera(), 1);
	// diagLog("after"); // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 30)

	PerFrameData perFrame{};
	perFrame.deltaTimeAndTime = float2(deltaTime, 0.0f);
	perFrame.frameIndex = frameIndex++;
	perFrame.padding0 = 0;
	// The consumers (RenderVS.hlsl, CullCS.hlsl) subtract this to reach the camera
	// relative space CameraView / CameraViewProj consume. It is the active camera's eye
	// position straight out of the renderer's shadow state
	// (Util::GetEyePosition() == shadowState->posAdjust.getEye()), deliberately not the
	// Globals::game::frameBufferCached snapshot and not the shader's register(b12) copy.
	// The per frame cache is captured by the Map/Unmap hook, so it can still hold
	// whichever pass uploaded the engine's per frame buffer last (water, shadow,
	// cubemap) rather than the camera this draw actually runs under - and that mismatch
	// is what dragged the source along with the camera in third person and TFC. The
	// shadow state's posAdjust is the camera the engine is rendering with right now, the
	// same source GrassCollision.cpp already subtracts in its vertex stage.
	const RE::NiPoint3 eyePosition = Util::GetEyePosition();
	perFrame.cameraPosAdjust = float4(eyePosition.x, eyePosition.y, eyePosition.z, 0.0f);
	perFrameCB->Update(perFrame);

	// The emission and simulation passes write the particle buffer and the draw reads it
	// straight back, so all three live inside a single state save.
	Effects11Util::D3D11ScopedPostFxBackup stateBackup;
	stateBackup.Save(context);

	auto* profiler = globals::profiler;

	// One Emit + Simulate pair per emitter, in load order (the pool was partitioned in
	// LoadEmitters() in that same order). Every pass re-publishes the emitter block
	// first, because EmitCS.hlsl / SimulateCS.hlsl read slotBase, emitterIndex,
	// maxParticles and spawnCount straight off it.
	for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
		auto& definition = emitters[emitterIndex];
		const uint32_t quota = definition.quota;
		if (quota == 0)
			continue;

		// CPU side emission state, all of it per emitter. The origin is resolved in
		// world space because that is the space the shaders interpolate between
		// (section 4.2), and the recorded previous origin is one frame behind on
		// purpose: EmitterData carries that value, so the block has to be uploaded
		// before it is replaced.
		const float3 worldOrigin = ResolveWorldOrigin(definition);
		if (!definition.emitterInitialized) {
			// First frame, or the first frame after the emitters were reloaded: prev == cur
			// makes the interpolation degenerate to "spawn at the current origin", instead
			// of dragging particles in from wherever the emitter used to be.
			definition.previousWorldPosition = worldOrigin;
			definition.emitterInitialized = true;
		}

		const uint32_t spawnCount = ComputeSpawnCount(definition, deltaTime, quota);
		emitterCB->Update(BuildEmitterData(definition, worldOrigin, static_cast<uint32_t>(emitterIndex), definition.slotBase, spawnCount));
		definition.previousWorldPosition = worldOrigin;

		// Pass 1a: hand this frame's spawns to the pool. Skipped when nothing is due, which
		// is the common case for an emitter whose spawn rate is below one particle per frame.
		if (spawnCount > 0) {
			profiler->BeginPass("GPUParticles::Emit");

			context->CSSetShader(emitCS.get(), nullptr, 0);

			// Slots 0-2 match the declarations in EmitCS.hlsl: the particles, then the
			// freelist and its per emitter stack pointers.
			ID3D11UnorderedAccessView* emitViews[] = { particleBuffer->uav.get(), deadListBuffer->uav.get(), deadCountBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 3, emitViews, nullptr);

			ID3D11Buffer* emitConstantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, emitConstantBuffers);

			// EmitCS.hlsl keeps the spawn position in absolute world space and reads no
			// FrameBuffer state, so it needs no register(b12) binding here. The camera
			// relative conversion belongs to the consumers instead: RenderVS.hlsl binds b12
			// itself before the draw.

			// One thread per particle this frame, so the dispatch comes straight from the
			// count the CPU published in EmitterData.
			context->Dispatch((spawnCount + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);

			ID3D11UnorderedAccessView* nullEmitViews[] = { nullptr, nullptr, nullptr };
			context->CSSetUnorderedAccessViews(0, 3, nullEmitViews, nullptr);
			ID3D11Buffer* nullEmitConstantBuffers[] = { nullptr };
			context->CSSetConstantBuffers(0, 1, nullEmitConstantBuffers);
			context->CSSetShader(nullptr, nullptr, 0);

			profiler->EndPass();
		}

		// Pass 1b: advance every slot of this emitter's range. Nothing but the emitter
		// parameters left the CPU, so this pass costs the same whether it drives sixteen
		// particles or sixteen thousand.
		{
			profiler->BeginPass("GPUParticles::Simulate");

			context->CSSetShader(simulateCS.get(), nullptr, 0);

			// The same three slots as the emission pass: the simulation pushes retired slots
			// back onto the freelist and never pops from it.
			ID3D11UnorderedAccessView* unorderedAccessViews[] = { particleBuffer->uav.get(), deadListBuffer->uav.get(), deadCountBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 3, unorderedAccessViews, nullptr);

			ID3D11Buffer* constantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, constantBuffers);

			context->Dispatch((quota + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);

			// Unbind before the draw, so that the buffer is not still bound as an output
			// while the vertex shader reads it as an input.
			ID3D11UnorderedAccessView* nullViews[] = { nullptr, nullptr, nullptr };
			context->CSSetUnorderedAccessViews(0, 3, nullViews, nullptr);
			ID3D11Buffer* nullBuffers[] = { nullptr, nullptr };
			context->CSSetConstantBuffers(0, 2, nullBuffers);
			context->CSSetShader(nullptr, nullptr, 0);

			profiler->EndPass();
		}
	}

#if 0 // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 31.2, DIAGP)
// TEMP DIAGNOSTIC (docs/PLAN.md section 31.2): read back the particle buffer the
// vertex shader is about to draw, to settle whether particle.position really holds
// the absolute world origin the CPU published (~player + FollowOffset, hundreds of
// units off the camera) or a camera-relative value. This is the last unverified
// rendering input now that the camera chain (view / proj / posAdjust) is confirmed
// correct (§30 / §31.1). Runs after SimulateCS, so the values are exactly what
// RenderVS consumes this frame; compare dEye against the eye logged by DIAG[after]:
// a few hundred units means the buffer is right, near zero means camera-relative.
if (diagFrame && particleBuffer) {
D3D11_BUFFER_DESC pDesc{};
particleBuffer->resource.get()->GetDesc(&pDesc);
if (pDesc.ByteWidth > 0) {
D3D11_BUFFER_DESC stagingDesc{};
stagingDesc.Usage = D3D11_USAGE_STAGING;
stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
stagingDesc.ByteWidth = pDesc.ByteWidth;
ID3D11Buffer* staging = nullptr;
if (SUCCEEDED(globals::d3d::device->CreateBuffer(&stagingDesc, nullptr, &staging)) && staging) {
context->CopyResource(staging, particleBuffer->resource.get());
D3D11_MAPPED_SUBRESOURCE mapped{};
if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
const ParticleData* slots = static_cast<const ParticleData*>(mapped.pData);
const RE::NiPoint3 eye = Util::GetEyePosition();
uint32_t shown = 0;
for (uint32_t i = 0; i < activeSlots && shown < 8; ++i) {
if (slots[i].maxLife <= 0.0f)
continue;
const RE::NiPoint3 pos(slots[i].position.x, slots[i].position.y, slots[i].position.z);
logger::info(
"[GPU Particles] DIAGP slot={} pos=({:.2f},{:.2f},{:.2f}) dEye={:.2f} vel=({:.2f},{:.2f},{:.2f}) life={:.3f} maxLife={:.3f}",
i,
pos.x, pos.y, pos.z,
pos.GetDistance(eye),
slots[i].velocity.x, slots[i].velocity.y, slots[i].velocity.z,
slots[i].life, slots[i].maxLife);
++shown;
}
context->Unmap(staging, 0);
}
staging->Release();
}
}
}
#endif // TEMP DISABLED: DIAGP

//	// Pass 1.5: compact the slots that are alive and on screen into the visible
//	// list and publish its length as the indirect instance count. This is also what
//	// keeps dead slots out of the vertex shader, which the fallback path cannot do.
//	if (cullParticles) {
//		profiler->BeginPass("GPUParticles::Cull");
//
//		// Reset the counter to zero before the cull. InterlockedAdd then advances it
//		// once per surviving particle, so it ends up holding the visible list length.
//		const UINT zeroInstanceCount[4] = { 0, 0, 0, 0 };
//		context->ClearUnorderedAccessViewUint(countBuffer->uav.get(), zeroInstanceCount);
//
//		context->CSSetShader(cullCS.get(), nullptr, 0);
//
//		// Slots 0 and 1 match the declarations in CullCS.hlsl: the counter, then the
//		// compact list it fills.
//		ID3D11UnorderedAccessView* cullViews[] = { countBuffer->uav.get(), visibleListBuffer->uav.get() };
//		context->CSSetUnorderedAccessViews(0, 2, cullViews, nullptr);
//
//		ID3D11ShaderResourceView* cullParticleViews[] = { particleBuffer->srv.get() };
//		context->CSSetShaderResources(0, 1, cullParticleViews);
//
//		ID3D11Buffer* cullConstantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
//		context->CSSetConstantBuffers(0, 2, cullConstantBuffers);
//
//		// CullCS.hlsl reads the shared view-projection matrix out of FrameBuffer
//		// (register(b12)), the same block the vertex shader uses, and its camera
//		// position out of our own b1 per frame block (see RenderVS.hlsl).
//		// DeferredPasses only binds the b12 layout for its own compute stage, so bind
//		// it here rather than relying on what the engine left in slot 12.
//		ID3D11Buffer* cullFrameBuffers[] = { *globals::game::perFrame };
//		context->CSSetConstantBuffers(12, 1, cullFrameBuffers);
//
//		context->Dispatch((activeParticles + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);
//
//		// Move the counter into the instance count slot of the indirect argument block.
//		// The vertex count was seeded once and stays put.
//		D3D11_BOX countBox{};
//		countBox.left = 0;
//		countBox.right = sizeof(uint32_t);
//		countBox.top = 0;
//		countBox.bottom = 1;
//		countBox.front = 0;
//		countBox.back = 1;
//		context->CopySubresourceRegion(indirectArgsBuffer->resource.get(), 0, sizeof(uint32_t) * kInstanceCountIndex, 0, 0, countBuffer->resource.get(), 0, &countBox);
//
//		// Unbind everything this pass bound, so the vertex shader can read the list
//		// it just produced and the next compute dispatch starts from a clean slate.
//		// The post FX backup does not cover compute stage bindings.
//		ID3D11UnorderedAccessView* nullCullViews[] = { nullptr, nullptr };
//		context->CSSetUnorderedAccessViews(0, 2, nullCullViews, nullptr);
//		ID3D11ShaderResourceView* nullCullParticleViews[] = { nullptr };
//		context->CSSetShaderResources(0, 1, nullCullParticleViews);
//		ID3D11Buffer* nullCullConstantBuffers[] = { nullptr, nullptr };
//		context->CSSetConstantBuffers(0, 2, nullCullConstantBuffers);
//		context->CSSetShader(nullptr, nullptr, 0);
//
//		// Read the survivor count back for the settings UI. The copy has to happen after
//		// the unbind above, because a resource cannot be copied while it is still bound as
//		// a UAV. A readback stalls the pipeline until the frame the culling pass wrote is
//		// done, so it only runs while the panel that shows the number is open (DrawSettings
//		// sets the flag). The count the draw itself uses was already published to the
//		// indirect arguments by the copy above, so nothing here is on the draw's path.
//		if (countStagingBuffer && readbackCounts) {
//			context->CopyResource(countStagingBuffer->resource.get(), countBuffer->resource.get());
//			D3D11_MAPPED_SUBRESOURCE countMapping{};
//			if (SUCCEEDED(context->Map(countStagingBuffer->resource.get(), 0, D3D11_MAP_READ, 0, &countMapping))) {
//				std::memcpy(&visibleParticleCount, countMapping.pData, sizeof(uint32_t));
//				context->Unmap(countStagingBuffer->resource.get(), 0);
//			}
//		}
//
//		profiler->EndPass();
//	}

	// Pass 2: draw one camera facing quad per particle. The quad corners come from
	// SV_VertexID and the particle from SV_InstanceID, which indexes either the
	// compact list or the particle buffer itself, so neither a vertex buffer nor an
	// index buffer is bound.
	{
		profiler->BeginPass("GPUParticles::Render");

		D3D11_TEXTURE2D_DESC mainTextureDesc{};
		main.texture->GetDesc(&mainTextureDesc);
		D3D11_VIEWPORT viewport{
			0.0f,
			0.0f,
			static_cast<float>(mainTextureDesc.Width),
			static_cast<float>(mainTextureDesc.Height),
			0.0f,
			1.0f
		};

#if 0 // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 31.3, DIAGR)
		// TEMP DIAGNOSTIC (docs/PLAN.md section 31.3): locate the particle cluster on
		// screen without an external capture tool. kMAIN is the same target the deferred
		// composite writes the finished scene into, and the draw below is additive, so
		// reading kMAIN once just before the draw and once just after it, then
		// subtracting, leaves the particle contribution alone. The brightest difference
		// cell is where the cluster actually rasterised. One grid is printed per 30th
		// frame: capture at one camera heading, orbit, capture again. A cluster that
		// walks across the grid is world anchored; one that keeps the same cell is still
		// glued to the camera / frustum.
		constexpr uint32_t kDiagGW = 24;
		constexpr uint32_t kDiagGH = 14;
		float diagBefore[kDiagGH][kDiagGW] = {};
		float diagAfter[kDiagGH][kDiagGW] = {};
		auto diagReadGrid = [&](float (&a_grid)[kDiagGH][kDiagGW]) {
			auto* diagDevice = globals::d3d::device;
			auto* diagContext = globals::d3d::context;
			D3D11_TEXTURE2D_DESC diagSrcDesc{};
			main.texture->GetDesc(&diagSrcDesc);
			// A multisampled texture cannot be mapped, so resolve it into a single
			// sampled mirror first and read that instead.
			ID3D11Texture2D* diagSingle = nullptr;
			ID3D11Texture2D* diagSource = main.texture;
			if (diagSrcDesc.SampleDesc.Count > 1) {
				D3D11_TEXTURE2D_DESC diagResolveDesc = diagSrcDesc;
				diagResolveDesc.SampleDesc.Count = 1;
				diagResolveDesc.SampleDesc.Quality = 0;
				diagResolveDesc.Usage = D3D11_USAGE_DEFAULT;
				diagResolveDesc.BindFlags = 0;
				diagResolveDesc.CPUAccessFlags = 0;
				diagResolveDesc.MiscFlags = 0;
				if (FAILED(diagDevice->CreateTexture2D(&diagResolveDesc, nullptr, &diagSingle)) || !diagSingle)
					return;
				diagContext->ResolveSubresource(diagSingle, 0, main.texture, 0, diagSrcDesc.Format);
				diagSource = diagSingle;
			}
			D3D11_TEXTURE2D_DESC diagStageDesc = diagSrcDesc;
			diagStageDesc.SampleDesc.Count = 1;
			diagStageDesc.SampleDesc.Quality = 0;
			diagStageDesc.Usage = D3D11_USAGE_STAGING;
			diagStageDesc.BindFlags = 0;
			diagStageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			diagStageDesc.MiscFlags = 0;
			ID3D11Texture2D* diagStaging = nullptr;
			if (SUCCEEDED(diagDevice->CreateTexture2D(&diagStageDesc, nullptr, &diagStaging)) && diagStaging) {
				diagContext->CopyResource(diagStaging, diagSource);
				D3D11_MAPPED_SUBRESOURCE diagMapped{};
				if (SUCCEEDED(diagContext->Map(diagStaging, 0, D3D11_MAP_READ, 0, &diagMapped))) {
					const uint8_t* diagBase = static_cast<const uint8_t*>(diagMapped.pData);
					const uint32_t diagWidth = diagSrcDesc.Width;
					const uint32_t diagHeight = diagSrcDesc.Height;
					for (uint32_t diagY = 0; diagY < diagHeight; ++diagY) {
						const uint8_t* diagRow = diagBase + static_cast<size_t>(diagY) * diagMapped.RowPitch;
						const uint32_t diagGY = std::min(kDiagGH - 1, diagY * kDiagGH / diagHeight);
						for (uint32_t diagX = 0; diagX < diagWidth; ++diagX) {
							// Monotonic brightness proxy: for every packed float format the
							// stored bit pattern grows with the value, so summing the raw
							// channels ranks pixels by luminance, which is all the diff needs.
							float diagLum = 0.0f;
							if (diagSrcDesc.Format == DXGI_FORMAT_R11G11B10_FLOAT) {
								const uint32_t diagWord = reinterpret_cast<const uint32_t*>(diagRow)[diagX];
								diagLum = static_cast<float>(diagWord & 0x7FF) + static_cast<float>((diagWord >> 11) & 0x7FF) + static_cast<float>((diagWord >> 22) & 0x3FF);
							} else if (diagSrcDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || diagSrcDesc.Format == DXGI_FORMAT_R16G16B16A16_UNORM) {
								const uint16_t* diagHalf = reinterpret_cast<const uint16_t*>(diagRow) + static_cast<size_t>(diagX) * 4;
								diagLum = static_cast<float>(diagHalf[0]) + static_cast<float>(diagHalf[1]) + static_cast<float>(diagHalf[2]);
							} else {
								const uint8_t* diagByte = diagRow + static_cast<size_t>(diagX) * 4;
								diagLum = static_cast<float>(diagByte[0]) + static_cast<float>(diagByte[1]) + static_cast<float>(diagByte[2]);
							}
							const uint32_t diagGX = std::min(kDiagGW - 1, diagX * kDiagGW / diagWidth);
							if (diagLum > a_grid[diagGY][diagGX])
								a_grid[diagGY][diagGX] = diagLum;
						}
					}
					diagContext->Unmap(diagStaging, 0);
				}
				diagStaging->Release();
			}
			if (diagSingle)
				diagSingle->Release();
		};

		if (diagFrame)
			diagReadGrid(diagBefore);
#endif // TEMP DISABLED: DIAGR

		ID3D11RenderTargetView* renderTargets[] = { main.RTV };
		context->OMSetRenderTargets(1, renderTargets, nullptr);
		context->RSSetViewports(1, &viewport);

		context->OMSetBlendState(additiveBlendState.get(), nullptr, 0xFFFFFFFF);
		// Additive particles are order independent, so the first version needs neither
		// depth testing nor a depth write to composite correctly.
		context->OMSetDepthStencilState(nullptr, 0);

		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

		context->PSSetShader(renderPS.get(), nullptr, 0);

//		if (cullParticles) {
//			// The compacted list variant indexes the visible list from SV_InstanceID,
//			// so it reads both buffers: slots 0 and 1 match RenderVS.hlsl.
//			context->VSSetShader(renderVSCulled.get(), nullptr, 0);
//			ID3D11ShaderResourceView* culledParticleViews[] = { particleBuffer->srv.get(), visibleListBuffer->srv.get() };
//			context->VSSetShaderResources(0, 2, culledParticleViews);
//		} else {
//			context->VSSetShader(renderVS.get(), nullptr, 0);
//			ID3D11ShaderResourceView* particleViews[] = { particleBuffer->srv.get() };
//			context->VSSetShaderResources(0, 1, particleViews);
//		}
		// Culling is disabled (see the cullParticles note above), so the full slot range
		// variant always draws; the compacted list variant is kept above, commented.
		context->VSSetShader(renderVS.get(), nullptr, 0);
		ID3D11ShaderResourceView* particleViews[] = { particleBuffer->srv.get() };
		context->VSSetShaderResources(0, 1, particleViews);

		// RenderVS still lifts the particle into clip space through the shared
		// CameraView / CameraProj matrices in FrameBuffer (register(b12));
		// DeferredPasses only binds that layout for its compute stage, so bind it for
		// the vertex shader here as well instead of relying on whatever the engine
		// last left in slot 12. The camera *position* is deliberately not taken from
		// this block: RenderVS reads it from our own b1 instead, because the engine's
		// per frame buffer does not reliably hold the active camera's position when
		// the vertex shader runs. The buffer is the engine's own, so leaving it bound
		// afterwards is harmless.
		ID3D11Buffer* frameBuffers[] = { *globals::game::perFrame };
		context->VSSetConstantBuffers(12, 1, frameBuffers);
		// The pixel shader samples exponential height fog, whose scene depth probe
		// needs FrameBuffer::CameraViewProj (register(b12)) as well, so bind it for
		// the pixel stage too. The buffer belongs to the engine, so leaving it
		// bound afterwards is harmless (same as the vertex stage binding above).
		context->PSSetConstantBuffers(12, 1, frameBuffers);

		// One draw per emitter, in the same load order the pool was partitioned in.
		// The emitter block is re-published before each draw, so both stages see that
		// emitter's textureIndex, and DrawInstanced's StartInstanceLocation starts
		// SV_InstanceID at the emitter's slotBase - which is exactly why RenderVS.hlsl
		// can keep slotIndex = instanceID. Slot 0 is the emitter block
		// RenderVS.hlsl / RenderPS.hlsl read; slot 1 is the per frame block RenderVS.hlsl
		// takes its camera position from (b1).
//		// The instance count is whatever the culling pass published, so the CPU does
//		// not need to know how many particles survived.
		for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
			const auto& definition = emitters[emitterIndex];
			const uint32_t quota = definition.quota;
			if (quota == 0)
				continue;

			// Rebuild the emitter block this draw reads. previousWorldPosition is this
			// frame's origin by now (the Emit/Simulate loop wrote it back), and the draw
			// reads nothing that depends on the spawn count, so 0 is fine here.
			emitterCB->Update(BuildEmitterData(definition, definition.previousWorldPosition, static_cast<uint32_t>(emitterIndex), definition.slotBase, 0));

			ID3D11Buffer* renderConstantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->VSSetConstantBuffers(0, 2, renderConstantBuffers);
			// The pixel shader reads textureIndex from the same emitter block, so it
			// needs the buffer too. D3D11ScopedPostFxBackup restores pixel shader
			// constant buffer 0 and shader resource view 0 afterwards, so neither
			// binding has to be undone by hand.
			context->PSSetConstantBuffers(0, 1, renderConstantBuffers);

			// Null when the emitter declares no texture. The pixel shader branches on
			// textureIndex before it samples, so a null view is never read.
			ID3D11ShaderResourceView* textureViews[] = { particleTexture.get() };
			context->PSSetShaderResources(0, 1, textureViews);

			context->DrawInstanced(4, quota, 0, definition.slotBase);
		}

		ID3D11RenderTargetView* nullRenderTargets[] = { nullptr };
		context->OMSetRenderTargets(1, nullRenderTargets, nullptr);

#if 0 // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 31.3, DIAGR)
		// TEMP DIAGNOSTIC (docs/PLAN.md section 31.3): compare the grid captured before
		// the draw with the one captured now. The difference is the particles alone, so
		// the peak cell and the ASCII map below show exactly where the cluster landed.
		if (diagFrame) {
			diagReadGrid(diagAfter);

			float diagMaxDiff = 0.0f;
			uint32_t diagPeakGX = 0;
			uint32_t diagPeakGY = 0;
			for (uint32_t diagGY = 0; diagGY < kDiagGH; ++diagGY) {
				for (uint32_t diagGX = 0; diagGX < kDiagGW; ++diagGX) {
					const float diagDiff = diagAfter[diagGY][diagGX] - diagBefore[diagGY][diagGX];
					if (diagDiff > diagMaxDiff) {
						diagMaxDiff = diagDiff;
						diagPeakGX = diagGX;
						diagPeakGY = diagGY;
					}
				}
			}

			D3D11_TEXTURE2D_DESC diagTexDesc{};
			main.texture->GetDesc(&diagTexDesc);
			logger::info(
				"[GPU Particles] DIAGR peak=({:.3f},{:.3f}) cell=({},{}) mag={:.0f} fmt={} msaa={} tex={}x{}",
				(static_cast<float>(diagPeakGX) + 0.5f) / static_cast<float>(kDiagGW),
				(static_cast<float>(diagPeakGY) + 0.5f) / static_cast<float>(kDiagGH),
				diagPeakGX, diagPeakGY, diagMaxDiff,
				static_cast<uint32_t>(diagTexDesc.Format), diagTexDesc.SampleDesc.Count,
				diagTexDesc.Width, diagTexDesc.Height);

			const char* diagRamp = " .:-=+*#%@";
			for (uint32_t diagGY = 0; diagGY < kDiagGH; ++diagGY) {
				char diagLine[kDiagGW + 1];
				for (uint32_t diagGX = 0; diagGX < kDiagGW; ++diagGX) {
					const float diagDiff = diagAfter[diagGY][diagGX] - diagBefore[diagGY][diagGX];
					int diagLevel = diagMaxDiff > 0.0f ? static_cast<int>(diagDiff / diagMaxDiff * 9.0f + 0.5f) : 0;
					diagLevel = std::clamp(diagLevel, 0, 9);
					diagLine[diagGX] = diagRamp[diagLevel];
				}
				diagLine[kDiagGW] = '\0';
				logger::info("[GPU Particles] DIAGR row={:02} |{}|", diagGY, diagLine);
			}
		}
#endif // TEMP DISABLED: DIAGR

		profiler->EndPass();
	}

	stateBackup.Restore(context);
	stateBackup.Release();

	// D3D11ScopedPostFxBackup does not capture the vertex shader SRV/CB we bound,
	// so clear them explicitly to avoid leaking the particle buffer, the visible
	// list and the emitter CB into the next deferred draw.
	ID3D11ShaderResourceView* nullParticleViews[] = { nullptr, nullptr };
	context->VSSetShaderResources(0, 2, nullParticleViews);
	ID3D11Buffer* nullRenderCBs[] = { nullptr, nullptr };
	context->VSSetConstantBuffers(0, 2, nullRenderCBs);
}
