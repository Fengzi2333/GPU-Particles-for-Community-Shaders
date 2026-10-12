#include "GPUParticles.h"

#include <algorithm>
#include <cctype>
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
	DepthOcclusion,
	DepthFuncMode,
	SoftParticleUVPath,
	FollowPlayer,
	FollowOffsetX,
	FollowOffsetY,
	FollowOffsetZ,
	ParticleCapacity,
	ProjectionProbe,
	CameraOriginProbe,
	InjectX,
	InjectY,
	InjectZ)

namespace
{
	/** @brief Folder scanned for emitter definitions, relative to the game root. */
	constexpr const wchar_t* kEmitterDirectory = L"Data\\SKSE\\Plugins\\GPUParticles\\Emitters";

	/**
	 * @brief Multiplies a row-major 4x4 by a 4-component vector, i.e. HLSL's `mul(matrix, vector)`.
	 * @details The engine's matrices are stored row major (`REX::W32::XMFLOAT4X4`, 16 contiguous
	 * floats) and every shader in the tree multiplies them with the vector on the right, so the
	 * CPU twin of that expression is this: row i of the result is row i of the matrix dotted with
	 * the vector. Spelled out rather than pulled in from DirectXMath so the readout cannot drift
	 * from the shader it is supposed to predict.
	 */
	float4 MulRowMajor(const float* a_matrix, const float4& a_vector)
	{
		float out[4];
		for (int row = 0; row < 4; ++row) {
			const float* m = a_matrix + row * 4;
			out[row] = m[0] * a_vector.x + m[1] * a_vector.y + m[2] * a_vector.z + m[3] * a_vector.w;
		}
		return float4(out[0], out[1], out[2], out[3]);
	}

	/**
	 * @brief Reads the engine's per frame constant buffer - the shader's register(b12) - back to
	 *        the CPU.
	 * @details The one thing the CPU cannot otherwise see is which `CameraView` / `CameraProj`
	 * the vertex shader is bound to while our draw runs, and the camera position probe is
	 * meaningless without them. The buffer is dynamic, so it rejects D3D11_MAP_READ directly and
	 * is copied into a staging mirror first. Callers are the settings panel (while its Debug
	 * section is on screen) and one log line every 30th frame, so the stall lands in a menu or
	 * in a throttled diagnostic and never in the per frame path.
	 * @return False when there is no device, no engine buffer, or the copy / map failed; the
	 *         caller then reports "n/a" instead of a number it did not measure.
	 */
	bool ReadEnginePerFrameBuffer(globals::FrameBuffer& a_out)
	{
		auto device = globals::d3d::device;
		auto context = globals::d3d::context;
		ID3D11Buffer* enginePerFrame = *globals::game::perFrame;
		if (!device || !context || !enginePerFrame)
			return false;

		D3D11_BUFFER_DESC sourceDesc{};
		enginePerFrame->GetDesc(&sourceDesc);
		if (sourceDesc.ByteWidth == 0)
			return false;

		D3D11_BUFFER_DESC stagingDesc{};
		stagingDesc.Usage = D3D11_USAGE_STAGING;
		stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		stagingDesc.ByteWidth = sourceDesc.ByteWidth;
		ID3D11Buffer* staging = nullptr;
		if (FAILED(device->CreateBuffer(&stagingDesc, nullptr, &staging)) || !staging)
			return false;

		bool read = false;
		context->CopyResource(staging, enginePerFrame);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
			std::memcpy(&a_out, mapped.pData, std::min<size_t>(sourceDesc.ByteWidth, sizeof(globals::FrameBuffer)));
			context->Unmap(staging, 0);
			read = true;
		}
		staging->Release();
		return read;
	}

	/**
	 * @brief CPU twin of RenderVS.hlsl's projection: camera-relative position -> NDC.
	 * @details `mul(CameraView, float4(x, 1))`, then `mul(CameraProj, .)` and the perspective
	 * divide - field for field what the vertex shader does, so the panel's "predicted NDC" is a
	 * real prediction and not a paraphrase. Together with the measured cluster position from the
	 * DRAW probe it answers the one question left after every camera input was verified: does the
	 * vertex stage put the particle where the CPU thinks the matrices put it?
	 * @return False when w <= 0, i.e. the point is on or behind the camera and has no screen
	 *         position at all.
	 */
	bool ProjectToNdc(const globals::FrameBuffer& a_frame, const float3& a_cameraRelative, float2& a_ndc)
	{
		const float4 view = MulRowMajor(reinterpret_cast<const float*>(&a_frame.CameraView), float4(a_cameraRelative.x, a_cameraRelative.y, a_cameraRelative.z, 1.0f));
		const float4 clip = MulRowMajor(reinterpret_cast<const float*>(&a_frame.CameraProj), float4(view.x, view.y, view.z, 1.0f));
		if (clip.w <= 1e-6f)
			return false;

		a_ndc = float2(clip.x / clip.w, clip.y / clip.w);
		return true;
	}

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

	/**
	 * @brief Reads a signed integer from an INI section, falling back when absent or malformed.
	 * @details Burst cycles are the one emitter value where a negative number carries
	 * meaning (-1 fires forever), so unlike GetIniUInt() this variant accepts one.
	 * Windows longs are 32 bit, so the narrowing back to int32_t is lossless.
	 */
	int32_t GetIniInt(CSimpleIniA& a_ini, const char* a_section, const char* a_key, int32_t a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		if (!value)
			return a_default;

		char* end = nullptr;
		const long parsed = std::strtol(value, &end, 10);
		return end == value ? a_default : static_cast<int32_t>(parsed);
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

	/** @brief Case insensitive comparison, for the INI enum values ("Additive" == "additive"). */
	bool EqualsIgnoreCase(const std::string& a_lhs, const char* a_rhs)
	{
		size_t index = 0;
		for (; index < a_lhs.size() && a_rhs[index] != '\0'; index++) {
			const char lhs = static_cast<char>(std::tolower(static_cast<unsigned char>(a_lhs[index])));
			const char rhs = static_cast<char>(std::tolower(static_cast<unsigned char>(a_rhs[index])));
			if (lhs != rhs)
				return false;
		}

		return index == a_lhs.size() && a_rhs[index] == '\0';
	}

	/**
	 * @brief Reports an INI value this build does not implement, once, while the file loads.
	 * @details Keys like [Emitter] BlendMode, [Emitter] RenderMode and [Shape] Type are
	 * documented in the shipped INI but used to be dropped by the parser without a word,
	 * which turned "I set it and nothing changed" into an undiagnosable report
	 * (docs/particle-emission-pool.md section 14.2). The value stays unimplemented - the
	 * point is that the log now says so instead of quietly serving the default.
	 */
	void WarnUnimplementedValue(const std::string& a_emitterName, const char* a_section, const char* a_key, const std::string& a_value, const char* a_implemented)
	{
		logger::warn("[GPU Particles] Emitter '{}': [{}] {} = '{}' is not implemented, using '{}' instead",
			a_emitterName, a_section, a_key, a_value, a_implemented);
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

	// Say the over-allocation out loud once, before the walk: the per emitter warnings
	// below only repeat the symptom, and reading them one at a time never tells you what
	// the INI set as a whole asks for. Either the pool has to grow or the requests have
	// to shrink (docs/particle-emission-pool.md section 6.4).
	uint64_t totalDemand = 0;
	for (const auto& emitter : emitters)
		totalDemand += emitter.maxParticles;
	if (totalDemand > capacity) {
		logger::warn("[GPU Particles] Pool exhausted: {} emitter(s) ask for {} particle(s) in total but the pool capacity is {}; serving them first come, first served in file name order and truncating the rest",
			emitters.size(), totalDemand, capacity);
	}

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

/**
 * @brief Records one manual burst on every emitter carrying this [Emitter] Name.
 * @details The event driven half of burst mode, see docs/particle-emission-pool.md
 * section 7.4. Matched against the definition name rather than the file, because that is
 * the identity the INI itself declares (and the panel shows). A name that matches nothing is
 * not an error: callers fire these from game events that may not have a matching emitter
 * loaded, so the return value is how a caller can tell the two apart.
 */
uint32_t GPUParticles::TriggerBurstByName(const std::string& a_name)
{
	uint32_t triggered = 0;
	for (auto& emitter : emitters) {
		if (emitter.name == a_name) {
			emitter.pendingManualBursts++;
			triggered++;
		}
	}

	return triggered;
}

/** @brief Records one manual burst on the emitter at a_index in load order. */
uint32_t GPUParticles::TriggerBurstByIndex(size_t a_index)
{
	if (a_index >= emitters.size())
		return 0;

	emitters[a_index].pendingManualBursts++;
	return 1;
}

/**
 * @brief Records one manual burst on every loaded emitter.
 * @details What the settings panel's "Trigger All Burst Sources" button calls, so every
 * emitter that has a burst count can be checked from one click.
 */
uint32_t GPUParticles::TriggerAllBursts()
{
	for (auto& emitter : emitters)
		emitter.pendingManualBursts++;

	return static_cast<uint32_t>(emitters.size());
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
	// The file name is kept as well as the display name: the settings panel lists the
	// emitters by name, and the shipped default.ini gives every copy the same one, so
	// without this four emitters read as four identical rows.
	parsed.fileName = a_path.filename().string();
	parsed.texturePath = GetIniString(ini, "Emitter", "Texture", "");

	// BlendMode / RenderMode / [Shape] Type are keys the shipped INI documents and this
	// parser used to drop on the floor without a word, so an author who changed one saw
	// no effect and no reason why (docs/particle-emission-pool.md section 14.2). They are
	// parsed properly now, and every value that is still unimplemented is reported once.
	const std::string blendMode = GetIniString(ini, "Emitter", "BlendMode", "Additive");
	if (EqualsIgnoreCase(blendMode, "Additive")) {
		parsed.blendMode = BlendMode::Additive;
	} else if (EqualsIgnoreCase(blendMode, "Premultiplied") || EqualsIgnoreCase(blendMode, "Premult")) {
		parsed.blendMode = BlendMode::Premultiplied;
	} else if (EqualsIgnoreCase(blendMode, "Alpha")) {
		// Called out on its own because it is the one mode that is missing for a reason
		// rather than for lack of time: straight alpha needs the particles sorted back to
		// front, and that sort does not exist yet.
		logger::warn("[GPU Particles] Emitter '{}': [Emitter] BlendMode = 'Alpha' is not implemented (it needs a back to front particle sort); using 'Additive' instead. Implemented: Additive, Premultiplied",
			parsed.name);
		parsed.blendMode = BlendMode::Additive;
	} else {
		WarnUnimplementedValue(parsed.name, "Emitter", "BlendMode", blendMode, "Additive");
		parsed.blendMode = BlendMode::Additive;
	}

	// Only billboards exist: RenderVS.hlsl expands a camera facing quad and nothing else.
	const std::string renderMode = GetIniString(ini, "Emitter", "RenderMode", "Billboard");
	if (!EqualsIgnoreCase(renderMode, "Billboard"))
		WarnUnimplementedValue(parsed.name, "Emitter", "RenderMode", renderMode, "Billboard");

	// Depth occlusion (docs/particle-emission-pool.md section 16.3). Inherit is what an INI
	// that says nothing gets, and it is deliberately the only value that follows the panel's
	// master toggle: On / Off are per content overrides that win over it, which is what lets a
	// light shaft stay visible through a wall while everything else is occluded. An
	// unrecognised value is reported and read as Inherit, the same rule BlendMode and
	// RenderMode follow, because a typo that silently turns occlusion off is exactly the kind
	// of quiet failure this parser is meant to stop.
	const std::string depthTest = GetIniString(ini, "Emitter", "DepthTest", "Inherit");
	if (EqualsIgnoreCase(depthTest, "Inherit")) {
		parsed.depthTest = DepthTest::Inherit;
	} else if (EqualsIgnoreCase(depthTest, "On")) {
		parsed.depthTest = DepthTest::On;
	} else if (EqualsIgnoreCase(depthTest, "Off")) {
		parsed.depthTest = DepthTest::Off;
	} else {
		logger::warn("[GPU Particles] Emitter '{}': [Emitter] DepthTest = '{}' is not one of Inherit / On / Off; using 'Inherit' (which follows the panel's Depth Occlusion toggle)",
			parsed.name, depthTest);
	}
	// The slot count is only a request here: LoadEmitters() truncates it to whatever
	// the shared pool has left, in load order (docs/particle-emission-pool.md
	// section 10, step 3). The clamp to ParticleCapacity happens there, where every
	// emitter is known, instead of per file.
	parsed.maxParticles = GetIniUInt(ini, "Emitter", "MaxParticles", parsed.maxParticles);
	parsed.spawnRate = GetIniFloat(ini, "Emission", "SpawnRate", parsed.spawnRate);
	// Distance mode: particles per world unit travelled rather than per second, which
	// holds the density steady for an emitter that rides something fast (a trail, a
	// wheel track, a flight path). It stacks with SpawnRate instead of replacing it,
	// and 0 leaves it off, so an INI written before this existed keeps its behaviour.
	parsed.spawnRateDistance = std::max(GetIniFloat(ini, "Emission", "SpawnRateDistance", parsed.spawnRateDistance), 0.0f);
	// Ceiling on the rate modes for a single frame. A stalled frame (a load, a
	// breakpoint) can make the accumulator arbitrarily large, so this is what stops it
	// dumping a whole quota at once; bursts are discrete events and are not subject to
	// it. See docs/particle-emission-pool.md section 5.4.
	parsed.maxSpawnPerFrame = std::max(GetIniUInt(ini, "Emission", "MaxSpawnPerFrame", parsed.maxSpawnPerFrame), 1u);

	parsed.lifeMin = GetIniFloat(ini, "Life", "LifeMin", parsed.lifeMin);
	parsed.lifeMax = GetIniFloat(ini, "Life", "LifeMax", parsed.lifeMax);

	parsed.radius = std::max(GetIniFloat(ini, "Shape", "Radius", parsed.radius), 0.0f);
	// Sphere covers Point (a sphere of radius 0), which is why the two share one code
	// path. Box and Cone have no sampling code yet, so a request for one is reported
	// rather than drawn as a sphere.
	const std::string shapeType = GetIniString(ini, "Shape", "Type", "Sphere");
	if (!EqualsIgnoreCase(shapeType, "Sphere") && !EqualsIgnoreCase(shapeType, "Point"))
		WarnUnimplementedValue(parsed.name, "Shape", "Type", shapeType, "Sphere / Point");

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

	// Burst mode (docs/particle-emission-pool.md section 7.1). Count 0 keeps it off, and
	// Cycles -1 fires forever. burstTimer and burstsFired are runtime state, still at
	// their defaults here, which is deliberate: a freshly loaded or reloaded emitter
	// then bursts on the first frame it is simulated instead of after one silent
	// interval, which is what a muzzle flash or an eruption wants.
	parsed.burstCount = GetIniUInt(ini, "Burst", "Count", parsed.burstCount);
	parsed.burstInterval = std::max(GetIniFloat(ini, "Burst", "Interval", parsed.burstInterval), 0.01f);
	parsed.burstCycles = GetIniInt(ini, "Burst", "Cycles", parsed.burstCycles);

	logger::info("[GPU Particles] Emitter '{}' ({} particles) loaded from '{}'", parsed.name, parsed.maxParticles, a_path.filename().string());

	a_definition = std::move(parsed);
	return true;
}

/**
 * @brief Resolves the emitter's emission origin in absolute world space.
 * @details The INI Shape/Position, or the player's reference position while FollowPlayer
 * is on, plus the Follow offset in either case - unless the panel's source override is on,
 * which short circuits all three and returns the probe triplet as is (section 17.9).
 * World space is where the origin has to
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
	// The panel's source override wins over everything below, and it is the only branch that
	// does not look at a_definition at all. It exists because the three preset buttons used
	// to write Settings::InjectX/Y/Z and nothing else, and that triplet's only consumer was
	// PerFrameData::debugParticlePos - read by RenderVS.hlsl alone. So the press moved the
	// projection probe's input while the emission source stayed exactly where the INI or the
	// player put it, which is why the panel's own "World source" line did not budge
	// (docs/particle-emission-pool.md section 17.9). Routing the override through here makes
	// the buttons move the thing the readout names, and makes it the sim's real spawn point:
	// EmitCS.hlsl spawns at EmitterData::position and SimulateCS.hlsl interpolates from
	// prevPosition towards it, both of which are built from this function's return value.
	//
	// The Follow offset is deliberately skipped rather than added: an absolute point that a
	// slider can silently shift would put back exactly the ambiguity this override is here to
	// remove ("did the press do nothing, or did the offset eat it?"). Every emitter resolves
	// to the same point while it is on, which is the point.
	if (sourceOverride)
		return float3(settings.InjectX, settings.InjectY, settings.InjectZ);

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
 * @brief Particles the rate modes (rate over time, rate over distance) owe this frame.
 * @details Step 2 of docs/particle-emission-pool.md section 10, i.e. the accumulator of
 * section 5.1. Both rates add into one persistent remainder carried on the definition,
 * the integer part is what gets emitted and the fraction stays behind for the next
 * frame - which is what lets a rate below one particle per frame (0.5/s) still emit
 * instead of flooring to nothing on every single frame.
 *
 * The distance term measures the origin's own movement, so an emitter riding something
 * fast lays down a constant number of particles per world unit rather than per second.
 * Both terms are world space quantities, which is why the travel distance is handed in
 * rather than measured here.
 *
 * The per frame cap clips the integer part only (section 5.4): a stalled frame that has
 * built a backlog has that backlog dropped rather than queued, while the fraction
 * belonging to the current schedule survives.
 */
uint32_t GPUParticles::ComputeSpawnCount(EmitterDefinition& a_definition, float a_deltaTime, float a_travelDistance, uint32_t a_totalSlots) const
{
	if (a_totalSlots == 0)
		return 0;

	float& accumulator = a_definition.emissionAccumulator;

	// A zero or negative delta time (a paused menu, the first frame) must not drain the
	// accumulator, so each term is skipped rather than evaluated to zero.
	if (a_deltaTime > 0.0f)
		accumulator += std::max(a_definition.spawnRate, 0.0f) * a_deltaTime;
	if (a_travelDistance > 0.0f)
		accumulator += std::max(a_definition.spawnRateDistance, 0.0f) * a_travelDistance;

	// Split the whole particles from the fraction *before* the cap, so the cap can only
	// ever drop a backlog and never the remainder that is still being earned.
	const float whole = std::floor(accumulator);
	accumulator -= whole;

	const uint32_t capped = static_cast<uint32_t>(std::min(whole, static_cast<float>(a_definition.maxSpawnPerFrame)));
	// The quota is the hard ceiling: more than the emitter owns cannot be spawned.
	return std::min(capped, a_totalSlots);
}

/**
 * @brief Particles a burst owes this frame, 0 when no burst is due.
 * @details Step 2 of docs/particle-emission-pool.md section 10, burst mode (section
 * 7.2). A burst is a discrete event - a muzzle flash, an eruption, a footfall - which is
 * why its count is deliberately NOT subject to maxSpawnPerFrame: that cap exists to tame
 * the continuous rates, and applying it here would silently cut an eruption short. The
 * caller clamps the frame's total to the emitter's quota, which is the real ceiling.
 *
 * burstTimer starts at 0 (runtime state, never INI content), so a freshly loaded or
 * reloaded emitter fires its first burst on the first frame it is simulated rather than
 * after one silent interval. That is the game intuitive reading for a burst source: the
 * muzzle flash happens when the emitter appears, not a second later.
 */
uint32_t GPUParticles::UpdateBurst(EmitterDefinition& a_definition, float a_deltaTime) const
{
	if (a_definition.burstCount == 0 || a_deltaTime <= 0.0f)
		return 0;

	// Cycles < 0 fires forever; anything else stops once that many bursts have gone out.
	if (a_definition.burstCycles >= 0 && a_definition.burstsFired >= a_definition.burstCycles)
		return 0;

	a_definition.burstTimer -= a_deltaTime;
	if (a_definition.burstTimer > 0.0f)
		return 0;

	// Fired. Adding the interval instead of assigning it keeps the long run cadence on
	// the interval even though frames land off it. A single frame longer than a whole
	// interval would leave the timer negative and fire again next frame, so it is
	// snapped back to the interval: one stalled frame (a load, a breakpoint) owes one
	// burst, not a run of them that the quota could not absorb anyway.
	a_definition.burstTimer += a_definition.burstInterval;
	if (a_definition.burstTimer <= 0.0f)
		a_definition.burstTimer = a_definition.burstInterval;

	a_definition.burstsFired++;
	return a_definition.burstCount;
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
	// cache can lag behind the last per frame upload). That is the shipping default: the
	// panel's Camera Origin probe can put either of the other two here while it is set,
	// so the two rejected sources can be compared against the shipping one in game
	// (docs/particle-emission-pool.md section 17). The origin therefore arrives here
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

	ImGui::SeparatorText("Depth");

	ImGui::Checkbox("Depth Occlusion", &settings.DepthOcclusion);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Let scene geometry hide particles. The draw tests every pixel against the main depth buffer, so a wall, an actor or the ground in front of a particle hides exactly the pixels it covers. Emitters can override this one by one with [Emitter] DepthTest = On / Off, and the per emitter rows below show what each of them ends up with.");

	// Both entries below are probes (docs/particle-emission-pool.md section 16.4), not settings
	// anybody should have to understand: one of each pair is the derived value, and the
	// comparison exists so a single game session can settle it by observation instead of a
	// rebuild. They are stored as ints, so clamp on the way out - the settings file is editable.
	ImGui::Combo("Depth Function", &settings.DepthFuncMode, "Less Equal (derived)\0Greater Equal (probe)\0");
	settings.DepthFuncMode = std::clamp(settings.DepthFuncMode, 0, 1);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("TEMPORARY probe: the comparison the occlusion depth state uses. Less Equal is the derived value, because the main depth buffer is a non reversed Z buffer where nearer geometry stores the smaller depth. If turning occlusion on makes whole emitters disappear instead of hiding them behind walls, switch to Greater Equal - and if that is the one that works, the other is the value written into the code and this box is deleted.");

	ImGui::Combo("Soft Particle UV", &settings.SoftParticleUVPath, "positionCS (derived)\0viewToUV (probe)\0");
	settings.SoftParticleUVPath = std::clamp(settings.SoftParticleUVPath, 0, 1);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("TEMPORARY probe: which screen position the soft particle fade samples the scene depth with. positionCS is the rasterizer's own pixel position, which the full screen viewport makes identical to the depth texel coordinate. viewToUV is the vertex shader chain that shipped misaligned (Softness barely doing anything, a bright spot shaped like the player inside the cluster). Compare the two once, then the wrong one is deleted.");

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
	if (emitters.empty())
		ImGui::TextWrapped("No emitter INI was found under Data\\SKSE\\Plugins\\GPUParticles\\Emitters.");

	// One row per emitter, carrying every number that decides whether it is visible in
	// game: what it asked the pool for, what the pool actually gave it, and what it did
	// with that this frame. The granted / requested pair is the important one - a starved
	// emitter keeps its full request in maxParticles, so a row that showed the request
	// alone read as "fine" while the emitter rendered nothing at all
	// (docs/particle-emission-pool.md section 14.5).
	for (size_t emitterIndex = 0; emitterIndex < emitters.size(); emitterIndex++) {
		const auto& emitter = emitters[emitterIndex];
		const uint32_t quota = emitter.quota;
		const bool starved = quota == 0;

		// The shipped INI gives every copy the same [Emitter] Name, so the file name is
		// what makes these rows tellable apart.
		ImGui::BulletText("%s  [%s]", emitter.name.c_str(), emitter.fileName.c_str());

		ImGui::SameLine();
		if (starved) {
			ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "0 / %u slots - STARVED", emitter.maxParticles);
		} else if (quota < emitter.maxParticles) {
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "%u / %u slots - truncated", quota, emitter.maxParticles);
		} else {
			ImGui::Text("%u slots", quota);
		}
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Slots granted / slots requested. The pool is handed out first come, first served in file name order, so an emitter listed late may get fewer slots - or none at all, in which case the draw skips it entirely.");

		ImGui::SameLine();
		ImGui::Text("| alive %u", emitter.lastAliveCount);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Live particles in this emitter's pool range, read back from its freelist while this panel is open. A saturated emitter settles at roughly quota / average lifetime, which is why raising SpawnRate past that point stops changing anything.");

		ImGui::SameLine();
		ImGui::Text("| spawned %u", emitter.lastSpawnCount);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Particles this emitter got to spawn on the last simulated frame, after the pool's quota had its say. A non-zero SpawnRate with 0 here means every new particle was dropped for want of a free slot.");

		ImGui::SameLine();
		ImGui::Text("| burst %u x %.2fs x %d", emitter.burstCount, emitter.burstInterval, emitter.burstCycles);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Count = particles per burst (0 turns bursts off), Interval = seconds between automatic bursts, Cycles = how many the automatic schedule may fire (-1 unlimited, 0 none). Manual triggers are not limited by Cycles.");

		// Which occlusion rule this emitter ended up with, resolved here rather than in the
		// parser so the master toggle is visible in the answer: an INI that says Inherit and a
		// toggle that is off means "off", and the row should say so.
		ImGui::SameLine();
		const char* depthLabel = emitter.depthTest == DepthTest::On   ? "on" :
		                         emitter.depthTest == DepthTest::Off ? "off" :
		                                                               (settings.DepthOcclusion ? "on (inherit)" : "off (inherit)");
		ImGui::Text("| depth: %s", depthLabel);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Whether scene geometry hides this emitter, from [Emitter] DepthTest. Inherit follows the panel's Depth Occlusion toggle, which is currently %s.", settings.DepthOcclusion ? "on" : "off");

		// Manual trigger: one burst on the next frame, on top of whatever the schedule owes.
		// Disabled when there is no burst count to fire, or when the pool starved the
		// emitter - a trigger that cannot be served is dropped, so offering the button would
		// promise something the emitter cannot deliver.
		ImGui::SameLine();
		ImGui::PushID(static_cast<int>(emitterIndex));
		ImGui::BeginDisabled(emitter.burstCount == 0 || starved);
		if (ImGui::Button("Trigger"))
			TriggerBurstByIndex(emitterIndex);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Fire one burst of %u particles from this emitter on the next frame. Disabled when Count is 0, or when the pool starved this emitter.", emitter.burstCount);
		ImGui::PopID();
	}

	// Every burst source at once, through the same signal the per emitter buttons raise, so
	// one click settles whether the manual path works at all.
	if (ImGui::Button("Trigger All Burst Sources"))
		TriggerAllBursts();
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Fire one burst from every loaded emitter on the next frame. Emitters with Count = 0, and emitters the pool starved, spawn nothing.");

	// The pool as a whole: how many slots exist, how many are live, and how much the INI
	// set asked for. A total request above the capacity is the same over-allocation the
	// "Pool exhausted" warning reports in the log, kept on screen so it does not have to be
	// reconstructed by adding up N truncation messages.
	ImGui::SeparatorText("Particle Counts");
	ImGui::Text("Pool slots: %u (capacity %u)", lastActiveParticles, bufferCapacity);

	uint64_t totalRequested = 0;
	uint64_t totalGranted = 0;
	uint64_t totalAlive = 0;
	for (const auto& emitter : emitters) {
		totalRequested += emitter.maxParticles;
		totalGranted += emitter.quota;
		totalAlive += emitter.lastAliveCount;
	}
	ImGui::Text("Requested %llu / granted %llu / alive %llu",
		static_cast<unsigned long long>(totalRequested),
		static_cast<unsigned long long>(totalGranted),
		static_cast<unsigned long long>(totalAlive));
	if (totalRequested > bufferCapacity)
		ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "The INI set asks for more slots than the pool has: raise Particle Capacity, or lower MaxParticles.");

	ImGui::SeparatorText("Debug");

	// The readout (docs/particle-emission-pool.md section 17). Every number here is an input that
	// decides where the cloud lands, and each one is printed from the value the draw itself used:
	// the camera is Draw()'s own upload, the source goes through the same ResolveWorldOrigin() the
	// draw calls, and the particle position is read back out of the GPU buffer. Putting them side
	// by side is the entire point, so nothing here is summarised or rounded away.
	// While the feature is off nothing below is refreshed, so say so rather than presenting the
	// last drawn frame's numbers as this frame's.
	if (!settings.Enabled)
		ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "Disabled: the readout below is from the last frame that drew.");
	const float3 worldSource = emitters.empty() ? float3(0.0f, 0.0f, 0.0f) : ResolveWorldOrigin(emitters.front());
	const float3 sourceToCamera = worldSource - lastCameraPos;
	ImGui::Text("World source: (%.2f, %.2f, %.2f)%s", worldSource.x, worldSource.y, worldSource.z,
		sourceOverride ? "   [override: the probe position below]" : "");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("ResolveWorldOrigin() for the first emitter: the absolute world position the emitters are spawns from, the same call this frame's Draw() made. The trailing marker appears while the panel's source override is on, i.e. while this value comes from the three probe fields instead of the INI Position / FollowPlayer - so pressing a preset and seeing this line change is the confirmation that the emission source moved, not just the probe input.");
	ImGui::Text("Camera pos:   (%.2f, %.2f, %.2f)   dEye = %.2f", lastCameraPos.x, lastCameraPos.y, lastCameraPos.z, sourceToCamera.Length());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("The camera position this frame's Draw() uploaded (PerFrameData::cameraPosAdjust), i.e. what RenderVS.hlsl subtracts. dEye is the distance from that camera to the emission source: a source that is meant to sit next to the player and reads thousands of units away is a source problem, not a projection one.");

	// The CPU twin of the vertex shader, run on the matrices the vertex shader is actually bound
	// to (the engine per frame buffer, read back). This is the number to compare against where the
	// cloud is seen on screen: agreement clears the vertex stage, a mismatch is its own bug.
	globals::FrameBuffer engineFrame{};
	const bool engineRead = ReadEnginePerFrameBuffer(engineFrame);
	float2 sourceNdc{};
	const bool haveSourceNdc = engineRead && ProjectToNdc(engineFrame, sourceToCamera, sourceNdc);
	if (haveSourceNdc)
		ImGui::Text("Source screen UV: (%.3f, %.3f)", sourceNdc.x * 0.5f + 0.5f, 0.5f - sourceNdc.y * 0.5f);
	else
		ImGui::TextUnformatted("Source screen UV: n/a");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Where the CPU predicts the emission source lands, in screen UV with (0, 0) at the top left - the same convention as the measured peak cell the pixel diff probe logs. \"n/a\" means the matrices could not be read back or the source is behind the camera.");

	// Per emitter particle position: the other half of the comparison (docs/particle-emission-pool.md
	// section 17). "n/a" is printed rather than a stale number, because a readout that shows a
	// position while the emitter has nothing alive is worse than one that shows nothing.
	for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
		const auto& emitter = emitters[emitterIndex];
		if (!emitter.probeParticleValid) {
			ImGui::Text("  [%u] %s: particle n/a (%u/%u alive in window)", static_cast<uint32_t>(emitterIndex), emitter.fileName.c_str(),
				emitter.probeAliveInWindow, std::min(emitter.quota, kProbeSlots));
			continue;
		}
		const float3 particleToCamera = emitter.probeParticlePosition - lastCameraPos;
		float2 particleNdc{};
		const bool haveParticleNdc = engineRead && ProjectToNdc(engineFrame, particleToCamera, particleNdc);
		if (haveParticleNdc)
			ImGui::Text("  [%u] %s: particle (%.2f, %.2f, %.2f) dEye = %.2f  UV (%.3f, %.3f)", static_cast<uint32_t>(emitterIndex), emitter.fileName.c_str(),
				emitter.probeParticlePosition.x, emitter.probeParticlePosition.y, emitter.probeParticlePosition.z,
				particleToCamera.Length(), particleNdc.x * 0.5f + 0.5f, 0.5f - particleNdc.y * 0.5f);
		else
			ImGui::Text("  [%u] %s: particle (%.2f, %.2f, %.2f) dEye = %.2f  UV n/a", static_cast<uint32_t>(emitterIndex), emitter.fileName.c_str(),
				emitter.probeParticlePosition.x, emitter.probeParticlePosition.y, emitter.probeParticlePosition.z,
				particleToCamera.Length());
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("A live particle's absolute world position, read back out of the GPU buffer, plus where the CPU predicts it lands. The probe fields below never overwrite it, so this is the simulation's own output and can be compared against both the emission source above and the drawn cloud. While Override Emission Source is on the simulation spawns at those fields, so the two agreeing is no longer evidence of anything.");
	}

	ImGui::SeparatorText("Projection Probe / Emission Source Override");
	ImGui::Combo("Mode", &settings.ProjectionProbe, "Off (shipping)\0Absolute world position\0Camera relative offset\0No camera subtract\0Camera minus world\0No View rotation\0View twice\0Inverse view first\0No billboard (dots)\0World axis billboard\0Emitter centre\0");
	settings.ProjectionProbe = std::clamp(settings.ProjectionProbe, 0, static_cast<int>(DebugProjectionMode::EmitterCentre));
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("TEMPORARY probe: which expression RenderVS.hlsl projects with. Off is the shipping path, and the last six entries each remove, repeat or replace exactly one term of it - the CameraView rotation (No View / View twice / Inverse view first), the sprite extent (No billboard / World axis billboard) and the particle's own position (Emitter centre) - so a term can be cleared or convicted from one frame instead of an argument. The injected position below replaces the particle's own and travels in the per frame block, so the ParticlePos readout above keeps showing what the simulation produced while the cloud is drawn somewhere else, which is what separates \"the data is wrong\" from \"the projection is wrong\" in one glance.");

	// Which of the three camera positions this draw subtracts. The shader never sees this
	// choice: Draw() picks the value and uploads it in the per frame block, so the mode above
	// and the origin here are two independent axes of the same test - and the second axis is
	// the one the report points at, since a cloud that is displaced relative to the terrain is
	// displaced by exactly the difference between two per frame camera positions.
	ImGui::Combo("Camera Origin", &settings.CameraOriginProbe, "Eye (shadow state, shipping)\0FrameBuffer::CameraPosAdjust (cached)\0WorldRootCamera translation\0");
	settings.CameraOriginProbe = std::clamp(settings.CameraOriginProbe, 0, static_cast<int>(CameraOriginSource::CameraObject));
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("TEMPORARY probe: which camera position RenderVS.hlsl subtracts from a particle's absolute world position this frame. Eye is the shipping source; the other two are the sources that were tried before it. Switching this on a still frame shows whether the cloud's displacement is the difference between two entries here - and since the terrain is transformed by the engine's register(b12) camera, the entry the terrain agrees with is the one that leaves the cloud in place relative to it. The value each resolves to is printed in the Debug readout above, next to the engine's own CameraPosAdjust, so a stale cached snapshot is visible as a disagreement rather than as an unexplained shift.");

	// The triplet below has two consumers, and the checkbox decides whether the second one is
	// live: RenderVS.hlsl reads it as the projection probe's input (always), and
	// ResolveWorldOrigin() returns it as the emission source while the override is on. Before
	// that switch existed the presets wrote the fields only, so the emission source stayed where
	// the INI or the player had put it - which is why "= Player" looked like a no-op and why the
	// World source readout above never moved (docs/particle-emission-pool.md section 17.9).
	ImGui::Checkbox("Override Emission Source", &sourceOverride);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("While this is on, ResolveWorldOrigin() returns the three fields below as an absolute world position and ignores the INI Position, FollowPlayer and the Follow offset: EmitCS.hlsl then spawns there and SimulateCS.hlsl interpolates towards it, so the cloud really is emitted from that point. Watch the \"World source\" readout above move with it. Session only - never written to the settings file, so it cannot leak into a normal install.");

	ImGui::DragFloat("Inject X", &settings.InjectX, 1.0f, -1.0e7f, 1.0e7f, "%.1f");
	ImGui::DragFloat("Inject Y", &settings.InjectY, 1.0f, -1.0e7f, 1.0e7f, "%.1f");
	ImGui::DragFloat("Inject Z", &settings.InjectZ, 1.0f, -1.0e7f, 1.0e7f, "%.1f");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("World position the two injection modes project, and - while Override Emission Source is on - the position the emitters are spawned and simulated from. Ctrl+click a field to type an exact value; the presets below are the three values worth comparing.");

	// Presets, in the order they answer questions: the camera (does the cloud sit on the eye?),
	// the player (does it sit on the body?) and the live particle (does re-emitting the value the
	// simulation produced draw the same cloud?). None of them is guessed - each copies a number
	// the readout above is already showing - and each of the three also switches the source
	// override on, so the press is visible in "World source" in the same frame. Writing the
	// fields alone only ever moved the projection probe, never the emission source.
	if (ImGui::Button("= Camera")) {
		settings.InjectX = lastCameraPos.x;
		settings.InjectY = lastCameraPos.y;
		settings.InjectZ = lastCameraPos.z;
		sourceOverride = true;
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Copy the camera position this frame's Draw() uploaded into the fields and switch the emission source over to it: the cloud is then spawned at the eye. Add Mode = Camera relative offset if you want it drawn in front of the camera instead of on top of it.");
	ImGui::SameLine();
	if (ImGui::Button("= Player")) {
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			const auto position = player->GetPosition();
			settings.InjectX = position.x;
			settings.InjectY = position.y;
			settings.InjectZ = position.z;
			sourceOverride = true;
		}
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("The player's own reference position - the FollowPlayer emission reference - and switches the emission source over to it. With FollowPlayer already on this changes nothing for the source, which is the correct reading: this button answers \"is the source on the body?\", it does not move it there.");
	ImGui::SameLine();
	ImGui::BeginDisabled(emitters.empty() || !emitters.front().probeParticleValid);
	if (ImGui::Button("= Particle")) {
		settings.InjectX = emitters.front().probeParticlePosition.x;
		settings.InjectY = emitters.front().probeParticlePosition.y;
		settings.InjectZ = emitters.front().probeParticlePosition.z;
		sourceOverride = true;
	}
	ImGui::EndDisabled();
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Copy the last readback particle position into the fields and switch the emission source over to it, so the emitters spawn where the simulation last was. Disabled until a readback has actually produced a live slot: the window readback runs on the diagnostic frames, and a stale position would silently point the source at wherever the cloud used to be.");
	ImGui::SameLine();
	if (ImGui::Button("= INI (clear)"))
		sourceOverride = false;
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Drop back to the INI Position / FollowPlayer source. The three fields keep their values and still drive the projection probe, so the two halves of this block can be compared without retyping anything.");

	ImGui::Checkbox("Measure On Screen (1 frame in 30)", &screenMeasureRequested);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Log where the particles actually rasterise, by diffing the main render target before and after the draw on every 30th frame. It costs a full screen resolve and copy each time, so it is off by default; while it is on, the peak cell it logs is the measured position the predicted UV above can be compared against.");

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

/**
 * @brief Creates the depth states the occlusion pass picks between.
 * @details Both comparisons are built together, so switching the probe is a pointer swap at
 * draw time instead of a device call inside the draw loop, and the setting that moved is
 * remembered in depthStateFunc so this is a no op on every other frame. Depth writes are off
 * and the stencil is untouched: this pass is tested against the scene's depth, it must not
 * contribute to it - a particle that wrote depth would hide the particles behind it and make
 * everything drawn after this pass measure itself against a depth no geometry produced. See
 * docs/particle-emission-pool.md section 16.3.
 */
void GPUParticles::EnsureDepthStates()
{
	const int requestedFunc = std::clamp(settings.DepthFuncMode, 0, 1);
	if (depthStateFunc == requestedFunc && occludeDepthStates[0] && occludeDepthStates[1] && noDepthTestState)
		return;

	auto* device = globals::d3d::device;
	if (!device)
		return;

	if (!noDepthTestState) {
		// The explicit opt out state; see GPUParticles::noDepthTestState for why the default
		// state a null pointer stands for cannot be used here.
		D3D11_DEPTH_STENCIL_DESC offDesc{};
		offDesc.DepthEnable = FALSE;
		offDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		offDesc.StencilEnable = FALSE;
		DX::ThrowIfFailed(device->CreateDepthStencilState(&offDesc, noDepthTestState.put()));
	}

	// Index i is the comparison DepthFunc(i) names, which is what lets Draw() select the state
	// with the clamped setting directly.
	const D3D11_COMPARISON_FUNC comparisons[] = { D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_GREATER_EQUAL };

	D3D11_DEPTH_STENCIL_DESC depthDesc{};
	depthDesc.DepthEnable = TRUE;
	depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	depthDesc.StencilEnable = FALSE;

	for (size_t i = 0; i < 2; ++i) {
		depthDesc.DepthFunc = comparisons[i];
		DX::ThrowIfFailed(device->CreateDepthStencilState(&depthDesc, occludeDepthStates[i].put()));
	}

	depthStateFunc = requestedFunc;
	logger::info("[GPU Particles] Occlusion depth states built (comparison {})",
		requestedFunc == static_cast<int>(DepthFunc::LessEqual) ? "LessEqual" : "GreaterEqual");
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

	// The premultiplied counterpart: ONE / INV_SRC_ALPHA, with the sprite premultiplied by
	// RenderPS.hlsl. Also order independent, so it needs no particle sort either. Only the
	// colour blend changes: the alpha blend terms stay as they are above, because this pass
	// has no business perturbing the alpha the rest of the frame accumulates.
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	DX::ThrowIfFailed(globals::d3d::device->CreateBlendState(&blendDesc, premultipliedBlendState.put()));

	// The depth states the occlusion pass binds are device state like the two blend states
	// above, so they belong here as well. Building them is idempotent and records which
	// comparison they were built with; Draw() calls the same helper again if the panel's
	// comparison probe moved.
	EnsureDepthStates();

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
	// the indirect draw arguments, both constant buffers, both blend states,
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
	renderPSPremultiplied = nullptr;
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
		deadCountStaging = nullptr;
		deadCountStagingCapacity = 0;
		particleProbeStaging = nullptr;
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

	// Staging mirror of deadCountBuffer, which is where the settings panel's live counts
	// come from (see Draw()). It is created here with the buffers it mirrors rather than on
	// demand, so no frame ever allocates a resource (the Reset() note explains why that
	// matters); at 4 bytes per emitter it costs nothing to keep around. deadCountBuffer
	// binds no shader resource view, so CopyResource only needs the two to match in size,
	// format and dimension - which they do, both being structured uint32 arrays of
	// emitterCount elements.
	D3D11_BUFFER_DESC deadCountStagingDesc{};
	deadCountStagingDesc.Usage = D3D11_USAGE_STAGING;
	deadCountStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	deadCountStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	deadCountStagingDesc.StructureByteStride = sizeof(uint32_t);
	deadCountStagingDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * emitterCount);
	deadCountStaging = eastl::make_unique<Buffer>(deadCountStagingDesc, nullptr, "GPUParticles::DeadCountStaging");
	deadCountStagingCapacity = emitterCount;

	// Staging mirror the settings panel's ParticlePos readout is copied through. kProbeSlots
	// slots rather than the whole pool: the readout needs one representative live particle per
	// emitter, and Draw() copies that emitter's newest slots into here with a box copy, so the
	// mirror never grows past 1.5 KB. Same reason as deadCountStaging for creating it here -
	// a frame must never allocate a resource (see the Reset() note) - and it is only filled
	// while the panel is open, because the copy plus the Map stalls the pipeline.
	D3D11_BUFFER_DESC probeStagingDesc{};
	probeStagingDesc.Usage = D3D11_USAGE_STAGING;
	probeStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	probeStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	probeStagingDesc.StructureByteStride = sizeof(ParticleData);
	probeStagingDesc.ByteWidth = static_cast<UINT>(sizeof(ParticleData) * kProbeSlots);
	particleProbeStaging = eastl::make_unique<Buffer>(probeStagingDesc, nullptr, "GPUParticles::ParticleProbeStaging");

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
	// The same file compiled with the premultiplied sprite output enabled. One file for
	// both, like the two RenderVS variants above, so the sprite maths cannot drift apart
	// (docs/particle-emission-pool.md section 14).
	const std::vector<std::pair<const char*, const char*>> premultipliedDefines{ { "GPUPARTICLES_PREMULTIPLIED", "1" } };
	renderPSPremultiplied.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderPS.hlsl", premultipliedDefines, "ps_5_0")));
	simulateCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateCS.hlsl", {}, "cs_5_0")));
	emitCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitCS.hlsl", {}, "cs_5_0")));
//	cullCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\CullCS.hlsl", {}, "cs_5_0")));

	if (!renderVS || !renderPS || !simulateCS || !emitCS)
		logger::error("[GPU Particles] One or more shaders failed to compile, the feature will not draw");
	// Optional variant: losing only this one costs the premultiplied emitters their blend
	// mode (Draw() falls back to additive for them), so it is a warning, not a failure.
	if (!renderPSPremultiplied)
		logger::warn("[GPU Particles] RenderPS premultiplied variant failed to compile; emitters asking for BlendMode = Premultiplied will draw additively");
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
	// The diagnostic frame is decided HERE, before frameIndex advances (it is consumed by
	// post increment further down: perFrame.frameIndex = frameIndex++), and every consumer
	// below shares this one value. A test repeated after that line reads a different frame -
	// which is exactly the off by one this replaces: the window readback ran on the frames
	// stored as 0, 30, 60 while the log line ran on 29, 59, 89. The two therefore never met,
	// so the log always described a probe the readback had already invalidated, and the panel
	// showed n/a for every emitter on the frames its numbers were printed
	// (docs/particle-emission-pool.md section 17.9).
	const bool diagFrame = (frameIndex % 30) == 0;
	// Captured and cleared rather than only cleared: the per emitter live counts at the
	// end of the emitter loop are the other consumer of this request, and they run after
	// the simulation step. The 1-in-30 frame term is what lets a captured log carry the same
	// numbers as the panel without the game having to run inside a menu: both readbacks below
	// stall the pipeline, so they must never run on every frame of normal play.
	const bool readbackCounts = countReadbackRequested || diagFrame;
	countReadbackRequested = false;

	// The emission state below is per emitter (LoadEmitters partitioned the pool in
	// load order and the loops further down walk that same order), so only the frame
	// level input is resolved here.
	const float deltaTime = globals::game::deltaTime ? *globals::game::deltaTime : 0.0f;

#if 0 // TEMP DISABLED: superseded by the live DIAG probe further down (docs/particle-emission-pool.md section 17); kept for reference only, and it would not compile as written - its worldOrigin did not survive the emitter loop restructure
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
	// diagFrame itself is resolved once near the top of Draw(), before frameIndex advances,
	// and is shared by every consumer (docs/particle-emission-pool.md section 17.9).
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
	// The spare dword carries the soft particle UV probe to RenderPS.hlsl (see
	// kPerFrameFlagSoftUVPositionCS). Neither compute pass nor the vertex shader reads it, and
	// the pixel shader needs to know which of the two depth sampling paths this frame uses.
	perFrame.padding0 = settings.SoftParticleUVPath == static_cast<int>(SoftParticleUV::PositionCS) ?
	                        kPerFrameFlagSoftUVPositionCS :
	                        0u;
	// The projection probe shares that dword: bits 1-4 hold a DebugProjectionMode and
	// RenderVS.hlsl switches on them (docs/particle-emission-pool.md section 17). Clamped
	// rather than trusted, because the settings file is hand editable and an out of range
	// value would otherwise select a mode the shader has no branch for.
	const int projectionMode = std::clamp(settings.ProjectionProbe, 0, static_cast<int>(DebugProjectionMode::EmitterCentre));
	perFrame.padding0 |= static_cast<uint32_t>(projectionMode) << kPerFrameFlagProjectionShift;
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
	// same source GrassCollision.cpp already subtracts in its vertex stage. That is the
	// default; which of the three camera positions actually goes into the block is selectable
	// per frame below (Settings::CameraOriginProbe), so the two sources this comment rejected
	// can be compared against it in game instead of in a comment.
	const RE::NiPoint3 eyePosition = Util::GetEyePosition();
	// TEMPORARY PROBE (GPUParticles::CameraOriginSource, docs/particle-emission-pool.md
	// section 17): the eye above is the shipping source, and the two alternatives are the
	// per frame cache section 27 shipped first and the camera object itself. All three are per
	// frame camera positions, so a cloud displaced by the difference between two of them moves
	// with the camera while the terrain, which is transformed by register(b12), does not -
	// which is the reported symptom. Selecting it here rather than in the shader makes the
	// whole draw follow it, including the CPU side prediction in the diagnostic block below,
	// which is built from this same float4.
	RE::NiPoint3 cameraOriginPosition = eyePosition;
	const char* cameraOriginName = "eye";
	const int cameraOriginProbe = std::clamp(settings.CameraOriginProbe, 0, static_cast<int>(CameraOriginSource::CameraObject));
	if (cameraOriginProbe == static_cast<int>(CameraOriginSource::EngineFrameBuffer)) {
		// The CPU snapshot of the engine's per frame block - free to read, unlike the true
		// register(b12) readback, which stalls the pipeline and therefore only runs on
		// diagnostic frames. Those frames print both, so a stale snapshot shows up as a
		// mismatch instead of as an unexplained offset.
		const auto& cached = globals::game::frameBufferCached.GetCameraPosAdjust();
		cameraOriginPosition.x = cached.x;
		cameraOriginPosition.y = cached.y;
		cameraOriginPosition.z = cached.z;
		cameraOriginName = "cached(b12)";
	} else if (cameraOriginProbe == static_cast<int>(CameraOriginSource::CameraObject)) {
		// The third opinion: the camera object's own translation column, which is neither
		// constant buffer and cannot be a snapshot of one.
		RE::NiCamera* camera = RE::Main::WorldRootCamera();
		if (camera) {
			cameraOriginPosition = camera->world.translate;
			cameraOriginName = "camera";
		} else {
			cameraOriginName = "eye(no camera)";
		}
	}
	perFrame.cameraPosAdjust = float4(cameraOriginPosition.x, cameraOriginPosition.y, cameraOriginPosition.z, 0.0f);
	// The panel reports this exact value instead of asking the camera again: DrawSettings() runs
	// after this frame's Draw(), and a second query is free to return something the vertex shader
	// never saw - which is the class of mistake the readout exists to catch.
	lastCameraPos = float3(perFrame.cameraPosAdjust.x, perFrame.cameraPosAdjust.y, perFrame.cameraPosAdjust.z);
	// Uploaded last, once every Emit / Simulate pass has already run: the probe position is read
	// by RenderVS.hlsl alone, so it never reaches the particle buffer, and the panel's ParticlePos
	// readout keeps reporting what the simulation itself produced.
	perFrame.debugParticlePos = float4(settings.InjectX, settings.InjectY, settings.InjectZ, 0.0f);
	perFrameCB->Update(perFrame);

	// TEMP DIAGNOSTIC (docs/particle-emission-pool.md section 17). One line every 30th frame,
	// and only on those frames is the engine's per frame buffer - the shader's register(b12) -
	// read back, because it costs a pipeline stall and it is the only way to see which matrices
	// this draw really projects with. The line carries three independent answers:
	//   1. b1MatchesB12: the origin this frame uploaded against the engine's CameraPosAdjust out
	//      of the same upload. A false means this draw projects with a camera position the rest
	//      of the frame does not agree with - the one state the origin probe creates on purpose,
	//      so read it together with originSrc;
	//   2. the emission source, the eye, the difference between them and the source's distance to
	//      the player and the camera, so "the source sits where it should" needs no arithmetic
	//      on the reader's side. playerRender is that same difference taken from the player's own
	//      reference position instead, i.e. where the sim would spawn if FollowPlayer alone had
	//      its say, and srcOverride says whether the panel's source override is what put the
	//      source there (section 17.9) - so "which of the three is driving this frame" is one
	//      line, not a deduction;
	//   3. perFrameUpload, the block this frame handed to perFrameCB->Update() (its size printed
	//      with it). It is the CPU side of register(b1) rather than a GPU readback - a dynamic
	//      constant buffer cannot be copied into staging - and what makes it worth printing next
	//      to the injection is that it is the value the probe modes above project with, so
	//      "the shader never saw my number" stops being a hypothesis;
	//   4. probeNdc: where the CPU predicts the read back particle lands, computed through the CPU
	//      twin of the vertex shader with the same matrices. The measured position comes from the
	//      DRAW probe (the grid of pixel differences); agreement clears the vertex stage, a
	//      disagreement is the vertex stage's own problem.
	// diagFrame is the one value resolved at the top of Draw(), before frameIndex advanced:
	// it must not be re-evaluated past that point or this log describes a different frame
	// than the readback above it (docs/particle-emission-pool.md section 17.9).
	// The pixel diff probe is the one diagnostic that can visibly hitch (it allocates a full
	// screen resolve + staging pair per measurement), so it runs only while the panel's
	// "measure on screen" box is ticked, on the same 1-in-30 frames the log line uses.
	const bool measureFrame = diagFrame && screenMeasureRequested;
	if (diagFrame) {
		const RE::NiPoint3 eye = Util::GetEyePosition();
		const auto& cached = globals::game::frameBufferCached.GetCameraPosAdjust();
		RE::NiCamera* cam = RE::Main::WorldRootCamera();
		const RE::NiPoint3 camPos = cam ? cam->world.translate : RE::NiPoint3{};
		const RE::NiPoint3 playerPos = globals::game::player ? globals::game::player->GetPosition() : RE::NiPoint3{};
		const float3 worldOrigin = emitters.empty() ? float3(0.0f, 0.0f, 0.0f) : ResolveWorldOrigin(emitters.front());
		const float3 eyeFloat = float3(perFrame.cameraPosAdjust.x, perFrame.cameraPosAdjust.y, perFrame.cameraPosAdjust.z);

		globals::FrameBuffer engineFrame{};
		const bool engineRead = ReadEnginePerFrameBuffer(engineFrame);
		const float3 b12Pos = float3(engineFrame.CameraPosAdjust.x, engineFrame.CameraPosAdjust.y, engineFrame.CameraPosAdjust.z);
		const bool b1MatchesB12 = engineRead &&
		                          b12Pos.x == perFrame.cameraPosAdjust.x &&
		                          b12Pos.y == perFrame.cameraPosAdjust.y &&
		                          b12Pos.z == perFrame.cameraPosAdjust.z;

		const bool probeValid = !emitters.empty() && emitters.front().probeParticleValid;
		const float3 probeWorld = probeValid ? emitters.front().probeParticlePosition : float3(0.0f, 0.0f, 0.0f);
		float2 probeNdc{};
		const bool haveProbeNdc = probeValid && engineRead && ProjectToNdc(engineFrame, probeWorld - eyeFloat, probeNdc);

		// The injected position runs through the same prediction, with the expression belonging
		// to the selected mode, so "point the box at the camera and watch whether the cloud
		// follows" can be read off this line instead of two screenshots.
		float3 injectedRelative = float3(settings.InjectX, settings.InjectY, settings.InjectZ);
		if (projectionMode <= static_cast<int>(DebugProjectionMode::AbsolutePosition))
			injectedRelative = injectedRelative - eyeFloat;
		float2 injectedNdc{};
		const bool haveInjectedNdc = engineRead && ProjectToNdc(engineFrame, injectedRelative, injectedNdc);

		logger::info(
			"[GPU Particles] DIAG frame={} follow={} srcOverride={} mode={} originSrc={} origin=({:.2f},{:.2f},{:.2f}) world=({:.2f},{:.2f},{:.2f}) eye=({:.2f},{:.2f},{:.2f}) "
			"b12Pos=({:.2f},{:.2f},{:.2f}) b1MatchesB12={} cached=({:.2f},{:.2f},{:.2f}) cam=({:.2f},{:.2f},{:.2f}) "
			"player=({:.2f},{:.2f},{:.2f}) render=({:.2f},{:.2f},{:.2f}) playerRender=({:.2f},{:.2f},{:.2f}) dEyeCam={:.2f} dEyePlayer={:.2f} "
			"probe=({:.2f},{:.2f},{:.2f}) probeValid={} probeNdc=({:.3f},{:.3f}) haveProbeNdc={} "
			"inject=({:.1f},{:.1f},{:.1f}) injectNdc=({:.3f},{:.3f}) haveInjectNdc={} perFrameUpload=({:.1f},{:.1f},{:.1f}) perFrameBytes={}",
			perFrame.frameIndex, settings.FollowPlayer, sourceOverride, projectionMode,
			cameraOriginName, eyeFloat.x, eyeFloat.y, eyeFloat.z,
			worldOrigin.x, worldOrigin.y, worldOrigin.z,
			eye.x, eye.y, eye.z,
			b12Pos.x, b12Pos.y, b12Pos.z, b1MatchesB12,
			cached.x, cached.y, cached.z,
			camPos.x, camPos.y, camPos.z,
			playerPos.x, playerPos.y, playerPos.z,
			worldOrigin.x - eye.x, worldOrigin.y - eye.y, worldOrigin.z - eye.z,
			playerPos.x - eye.x, playerPos.y - eye.y, playerPos.z - eye.z,
			eye.GetDistance(camPos), eye.GetDistance(playerPos),
			probeWorld.x, probeWorld.y, probeWorld.z, probeValid,
			probeNdc.x, probeNdc.y, haveProbeNdc,
			settings.InjectX, settings.InjectY, settings.InjectZ,
			injectedNdc.x, injectedNdc.y, haveInjectedNdc,
			perFrame.debugParticlePos.x, perFrame.debugParticlePos.y, perFrame.debugParticlePos.z,
			static_cast<int>(sizeof(perFrame)));

		// The particle side of the same comparison, one line per emitter the readback found a
		// live slot for. Absent rather than zero when it did not: a zero position would read as
		// a measurement.
		for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
			const auto& definition = emitters[emitterIndex];
			if (!definition.probeParticleValid)
				continue;
			logger::info("[GPU Particles] DIAGP emitter={} name='{}' particle=({:.2f},{:.2f},{:.2f}) dEye={:.2f} aliveInWindow={}/{}",
				emitterIndex, definition.name,
				definition.probeParticlePosition.x, definition.probeParticlePosition.y, definition.probeParticlePosition.z,
				(definition.probeParticlePosition - eyeFloat).Length(),
				definition.probeAliveInWindow, std::min(definition.quota, kProbeSlots));
		}
	}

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

		// Manual bursts are taken before the starvation check below, so a trigger aimed at
		// an emitter the pool starved is dropped instead of piling up until the pool frees
		// up. That is the same "truncated, never queued" rule every other over budget spawn
		// follows here (section 5.4). Taking it as a count rather than a flag is what lets
		// three triggers in one frame still produce three bursts.
		const uint32_t manualBursts = definition.pendingManualBursts;
		definition.pendingManualBursts = 0;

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
			// of dragging particles in from wherever the emitter used to be, and it keeps
			// the distance mode from charging this frame for a move it never saw.
			definition.previousWorldPosition = worldOrigin;
			definition.emitterInitialized = true;
		}

		// World units the origin actually travelled since the previous frame: the distance
		// mode's input. Measured before the emitter block is built, because that block
		// still carries the previous origin on purpose (section 4.2).
		const float travelDistance = (worldOrigin - definition.previousWorldPosition).Length();

		// The rate modes and the bursts are kept separate here because they answer to
		// different rules: the rates share one remainder accumulator and are clipped by
		// maxSpawnPerFrame, while a burst is a discrete event that only the quota may
		// clip. Their sum is what EmitCS.hlsl dispatches over, and it must stay inside
		// this emitter's own slot range, so the quota clamps the total.
		const uint32_t rateCount = ComputeSpawnCount(definition, deltaTime, travelDistance, quota);
		const uint32_t autoBurst = UpdateBurst(definition, deltaTime);
		// Manual bursts ride on top of whatever the interval owed. burstCycles deliberately
		// does not gate them: that counter paces the automatic schedule, and a swing that
		// happens now must not be swallowed because the schedule ran out (section 7.4).
		const uint64_t manualBurst = static_cast<uint64_t>(manualBursts) * static_cast<uint64_t>(definition.burstCount);
		const uint64_t requested = static_cast<uint64_t>(rateCount) + static_cast<uint64_t>(autoBurst) + manualBurst;
		const uint32_t spawnCount = static_cast<uint32_t>(std::min<uint64_t>(requested, quota));
		// Panel readout: what this emitter actually got to spawn once the quota had its say,
		// which is what makes "the pool capped me" visible next to the live count below.
		definition.lastSpawnCount = spawnCount;

		const EmitterData emitterData = BuildEmitterData(definition, worldOrigin, static_cast<uint32_t>(emitterIndex), definition.slotBase, spawnCount);
		emitterCB->Update(emitterData);
		// What was actually uploaded for this emitter, next to the origin it was built from. The
		// block deliberately carries the PREVIOUS origin (section 4.2), so printing both turns
		// "the source moved" and "the emitter teleported" into one line each instead of two
		// frames to compare by eye. Logged before previousWorldPosition advances, so the value
		// printed is the one the block above actually carries
		// (docs/particle-emission-pool.md section 17.4).
		if (diagFrame)
			logger::info("[GPU Particles] DIAGE emitter={} name='{}' position=({:.2f},{:.2f},{:.2f}) prevPosition=({:.2f},{:.2f},{:.2f}) spawnCount={} travel={:.2f} quota={}",
				emitterIndex, definition.name,
				emitterData.position.x, emitterData.position.y, emitterData.position.z,
				emitterData.prevPosition.x, emitterData.prevPosition.y, emitterData.prevPosition.z,
				emitterData.spawnCount, travelDistance, quota);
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

	// Per emitter live counts, i.e. the number the pool actually let each emitter keep.
	// deadCountBuffer[i] is emitter i's freelist head, so alive_i = quota_i - head_i
	// exactly - no approximation and no second buffer to keep in step. Read back only
	// while the settings panel is open, because Map stalls the pipeline for the rest of
	// the frame; that stall is invisible in a menu, and the readback is 4 bytes per
	// emitter compared to walking the particle buffer, which is why the earlier "no
	// staging readback" decision (section 11.2) is revisited here. Without this number the
	// panel cannot show that an emitter is alive-but-empty, which is exactly the state a
	// starved emitter is in (section 14.5).
	if (readbackCounts && deadCountStaging && deadCountBuffer) {
		context->CopyResource(deadCountStaging->resource.get(), deadCountBuffer->resource.get());

		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (SUCCEEDED(context->Map(deadCountStaging->resource.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
			const uint32_t* heads = static_cast<const uint32_t*>(mapped.pData);
			for (size_t emitterIndex = 0; emitterIndex < emitters.size(); emitterIndex++) {
				const auto& definition = emitters[emitterIndex];
				// Clamped rather than trusted: the head is written by two compute passes, and
				// a count above the quota would underflow into a nonsense live count.
				const uint32_t free = std::min(heads[emitterIndex], definition.quota);
				emitters[emitterIndex].lastAliveCount = definition.quota - free;
			}

			context->Unmap(deadCountStaging->resource.get(), 0);
		}
	}

	// ParticlePos readout (docs/particle-emission-pool.md section 17): the position the
	// simulation just left in one representative live particle per emitter, so the panel can put
	// it next to where the cloud is drawn. The window is kProbeSlots wide and sits at the top of
	// the emitter's range - the slots EmitCS.hlsl is handing out right now - and the copy is a
	// byte range, which is why its offsets are multiples of the slot stride.
	if (readbackCounts && particleProbeStaging && particleBuffer) {
		for (auto& definition : emitters) {
			definition.probeParticleValid = false;
			definition.probeAliveInWindow = 0;
			if (definition.quota == 0)
				continue;

			const uint32_t window = std::min(definition.quota, kProbeSlots);
			const uint32_t firstSlot = definition.slotBase + definition.quota - window;
			const D3D11_BOX box{
				static_cast<UINT>(firstSlot * sizeof(ParticleData)), 0, 0,
				static_cast<UINT>((firstSlot + window) * sizeof(ParticleData)), 1, 1
			};
			context->CopySubresourceRegion(particleProbeStaging->resource.get(), 0, 0, 0, 0, particleBuffer->resource.get(), 0, &box);

			D3D11_MAPPED_SUBRESOURCE probeMapped{};
			if (FAILED(context->Map(particleProbeStaging->resource.get(), 0, D3D11_MAP_READ, 0, &probeMapped)))
				continue;

			const auto* slots = static_cast<const ParticleData*>(probeMapped.pData);
			for (uint32_t index = 0; index < window; ++index) {
				// The same two tests SimulateCS.hlsl and CullCS.hlsl use to call a slot dead:
				// maxLife == 0 means never simulated, life >= maxLife means already retired.
				const ParticleData& particle = slots[index];
				if (particle.maxLife <= 0.0f || particle.life >= particle.maxLife)
					continue;
				if (!definition.probeParticleValid) {
					definition.probeParticlePosition = particle.position;
					definition.probeParticleValid = true;
				}
				++definition.probeAliveInWindow;
			}

			context->Unmap(particleProbeStaging->resource.get(), 0);
		}
	} else {
		// Stale values from an earlier frame would read as this frame's measurement, and the
		// panel is their only consumer, so leaving them behind is exactly the wrong default.
		for (auto& definition : emitters) {
			definition.probeParticleValid = false;
			definition.probeAliveInWindow = 0;
		}
	}

#if 0 // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 32.2, probe C, DIAGP)
	// TEMP DIAGNOSTIC (docs/PLAN.md section 32.2, probe C): read the particle buffer back
	// after every emitter has emitted and simulated, so the positions below are exactly
	// what RenderVS.hlsl consumes this frame. The old section 31.2 block read one flat slot
	// range and referenced activeSlots (gone); this version walks each emitter's own range.
	// Three regions holding the same coordinates confirm the CPU published one point for
	// all three (INI data problem); three genuinely apart regions that still render as one
	// blob indict the DrawInstanced(StartInstanceLocation) / SV_InstanceID contract.
	// This whole block is disabled, so the test below is its own copy rather than the shared
	// diagFrame resolved at the top of Draw() - which is exactly the off by one section 17.9
	// fixed everywhere the code is live. Kept for reference only; do not revive as is.
	const bool diagFrameProbeC = (frameIndex % 30) == 0;
	if (diagFrameProbeC && particleBuffer) {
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
					for (size_t ei = 0; ei < emitters.size(); ++ei) {
						const auto& def = emitters[ei];
						uint32_t alive = 0;
						uint32_t shown = 0;
						for (uint32_t local = 0; local < def.quota; ++local) {
							const ParticleData& p = slots[def.slotBase + local];
							if (p.maxLife <= 0.0f)
								continue;
							++alive;
							if (shown < 2) {
								const RE::NiPoint3 pos(p.position.x, p.position.y, p.position.z);
								logger::info(
									"[GPU Particles] DIAGP emitter={} name='{}' slot={} pos=({:.2f},{:.2f},{:.2f}) dEye={:.2f} vel=({:.2f},{:.2f},{:.2f}) life={:.3f}",
									ei, def.name, def.slotBase + local,
									pos.x, pos.y, pos.z, pos.GetDistance(eye),
									p.velocity.x, p.velocity.y, p.velocity.z, p.life);
								++shown;
							}
						}
						logger::info("[GPU Particles] DIAGP emitter={} name='{}' slotBase={} quota={} aliveSlots={}",
							ei, def.name, def.slotBase, def.quota, alive);
					}
					context->Unmap(staging, 0);
				}
				staging->Release();
			}
		}

		// Freelist heads: deadCountBuffer[ei] is emitter ei's stack top, so quota - head
		// is how many slots that emitter handed out this frame. It cross checks the alive
		// counts above (alive + free should equal quota).
		if (deadCountBuffer) {
			D3D11_BUFFER_DESC dcDesc{};
			deadCountBuffer->resource.get()->GetDesc(&dcDesc);
			D3D11_BUFFER_DESC dcStagingDesc{};
			dcStagingDesc.Usage = D3D11_USAGE_STAGING;
			dcStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			dcStagingDesc.ByteWidth = dcDesc.ByteWidth;
			ID3D11Buffer* dcStaging = nullptr;
			if (dcStagingDesc.ByteWidth > 0 &&
				SUCCEEDED(globals::d3d::device->CreateBuffer(&dcStagingDesc, nullptr, &dcStaging)) && dcStaging) {
				context->CopyResource(dcStaging, deadCountBuffer->resource.get());
				D3D11_MAPPED_SUBRESOURCE dcMapped{};
				if (SUCCEEDED(context->Map(dcStaging, 0, D3D11_MAP_READ, 0, &dcMapped))) {
					const uint32_t* heads = static_cast<const uint32_t*>(dcMapped.pData);
					for (size_t ei = 0; ei < emitters.size(); ++ei) {
						logger::info("[GPU Particles] DIAGP emitter={} name='{}' deadHead={} quota={}",
							ei, emitters[ei].name, heads[ei], emitters[ei].quota);
					}
					context->Unmap(dcStaging, 0);
				}
				dcStaging->Release();
			}
		}
	}
#endif // TEMP DISABLED: probe C, DIAGP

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

		// TEMP DIAGNOSTIC (docs/particle-emission-pool.md section 17, probe I5 - PLAN.md section
		// 31.3's grid, live again): locate the particle cluster on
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

		if (measureFrame)
			diagReadGrid(diagBefore);

		// Depth occlusion (docs/particle-emission-pool.md section 16.3). The sprites are tested
		// against the scene's own depth buffer by the hardware, per pixel, so geometry standing
		// in front of a particle hides exactly the pixels it covers, and a particle half behind
		// a column is cut along the column's contour. Deciding in the pixel shader and
		// discarding instead was rejected: it forfeits early depth rejection and still leaves
		// the sprite in this pass's depth buffer, and it cannot express the per pixel cut any
		// better than the fixed function test does.
		//
		// The decision is per emitter ([Emitter] DepthTest: Inherit follows the panel's master
		// toggle, On / Off override it), so the depth *state* is swapped inside the loop below;
		// the view is bound once here, and only when some emitter actually asked for occlusion.
		auto emitterOccluded = [this](const EmitterDefinition& a_definition) {
			switch (a_definition.depthTest) {
			case DepthTest::On:
				return true;
			case DepthTest::Off:
				return false;
			case DepthTest::Inherit:
			default:
				return settings.DepthOcclusion;
			}
		};
		bool anyEmitterOccluded = false;
		for (const auto& definition : emitters)
			anyEmitterOccluded = anyEmitterOccluded || emitterOccluded(definition);

		// Clamped rather than trusted: the settings file is hand editable, and this value is
		// also the index into occludeDepthStates.
		const int depthFuncIndex = std::clamp(settings.DepthFuncMode, 0, 1);
		ID3D11DepthStencilView* mainDSV = nullptr;
		if (anyEmitterOccluded) {
			// The comparison is a probe, so the states are rebuilt when it moved. A failure is
			// not fatal: the frame draws its particles without occlusion instead of losing them.
			if (depthStateFunc != depthFuncIndex || !occludeDepthStates[0] || !occludeDepthStates[1]) {
				try {
					EnsureDepthStates();
				} catch (const std::exception& e) {
					logger::error("[GPU Particles] Depth state rebuild failed ({}); drawing without depth occlusion this frame", e.what());
				}
			}
			if (occludeDepthStates[depthFuncIndex])
				mainDSV = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0];
		}

		if (mainDSV && !depthDiagnosticsLogged) {
			// One line for the whole session. None of these can be seen from the outside, and
			// one of them is genuinely subtle: D3D11 does not allow a texture to be a depth
			// stencil view and a shader resource at the same time, and it resolves that by
			// unbinding the SRV. The soft particle fade reads the scene depth through the SRV
			// the deferred chain published (SharedData::DepthTexture, register t17), so if that
			// SRV is a view of the same texture as this stencil view, binding the view above
			// dropped it and the fade reads a null slot for this frame. Which of the two it is
			// depends on the load order - with Terrain Blending on, t17 is its own 16 bit depth
			// copy and there is no conflict at all - so it is reported instead of assumed. See
			// docs/particle-emission-pool.md section 16.4.
			depthDiagnosticsLogged = true;
			ID3D11ShaderResourceView* sceneDepthSRV = Util::GetCurrentSceneDepthSRV(true);
			ID3D11Resource* dsvResource = nullptr;
			ID3D11Resource* srvResource = nullptr;
			mainDSV->GetResource(&dsvResource);
			if (sceneDepthSRV)
				sceneDepthSRV->GetResource(&srvResource);
			const bool sameResource = dsvResource && srvResource && dsvResource == srvResource;
			logger::info("[GPU Particles] Depth occlusion: dsv={} depthStates={} comparison={} softUV={} t17={} t17IsSameResource={}",
				static_cast<const void*>(mainDSV),
				occludeDepthStates[0] && occludeDepthStates[1],
				depthFuncIndex == static_cast<int>(DepthFunc::LessEqual) ? "LessEqual" : "GreaterEqual",
				settings.SoftParticleUVPath == static_cast<int>(SoftParticleUV::PositionCS) ? "positionCS" : "viewToUV",
				static_cast<const void*>(sceneDepthSRV),
				sameResource);
			if (sameResource)
				logger::warn("[GPU Particles] The main depth buffer is both the occlusion DSV and the t17 depth SRV: the soft particle fade reads a null slot while occlusion is on. Turn Terrain Blending on (its 16 bit depth copy removes the conflict) or set Softness = 0.");
			if (dsvResource)
				dsvResource->Release();
			if (srvResource)
				srvResource->Release();
		}

		// What an emitter that is not occluded gets while the depth view above is bound. It has
		// to be the explicit "no test, no write" state rather than nullptr: a null state means
		// the D3D11 default one, which has depth testing enabled and would hide every
		// [Emitter] DepthTest = Off emitter behind geometry anyway - and write particle depths
		// into the scene buffer for the passes after this one. Only when no view was bound at
		// all is the null state the same thing.
		ID3D11DepthStencilState* const noDepthState = mainDSV ? noDepthTestState.get() : nullptr;

		ID3D11RenderTargetView* renderTargets[] = { main.RTV };
		context->OMSetRenderTargets(1, renderTargets, mainDSV);
		context->RSSetViewports(1, &viewport);

		// Defaults for the loop below: each emitter overrides the blend state, and the
		// sprite shader that goes with it, from its own BlendMode.
		context->OMSetBlendState(additiveBlendState.get(), nullptr, 0xFFFFFFFF);
		// Both supported modes are order independent, so no particle sort and no depth write is
		// needed for them to composite correctly. Occlusion is the one thing here that does read
		// depth, and it is per emitter: the loop below swaps this state per emitter (see
		// noDepthState above).
		context->OMSetDepthStencilState(noDepthState, 0);

		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

		// Additive is the default here; each emitter overrides it (and the pixel shader
		// that has to go with it) at the top of the draw loop below.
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
		// emitter's textureIndex. StartInstanceLocation is deliberately left at 0:
		// per D3D semantics it does NOT raise SV_InstanceID's start value, so passing
		// the emitter's slotBase here made every draw read emitter 0's slots (proven
		// in game - three offset draws all rendered emitter 0). RenderVS.hlsl instead
		// lifts SV_InstanceID into the pool by adding this emitter's slotBase itself,
		// which it already receives in the emitter block. Slot 0 is the emitter block
		// RenderVS.hlsl / RenderPS.hlsl read; slot 1 is the per frame block RenderVS.hlsl
		// takes its camera position from (b1).
//		// The instance count is whatever the culling pass published, so the CPU does
//		// not need to know how many particles survived.
		for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
			const auto& definition = emitters[emitterIndex];
			const uint32_t quota = definition.quota;
			if (quota == 0)
				continue;

			// Per emitter blending, plus the sprite shader that matches it: the
			// premultiplied mode has to have its colour premultiplied by the shader, so the
			// two always change together. A missing variant (a failed compile, say) falls
			// back to additive rather than dropping the emitter from the frame.
			const bool premultiplied = definition.blendMode == BlendMode::Premultiplied &&
			                           renderPSPremultiplied && premultipliedBlendState;
			context->OMSetBlendState(premultiplied ? premultipliedBlendState.get() : additiveBlendState.get(), nullptr, 0xFFFFFFFF);
			context->PSSetShader(premultiplied ? renderPSPremultiplied.get() : renderPS.get(), nullptr, 0);

			// Occlusion follows the same per emitter rule as the blend state above: swap between
			// the state that tests and the explicit "no test, no write" one (noDepthState, not
			// nullptr - see its note above). An emitter only ever gets the testing state when
			// the depth stencil view was actually obtained, because a depth state without a
			// view tests nothing anyway; the conservative default says so out loud.
			context->OMSetDepthStencilState(emitterOccluded(definition) && mainDSV ? occludeDepthStates[depthFuncIndex].get() : noDepthState, 0);

			// Rebuild the emitter block this draw reads. previousWorldPosition is this
			// frame's origin by now (the Emit/Simulate loop wrote it back), and the draw
			// reads nothing that depends on the spawn count, so 0 is fine here.
			emitterCB->Update(BuildEmitterData(definition, definition.previousWorldPosition, static_cast<uint32_t>(emitterIndex), definition.slotBase, 0));

			ID3D11Buffer* renderConstantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->VSSetConstantBuffers(0, 2, renderConstantBuffers);
			// The pixel shader reads textureIndex from the same emitter block, so it needs the
			// buffer too. Slot 1 is the per frame block: RenderPS.hlsl reads the soft particle
			// UV probe out of its spare dword. D3D11ScopedPostFxBackup restores pixel shader
			// constant buffers 0..1 and shader resource view 0 afterwards, so none of these
			// bindings has to be undone by hand.
			context->PSSetConstantBuffers(0, 2, renderConstantBuffers);

			// Null when the emitter declares no texture. The pixel shader branches on
			// textureIndex before it samples, so a null view is never read.
			ID3D11ShaderResourceView* textureViews[] = { particleTexture.get() };
			context->PSSetShaderResources(0, 1, textureViews);

			// StartInstanceLocation is 0 on purpose: it does not offset SV_InstanceID,
			// so RenderVS.hlsl adds this emitter's slotBase itself (see the comment
			// above the loop).
			context->DrawInstanced(4, quota, 0, 0);
		}

		ID3D11RenderTargetView* nullRenderTargets[] = { nullptr };
		context->OMSetRenderTargets(1, nullRenderTargets, nullptr);

		// TEMP DIAGNOSTIC (docs/particle-emission-pool.md section 17, probe I5): compare the grid captured before
		// the draw with the one captured now. The difference is the particles alone, so
		// the peak cell and the ASCII map below show exactly where the cluster landed.
		if (measureFrame) {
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

		// Binding a depth stencil view unbinds any shader resource view of the same texture
		// (D3D11 does not let a texture be read and written at once), so if the scene depth SRV
		// the deferred chain published at t17 is a view of the main depth buffer, this draw
		// dropped it. The one line diagnostic above said whether that is the case; this puts the
		// binding back either way, so the passes that run after this one - and the next frame -
		// see what they expect instead of a null slot. Re-binding a different texture (Terrain
		// Blending's 16 bit depth copy) is a no-op.
		if (mainDSV) {
			if (auto* sceneDepthSRV = Util::GetCurrentSceneDepthSRV(true))
				context->PSSetShaderResources(17, 1, &sceneDepthSRV);
		}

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
