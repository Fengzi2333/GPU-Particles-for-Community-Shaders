#pragma once
#define GPUPARTICLES_UNIFIED_MATERIAL 1
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>

/** @brief One material contract. Compatibility is translated into individual input sources. */
namespace GPUParticlesMaterial
{
	inline constexpr uint32_t NoTexture = UINT32_MAX;
	inline constexpr std::array<const char*, 4> TextureKeys = { "BaseColorTexture", "OpacityTexture", "OpticalDepthTexture", "EmissionTexture" };
	enum Source : uint32_t
	{
		EmitterCurve = 1,
		EmissionConstant = 2,
		EmissionTexture = 4,
		LegacyBase = 8,
		LegacyOpacity = 16,
		RadialOpacity = 32
	};
	struct Definition
	{
		std::array<float, 3> baseColor{ 1, 1, 1 };
		float opacity = 1, opticalDepth = 0;
		std::array<float, 3> emissionColor{};
		float emissionStrength = 0;
		std::array<std::string, 4> textures;
		std::array<bool, 4> textureKeyProvided{};
		bool emissionColorConfigured = false, emissionStrengthSpecified = false, emissionTexture = false;
		bool baseOverride = false, opacityOverride = false, curveConfigured = false;
	};
	/** @brief Removes surrounding INI whitespace. */
	inline std::string_view Trim(std::string_view text)
	{
		const auto first = text.find_first_not_of(" \t\r\n");
		return first == text.npos ? std::string_view{} : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
	}
	/** @brief Rejects partial, nonfinite and out-of-domain numbers. */
	inline bool Number(std::string_view text, float maximum, float& result)
	{
		const std::string value(Trim(text));
		if (value.empty())
			return false;
		char* end = nullptr;
		errno = 0;
		const double parsed = std::strtod(value.c_str(), &end);
		if (end != value.c_str() + value.size() || errno == ERANGE || !std::isfinite(parsed) || parsed < 0 || parsed > maximum)
			return false;
		result = static_cast<float>(parsed);
		return std::isfinite(result);
	}
	/** @brief Rejects parent components, including Windows trailing-space/dot aliases. */
	inline bool SafeTexturePath(std::string_view text)
	{
		while (!text.empty()) {
			const auto end = text.find_first_of("/\\");
			const auto component = Trim(text.substr(0, end));
			if (component.size() >= 2 && component.find_first_not_of(". ") == component.npos)
				return false;
			if (end == text.npos)
				break;
			text.remove_prefix(end + 1);
		}
		return true;
	}
	/** @brief Strict linear RGB constant parser. Black is a value, not missing data. */
	inline bool ParseColorConstant(std::string_view tail, std::array<float, 3>& field)
	{
		std::array<float, 3> values{};
		for (size_t i = 0; i < 3; ++i) {
			const auto comma = tail.find(',');
			if ((i < 2 && comma == tail.npos) || (i == 2 && comma != tail.npos) || !Number(tail.substr(0, comma), 1, values[i]))
				return false;
			if (i < 2)
				tail.remove_prefix(comma + 1);
		}
		field = values;
		return true;
	}
	/** @brief Parses new fields; explicit empty resource keys unbind corresponding compatibility sources. */
	template <class Getter, class Warning>
	Definition Parse(Getter get, Warning warn)
	{
		Definition m;
		if (get("Mode"))
			warn("Mode (deprecated; ignored)");
		m.baseOverride = get("BaseColorTexture") != nullptr;
		m.opacityOverride = get("OpacityTexture") != nullptr;
		m.emissionStrengthSpecified = get("EmissionStrength") != nullptr;
		const auto scalar = [&](const char* key, float maximum, float& field) {
			if (const char* text = get(key)) {
				if (!Number(text, maximum, field))
					warn(key);
			}
		};
		if (const char* text = get("BaseColor")) {
			if (!ParseColorConstant(text, m.baseColor))
				warn("BaseColor");
		}
		scalar("Opacity", 1, m.opacity);
		scalar("OpticalDepth", std::numeric_limits<float>::max(), m.opticalDepth);
		scalar("EmissionStrength", std::numeric_limits<float>::max(), m.emissionStrength);
		if (const char* text = get("EmissionColor")) {
			if (!Trim(text).empty()) {
				m.emissionColorConfigured = ParseColorConstant(text, m.emissionColor);
				if (!m.emissionColorConfigured)
					warn("EmissionColor");
			}
		}
		if (const char* text = get("EmissionColorSource")) {
			const auto source = Trim(text);
			if (source == "Texture")
				m.emissionTexture = true;
			else if (source != "Emitter")
				warn("EmissionColorSource");
		}
		for (size_t i = 0; i < TextureKeys.size(); ++i)
			if (const char* text = get(TextureKeys[i])) {
				m.textureKeyProvided[i] = true;
				const auto path = Trim(text);
				if (SafeTexturePath(path))
					m.textures[i] = std::string(path);
				else
					warn(TextureKeys[i]);
			}
		return m;
	}
	using ColorCurveKey = std::array<float, 4>;
	using ColorCurve = std::array<ColorCurveKey, 4>;
	/** @brief Parses complete 0..255 RGB[A], defaulting missing alpha to 255; failure leaves output untouched. */
	inline bool ParseColorCurveKey(std::string_view tail, ColorCurveKey& output)
	{
		ColorCurveKey values{ 255, 255, 255, 255 };
		for (size_t channel = 0; channel < 4; ++channel) {
			const auto comma = tail.find(',');
			if (!Number(tail.substr(0, comma), 255, values[channel]))
				return false;
			if (comma == tail.npos) {
				if (channel < 2)
					return false;
				for (auto& value : values) value /= 255.0f;
				output = values;
				return true;
			}
			if (channel == 3)
				return false;
			tail.remove_prefix(comma + 1);
		}
		return false;
	}
	/** @brief Recognizes authored RGB using exactly the same parser as actual curve loading. */
	template <class Getter>
	bool HasColorCurve(Getter get)
	{
		ColorCurveKey value{};
		for (const char* key : { "ColorStart", "ColorEnd", "Color0", "Color1", "Color2", "Color3" })
			if (const char* text = get(key); text && ParseColorCurveKey(text, value))
				return true;
		return false;
	}
	/** @brief Expands old two-point keys then applies four-point overrides; rejects/warns each invalid field independently. */
	template <class Getter, class Warning>
	void LoadColorCurve(Getter get, ColorCurve& curve, Warning warn)
	{
		const auto load = [&](const char* key, ColorCurveKey& field) {
			if (const char* text = get(key)) {
				if (!ParseColorCurveKey(text, field))
					warn(key);
			}
		};
		auto start = curve[0], end = curve[3];
		load("ColorStart", start);
		load("ColorEnd", end);
		curve = { start, start, end, end };
		for (size_t index = 0; index < curve.size(); ++index) {
			const auto key = std::string("Color") + std::to_string(index);
			load(key.c_str(), curve[index]);
		}
	}
	/** @brief Loads legacy emission only when the new strength key is absent. */
	template <class Warning>
	void Adapt(Definition& m, const char* legacyEmissive, bool curveConfigured, Warning warn)
	{
		m.curveConfigured = curveConfigured;
		if (!m.emissionStrengthSpecified && legacyEmissive) {
			float value = 0;
			if (Number(legacyEmissive, std::numeric_limits<float>::max(), value))
				m.emissionStrength = std::min(value, 4.f);
			else
				warn("Appearance.Emissive");
		}
	}
	/** @brief Selects the asset for one usage pool; rebinding opacity preserves original old RGB including A=0 texels. */
	inline const std::string& TexturePath(const Definition& m, size_t usage, const std::string& oldSprite)
	{
		return usage == 0 && !m.baseOverride && m.opacityOverride ? oldSprite : m.textures[usage];
	}
	/** @brief Resolves asset-generation availability into source flags, never into a material mode. */
	inline uint32_t SourceFlags(const Definition& m, bool preparedSprite)
	{
		uint32_t flags = (m.curveConfigured ? EmitterCurve : 0u) | (m.emissionColorConfigured ? EmissionConstant : 0u) | (m.emissionTexture ? EmissionTexture : 0u);
		if (!m.baseOverride && !m.opacityOverride && preparedSprite)
			flags |= LegacyBase;
		if (!m.opacityOverride)
			flags |= preparedSprite ? LegacyOpacity : RadialOpacity;
		return flags;
	}
}
