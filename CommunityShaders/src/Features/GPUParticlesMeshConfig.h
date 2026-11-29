#pragma once

#include "GPUParticlesCross.h"
#include "GPUParticlesMaterial.h"
#include "GPUParticlesMeshPaths.h"
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace GPUParticlesMesh
{
	using Vector = GPUParticlesCross::Vector;
	using Quaternion = GPUParticlesCross::Quaternion;
	enum class Shading : uint32_t { PBR, Unlit };
	enum class RotationSpace : uint32_t { Local, World };
	enum class NormalEncoding : uint32_t { XYZ, BC5 };
	enum class AssetFormat : uint32_t { NIF, OBJ };

	/** @brief Configurable safety ceilings; none disables device or integer representation checks. */
	struct Limits
	{
		uint64_t gpuPeakBytes = 256ull * 1024 * 1024;
		uint64_t trianglesPerGroup = 1048576;
		uint64_t cpuPeakBytes = 512ull * 1024 * 1024;
		uint64_t fileBytes = 128ull * 1024 * 1024;
		uint32_t vertices = 1048576, triangles = 1048576;
		uint32_t materials = 1024, submeshes = 1024;
		uint32_t hierarchyDepth = 64, lineBytes = 1048576;
		uint64_t polygonWork = 64'000'000;
	};

	/** @brief Surface additions; existing base/opacity/emission source parsing remains shared. */
	struct Surface
	{
		Shading shading = Shading::PBR;
		float metallic = 0, roughness = .5f, occlusion = 1, dielectricF0 = .04f;
		float normalStrength = 1;
		bool doubleSided = false, vertexColor = true;
		NormalEncoding normalEncoding = NormalEncoding::XYZ;
		std::array<std::string, 4> textures; // normal, metallic, roughness, occlusion
		std::array<uint32_t, 3> channels{}; // linear scalar texture channel, default R
	};

	/** @brief CPU authoring data, separate from unchanged particle/emitter GPU blocks. */
	struct Config
	{
		std::string asset;
		AssetFormat format = AssetFormat::NIF;
		bool valid = false, flipV = false;
		Vector axisScale{ 1, 1, 1 }, eulerDegrees;
		GPUParticlesCross::Source orientationSource = GPUParticlesCross::Source::World;
		GPUParticlesCross::UpdateMode orientationUpdate = GPUParticlesCross::UpdateMode::Live;
		float velocityThreshold = .0001f;
		Vector initialDegrees, randomDegreesMin, randomDegreesMax, angularDegreesMin, angularDegreesMax;
		RotationSpace rotationSpace = RotationSpace::Local;
		Surface surface;
	};

	/** @brief Minimum persistent instance state; no mesh data or emitter constants are duplicated here. */
	struct State
	{
		Quaternion baseOrientation;
		Quaternion rotation;
		Vector angularVelocity;
		uint32_t valid = 0;
	};
	static_assert(sizeof(State) == 48 && offsetof(State, baseOrientation) == 0 &&
		offsetof(State, rotation) == 16 && offsetof(State, angularVelocity) == 32 && offsetof(State, valid) == 44);

	/** @brief Parses common finite numbers without accepting partial tokens or overflow. */
	inline bool BoundedNumber(std::string_view text, double minimum, double maximum, float& output)
	{
		double value = 0;
		if (!GPUParticlesCross::Number(text, value) || value < minimum || value > maximum)
			return false;
		output = static_cast<float>(value);
		return true;
	}

	/** @brief Parses exactly three bounded components; failure never partially changes output. */
	inline bool BoundedVector(std::string_view text, double minimum, double maximum, Vector& output)
	{
		std::array<float, 3> components{};
		for (size_t index = 0; index < 3; ++index) {
			const auto separator = text.find(',');
			if ((index < 2 && separator == text.npos) || (index == 2 && separator != text.npos) ||
				!BoundedNumber(text.substr(0, separator), minimum, maximum, components[index]))
				return false;
			if (index != 2)
				text.remove_prefix(separator + 1);
		}
		output = { components[0], components[1], components[2] };
		return true;
	}

	/** @brief Case-insensitive ASCII enum comparison after trimming surrounding INI whitespace. */
	inline bool Equal(std::string_view a, std::string_view b)
	{
		a = GPUParticlesCross::Trim(a);
		if (a.size() != b.size())
			return false;
		for (size_t index = 0; index < a.size(); ++index)
			if (std::tolower(static_cast<unsigned char>(a[index])) != std::tolower(static_cast<unsigned char>(b[index])))
				return false;
		return true;
	}

	/** @brief Parses explicitly authored surface settings; missing fields retain the supplied slot defaults. */
	template <class Getter, class Warning>
	Surface ParseSurface(Getter get, Warning warn, Surface surface = {})
	{
		const auto number = [&](const char* key, float minimum, float maximum, float& field) {
			if (const char* raw = get(key); raw && !BoundedNumber(raw, minimum, maximum, field))
				warn(key, "invalid surface scalar; retained default");
		};
		if (const char* raw = get("Shading")) {
			if (Equal(raw, "PBR")) surface.shading = Shading::PBR;
			else if (Equal(raw, "Unlit")) surface.shading = Shading::Unlit;
			else warn("Shading", "expected PBR or Unlit; retained default");
		}
		number("Metallic", 0, 1, surface.metallic);
		number("Roughness", .04f, 1, surface.roughness); // CS PBR::Constants::MinRoughness
		number("Occlusion", 0, 1, surface.occlusion);
		number("DielectricF0", 0, 1, surface.dielectricF0);
		number("NormalStrength", 0, 16, surface.normalStrength);
		const auto boolean = [&](const char* key, bool& value) {
			if (const char* raw = get(key)) {
				if (Equal(raw, "true") || Equal(raw, "1")) value = true;
				else if (Equal(raw, "false") || Equal(raw, "0")) value = false;
				else warn(key, "expected true/false; retained default");
			}
		};
		boolean("DoubleSided", surface.doubleSided);
		boolean("VertexColor", surface.vertexColor);
		if (const char* raw = get("NormalEncoding")) {
			if (Equal(raw, "XYZ")) surface.normalEncoding = NormalEncoding::XYZ;
			else if (Equal(raw, "BC5")) surface.normalEncoding = NormalEncoding::BC5;
			else warn("NormalEncoding", "expected XYZ or BC5; retained default");
		}
		constexpr std::array textureKeys{ "NormalTexture", "MetallicTexture", "RoughnessTexture", "OcclusionTexture" };
		for (size_t index = 0; index < textureKeys.size(); ++index) {
			if (const char* raw = get(textureKeys[index])) {
				const auto text = GPUParticlesCross::Trim(raw);
				if (text.empty()) surface.textures[index].clear();
				else if (Paths::SafeRelative(text)) surface.textures[index] = Paths::NormalizeRelative(text);
				else {
					// Preserve the invalid authored reference so runtime admission rejects it, not a different material.
					surface.textures[index] = std::string(text);
					warn(textureKeys[index], "unsafe path; surface asset admission must fail");
				}
			}
		}
		constexpr std::array channelKeys{ "MetallicChannel", "RoughnessChannel", "OcclusionChannel" };
		for (size_t index = 0; index < channelKeys.size(); ++index)
			if (const char* raw = get(channelKeys[index])) {
				constexpr std::array names{ "R", "G", "B", "A" };
				bool found = false;
				for (uint32_t channel = 0; channel < names.size(); ++channel)
					if (Equal(raw, names[channel])) { surface.channels[index] = channel; found = true; break; }
				if (!found) warn(channelKeys[index], "expected R/G/B/A; retained default");
			}
		return surface;
	}

	/** @brief Parses Mesh-specific fields; only an explicit safe .nif/.obj reference admits the definition. */
	template <class Getter, class Warning>
	Config Parse(Getter get, Warning warn)
	{
		Config config;
		if (const char* raw = get("Mesh", "Asset")) {
			config.asset = Paths::NormalizeRelative(GPUParticlesCross::Trim(raw));
			const auto extension = config.asset.find_last_of('.');
			if (extension != config.asset.npos) {
				const auto suffix = std::string_view(config.asset).substr(extension);
				if (Equal(suffix, ".nif")) { config.format = AssetFormat::NIF; config.valid = true; }
				else if (Equal(suffix, ".obj")) { config.format = AssetFormat::OBJ; config.valid = true; }
			}
		}
		if (!config.valid)
			warn("Mesh", "Asset", "missing, unsafe or unsupported asset; Mesh emitter rejected");
		const auto scalar = [&](const char* section, const char* key, float minimum, float maximum, float& field) {
			if (const char* raw = get(section, key); raw && !BoundedNumber(raw, minimum, maximum, field))
				warn(section, key, "invalid scalar; retained default");
		};
		const auto vector = [&](const char* section, const char* key, double limit, Vector& field) {
			if (const char* raw = get(section, key); raw && !BoundedVector(raw, -limit, limit, field))
				warn(section, key, "invalid vector; retained default");
		};
		vector("Mesh", "AxisScale", 1000000, config.axisScale);
		vector("Orientation", "EulerDegrees", 360000, config.eulerDegrees);
		scalar("Orientation", "VelocityThreshold", .000001f, 1000000, config.velocityThreshold);
		if (const char* raw = get("Orientation", "Source")) {
			if (Equal(raw, "World")) config.orientationSource = GPUParticlesCross::Source::World;
			else if (Equal(raw, "Emitter")) config.orientationSource = GPUParticlesCross::Source::Emitter;
			else if (Equal(raw, "Velocity")) config.orientationSource = GPUParticlesCross::Source::Velocity;
			else warn("Orientation", "Source", "expected World/Emitter/Velocity; retained World");
		}
		if (const char* raw = get("Orientation", "UpdateMode")) {
			if (Equal(raw, "Live")) config.orientationUpdate = GPUParticlesCross::UpdateMode::Live;
			else if (Equal(raw, "AtSpawn")) config.orientationUpdate = GPUParticlesCross::UpdateMode::AtSpawn;
			else warn("Orientation", "UpdateMode", "expected Live/AtSpawn; retained Live");
		}
		if (const char* raw = get("Mesh", "FlipV")) {
			if (Equal(raw, "true") || Equal(raw, "1")) config.flipV = true;
			else if (!Equal(raw, "false") && !Equal(raw, "0")) warn("Mesh", "FlipV", "expected true/false; retained false");
		}
		vector("MeshRotation", "EulerDegrees", 360000, config.initialDegrees);
		vector("MeshRotation", "RandomMin", 360000, config.randomDegreesMin);
		vector("MeshRotation", "RandomMax", 360000, config.randomDegreesMax);
		vector("MeshRotation", "AngularVelocityMin", 360000, config.angularDegreesMin);
		vector("MeshRotation", "AngularVelocityMax", 360000, config.angularDegreesMax);
		const auto order = [&](Vector& minimum, Vector& maximum, const char* key) {
			std::array<float*, 3> low{ &minimum.x, &minimum.y, &minimum.z };
			std::array<float*, 3> high{ &maximum.x, &maximum.y, &maximum.z };
			bool exchanged = false;
			for (size_t index = 0; index < low.size(); ++index)
				if (*low[index] > *high[index]) { std::swap(*low[index], *high[index]); exchanged = true; }
			if (exchanged) warn("MeshRotation", key, "reversed components exchanged");
		};
		order(config.randomDegreesMin, config.randomDegreesMax, "RandomMin/RandomMax");
		order(config.angularDegreesMin, config.angularDegreesMax, "AngularVelocityMin/AngularVelocityMax");
		if (const char* raw = get("MeshRotation", "Space")) {
			if (Equal(raw, "Local")) config.rotationSpace = RotationSpace::Local;
			else if (Equal(raw, "World")) config.rotationSpace = RotationSpace::World;
			else warn("MeshRotation", "Space", "expected Local/World; retained Local");
		}
		config.surface = ParseSurface([&](const char* key) { return get("MeshMaterial", key); },
			[&](const char* key, const char* message) { warn("MeshMaterial", key, message); });
		return config;
	}

	/** @brief Checked resource arithmetic used before narrowing any D3D11 allocation/count field. */
	inline bool CheckedProduct(uint64_t a, uint64_t b, uint64_t& result)
	{
		if (b != 0 && a > UINT64_MAX / b)
			return false;
		result = a * b;
		return true;
	}

	/** @brief Tracks nominal resident bytes including candidate/live overlap; never wraps on failure. */
	class PeakBudget
	{
	public:
		explicit PeakBudget(uint64_t limit) : limit_(limit) {}
		/** @brief Acquires resident bytes atomically with respect to this render-thread ledger. */
		bool Acquire(uint64_t bytes)
		{
			if (resident_ > limit_ || bytes > limit_ - resident_)
				return false;
			resident_ += bytes;
			peak_ = std::max(peak_, resident_);
			return true;
		}
		/** @brief Releases proven retired bytes; an invalid release is rejected without changing state. */
		bool Release(uint64_t bytes)
		{
			if (bytes > resident_) return false;
			resident_ -= bytes;
			return true;
		}
		uint64_t Resident() const { return resident_; }
		uint64_t Peak() const { return peak_; }
	private:
		uint64_t limit_, resident_ = 0, peak_ = 0;
	};
}
