#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace GPUParticlesMesh::Paths
{
	/** @brief Reject malformed, overlong, surrogate and out-of-range UTF-8 before an engine name is opened. */
	inline bool ValidUtf8(std::string_view text)
	{
		for (size_t index = 0; index < text.size();) {
			const auto first = static_cast<unsigned char>(text[index++]);
			if (first < 0x80) continue;
			unsigned remaining = 0, codepoint = 0, minimum = 0;
			if (first >= 0xC2 && first <= 0xDF) { remaining = 1; codepoint = first & 0x1F; minimum = 0x80; }
			else if (first >= 0xE0 && first <= 0xEF) { remaining = 2; codepoint = first & 0x0F; minimum = 0x800; }
			else if (first >= 0xF0 && first <= 0xF4) { remaining = 3; codepoint = first & 0x07; minimum = 0x10000; }
			else return false;
			if (remaining > text.size() - index) return false;
			while (remaining--) {
				const auto next = static_cast<unsigned char>(text[index++]);
				if ((next & 0xC0) != 0x80) return false;
				codepoint = (codepoint << 6) | (next & 0x3F);
			}
			if (codepoint < minimum || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) return false;
		}
		return true;
	}

	/** @brief Validate a relative resource name; runtime backend selection is owned by Skyrim's resource system. */
	inline bool SafeRelative(std::string_view path)
	{
		if (path.empty() || path.size() > 32760 || !ValidUtf8(path) || path.front() == '/' || path.front() == '\\')
			return false;
		for (const unsigned char character : path) {
			if (character < 32 || character == 127 || std::string_view(":*?\"<>|").find(static_cast<char>(character)) != std::string_view::npos)
				return false;
		}
		size_t begin = 0;
		while (begin < path.size()) {
			const size_t separator = path.find_first_of("/\\", begin);
			const auto component = path.substr(begin, separator == path.npos ? path.size() - begin : separator - begin);
			if (component.empty() || component == "." || component == ".." || component.back() == '.' || component.back() == ' ')
				return false;
			const auto extension = component.find('.');
			std::string stem(component.substr(0, extension));
			while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.')) stem.pop_back();
			std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char value) { return static_cast<char>(std::toupper(value)); });
			if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CLOCK$" || stem == "CONIN$" || stem == "CONOUT$")
				return false;
			if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '0' && stem[3] <= '9')
				return false;
			// Windows also recognizes superscript 1, 2 and 3 in DOS device names (UTF-8).
			if (stem.size() == 5 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
				static_cast<unsigned char>(stem[3]) == 0xC2 &&
				(static_cast<unsigned char>(stem[4]) == 0xB9 || static_cast<unsigned char>(stem[4]) == 0xB2 || static_cast<unsigned char>(stem[4]) == 0xB3))
				return false;
			if (separator == path.npos)
				return true;
			begin = separator + 1;
		}
		return false;
	}

	/** @brief Returns slash-normalized safe relative input, or an empty string when input is rejected. */
	inline std::string NormalizeRelative(std::string_view path)
	{
		if (!SafeRelative(path))
			return {};
		std::string normalized(path);
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		return normalized;
	}

	/** @brief Resolves an authored dependency relative to its safe owner without accepting parent traversal. */
	inline std::string ResolveDependency(std::string_view owner, std::string_view dependency)
	{
		const auto normalizedOwner = NormalizeRelative(owner);
		const auto normalizedDependency = NormalizeRelative(dependency);
		if (normalizedOwner.empty() || normalizedDependency.empty())
			return {};
		const auto separator = normalizedOwner.find_last_of('/');
		return separator == normalizedOwner.npos ? normalizedDependency : normalizedOwner.substr(0, separator + 1) + normalizedDependency;
	}
}
