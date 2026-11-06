// Match the engine/PCH include order. NOMINMAX does NOT suppress Windows' RGB macro.
#define NOMINMAX
#include <Windows.h>
#ifndef RGB
#	error Windows RGB macro must be active for this integration regression
#endif

// Tests real production parser AND loading-boundary adapter, no engine initialization.
#include "GPUParticlesMaterial.h"
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>
int main()
{
	using namespace GPUParticlesMaterial;
	int checks = 0, failed = 0;
	auto check = [&](bool ok, const char* name) {++checks;if(!ok){++failed;std::printf("FAIL %s\n",name);} };
	std::map<std::string, std::string> fields;
	std::vector<std::string> warnings;
	auto parse = [&] {warnings.clear();return Parse([&](const char* key)->const char*{auto i=fields.find(key);return i==fields.end()?nullptr:i->second.c_str();},[&](const char* key){warnings.emplace_back(key);}); };
	auto m = parse();
	check(m.emissionColor[0] == 0 && m.emissionStrength == 0, "emission unset is not default white");
	fields["Mode"] = "Legacy";
	m = parse();
	check(warnings.size() == 1, "old Mode is always deprecated, not a runtime model");
	fields.clear();
#ifdef GPUPARTICLES_UNIFIED_MATERIAL
	auto adapt = [&](const char* old, bool curve) { Adapt(m, old, curve, [&](const char* key) { warnings.emplace_back(key); }); };
	check(!m.emissionColorConfigured, "default emission color is unset");
	for (auto text : { "", " ", "nan,0,0", "1,0", "1,2,0" }) {
		fields["EmissionColor"] = text;
		m = parse();
		check(!m.emissionColorConfigured, "empty/illegal emission means base fallback");
		check(warnings.size() == (Trim(text).empty() ? 0u : 1u), "only illegal nonempty emission warns");
	}
	fields["EmissionColor"] = "0,0,0";
	m = parse();
	check(m.emissionColorConfigured && m.emissionColor[0] == 0, "explicit black emission valid");
	fields.clear();
	m = parse();
	adapt("2", false);
	check(m.emissionStrength == 2, "old Emissive adapted when new strength absent");
	fields["EmissionStrength"] = "0";
	m = parse();
	adapt("2", false);
	check(m.emissionStrength == 0, "explicit zero strength overrides old Emissive");
	fields["EmissionStrength"] = "nan";
	m = parse();
	adapt("2", false);
	check(m.emissionStrength == 0 && warnings.size() == 1, "invalid explicit strength uses default, not old value");
	fields.clear();
	m = parse();
	adapt(nullptr, false);
	check(SourceFlags(m, true) == (LegacyBase | LegacyOpacity), "old sprite maps color and alpha sources");
	check(SourceFlags(m, false) == RadialOpacity, "missing old sprite maps procedural coverage");
	fields["OpacityTexture"] = "";
	m = parse();
	adapt(nullptr, true);
	check(SourceFlags(m, true) == EmitterCurve, "explicit empty opacity unbinds old A only");
	fields["BaseColorTexture"] = "";
	m = parse();
	adapt(nullptr, false);
	check(SourceFlags(m, true) == 0, "explicit empty color unbinds old RGB");
	fields.clear();
	fields["Opacity"] = "0.3";
	m = parse();
	adapt(nullptr, false);
	check(SourceFlags(m, true) == (LegacyBase | LegacyOpacity) && m.opacity == .3f, "new opacity constant only changes fallback; old A inherited");
	fields.clear();
	fields["BaseColor"] = "0.2,0.4,0.6";
	m = parse();
	adapt(nullptr, false);
	check(SourceFlags(m, true) == (LegacyBase | LegacyOpacity), "new base constant is fallback, not unbind");
	for (auto text : { "nan", "inf", "-1", "1e99", "0.2garbage" }) {
		fields.clear();
		fields["Opacity"] = text;
		m = parse();
		check(m.opacity == 1 && warnings.size() == 1, "invalid opacity fallback");
	}
	for (auto key : { "OpticalDepth", "EmissionStrength" })
		for (auto text : { "nan", "inf", "-0.1" }) {
			fields.clear();
			fields[key] = text;
			m = parse();
			check((std::string(key) == "OpticalDepth" ? m.opticalDepth : m.emissionStrength) == 0 && warnings.size() == 1, "finite nonnegative scalar validation");
		}
	for (auto text : { "../a.dds", "textures\\..\\a.dds", "textures/../a.dds", "textures\\.. /a.dds" }) {
		fields.clear();
		fields["OpacityTexture"] = text;
		m = parse();
		check(m.textures[1].empty() && warnings.size() == 1 && m.opacityOverride && m.textureKeyProvided[1], "invalid new resource still overrides old binding");
	}
	fields.clear();
	fields["EmissionColorSource"] = "Texture";
	fields["EmissionColor"] = "0,0,0";
	m = parse();
	check((SourceFlags(m, false) & (EmissionTexture | EmissionConstant)) == (EmissionTexture | EmissionConstant), "emission source and explicit black independently represented");
	fields["EmissionColorSource"] = "Typo";
	m = parse();
	check(!m.emissionTexture && warnings.size() == 1, "invalid emission source defaults Emitter");
	const std::string oldPath = "old.dds";
	fields.clear();
	m = parse();
	check(!m.textureKeyProvided[0] && !m.textureKeyProvided[1], "absent texture keys preserve presence information");
	fields["OpacityTexture"] = "";
	m = parse();
	check(TexturePath(m, 0, oldPath) == oldPath, "separating coverage re-prepares original old RGB without alpha loss");
	fields["BaseColorTexture"] = "../invalid.dds";
	m = parse();
	check(TexturePath(m, 0, oldPath).empty() && m.textureKeyProvided[0] && (SourceFlags(m, true) & LegacyBase) == 0, "invalid new color does not borrow old sprite");
	fields.clear();
	fields["Opacity"] = "0.3";
	m = parse();
	check(SourceFlags(m, false) == RadialOpacity, "constant alone does not unbind inherited radial source");
	fields["OpacityTexture"] = "";
	m = parse();
	check(SourceFlags(m, false) == 0, "empty opacity key unbinds inherited radial source");
	fields.clear();
	fields["BaseColorTexture"] = "bad.dds";
	m = parse();
	check(TexturePath(m, 0, oldPath) == "bad.dds" && (SourceFlags(m, true) & LegacyBase) == 0, "failed new color remains its own requested source, no old fallback");
	std::map<std::string, std::string> appearance;
	auto getter = [&](const char* key) -> const char* {auto i=appearance.find(key);return i==appearance.end()?nullptr:i->second.c_str(); };
	check(!HasColorCurve(getter), "preinitialized white curve is not authored");
	appearance["ColorEnd"] = "255,0,0,0";
	check(HasColorCurve(getter), "old two point color recognized");
	appearance.clear();
	appearance["Color2"] = "0,255,0,128";
	check(HasColorCurve(getter), "four point color recognized");
	appearance["Color2"] = "nan,0,0";
	check(!HasColorCurve(getter), "nonfinite curve not accepted as authored RGB");
	appearance["Color2"] = "256,0,0,255";
	check(!HasColorCurve(getter), "out-of-domain curve is not authored RGB");
	appearance["Color2"] = "-1,0,0,255";
	check(!HasColorCurve(getter), "negative curve is not authored RGB");
	check(RGB(1, 2, 3) == 0x030201u, "Windows RGB macro remains usable after production header");
	const ColorCurveKey fallback{ .25f, .5f, .75f, 1 };
	for (const char* text : { "", "1,2", "1,2,", "1,,3", "nan,0,0,255", "0,inf,0,255", "0,0,0,nan", "256,0,0,255", "-1,0,0,255", "0,0,0,256", "0,0,0,-1", "1,2,3,4,5", "1,2,3garbage", "1,2,3,4garbage" }) {
		auto value = fallback;
		check(!ParseColorCurveKey(text, value) && value == fallback, "bad curve key is rejected without changing fallback");
	}
	ColorCurveKey color{};
	check(ParseColorCurveKey("255,128,0", color) && color[0] == 1 && std::abs(color[1] - 128.f / 255) < 1e-7f && color[3] == 1, "RGB accepts optional alpha default 255");
	check(ParseColorCurveKey(" 0, 255, 128, 64 ", color) && color[1] == 1 && std::abs(color[3] - 64.f / 255) < 1e-7f, "RGBA valid normalization preserved");
	for (const char* key : { "ColorStart", "ColorEnd", "Color0", "Color1", "Color2", "Color3" }) {
		appearance.clear();
		appearance[key] = "nan,0,0,255";
		const size_t index = std::string(key) == "ColorStart" ? 0 : std::string(key) == "ColorEnd" ? 3 :
		                                                                                             size_t(key[5] - '0');
		appearance[index == 1 ? "Color2" : "Color1"] = "255,0,0,255";
		ColorCurve curve{ fallback, fallback, fallback, fallback };
		warnings.clear();
		LoadColorCurve(getter, curve, [&](const char* invalid) { warnings.emplace_back(invalid); });
		check(warnings.size() == 1 && warnings[0] == key, "mixed curve warns only the invalid named key");
		check(curve[index] == fallback, "mixed curve preserves per-field fallback");
		bool finite = true;
		for (const auto& sample : curve)
			for (float channel : sample) finite = finite && std::isfinite(channel);
		check(finite && HasColorCurve(getter), "valid key enables curve without uploading invalid sibling");
	}
	appearance = { { "ColorStart", "255,0,0,128" }, { "ColorEnd", "0,0,255,0" } };
	ColorCurve expanded{ fallback, fallback, fallback, fallback };
	LoadColorCurve(getter, expanded, [](const char*) {});
	check(expanded[0] == expanded[1] && expanded[2] == expanded[3] && expanded[0][0] == 1 && expanded[3][2] == 1 && expanded[3][3] == 0, "old valid two-point expansion preserved");
#else
	check(false, "production loading adapter for unified source descriptors missing");
#endif
	std::printf("MATERIAL_INPUTS_CPU checks=%d failed=%d\n", checks, failed);
	return failed ? 1 : 0;
}
