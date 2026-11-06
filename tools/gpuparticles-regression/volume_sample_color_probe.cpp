#include "GPUParticlesMaterial.h"
#include <cstdio>
#include <fstream>
#include <map>
#include <string>

// Read the actual optional emitter, then use production parsing/loading rather
// than asserting its spelling. This catches accidental normalized color keys.
int main(int argc, char** argv)
{
	if (argc != 2)
		return 2;
	std::ifstream input(argv[1]);
	if (!input)
		return 2;
	std::map<std::string, std::string> appearance;
	std::string section, line;
	while (std::getline(input, line)) {
		const auto text = GPUParticlesMaterial::Trim(line);
		if (text.empty() || text.front() == ';')
			continue;
		if (text.front() == '[' && text.back() == ']') {
			section = text.substr(1, text.size() - 2);
			continue;
		}
		const auto equals = text.find('=');
		if (section == "Appearance" && equals != text.npos)
			appearance[std::string(GPUParticlesMaterial::Trim(text.substr(0, equals)))] =
				GPUParticlesMaterial::Trim(text.substr(equals + 1));
	}
	int checks = 0, failures = 0;
	const auto check = [&](bool valid) { ++checks; if (!valid) ++failures; };
	for (unsigned index = 0; index < 4; ++index) {
		const auto found = appearance.find("Color" + std::to_string(index));
		check(found != appearance.end());
		if (found == appearance.end())
			continue;
		GPUParticlesMaterial::ColorCurveKey parsed{};
		check(GPUParticlesMaterial::ParseColorCurveKey(found->second, parsed));
		for (float component : parsed)
			check(component == 1.0f);
	}
	GPUParticlesMaterial::ColorCurve curve{};
	GPUParticlesMaterial::LoadColorCurve(
		[&](const char* key) -> const char* {
			const auto found = appearance.find(key);
			return found == appearance.end() ? nullptr : found->second.c_str();
		}, curve, [&](const char*) { check(false); });
	for (const auto& key : curve)
		for (float component : key)
			check(component == 1.0f);
	std::printf("VOLUME_SAMPLE_COLOR_CHECKS=%d FAILED=%d (white RGB=1, lifeAlpha=1)\n", checks, failures);
	return failures ? 1 : 0;
}
