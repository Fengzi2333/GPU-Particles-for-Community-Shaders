// The host of the GPUParticles scene lighting regression.
//
// It runs the probe shader (lighting_probe.hlsl) on a WARP device. The shader includes
// the PRODUCTION helpers - the material contract and the lighting - so the code under
// test is the code the game runs.
//
// The oracle lives HERE, and it is INDEPENDENT: its own arithmetic for the colour
// source selection, for the compose, for the lighting factor and for the application,
// written out in C++ and never calling the shader's helpers. The case table carries a
// hand written expectation as well. All three have to agree:
//
//   the hand written expectation (what the case is about)
//   the oracle's answer           (the criterion, computed here)
//   the shader's answer           (the criterion, as the game runs it)
//
// A disagreement in any of them fails the run: the exit code is the assertion result.
//
// The oracle is also the ARGUMENT that the lighting has no view dependent term: it
// computes the factor from an ambient, a visibility, a directional light, a shadow and
// an emissive amount, and there is no normal and no view vector anywhere in it. The
// shader agreeing with it is therefore proof that the shader's lighting has none
// either - a per pixel normal or a camera facing one would change the answer.
//
// The oracle also carries the NORMALISATION of the directional light. The scene hands
// out an irradiance that carries the linear lighting's PI when the linear lighting is
// on; the opaque surfaces cancel that PI in their BRDF and the particle has no BRDF,
// so the particle applies the surface's own normalisation - Color::VanillaNormalization(),
// which is 1 / PI with the linear lighting ON and 1 with it OFF.
//
// The switch is a runtime one, so the probe runs BOTH: it reports the unnormalised
// value, the normalised one and the switch the shader really read, and the run
// asserts that the normalised one is the unnormalised one with the right factor
// applied - and that the lighting factor a particle in full light gets does not exceed
// the ambient plus the directional irradiance at the surfaces' scale. A helper that
// divided by PI unconditionally fails the run with the linear lighting off.
//
// The probe runs several times. The first run has the screen space textures, the
// vertex AO and the skylighting probe grid bound. The second run has a COMPLETELY
// DIFFERENT set of the screen space textures bound, and it has to answer exactly the
// same: the screen space term is borrowed from the BACKGROUND, so the background
// cannot change the particle. The third run has an empty probe grid bound, which is
// the "the sky says nothing" path. The fourth run has none of the screen space
// textures at all, which is the degradation path - and it has to answer the same as
// the first one, because the term is switched off.
//
// After those four, the scene is run once more with the LINEAR LIGHTING OFF, which
// is the other branch of the directional light's normalisation (a runtime decision -
// Common/Color.hlsli:7). With the linear lighting off the scene's directional light
// carries no PI and the particle has to take it as it is; with it on, the light
// carries the PI and the particle has to cancel it the way the surfaces do.
//
// Before those runs there is a discovery: the composite's ambient correction only
// does anything when the linear lighting is on, and the settings that switch it on
// live in Community Shaders' own feature data block at an offset this probe may not
// guess. The offset is found by filling the block with a pattern and reading back
// the setting the shader sees. The skylighting settings are found the same way.
//
// The script compares the digests of the SSGI and the non-SSGI variant byte for byte:
// the two have to be the same, because the borrowed term cannot change anything.
//
// Nothing here touches game data, MO2 or a real DDS. The samples are numbers chosen to
// cover the cases the lighting has to get right.

// d3d11.h pulls in Windows.h, whose max/min macros would break std::max below.
#define NOMINMAX
#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#pragma comment(lib, "d3d11.lib")

// Whether a texture description has a multisample count. The newer Windows SDKs
// dropped the field from the 3D description - a 3D texture is never multisampled -
// and the probe has to build against either spelling.
template <typename TDesc, typename = void>
struct HasSampleDesc : std::false_type
{};

template <typename TDesc>
struct HasSampleDesc<TDesc, std::void_t<decltype(std::declval<TDesc&>().SampleDesc)>> : std::true_type
{};

template <typename TDesc>
static void SetSingleSample(TDesc& a_desc)
{
	if constexpr (HasSampleDesc<TDesc>::value)
		a_desc.SampleDesc.Count = 1;
}

// The layouts below have to match the probe shader's byte for byte. The float4 members
// are 16 byte aligned on both sides, so the structures are 160 and 448 bytes each.
struct alignas(16) Vec4
{
	float x, y, z, w;
};

struct alignas(16) Case
{
	Vec4 sample;
	Vec4 tint;
	Vec4 ambient;
	Vec4 directional;
	Vec4 shadow;
	Vec4 indirect;
	// x = the sky's visibility at the particle's own position. There is no cosine
	// term any more: the directional light is not taken with a normal.
	Vec4 visibility;
	// x = the emissive amount: how much light the particle makes itself.
	Vec4 emissive;
	float litAmount;
	unsigned requestedSpriteColour;
	unsigned hasSprite;
	unsigned overrideToEmitterColour;
	unsigned keepSourceColour;
	unsigned pad0;
	unsigned pad1;
	unsigned pad2;
};

struct alignas(16) Output
{
	Vec4 material;
	Vec4 litMaterial;
	Vec4 lightingFactor;
	Vec4 litAmount;
	Vec4 gatheredAmbient;
	Vec4 gatheredDirectional;
	Vec4 gatheredShadow;
	Vec4 gatheredIndirect;
	Vec4 gatheredVisibility;
	Vec4 rawAmbient;
	Vec4 linearLighting;
	Vec4 rawSample;
	Vec4 rawTint;
	Vec4 outsideVisibility;
	Vec4 skylightingSettings;
	Vec4 upNormal;
	Vec4 otherPixelAmbient;
	Vec4 otherPixelDirectional;
	Vec4 otherPixelShadow;
	Vec4 otherPixelIndirect;
	Vec4 otherPixelVisibility;
	Vec4 otherCameraAmbient;
	Vec4 otherCameraDirectional;
	Vec4 otherCameraShadow;
	Vec4 otherCameraVisibility;
	// The directional light as the scene reports it, before the production helper's
	// own normalisation. The host needs the unscaled value to check that the
	// gathered term is that value with the surface's normalisation applied.
	Vec4 rawDirectional;
	// The lighting factor the gathered terms produce, through the production
	// GPUParticles_LightingFactor.
	Vec4 gatheredFactor;
	// The linear lighting's own switch, as the shader reads it. It decides whether
	// the directional light is normalised by 1 / PI or not at all, so the host has
	// to take the value the shader really has and not the one it meant to write.
	Vec4 enableLinearLighting;
};

// The two sides index the case table with their own stride. These sizes are the
// contract: if the host's layout and the shader's layout disagree, the shader reads
// the wrong case and every answer below is meaningless.
static_assert(sizeof(Case) == 160, "the case table must be 160 bytes on both sides");
static_assert(sizeof(Output) == 448, "the output table must be 448 bytes on both sides");

// ---------------------------------------------------------------------------
// The oracle. Its own arithmetic, no call into the shader.
// ---------------------------------------------------------------------------

// The colour source selection, written out again in C++: the sprite's own colour keeps
// the sample and drops the emitter's RGB, the emitter's colour keeps the tint and drops
// the sample's RGB (the colour becomes the coverage), and the fixed input's colour
// survives both.
static void OracleSelect(const Case& a_case, Vec4& a_sample, Vec4& a_tint)
{
	a_sample = a_case.sample;
	a_tint = a_case.tint;
	const bool useSpriteColour = (a_case.requestedSpriteColour != 0u)
		&& (a_case.hasSprite != 0u)
		&& (a_case.overrideToEmitterColour == 0u);
	if (useSpriteColour) {
		a_tint.x = 1.0f;
		a_tint.y = 1.0f;
		a_tint.z = 1.0f;
	} else if (a_case.keepSourceColour == 0u) {
		a_sample.x = a_sample.w;
		a_sample.y = a_sample.w;
		a_sample.z = a_sample.w;
	}
}

// The material: the premultiplied colour times the tint's colour and the tint's alpha;
// the coverage times the tint's alpha.
static Vec4 OracleCompose(const Vec4& a_sample, const Vec4& a_tint)
{
	Vec4 material;
	material.x = a_sample.x * a_tint.x * a_tint.w;
	material.y = a_sample.y * a_tint.y * a_tint.w;
	material.z = a_sample.z * a_tint.z * a_tint.w;
	material.w = a_sample.w * a_tint.w;
	return material;
}

// The lighting factor: the ambient scaled by the sky's visibility, plus the directional
// light scaled by the shadow, plus the screen space indirect light at its weight.
//
// There is NO cosine term and NO normal in it. That is the model: the directional
// light is the sun's colour and the shadow is the sun's own shadow map, and a
// billboard has no normal to take a cosine term with.
//
// The weight of the screen space term is ZERO: it is borrowed from the background
// pixel, so it is not the particle's light.
static Vec4 OracleLightingFactor(const Case& a_case)
{
	const float strength = std::min(std::max(a_case.shadow.y, 0.0f), 1.0f);
	const float shadow = 1.0f + (a_case.shadow.x - 1.0f) * strength;
	const float visibility = a_case.visibility.x;
	const float indirectWeight = 0.0f;
	Vec4 factor;
	factor.x = a_case.ambient.x * visibility + a_case.directional.x * shadow + a_case.indirect.x * indirectWeight;
	factor.y = a_case.ambient.y * visibility + a_case.directional.y * shadow + a_case.indirect.y * indirectWeight;
	factor.z = a_case.ambient.z * visibility + a_case.directional.z * shadow + a_case.indirect.z * indirectWeight;
	factor.w = 1.0f;
	return factor;
}

// The application: the colour is multiplied by the blend of white and the factor, plus
// the particle's own emission, and the alpha is not touched at all.
static Vec4 OracleApplyLighting(const Vec4& a_material, const Vec4& a_factor, float a_litAmount, float a_emissive)
{
	const float t = std::min(std::max(a_litAmount, 0.0f), 1.0f);
	Vec4 lit = a_material;
	lit.x = a_material.x * (1.0f + (a_factor.x - 1.0f) * t + a_emissive);
	lit.y = a_material.y * (1.0f + (a_factor.y - 1.0f) * t + a_emissive);
	lit.z = a_material.z * (1.0f + (a_factor.z - 1.0f) * t + a_emissive);
	lit.w = a_material.w;
	return lit;
}

// The screen space indirect light, decoded the way the deferred composite decodes it.
// Written out here from the formula, never calling the shader's helper.
//
//   il = max(0, YCoCgToRGB(float3(SHHallucinateZH3Irradiance(sh, normal), cocg)))
//
// The term is switched off in the production helper, so this is what the term WOULD
// be: the host computes it to prove that the textures really do carry something and
// the shader's zero is therefore not an empty texture.
static float OracleSHHallucinateZH3Irradiance(const Vec4& a_sh, float a_dirX, float a_dirY, float a_dirZ)
{
	const float pi = 3.14159265358979323846f;

	// The zonal axis: the normalised band vector.
	const float axisLength = std::sqrt(a_sh.w * a_sh.w + a_sh.y * a_sh.y + a_sh.z * a_sh.z);
	const float axisX = axisLength > 0.0f ? a_sh.w / axisLength : 0.0f;
	const float axisY = axisLength > 0.0f ? a_sh.y / axisLength : 0.0f;
	const float axisZ = axisLength > 0.0f ? a_sh.z / axisLength : 0.0f;

	float ratio = std::fabs(-a_sh.w * axisX - a_sh.y * axisY + a_sh.z * axisZ);
	ratio /= a_sh.x;
	const float zonalL2Coeff = a_sh.x * (0.08f * ratio + 0.6f * ratio * ratio);

	const float fZ = axisX * a_dirX + axisY * a_dirY + axisZ * a_dirZ;
	const float zhDir = std::sqrt(5.0f / (16.0f * pi)) * (3.0f * fZ * fZ - 1.0f);

	// The cosine lobe, convolved with the SH: the product integral is the dot product.
	const float lobeX = 0.8862269254527580137f;
	const float lobeY = -1.0233267079464884985f * a_dirY;
	const float lobeZ = 1.0233267079464884985f * a_dirZ;
	const float lobeW = -1.0233267079464884985f * a_dirX;
	float result = a_sh.x * lobeX + a_sh.y * lobeY + a_sh.z * lobeZ + a_sh.w * lobeW;
	result += 0.25f * zonalL2Coeff * zhDir;
	return std::max(0.0f, result);
}

static Vec4 OracleScreenSpaceIndirect(const Vec4& a_sh, const Vec4& a_coCg, float a_dirX, float a_dirY, float a_dirZ)
{
	const float ilY = OracleSHHallucinateZH3Irradiance(a_sh, a_dirX, a_dirY, a_dirZ);
	const float tmp = ilY - a_coCg.y;
	Vec4 indirect;
	indirect.x = std::max(0.0f, tmp + a_coCg.x);
	indirect.y = std::max(0.0f, ilY + a_coCg.y);
	indirect.z = std::max(0.0f, tmp - a_coCg.x);
	indirect.w = 1.0f;
	return indirect;
}

// The SH basis at a direction, and the SH ambient that comes out of it.
//
// The deferred composite's ambient is
//
//   Color::Ambient(max(0, SharedData::GetAmbient(normalWS)))
//
// and GetAmbient is SphericalHarmonics::Unproject over the three SH coefficient
// vectors the shared data block carries. Written out here from the formula, never
// calling the shader's helper.
static Vec4 OracleShEvaluate(float a_x, float a_y, float a_z)
{
	Vec4 result;
	result.x = 0.28209479177387814347403972578039f;
	result.y = -0.48860251190291992158638462283836f * a_y;
	result.z = 0.48860251190291992158638462283836f * a_z;
	result.w = -0.48860251190291992158638462283836f * a_x;
	return result;
}

static float OracleDot(const Vec4& a, const Vec4& b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

static Vec4 OracleUnproject(const Vec4& a_shR, const Vec4& a_shG, const Vec4& a_shB, const Vec4& a_dir)
{
	const Vec4 basis = OracleShEvaluate(a_dir.x, a_dir.y, a_dir.z);
	Vec4 result;
	result.x = OracleDot(a_shR, basis);
	result.y = OracleDot(a_shG, basis);
	result.z = OracleDot(a_shB, basis);
	result.w = 0.0f;
	return result;
}

// The composite's ambient correction, Color::Ambient: the ambient gamma and the
// ambient multiplier when the linear lighting is on, and nothing at all when it is
// not.
static Vec4 OracleAmbient(const Vec4& a_color, bool a_linearLighting, float a_gamma, float a_mult)
{
	Vec4 result;
	const float channels[3] = { a_color.x, a_color.y, a_color.z };
	float out[3];
	for (int i = 0; i < 3; ++i) {
		out[i] = a_linearLighting
			? std::pow(std::fabs(channels[i]), a_gamma) * a_mult
			: channels[i];
	}
	result.x = out[0];
	result.y = out[1];
	result.z = out[2];
	result.w = 0.0f;
	return result;
}

// The sky's visibility out of a probe's SH, the way the skylighting feature computes
// it: the SH is convolved with the cosine lobe of the normal, and the visibility is
// mixed with the minimum the feature allows.
//
//   visibility = saturate(dot(sh, cosineLobe(normal)) / PI)
//   result     = lerp(MinDiffuseVisibility, 1, visibility)
//
// Written out here from the formula, never calling the shader's helper.
static float OracleProbeVisibility(const Vec4& a_sh, float a_dirX, float a_dirY, float a_dirZ, float a_minVisibility)
{
	const float lobeX = 0.8862269254527580137f;
	const float lobeY = -1.0233267079464884985f * a_dirY;
	const float lobeZ = 1.0233267079464884985f * a_dirZ;
	const float lobeW = -1.0233267079464884985f * a_dirX;
	const float integral = a_sh.x * lobeX + a_sh.y * lobeY + a_sh.z * lobeZ + a_sh.w * lobeW;
	const float visibility = std::min(std::max(integral / 3.14159265358979323846f, 0.0f), 1.0f);
	return a_minVisibility + (1.0f - a_minVisibility) * visibility;
}

// How far two numbers may differ. The lighting is a handful of multiplies and one
// lerp, so the two sides agree to the last bit on any sane hardware - but the
// tolerance keeps a rounding difference from failing the run.
static bool Close(float a_actual, float a_expected)
{
	const float difference = std::fabs(a_actual - a_expected);
	const float magnitude = std::max(1.0f, std::fabs(a_expected));
	return difference <= 1e-5f * magnitude;
}

static bool Close(const Vec4& a_actual, const Vec4& a_expected)
{
	return Close(a_actual.x, a_expected.x)
		&& Close(a_actual.y, a_expected.y)
		&& Close(a_actual.z, a_expected.z)
		&& Close(a_actual.w, a_expected.w);
}

// NaN is not equal to itself, so a value comparison would report the layout as broken
// for the cases that carry one. The bits are what has to match.
static bool SameValue(float a, float b)
{
	return std::memcmp(&a, &b, sizeof(float)) == 0;
}

static bool SameValue(const Vec4& a_actual, const Vec4& a_expected)
{
	return SameValue(a_actual.x, a_expected.x)
		&& SameValue(a_actual.y, a_expected.y)
		&& SameValue(a_actual.z, a_expected.z)
		&& SameValue(a_actual.w, a_expected.w);
}

// ---------------------------------------------------------------------------
// The case table. The expectation is written out by hand for every case.
// ---------------------------------------------------------------------------

struct NamedCase
{
	const char* name;
	Case c;
	Vec4 expectedMaterial;
	Vec4 expectedFactor;
	Vec4 expectedLitMaterial;
};

// The lighting terms the cases share. The numbers are chosen so that the expectations
// below can be worked out by hand.
static const Vec4 AMBIENT = { 0.20f, 0.25f, 0.30f, 0.0f };
static const Vec4 DIRECTIONAL = { 0.80f, 0.60f, 0.40f, 0.0f };
static const Vec4 INDIRECT = { 0.10f, 0.05f, 0.02f, 0.0f };
static const float SHADOW_READING = 0.25;

static Case MakeCase(const Vec4& a_sample, const Vec4& a_tint,
	const Vec4& a_ambient, const Vec4& a_directional,
	float a_shadowReading, float a_shadowStrength,
	const Vec4& a_indirect, float a_visibility,
	float a_litAmount, float a_emissive,
	unsigned a_requested, unsigned a_hasSprite, unsigned a_overrideToEmitter, unsigned a_keepSource)
{
	Case c{};
	c.sample = a_sample;
	c.tint = a_tint;
	c.ambient = a_ambient;
	c.directional = a_directional;
	c.shadow = { a_shadowReading, a_shadowStrength, 0.0f, 0.0f };
	c.indirect = a_indirect;
	c.visibility = { a_visibility, 0.0f, 0.0f, 0.0f };
	c.emissive = { a_emissive, 0.0f, 0.0f, 0.0f };
	c.litAmount = a_litAmount;
	c.requestedSpriteColour = a_requested;
	c.hasSprite = a_hasSprite;
	c.overrideToEmitterColour = a_overrideToEmitter;
	c.keepSourceColour = a_keepSource;
	return c;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string binPath = argc > 1 ? argv[1] : "lighting_probe.bin";
	// Which compiled variant of the production helper this blob is. The game ships
	// three: the pixel shader is compiled with the SSGI define when the SSGI feature
	// is loaded, without it when it is not, and with the skylighting define as well
	// when the skylighting feature is loaded.
	const std::string variant = argc > 2 ? argv[2] : "ssgi";
	// Where the digest of this run is written, so that the script can compare the
	// variants with each other byte for byte. The digest is the main run's answers
	// and nothing else: it carries no variant name, so the SSGI and the non-SSGI
	// variant have to produce the very same bytes.
	const std::string digestPath = argc > 3 ? argv[3] : std::string();
	const bool withSsgi = (variant == "ssgi") || (variant == "skylighting");
	const bool withSkylighting = (variant == "skylighting");

	// A premultiplied sprite that is NOT white: the straight colour is (0.6, 0.3, 0.15).
	const Vec4 SPRITE = { 0.30f, 0.15f, 0.075f, 0.50f };
	// A colour key that is NOT white and has an alpha of its own.
	const Vec4 TINT = { 0.80f, 0.40f, 0.20f, 0.50f };
	// The procedural fallback: premultiplied white, so its colour IS its coverage.
	const Vec4 PROCEDURAL = { 0.50f, 0.50f, 0.50f, 0.50f };
	const Vec4 ZERO = { 0.0f, 0.0f, 0.0f, 0.0f };
	const Vec4 NO_AMBIENT = { 0.0f, 0.0f, 0.0f, 0.0f };
	const Vec4 NO_DIRECTIONAL = { 0.0f, 0.0f, 0.0f, 0.0f };
	const Vec4 NO_INDIRECT = { 0.0f, 0.0f, 0.0f, 0.0f };
	// The lighting the shared terms produce: the shadow is at full strength, so the
	// directional light is scaled by 0.25, the sky is fully visible and the borrowed
	// screen space light is off.
	//
	//   (0.20 + 0.80 * 0.25, 0.25 + 0.60 * 0.25, 0.30 + 0.40 * 0.25)
	//   = (0.40, 0.40, 0.40)
	const Vec4 SHARED_FACTOR = { 0.40f, 0.40f, 0.40f, 1.0f };

	const std::vector<NamedCase> cases = {
		// The emitter's colour, at the three lit amounts and the three emissive
		// amounts. The material is the sprite's coverage times the colour key:
		// (0.2, 0.1, 0.05) with a coverage of 0.25.
		//
		// The factor is (0.40, 0.40, 0.40), so the factor that is applied is
		// 1 + (0.40 - 1) * lit + emissive.
		{ "the emitter's colour / lit 0 / emissive 0", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.20f, 0.10f, 0.05f, 0.25f } },
		{ "the emitter's colour / lit 0.5 / emissive 0", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.5f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.14f, 0.07f, 0.035f, 0.25f } },
		{ "the emitter's colour / lit 1 / emissive 0", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.08f, 0.04f, 0.02f, 0.25f } },
		// The emissive term on its own: the particle takes none of the scene's light
		// and still glows. The factor that is applied is 1 + 0.5 and 1 + 1.
		{ "the emitter's colour / lit 0 / emissive 0.5", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.0f, 0.5f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.30f, 0.15f, 0.075f, 0.25f } },
		{ "the emitter's colour / lit 0 / emissive 1", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.0f, 1.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.40f, 0.20f, 0.10f, 0.25f } },
		// The emissive term on top of the scene's light: the two are added, not
		// exchanged. The factor that is applied is 0.70 + 0.5 and 0.70 + 1.
		{ "the emitter's colour / lit 0.5 / emissive 0.5", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.5f, 0.5f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.24f, 0.12f, 0.06f, 0.25f } },
		{ "the emitter's colour / lit 0.5 / emissive 1", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.5f, 1.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.34f, 0.17f, 0.085f, 0.25f } },
		{ "the emitter's colour / lit 1 / emissive 0.5", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 1.0f, 0.5f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.18f, 0.09f, 0.045f, 0.25f } },
		{ "the emitter's colour / lit 1 / emissive 1", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 1.0f, 1.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.28f, 0.14f, 0.07f, 0.25f } },

		// The sprite's own colour, at the three lit amounts. The emitter's RGB is
		// dropped and the sprite's premultiplied colour is the material:
		// (0.15, 0.075, 0.0375) with a coverage of 0.25.
		{ "the sprite's colour / lit 0", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.0f, 0.0f, 1, 1, 0, 0),
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, SHARED_FACTOR, { 0.15f, 0.075f, 0.0375f, 0.25f } },
		{ "the sprite's colour / lit 0.5", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.5f, 0.0f, 1, 1, 0, 0),
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, SHARED_FACTOR, { 0.105f, 0.0525f, 0.02625f, 0.25f } },
		{ "the sprite's colour / lit 1", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 1.0f, 0.0f, 1, 1, 0, 0),
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, SHARED_FACTOR, { 0.06f, 0.03f, 0.015f, 0.25f } },
		// The emissive term with the sprite's own colour: 0.15 * (0.40 + 1).
		{ "the sprite's colour / lit 1 / emissive 1", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 1.0f, 1.0f, 1, 1, 0, 0),
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, SHARED_FACTOR, { 0.21f, 0.105f, 0.0525f, 0.25f } },

		// The shadow strength 0: the directional light is not shadowed at all, so the
		// factor is (1.00, 0.85, 0.70).
		{ "the shadow strength 0", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 0.0f, NO_INDIRECT, 1.0f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 1.00f, 0.85f, 0.70f, 1.0f }, { 0.20f, 0.085f, 0.035f, 0.25f } },
		// The shadow strength 1: the directional light is scaled by the shadow map's
		// reading, so the factor is (0.40, 0.40, 0.40).
		{ "the shadow strength 1", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, NO_INDIRECT, 1.0f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.40f, 0.40f, 0.40f, 1.0f }, { 0.08f, 0.04f, 0.02f, 0.25f } },
		// The sky's visibility: it scales the ambient only, so the factor is
		// (0.20 * 0.5 + 0.80, 0.25 * 0.5 + 0.60, 0.30 * 0.5 + 0.40).
		{ "the sky's visibility", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 0.0f, NO_INDIRECT, 0.5f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.90f, 0.725f, 0.55f, 1.0f }, { 0.18f, 0.0725f, 0.0275f, 0.25f } },
		// The borrowed screen space light on its own: its weight is zero, so the
		// factor is NOTHING at all. If the term were alive this factor would be
		// (0.05, 0.025, 0.01) and the case would fail.
		{ "the borrowed indirect light alone", MakeCase(SPRITE, TINT, NO_AMBIENT, NO_DIRECTIONAL, SHADOW_READING, 0.0f, INDIRECT, 1.0f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f, 0.25f } },
		// A bright scene: the lighting is larger than one, and the sprite gets
		// brighter with it.
		{ "a bright scene", MakeCase(SPRITE, TINT, { 1.5f, 1.5f, 1.5f, 0.0f }, { 1.0f, 1.0f, 1.0f, 0.0f }, 1.0f, 1.0f, NO_INDIRECT, 1.0f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 2.50f, 2.50f, 2.50f, 1.0f }, { 0.50f, 0.25f, 0.125f, 0.25f } },
		// An HDR emission: the particle is brighter than its own colour, and the
		// scene's light is still there: 0.40 + 2.
		{ "an HDR emission", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, NO_INDIRECT, 1.0f, 1.0f, 2.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.48f, 0.24f, 0.12f, 0.25f } },
		// An emissive particle in a scene with no light at all: the factor is zero,
		// so the factor that is applied is 0 + 1 and the particle keeps its colour.
		{ "an emissive particle in the dark", MakeCase(SPRITE, TINT, AMBIENT, NO_DIRECTIONAL, SHADOW_READING, 0.0f, NO_INDIRECT, 0.0f, 1.0f, 1.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.20f, 0.10f, 0.05f, 0.25f } },

		// An emitter WITHOUT a sprite: the procedural fallback has no colour of its own
		// and keeps the emitter's colour either way.
		{ "no sprite", MakeCase(PROCEDURAL, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 1.0f, 0.0f, 1, 0, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.08f, 0.04f, 0.02f, 0.25f } },
		// The legacy "ignore DDS RGB" diagnostic asks for the emitter's colour, so it
		// wins over the switch.
		{ "the legacy override", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.5f, 0.0f, 1, 1, 1, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, SHARED_FACTOR, { 0.14f, 0.07f, 0.035f, 0.25f } },
		// The stage diagnostic's fixed input is the diagnostic's OWN colour: it survives
		// the emitter's colour mode, and the colour key still applies to it.
		{ "the fixed input survives", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 0.5f, 0.0f, 0, 1, 0, 1),
			{ 0.12f, 0.03f, 0.0075f, 0.25f }, SHARED_FACTOR, { 0.084f, 0.021f, 0.00525f, 0.25f } },
		// A zero coverage: nothing comes out, and nothing comes out as a NaN.
		{ "zero coverage", MakeCase(ZERO, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, INDIRECT, 1.0f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.0f, 0.0f, 0.0f, 0.0f }, SHARED_FACTOR, { 0.0f, 0.0f, 0.0f, 0.0f } },

		// The sky is hidden: the ambient is gone and only the sun is left.
		{ "the sky is hidden", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 0.0f, NO_INDIRECT, 0.0f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.80f, 0.60f, 0.40f, 1.0f }, { 0.16f, 0.06f, 0.02f, 0.25f } },
		// The sky and the shadow together: the ambient is halved and the sun is
		// scaled by the shadow map's reading.
		// (0.20 * 0.5 + 0.80 * 0.25, 0.25 * 0.5 + 0.60 * 0.25, 0.30 * 0.5 + 0.40 * 0.25)
		{ "the sky and the shadow together", MakeCase(SPRITE, TINT, AMBIENT, DIRECTIONAL, SHADOW_READING, 1.0f, NO_INDIRECT, 0.5f, 1.0f, 0.0f, 0, 1, 0, 0),
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.30f, 0.275f, 0.25f, 1.0f }, { 0.06f, 0.0275f, 0.0125f, 0.25f } },
	};

	// The D3D side: a WARP device, the cases in, the results out.
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
	std::printf("probe: creating the device (WARP)\n");
	// The feature level is not asked for: the Windows SDKs disagree about the name of
	// its type, and the probe has no use for the answer anyway - the device may be
	// NULL, and then the runtime picks the highest level it supports.
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
	if (FAILED(hr)) {
		std::printf("D3D11CreateDevice failed: 0x%08lx\n", hr);
		return 1;
	}

	std::ifstream file(binPath, std::ios::binary);
	if (!file) {
		std::printf("cannot open %s\n", binPath.c_str());
		return 1;
	}
	const std::vector<char> code((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	if (code.size() < 4 || code[0] != 'D' || code[1] != 'X' || code[2] != 'B' || code[3] != 'C') {
		std::printf("probe: the blob is not a DXBC container\n");
		return 1;
	}
	ID3D11ComputeShader* shader = nullptr;
	hr = device->CreateComputeShader(code.data(), code.size(), nullptr, &shader);
	if (FAILED(hr) || !shader) {
		std::printf("CreateComputeShader failed: 0x%08lx\n", hr);
		return 1;
	}

	const UINT count = static_cast<UINT>(cases.size());

	std::vector<Case> caseData;
	caseData.reserve(count);
	for (const auto& named : cases)
		caseData.push_back(named.c);

	D3D11_BUFFER_DESC desc{};
	desc.ByteWidth = sizeof(Case) * count;
	desc.Usage = D3D11_USAGE_DYNAMIC;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	desc.StructureByteStride = sizeof(Case);
	ID3D11Buffer* caseBuffer = nullptr;
	hr = device->CreateBuffer(&desc, nullptr, &caseBuffer);
	if (FAILED(hr) || !caseBuffer) {
		std::printf("CreateBuffer(case) failed: 0x%08lx\n", hr);
		return 1;
	}

	D3D11_MAPPED_SUBRESOURCE mapped{};
	hr = context->Map(caseBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
	if (FAILED(hr)) {
		std::printf("Map failed: 0x%08lx\n", hr);
		return 1;
	}
	std::memcpy(mapped.pData, caseData.data(), sizeof(Case) * count);
	context->Unmap(caseBuffer, 0);

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = DXGI_FORMAT_UNKNOWN;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	srvDesc.Buffer.NumElements = count;
	ID3D11ShaderResourceView* caseSRV = nullptr;
	hr = device->CreateShaderResourceView(caseBuffer, &srvDesc, &caseSRV);
	if (FAILED(hr) || !caseSRV) {
		std::printf("CreateSRV(case) failed: 0x%08lx\n", hr);
		return 1;
	}

	D3D11_BUFFER_DESC outDesc{};
	outDesc.ByteWidth = sizeof(Output) * count;
	outDesc.Usage = D3D11_USAGE_DEFAULT;
	outDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	outDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	outDesc.StructureByteStride = sizeof(Output);
	ID3D11Buffer* outBuffer = nullptr;
	hr = device->CreateBuffer(&outDesc, nullptr, &outBuffer);
	if (FAILED(hr) || !outBuffer) {
		std::printf("CreateBuffer(out) failed: 0x%08lx\n", hr);
		return 1;
	}

	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
	uavDesc.Format = DXGI_FORMAT_UNKNOWN;
	uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	uavDesc.Buffer.NumElements = count;
	ID3D11UnorderedAccessView* outUAV = nullptr;
	hr = device->CreateUnorderedAccessView(outBuffer, &uavDesc, &outUAV);
	if (FAILED(hr) || !outUAV) {
		std::printf("CreateUAV(out) failed: 0x%08lx\n", hr);
		return 1;
	}

	D3D11_BUFFER_DESC readDesc{};
	readDesc.ByteWidth = sizeof(Output) * count;
	readDesc.Usage = D3D11_USAGE_STAGING;
	readDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Buffer* readBuffer = nullptr;
	hr = device->CreateBuffer(&readDesc, nullptr, &readBuffer);
	if (FAILED(hr) || !readBuffer) {
		std::printf("CreateBuffer(read) failed: 0x%08lx\n", hr);
		return 1;
	}

	// The three constant blocks the probe binds: the shared data block (the SH ambient
	// and the directional light), the feature data block (the linear lighting settings
	// and the skylighting settings) and the per frame block. A block that is not bound
	// is not guaranteed to read as zero, so all three are bound explicitly.
	//
	// The blocks are bigger than any of the three, so one size serves all of them.
	//
	// The blocks are written as BYTES, not as floats: the settings that switch the
	// linear lighting on are an unsigned, and a float 1.0 written into an unsigned
	// field is 1065353216, not 1. The helpers below keep the two apart.
	const UINT kBlockByteCount = 8192;

	D3D11_BUFFER_DESC blockDesc{};
	blockDesc.ByteWidth = kBlockByteCount;
	blockDesc.Usage = D3D11_USAGE_DYNAMIC;
	blockDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	blockDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

	// Writes a block's bytes into a constant buffer. The blocks are dynamic, because
	// the feature data block is written twice: once with the discovery pattern and
	// once with the settings the run needs.
	auto writeBlock = [&](ID3D11Buffer* a_buffer, const std::vector<uint8_t>& a_bytes) -> bool {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		HRESULT writeHr = context->Map(a_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(writeHr)) {
			std::printf("Map(block) failed: 0x%08lx\n", writeHr);
			return false;
		}
		std::memcpy(mapped.pData, a_bytes.data(), a_bytes.size());
		context->Unmap(a_buffer, 0);
		return true;
	};

	auto createBlock = [&](ID3D11Buffer** a_buffer) -> bool {
		HRESULT createHr = device->CreateBuffer(&blockDesc, nullptr, a_buffer);
		if (FAILED(createHr) || !*a_buffer) {
			std::printf("CreateBuffer(block) failed: 0x%08lx\n", createHr);
			return false;
		}
		return true;
	};

	auto putFloat = [](std::vector<uint8_t>& a_bytes, UINT a_offset, float a_value) {
		std::memcpy(&a_bytes[a_offset], &a_value, sizeof(float));
	};

	auto putUInt = [](std::vector<uint8_t>& a_bytes, UINT a_offset, UINT a_value) {
		std::memcpy(&a_bytes[a_offset], &a_value, sizeof(UINT));
	};

	ID3D11Buffer* sharedDataBuffer = nullptr;
	ID3D11Buffer* featureDataBuffer = nullptr;
	ID3D11Buffer* zeroBuffer = nullptr;
	if (!createBlock(&sharedDataBuffer) || !createBlock(&featureDataBuffer) || !createBlock(&zeroBuffer))
		return 1;

	// The shared data block: the SH ambient coefficients, the direction of the sun and
	// the sun's own colour.
	//
	// The offsets are the ones the shared data cbuffer puts them at (WaterData[25]
	// and the ten float4s after it take 560 bytes, the scalars after those take 36,
	// and the three SH vectors are float4 aligned from there). They are CHECKED by
	// the run: the shader reports the ambient it unprojects and the oracle predicts
	// it from the coefficients written here, so a wrong offset fails the run
	// instead of quietly testing nothing.
	const UINT kAmbientShROffset = 608;
	const UINT kAmbientShGOffset = 624;
	const UINT kAmbientShBOffset = 640;
	// The direction of the sun: the shared data block carries the direction TOWARDS
	// the light, so a normal that faces the sun has a cosine term of one.
	const UINT kDirLightDirectionOffset = 400;
	const UINT kDirLightColorOffset = 416;

	// The coefficients are chosen so that the ambient is NOT zero and so that one of
	// its components is NEGATIVE. The production helper clamps it at zero before the
	// composite's correction, and a positive-only ambient would not notice that
	// clamp at all.
	//
	// They are also chosen so that the ambient taken with the world's up is NOT the
	// same as the ambient taken with any other normal: that is what makes the
	// "the ambient is taken with another normal" fault visible.
	const Vec4 kAmbientShR = { -1.0f, 0.0f, 0.0f, 0.0f };
	const Vec4 kAmbientShG = { 2.0f, 0.0f, 0.0f, 0.0f };
	const Vec4 kAmbientShB = { 0.0f, 0.0f, 3.0f, 0.0f };
	// The sun points along +Z. Nothing takes a cosine term any more, so the
	// direction does not reach the lighting - it is here to prove that.
	const Vec4 kDirLightDirection = { 0.0f, 0.0f, 1.0f, 0.0f };
	const Vec4 kDirLightColor = { 0.8f, 0.6f, 0.4f, 0.0f };

	std::vector<uint8_t> sharedBytes(kBlockByteCount, 0);
	std::memcpy(&sharedBytes[kAmbientShROffset], &kAmbientShR, sizeof(float) * 4);
	std::memcpy(&sharedBytes[kAmbientShGOffset], &kAmbientShG, sizeof(float) * 4);
	std::memcpy(&sharedBytes[kAmbientShBOffset], &kAmbientShB, sizeof(float) * 4);
	std::memcpy(&sharedBytes[kDirLightDirectionOffset], &kDirLightDirection, sizeof(float) * 4);
	std::memcpy(&sharedBytes[kDirLightColorOffset], &kDirLightColor, sizeof(float) * 4);

	if (!writeBlock(sharedDataBuffer, sharedBytes))
		return 1;

	if (!writeBlock(zeroBuffer, std::vector<uint8_t>(kBlockByteCount, 0)))
		return 1;

	// The screen space textures, in TWO sets.
	//
	// The screen space indirect light is borrowed from the BACKGROUND pixel, so it
	// must not reach the particle. The two sets hold COMPLETELY DIFFERENT values, so
	// a run with the second set bound has to answer exactly like the run with the
	// first one. Every texel of the second set differs from the first one, and the
	// texels inside one set differ from each other too - so the screen pixel the
	// probe reads cannot change the answer either.
	//
	// The format is a 32 bit float one rather than the production's 8 bit unorm and 16
	// bit float: the decode is what is under test here, and a float format keeps the
	// texture's value exact, so the oracle does not have to model the format's
	// precision.
	const Vec4 kShValue = { 0.4f, 0.1f, 0.2f, 0.3f };
	const Vec4 kShValueOther = { 0.05f, 0.2f, 0.35f, 0.15f };
	const Vec4 kCoCgValue = { 0.05f, -0.02f, 0.0f, 0.0f };
	const Vec4 kCoCgValueOther = { 0.2f, 0.1f, 0.0f, 0.0f };
	// The second set: every value is different again.
	const Vec4 kShValueSetB = { 0.9f, 0.4f, 0.1f, 0.05f };
	const Vec4 kShValueSetBOther = { 0.2f, 0.3f, 0.05f, 0.25f };
	const Vec4 kCoCgValueSetB = { -0.1f, 0.15f, 0.0f, 0.0f };
	const Vec4 kCoCgValueSetBOther = { 0.01f, -0.05f, 0.0f, 0.0f };
	// The screen space AO, which the particle pass does NOT read any more: it
	// describes the opaque surface BEHIND the sprite. Two of them are bound anyway,
	// with different values, and the answers have to be the same.
	const float kAoValue = 0.25f;
	const float kAoValueOther = 0.9f;

	const UINT textureSize = 4;
	ID3D11Texture2D* aoTexture = nullptr;
	ID3D11Texture2D* aoTextureOther = nullptr;
	ID3D11Texture2D* shTexture = nullptr;
	ID3D11Texture2D* shTextureOther = nullptr;
	ID3D11Texture2D* coCgTexture = nullptr;
	ID3D11Texture2D* coCgTextureOther = nullptr;
	ID3D11ShaderResourceView* aoSRV = nullptr;
	ID3D11ShaderResourceView* aoSRVOther = nullptr;
	ID3D11ShaderResourceView* shSRV = nullptr;
	ID3D11ShaderResourceView* shSRVOther = nullptr;
	ID3D11ShaderResourceView* coCgSRV = nullptr;
	ID3D11ShaderResourceView* coCgSRVOther = nullptr;
	{
		D3D11_TEXTURE2D_DESC texDesc{};
		texDesc.Width = textureSize;
		texDesc.Height = textureSize;
		texDesc.MipLevels = 1;
		texDesc.ArraySize = 1;
		texDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		SetSingleSample(texDesc);
		texDesc.Usage = D3D11_USAGE_IMMUTABLE;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		// The pixel the probe reads is (0, 0) and the second one is (1, 1). They hold
		// different values inside one set, and the whole second set holds different
		// values again.
		std::vector<float> aoPixels(textureSize * textureSize * 4, 0.0f);
		std::vector<float> aoPixelsOther(textureSize * textureSize * 4, 0.0f);
		std::vector<float> shPixels(textureSize * textureSize * 4, 0.0f);
		std::vector<float> shPixelsOther(textureSize * textureSize * 4, 0.0f);
		std::vector<float> coCgPixels(textureSize * textureSize * 4, 0.0f);
		std::vector<float> coCgPixelsOther(textureSize * textureSize * 4, 0.0f);
		aoPixels[0] = kAoValue;
		aoPixelsOther[0] = kAoValueOther;
		shPixels[0] = kShValue.x;
		shPixels[1] = kShValue.y;
		shPixels[2] = kShValue.z;
		shPixels[3] = kShValue.w;
		shPixelsOther[0] = kShValueSetBOther.x;
		shPixelsOther[1] = kShValueSetBOther.y;
		shPixelsOther[2] = kShValueSetBOther.z;
		shPixelsOther[3] = kShValueSetBOther.w;
		coCgPixels[0] = kCoCgValue.x;
		coCgPixels[1] = kCoCgValue.y;
		coCgPixelsOther[0] = kCoCgValueSetBOther.x;
		coCgPixelsOther[1] = kCoCgValueSetBOther.y;

		// The texel (1, 1) of the first set holds the "other" values, so the screen
		// pixel the probe reads cannot change the answer.
		const UINT secondPixel = (1 * textureSize + 1) * 4;
		shPixels[secondPixel + 0] = kShValueOther.x;
		shPixels[secondPixel + 1] = kShValueOther.y;
		shPixels[secondPixel + 2] = kShValueOther.z;
		shPixels[secondPixel + 3] = kShValueOther.w;
		coCgPixels[secondPixel + 0] = kCoCgValueOther.x;
		coCgPixels[secondPixel + 1] = kCoCgValueOther.y;
		// And the texel (0, 0) of the second set holds the second set's own values.
		shPixelsOther[0] = kShValueSetB.x;
		shPixelsOther[1] = kShValueSetB.y;
		shPixelsOther[2] = kShValueSetB.z;
		shPixelsOther[3] = kShValueSetB.w;
		coCgPixelsOther[0] = kCoCgValueSetB.x;
		coCgPixelsOther[1] = kCoCgValueSetB.y;

		D3D11_SUBRESOURCE_DATA aoData{};
		aoData.pSysMem = aoPixels.data();
		aoData.SysMemPitch = textureSize * 4 * sizeof(float);
		D3D11_SUBRESOURCE_DATA aoDataOther{};
		aoDataOther.pSysMem = aoPixelsOther.data();
		aoDataOther.SysMemPitch = textureSize * 4 * sizeof(float);
		D3D11_SUBRESOURCE_DATA shData{};
		shData.pSysMem = shPixels.data();
		shData.SysMemPitch = textureSize * 4 * sizeof(float);
		D3D11_SUBRESOURCE_DATA shDataOther{};
		shDataOther.pSysMem = shPixelsOther.data();
		shDataOther.SysMemPitch = textureSize * 4 * sizeof(float);
		D3D11_SUBRESOURCE_DATA coCgData{};
		coCgData.pSysMem = coCgPixels.data();
		coCgData.SysMemPitch = textureSize * 4 * sizeof(float);
		D3D11_SUBRESOURCE_DATA coCgDataOther{};
		coCgDataOther.pSysMem = coCgPixelsOther.data();
		coCgDataOther.SysMemPitch = textureSize * 4 * sizeof(float);

		hr = device->CreateTexture2D(&texDesc, &aoData, &aoTexture);
		if (FAILED(hr) || !aoTexture) {
			std::printf("CreateTexture2D(ao) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateTexture2D(&texDesc, &aoDataOther, &aoTextureOther);
		if (FAILED(hr) || !aoTextureOther) {
			std::printf("CreateTexture2D(aoOther) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateTexture2D(&texDesc, &shData, &shTexture);
		if (FAILED(hr) || !shTexture) {
			std::printf("CreateTexture2D(sh) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateTexture2D(&texDesc, &shDataOther, &shTextureOther);
		if (FAILED(hr) || !shTextureOther) {
			std::printf("CreateTexture2D(shOther) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateTexture2D(&texDesc, &coCgData, &coCgTexture);
		if (FAILED(hr) || !coCgTexture) {
			std::printf("CreateTexture2D(cocg) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateTexture2D(&texDesc, &coCgDataOther, &coCgTextureOther);
		if (FAILED(hr) || !coCgTextureOther) {
			std::printf("CreateTexture2D(cocgOther) failed: 0x%08lx\n", hr);
			return 1;
		}

		hr = device->CreateShaderResourceView(aoTexture, nullptr, &aoSRV);
		if (FAILED(hr) || !aoSRV) {
			std::printf("CreateSRV(ao) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateShaderResourceView(aoTextureOther, nullptr, &aoSRVOther);
		if (FAILED(hr) || !aoSRVOther) {
			std::printf("CreateSRV(aoOther) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateShaderResourceView(shTexture, nullptr, &shSRV);
		if (FAILED(hr) || !shSRV) {
			std::printf("CreateSRV(sh) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateShaderResourceView(shTextureOther, nullptr, &shSRVOther);
		if (FAILED(hr) || !shSRVOther) {
			std::printf("CreateSRV(shOther) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateShaderResourceView(coCgTexture, nullptr, &coCgSRV);
		if (FAILED(hr) || !coCgSRV) {
			std::printf("CreateSRV(cocg) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateShaderResourceView(coCgTextureOther, nullptr, &coCgSRVOther);
		if (FAILED(hr) || !coCgSRVOther) {
			std::printf("CreateSRV(cocgOther) failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// The vertex AO, which the deferred composite divides the screen space occlusion
	// by. The particle pass does NOT read it any more - it is the occlusion of the
	// background pixel - so the run binds two different ones and the answers have to
	// be the same.
	//
	// The format is the production's own - a single unorm channel.
	const float kVertexAoValue = 0.1f;
	const float kVertexAoValueOther = 0.7f;
	ID3D11Texture2D* vertexAoTexture = nullptr;
	ID3D11Texture2D* vertexAoTextureOther = nullptr;
	ID3D11ShaderResourceView* vertexAoSRV = nullptr;
	ID3D11ShaderResourceView* vertexAoSRVOther = nullptr;
	{
		D3D11_TEXTURE2D_DESC texDesc{};
		texDesc.Width = textureSize;
		texDesc.Height = textureSize;
		texDesc.MipLevels = 1;
		texDesc.ArraySize = 1;
		texDesc.Format = DXGI_FORMAT_R16_UNORM;
		SetSingleSample(texDesc);
		texDesc.Usage = D3D11_USAGE_IMMUTABLE;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		std::vector<uint16_t> vertexAoPixels(textureSize * textureSize, 0);
		std::vector<uint16_t> vertexAoPixelsOther(textureSize * textureSize, 0);
		vertexAoPixels[0] = static_cast<uint16_t>(std::lround(kVertexAoValue * 65535.0f));
		vertexAoPixelsOther[0] = static_cast<uint16_t>(std::lround(kVertexAoValueOther * 65535.0f));

		D3D11_SUBRESOURCE_DATA vertexAoData{};
		vertexAoData.pSysMem = vertexAoPixels.data();
		vertexAoData.SysMemPitch = textureSize * sizeof(uint16_t);
		D3D11_SUBRESOURCE_DATA vertexAoDataOther{};
		vertexAoDataOther.pSysMem = vertexAoPixelsOther.data();
		vertexAoDataOther.SysMemPitch = textureSize * sizeof(uint16_t);

		hr = device->CreateTexture2D(&texDesc, &vertexAoData, &vertexAoTexture);
		if (FAILED(hr) || !vertexAoTexture) {
			std::printf("CreateTexture2D(vertexAo) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateTexture2D(&texDesc, &vertexAoDataOther, &vertexAoTextureOther);
		if (FAILED(hr) || !vertexAoTextureOther) {
			std::printf("CreateTexture2D(vertexAoOther) failed: 0x%08lx\n", hr);
			return 1;
		}

		hr = device->CreateShaderResourceView(vertexAoTexture, nullptr, &vertexAoSRV);
		if (FAILED(hr) || !vertexAoSRV) {
			std::printf("CreateSRV(vertexAo) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateShaderResourceView(vertexAoTextureOther, nullptr, &vertexAoSRVOther);
		if (FAILED(hr) || !vertexAoSRVOther) {
			std::printf("CreateSRV(vertexAoOther) failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// The skylighting probe grid.
	//
	// The real one is 256x256x128 cells of 16 bit floats - about 67 MB - and this probe
	// does not allocate it: the stand-in is a 4x4x4 grid with ONE value in every cell,
	// and the array origin is shifted so that the cells the probe's point reads land
	// inside it.
	//
	// What that covers and what it does not:
	//   * COVERED: the probe grid is really read, its SH is really convolved with the
	//     cosine lobe of the up normal, and the visibility really comes out of that.
	//     The value is the same in every cell, so the weighted average is that value
	//     and the oracle can predict it without modelling the grid's own geometry.
	//   * NOT COVERED: the grid's real geometry - the 39 unit cells, the array's
	//     extent, the cell that is picked for a given position, the interior's
	//     fallback. The stand-in answers "what does the helper do with the SH it
	//     read", not "does the helper read the right cell".
	//
	// The EMPTY grid is the second half of the probe's answer: the visibility falls
	// to the minimum the feature allows, and the ambient with it.
	const Vec4 kProbeSh = { 0.5f, 0.25f, 0.125f, 0.0625f };
	const UINT kProbeDim = 4;
	ID3D11Texture3D* probeTexture = nullptr;
	ID3D11Texture3D* probeTextureEmpty = nullptr;
	ID3D11ShaderResourceView* probeSRV = nullptr;
	ID3D11ShaderResourceView* probeSRVEmpty = nullptr;
	{
		D3D11_TEXTURE3D_DESC texDesc{};
		texDesc.Width = kProbeDim;
		texDesc.Height = kProbeDim;
		texDesc.Depth = kProbeDim;
		texDesc.MipLevels = 1;
		// The float format, not the half float one the feature uses: the probe's
		// values are then the values the host wrote, and the oracle does not have to
		// model a rounding it cannot see.
		texDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		SetSingleSample(texDesc);
		// The default usage and an update afterwards: the immutable usage is refused
		// for a 3D texture on the WARP device this probe runs on.
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		// The values are chosen so that they survive the format exactly: the oracle
		// does not have to model a rounding it cannot see.
		std::vector<float> probeTexels(kProbeDim * kProbeDim * kProbeDim * 4, 0.0f);
		for (UINT i = 0; i < kProbeDim * kProbeDim * kProbeDim; ++i) {
			probeTexels[i * 4 + 0] = kProbeSh.x;
			probeTexels[i * 4 + 1] = kProbeSh.y;
			probeTexels[i * 4 + 2] = kProbeSh.z;
			probeTexels[i * 4 + 3] = kProbeSh.w;
		}

		D3D11_SUBRESOURCE_DATA probeData{};
		probeData.pSysMem = probeTexels.data();
		probeData.SysMemSlicePitch = kProbeDim * kProbeDim * 4 * sizeof(float);

		hr = device->CreateTexture3D(&texDesc, nullptr, &probeTexture);
		if (FAILED(hr) || !probeTexture) {
			std::printf("CreateTexture3D(probe) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateTexture3D(&texDesc, nullptr, &probeTextureEmpty);
		if (FAILED(hr) || !probeTextureEmpty) {
			std::printf("CreateTexture3D(probeEmpty) failed: 0x%08lx\n", hr);
			return 1;
		}
		// The empty grid stays as it was created: zero.
		context->UpdateSubresource(probeTexture, 0, nullptr, probeData.pSysMem, probeData.SysMemSlicePitch, 0);

		hr = device->CreateShaderResourceView(probeTexture, nullptr, &probeSRV);
		if (FAILED(hr) || !probeSRV) {
			std::printf("CreateSRV(probe) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateShaderResourceView(probeTextureEmpty, nullptr, &probeSRVEmpty);
		if (FAILED(hr) || !probeSRVEmpty) {
			std::printf("CreateSRV(probeEmpty) failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// One dispatch and one read back. The texture bindings are a parameter, because
	// the runs differ in them: the first has the screen space textures, the vertex AO
	// and the probe grid bound, the second has a COMPLETELY DIFFERENT set of the
	// screen space textures (and has to answer the same), the third has an empty probe
	// grid, and the fourth has none of the screen space textures, which is the
	// degradation path.
	ID3D11ShaderResourceView* nullSRV = nullptr;
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	ID3D11ComputeShader* nullShader = nullptr;
	ID3D11ShaderResourceView* nullViews[3] = { nullptr, nullptr, nullptr };

	auto dispatchAndRead = [&](ID3D11ShaderResourceView* a_vertexAo, ID3D11ShaderResourceView** a_ssgi,
		ID3D11ShaderResourceView* a_probe, std::vector<Output>& a_results) -> bool {
		context->CSSetShader(shader, nullptr, 0);
		context->CSSetShaderResources(0, 1, &caseSRV);
		context->CSSetShaderResources(8, 1, &a_probe);
		context->CSSetShaderResources(9, 1, &a_vertexAo);
		context->CSSetShaderResources(10, 3, a_ssgi);
		context->CSSetConstantBuffers(5, 1, &sharedDataBuffer);
		context->CSSetConstantBuffers(6, 1, &featureDataBuffer);
		context->CSSetConstantBuffers(12, 1, &zeroBuffer);
		context->CSSetUnorderedAccessViews(0, 1, &outUAV, nullptr);
		context->Dispatch((count + 63) / 64, 1, 1);
		context->CSSetShader(nullShader, nullptr, 0);
		context->CSSetShaderResources(0, 1, &nullSRV);
		context->CSSetShaderResources(8, 1, &nullSRV);
		context->CSSetShaderResources(9, 1, &nullSRV);
		context->CSSetShaderResources(10, 3, nullViews);
		context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
		context->CopyResource(readBuffer, outBuffer);

		D3D11_MAPPED_SUBRESOURCE readback{};
		HRESULT mapHr = context->Map(readBuffer, 0, D3D11_MAP_READ, 0, &readback);
		if (FAILED(mapHr)) {
			std::printf("Map(read) failed: 0x%08lx\n", mapHr);
			return false;
		}
		std::memcpy(a_results.data(), readback.pData, sizeof(Output) * count);
		context->Unmap(readBuffer, 0);
		return true;
	};

	// ---------------------------------------------------------------------------
	// The discovery of where the settings live.
	//
	// The composite's ambient correction (Color::Ambient) only does anything when the
	// linear lighting is on, and the settings that switch it on are in Community
	// Shaders' own feature data block, at an offset this probe may not guess: a wrong
	// guess would silently test nothing.
	//
	// So the offset is DISCOVERED. The feature data block is filled with a pattern -
	// the n-th word holds the number n - and the shader reports the settings it reads.
	// The numbers it reports ARE the indices of the words that hold them.
	// ---------------------------------------------------------------------------
	UINT settingsBaseWord = 0;
	UINT skylightingBaseWord = 0;
	{
		std::vector<uint8_t> pattern(kBlockByteCount, 0);
		for (UINT i = 0; i < kBlockByteCount / sizeof(float); ++i)
			putFloat(pattern, i * sizeof(float), static_cast<float>(i));
		if (!writeBlock(featureDataBuffer, pattern))
			return 1;

		std::vector<Output> discovery(count);
		if (!dispatchAndRead(nullptr, nullViews, nullptr, discovery))
			return 1;

		const float reportedGamma = discovery[0].linearLighting.x;
		const float reportedMult = discovery[0].linearLighting.y;
		if (!(reportedGamma >= 0.0f && reportedGamma < static_cast<float>(kBlockByteCount / sizeof(float)))) {
			std::printf("the discovery failed: the ambient gamma reads as %.6f, which is not a word index\n", reportedGamma);
			return 1;
		}
		const UINT gammaWord = static_cast<UINT>(reportedGamma);
		const UINT multWord = static_cast<UINT>(reportedMult);

		// The ambient gamma is the eighth word of the settings structure and the
		// ambient multiplier the nineteenth, so the two are eleven words apart. That
		// CONFIRMS the discovery: if the two do not sit that far apart, the structure
		// is not the one this probe assumes and the run would be testing nothing.
		if (multWord != gammaWord + 11) {
			std::printf("the discovery failed: the ambient gamma is at word %u and the ambient multiplier at word %u, but the settings structure puts them eleven words apart\n",
				gammaWord, multWord);
			return 1;
		}
		if (gammaWord < 7) {
			std::printf("the discovery failed: the ambient gamma is at word %u, which is before the structure could start\n", gammaWord);
			return 1;
		}
		settingsBaseWord = gammaWord - 7;
		std::printf("the linear lighting settings: the structure starts at word %u, the ambient gamma at word %u\n", settingsBaseWord, gammaWord);

		// The skylighting settings are found the same way. The array's origin is four
		// words before the minimum visibility (the struct puts a four word valid
		// margin between them), and that distance CONFIRMS the discovery the same way
		// the linear lighting one does.
		const float reportedArrayOrigin = discovery[0].skylightingSettings.x;
		const float reportedMinVisibility = discovery[0].skylightingSettings.y;
		if (!(reportedArrayOrigin >= 0.0f && reportedArrayOrigin < static_cast<float>(kBlockByteCount / sizeof(float)))
			|| !(reportedMinVisibility >= 0.0f && reportedMinVisibility < static_cast<float>(kBlockByteCount / sizeof(float)))) {
			std::printf("the discovery failed: the skylighting settings read as (%.6f %.6f), which are not word indices\n", reportedArrayOrigin, reportedMinVisibility);
			return 1;
		}
		const UINT arrayOriginWord = static_cast<UINT>(reportedArrayOrigin);
		const UINT minVisibilityWord = static_cast<UINT>(reportedMinVisibility);
		if (minVisibilityWord != arrayOriginWord + 8) {
			std::printf("the discovery failed: the array origin is at word %u and the minimum visibility at word %u, but the settings structure puts them eight words apart\n",
				arrayOriginWord, minVisibilityWord);
			return 1;
		}
		if (arrayOriginWord < 24) {
			std::printf("the discovery failed: the array origin is at word %u, which is before the structure could start\n", arrayOriginWord);
			return 1;
		}
		skylightingBaseWord = arrayOriginWord - 24;
		std::printf("the skylighting settings: the structure starts at word %u, the array origin at word %u\n", skylightingBaseWord, arrayOriginWord);
	}

	// The settings the run needs: the linear lighting ON, with an ambient gamma that
	// is not one and an ambient multiplier that is not one, so the composite's
	// correction really changes the ambient and a helper that forgot it fails.
	//
	// The directional light's own settings are left alone: the directional light is
	// linear here, so its correction cannot change the answer, and those settings are
	// not the ones under test.
	//
	// The skylighting settings: the array's origin is shifted so that the cells the
	// probe's point reads land inside the small stand-in grid, and the minimum
	// visibility is left at zero - the grid says "nothing is visible there", which is
	// the extreme the probe has to be able to see.
	//
	// The block stays in scope: the run with the linear lighting off needs the very
	// same settings with ONE word changed, and it must not be a different scene.
	std::vector<uint8_t> featureBytes(kBlockByteCount, 0);
	{
		putUInt(featureBytes, (settingsBaseWord + 0) * sizeof(float), 1u);   // enableLinearLighting
		putUInt(featureBytes, (settingsBaseWord + 1) * sizeof(float), 1u);   // isDirLightLinear
		putFloat(featureBytes, (settingsBaseWord + 2) * sizeof(float), 1.0f); // dirLightMult
		putFloat(featureBytes, (settingsBaseWord + 3) * sizeof(float), 1.0f); // lightGamma
		putFloat(featureBytes, (settingsBaseWord + 7) * sizeof(float), 2.0f); // ambientGamma
		putFloat(featureBytes, (settingsBaseWord + 16) * sizeof(float), 1.0f);// directionalLightMult
		putFloat(featureBytes, (settingsBaseWord + 17) * sizeof(float), 1.0f);// pointLightMult
		putFloat(featureBytes, (settingsBaseWord + 18) * sizeof(float), 0.5f);// ambientMult
		// The array's origin: the probe's point reads the cells around (127, 127, 63)
		// of the real grid, and this shift maps them onto (0, 0, 0) of the stand-in.
		putUInt(featureBytes, (skylightingBaseWord + 24) * sizeof(float), 129u);
		putUInt(featureBytes, (skylightingBaseWord + 25) * sizeof(float), 129u);
		putUInt(featureBytes, (skylightingBaseWord + 26) * sizeof(float), 65u);
		if (!writeBlock(featureDataBuffer, featureBytes))
			return 1;
	}

	// The four runs.
	std::vector<Output> mainRun(count);
	std::vector<Output> otherTexturesRun(count);
	std::vector<Output> emptyProbeRun(count);
	std::vector<Output> withoutTextures(count);

	{
		ID3D11ShaderResourceView* ssgiViews[3] = { aoSRV, shSRV, coCgSRV };
		ID3D11ShaderResourceView* ssgiViewsOther[3] = { aoSRVOther, shSRVOther, coCgSRVOther };
		if (!dispatchAndRead(vertexAoSRV, ssgiViews, probeSRV, mainRun))
			return 1;
		if (!dispatchAndRead(vertexAoSRVOther, ssgiViewsOther, probeSRV, otherTexturesRun))
			return 1;
		if (!dispatchAndRead(vertexAoSRV, ssgiViews, probeSRVEmpty, emptyProbeRun))
			return 1;
		if (!dispatchAndRead(nullptr, nullViews, probeSRV, withoutTextures))
			return 1;
	}

	// The digest of this run: the main run's answers and nothing else. The script
	// compares the digests of the SSGI and the non-SSGI variant byte for byte, so
	// the borrowed term cannot change anything without the run failing.
	if (!digestPath.empty()) {
		std::ofstream digest(digestPath, std::ios::binary);
		if (!digest) {
			std::printf("cannot write the digest %s\n", digestPath.c_str());
			return 1;
		}
		digest.write(reinterpret_cast<const char*>(mainRun.data()), static_cast<std::streamsize>(sizeof(Output) * count));
		digest.close();
	}

	// The three answers have to agree.
	std::printf("\n%-44s %-26s %-26s %-26s %s\n", "case", "expected", "oracle", "shader", "result");
	bool allOk = true;
	for (UINT i = 0; i < count; ++i) {
		const Case& c = cases[i].c;
		const Output& o = mainRun[i];

		// The oracle's own answer.
		Vec4 oracleSample{};
		Vec4 oracleTint{};
		OracleSelect(c, oracleSample, oracleTint);
		const Vec4 oracleMaterial = OracleCompose(oracleSample, oracleTint);
		const Vec4 oracleFactor = OracleLightingFactor(c);
		const Vec4 oracleLit = OracleApplyLighting(oracleMaterial, oracleFactor, c.litAmount, c.emissive.x);

		const bool materialOk = Close(cases[i].expectedMaterial, o.material) && Close(oracleMaterial, o.material);
		const bool factorOk = Close(cases[i].expectedFactor, o.lightingFactor) && Close(oracleFactor, o.lightingFactor);
		const bool litOk = Close(cases[i].expectedLitMaterial, o.litMaterial) && Close(oracleLit, o.litMaterial);

		// The shader has to have read the case it was sent: a stride that does not match
		// would make every answer above meaningless.
		const bool layoutOk = SameValue(o.rawSample.x, c.sample.x) && SameValue(o.rawSample.y, c.sample.y)
			&& SameValue(o.rawSample.z, c.sample.z) && SameValue(o.rawSample.w, c.sample.w)
			&& SameValue(o.rawTint.x, c.tint.x) && SameValue(o.rawTint.y, c.tint.y)
			&& SameValue(o.rawTint.z, c.tint.z) && SameValue(o.rawTint.w, c.tint.w)
			&& SameValue(o.litAmount.x, c.litAmount) && SameValue(o.litAmount.y, c.emissive.x);

		const bool ok = materialOk && factorOk && litOk && layoutOk;
		allOk = allOk && ok;

		if (!layoutOk)
			std::printf("  layout: the shader read a sample (%.4f %.4f %.4f %.4f), a lit amount %.4f and an emissive amount %.4f, the case says (%.4f %.4f %.4f %.4f), %.4f and %.4f\n",
				o.rawSample.x, o.rawSample.y, o.rawSample.z, o.rawSample.w, o.litAmount.x, o.litAmount.y,
				c.sample.x, c.sample.y, c.sample.z, c.sample.w, c.litAmount, c.emissive.x);

		char expectedText[64];
		char oracleText[64];
		char shaderText[64];
		std::snprintf(expectedText, sizeof(expectedText), "%.4f %.4f %.4f %.4f", cases[i].expectedLitMaterial.x, cases[i].expectedLitMaterial.y, cases[i].expectedLitMaterial.z, cases[i].expectedLitMaterial.w);
		std::snprintf(oracleText, sizeof(oracleText), "%.4f %.4f %.4f %.4f", oracleLit.x, oracleLit.y, oracleLit.z, oracleLit.w);
		std::snprintf(shaderText, sizeof(shaderText), "%.4f %.4f %.4f %.4f", o.litMaterial.x, o.litMaterial.y, o.litMaterial.z, o.litMaterial.w);
		std::printf("%-44s %-26s %-26s %-26s %s\n", cases[i].name, expectedText, oracleText, shaderText,
			ok ? "ok" : (!layoutOk ? "LAYOUT_MISMATCH"
				: (!materialOk ? "MATERIAL_MISMATCH"
					: (!factorOk ? "FACTOR_MISMATCH" : "LIT_MISMATCH"))));
	}

	// The alpha does not move: the coverage of every case has to be the same for every
	// lit amount and every emissive amount, and the same before and after the
	// lighting.
	{
		bool alphaOk = true;
		for (UINT i = 0; i < count; ++i) {
			if (!SameValue(mainRun[i].litMaterial.w, mainRun[i].material.w)) {
				std::printf("  alpha: case %u changed its coverage (%.6f -> %.6f)\n", i, mainRun[i].material.w, mainRun[i].litMaterial.w);
				alphaOk = false;
			}
		}
		// The three lit amounts of the same emitter have to end up with the same
		// coverage: the emitter's colour at 0, 0.5 and 1.
		const float coverages[3] = { mainRun[0].litMaterial.w, mainRun[1].litMaterial.w, mainRun[2].litMaterial.w };
		for (int i = 1; i < 3; ++i) {
			if (!SameValue(coverages[i], coverages[0])) {
				std::printf("  alpha: the coverage changed with the lit amount (%.6f -> %.6f)\n", coverages[0], coverages[i]);
				alphaOk = false;
			}
		}
		// And so do the three emissive amounts: the coverage does not move with them
		// either.
		const float emissiveCoverages[3] = { mainRun[0].litMaterial.w, mainRun[3].litMaterial.w, mainRun[4].litMaterial.w };
		for (int i = 1; i < 3; ++i) {
			if (!SameValue(emissiveCoverages[i], emissiveCoverages[0])) {
				std::printf("  alpha: the coverage changed with the emissive amount (%.6f -> %.6f)\n", emissiveCoverages[0], emissiveCoverages[i]);
				alphaOk = false;
			}
		}
		std::printf("\nalpha coverage unchanged by the lighting: %s\n", alphaOk ? "ok" : "MISMATCH");
		allOk = allOk && alphaOk;
	}

	// The sky's visibility, needed by the runs below and by the run with the
	// linear lighting off. Without the skylighting feature there is no probe, so
	// the sky is fully visible and the ambient is not reduced. With it, the
	// visibility is the probe's own answer: the SH of the stand-in grid, convolved
	// with the cosine lobe of the up normal.
	const float minVisibility = 0.0f;
	const float expectedVisibility = withSkylighting
		? OracleProbeVisibility(kProbeSh, 0.0f, 0.0f, 1.0f, minVisibility)
		: 1.0f;

	// 1 / PI, the normalisation the opaque surfaces apply when the linear
	// lighting is on (Common/Color.hlsli:341-344).
	const float kInversePi = 1.0f / 3.14159265358979323846f;

	// The terms the shader gathers from the scene.
	//
	// The screen space term is borrowed from the BACKGROUND, so it must not be there
	// at all: the shader's gathered indirect light has to be zero even though the
	// bound textures carry something.
	//
	// The variant without the SSGI define has no screen space term at all, so the
	// neutral value is the only answer there is - in either run.
	{
		const Output& with = mainRun[0];
		const Output& without = withoutTextures[0];

		// What the borrowed term WOULD be, decoded the composite's way with the up
		// normal. It is computed so that the zero below is not an empty texture.
		const Vec4 decodedIndirect = OracleScreenSpaceIndirect(kShValue, kCoCgValue, 0.0f, 0.0f, 1.0f);

		// The ambient: the SH ambient, then the composite's correction on it. The
		// normal is the world's up, the same one the production helper uses.
		const Vec4 rawAmbient = OracleUnproject(kAmbientShR, kAmbientShG, kAmbientShB, Vec4{ 0.0f, 0.0f, 1.0f, 0.0f });
		Vec4 clampedAmbient = rawAmbient;
		clampedAmbient.x = std::max(0.0f, clampedAmbient.x);
		clampedAmbient.y = std::max(0.0f, clampedAmbient.y);
		clampedAmbient.z = std::max(0.0f, clampedAmbient.z);
		const Vec4 correctedAmbient = OracleAmbient(clampedAmbient, true, 2.0f, 0.5f);

		// The sky's visibility. Without the skylighting feature there is no probe, so
		// the sky is fully visible and the ambient is not reduced. With it, the
		// visibility is the probe's own answer: the SH of the stand-in grid, convolved
		// with the cosine lobe of the up normal. (Computed above, because the run
		// with the linear lighting off needs it as well.)
		// Outside the grid the sky is fully visible, whatever the grid holds.
		const float expectedOutsideVisibility = 1.0f;

		// The normalisation the particle's directional light gets.
		//
		// The scene hands out an IRRADIANCE that carries the linear lighting's PI
		// when the linear lighting is on and the light is not linear
		// (Common/Color.hlsli:221-225), and the opaque surfaces cancel that PI in
		// their BRDF: the diffuse is
		//
		//   lightColor * saturate(NdotL) * Color::VanillaNormalization()
		//
		// (Common/LightingEval.hlsli:136). The particle multiplies its lighting
		// factor into the sprite's colour and nothing divides it afterwards, so it
		// has to apply the surface's own normalisation - Color::VanillaNormalization(),
		// which is 1 / PI with the linear lighting ON and 1 with it OFF
		// (Common/Color.hlsli:341-344).
		//
		// The switch is a RUNTIME one (Common/Color.hlsli:7: #define ENABLE_LL
		// SharedData::linearLightingSettings.enableLinearLighting), and the host does
		// NOT guess it: reportedEnable is the value the SHADER read out of the
		// feature data block, so the oracle follows the shader's own state.
		const float reportedEnable = with.enableLinearLighting.x;
		const float expectedScale = reportedEnable != 0.0f ? kInversePi : 1.0f;
		const Vec4 expectedDirectional = {
			kDirLightColor.x * expectedScale,
			kDirLightColor.y * expectedScale,
			kDirLightColor.z * expectedScale,
			0.0f };

		// The borrowed term is off, so the gathered indirect light is nothing - and
		// the texture really does carry something, so this is not an empty texture
		// that reads as zero.
		const bool indirectOk = Close(0.0f, with.gatheredIndirect.x) && Close(0.0f, with.gatheredIndirect.y)
			&& Close(0.0f, with.gatheredIndirect.z);
		const bool decodedIndirectOk = decodedIndirect.x > 0.0f || decodedIndirect.y > 0.0f || decodedIndirect.z > 0.0f;
		const bool visibilityOk = Close(expectedVisibility, with.gatheredVisibility.x);
		const bool normalOk = Close(0.0f, with.upNormal.x) && Close(0.0f, with.upNormal.y) && Close(1.0f, with.upNormal.z);
		const bool outsideOk = Close(expectedOutsideVisibility, with.outsideVisibility.x);
		// The uncorrected ambient, and the corrected one. A helper that forgot the
		// composite's correction would report the first as the second.
		const bool rawAmbientOk = Close(rawAmbient, with.rawAmbient);
		const bool ambientOk = Close(correctedAmbient, with.gatheredAmbient);
		const bool settingsOk = Close(2.0f, with.linearLighting.x) && Close(0.5f, with.linearLighting.y);
		// The linear lighting's switch, as the shader reads it. This run has it ON,
		// and the oracle above follows it.
		const bool enableOk = Close(1.0f, with.enableLinearLighting.x);
		// The directional light, at the normalisation the particle applies: the
		// sun's colour the host's own oracle knows, with the surface's
		// normalisation applied.
		const bool directionalOk = Close(expectedDirectional.x, with.gatheredDirectional.x)
			&& Close(expectedDirectional.y, with.gatheredDirectional.y)
			&& Close(expectedDirectional.z, with.gatheredDirectional.z);
		// The unnormalised value the shader read, so a wrong NORMALISATION can be
		// told apart from a wrong colour.
		const bool rawDirectionalOk = Close(kDirLightColor.x, with.rawDirectional.x)
			&& Close(kDirLightColor.y, with.rawDirectional.y)
			&& Close(kDirLightColor.z, with.rawDirectional.z);
		// THE normalisation assertion: the gathered directional term is the
		// unnormalised one with the surface's normalisation applied. A helper
		// that divided by PI unconditionally is PI times too bright here, and a
		// helper that never divided is PI times too dark - both fail.
		const bool scaleOk = Close(with.rawDirectional.x * expectedScale, with.gatheredDirectional.x)
			&& Close(with.rawDirectional.y * expectedScale, with.gatheredDirectional.y)
			&& Close(with.rawDirectional.z * expectedScale, with.gatheredDirectional.z);
		// The factor a particle in full light gets, against the upper bound the
		// scene's own light allows: the ambient (scaled by the sky's visibility)
		// plus the directional irradiance at the scale the surfaces see it at. A
		// directional term that was not normalised does not fit under that bound.
		const Vec4 expectedFactorBound = {
			correctedAmbient.x * expectedVisibility + expectedDirectional.x,
			correctedAmbient.y * expectedVisibility + expectedDirectional.y,
			correctedAmbient.z * expectedVisibility + expectedDirectional.z,
			0.0f };
		const bool upperBoundOk = with.gatheredFactor.x <= expectedFactorBound.x + 1e-4f
			&& with.gatheredFactor.y <= expectedFactorBound.y + 1e-4f
			&& with.gatheredFactor.z <= expectedFactorBound.z + 1e-4f;
		const bool shadowOk = Close(1.0f, with.gatheredShadow.x) && Close(0.0f, with.gatheredShadow.y);

		const bool degradedIndirectOk = Close(0.0f, without.gatheredIndirect.x) && Close(0.0f, without.gatheredIndirect.y) && Close(0.0f, without.gatheredIndirect.z);

		// The empty probe grid: the sky says nothing, so the visibility falls to the
		// minimum the feature allows.
		const bool emptyProbeOk = withSkylighting
			? (Close(minVisibility, emptyProbeRun[0].gatheredVisibility.x) && Close(minVisibility, emptyProbeRun[0].otherPixelVisibility.x))
			: (Close(1.0f, emptyProbeRun[0].gatheredVisibility.x) && Close(1.0f, emptyProbeRun[0].otherPixelVisibility.x));

		std::printf("variant: %s\n", variant.c_str());
		std::printf("gathered indirect light   : expected (0 0 0) shader (%.6f %.6f %.6f) %s\n",
			with.gatheredIndirect.x, with.gatheredIndirect.y, with.gatheredIndirect.z,
			indirectOk ? "ok" : "MISMATCH");
		std::printf("the borrowed term's value  : expected non zero, the texture carries (%.6f %.6f %.6f) %s\n",
			decodedIndirect.x, decodedIndirect.y, decodedIndirect.z,
			decodedIndirectOk ? "ok" : "MISMATCH");
		std::printf("gathered visibility       : expected %.6f shader %.6f %s\n", expectedVisibility, with.gatheredVisibility.x, visibilityOk ? "ok" : "MISMATCH");
		std::printf("the lighting's normal     : expected (0 0 1) shader (%.6f %.6f %.6f) %s\n", with.upNormal.x, with.upNormal.y, with.upNormal.z, normalOk ? "ok" : "MISMATCH");
		std::printf("the visibility outside     : expected %.6f shader %.6f %s\n", expectedOutsideVisibility, with.outsideVisibility.x, outsideOk ? "ok" : "MISMATCH");
		std::printf("the empty probe grid       : expected %.6f shader %.6f %s\n", withSkylighting ? minVisibility : 1.0f, emptyProbeRun[0].gatheredVisibility.x, emptyProbeOk ? "ok" : "MISMATCH");
		std::printf("raw ambient               : expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n",
			rawAmbient.x, rawAmbient.y, rawAmbient.z,
			with.rawAmbient.x, with.rawAmbient.y, with.rawAmbient.z,
			rawAmbientOk ? "ok" : "MISMATCH");
		std::printf("gathered ambient          : expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n",
			correctedAmbient.x, correctedAmbient.y, correctedAmbient.z,
			with.gatheredAmbient.x, with.gatheredAmbient.y, with.gatheredAmbient.z,
			ambientOk ? "ok" : "MISMATCH");
		std::printf("the linear lighting       : expected gamma 2 mult 0.5 shader gamma %.6f mult %.6f %s\n",
			with.linearLighting.x, with.linearLighting.y, settingsOk ? "ok" : "MISMATCH");
		std::printf("gathered directional      : expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n", expectedDirectional.x, expectedDirectional.y, expectedDirectional.z, with.gatheredDirectional.x, with.gatheredDirectional.y, with.gatheredDirectional.z, directionalOk ? "ok" : "MISMATCH");
		std::printf("the raw directional       : expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n", kDirLightColor.x, kDirLightColor.y, kDirLightColor.z, with.rawDirectional.x, with.rawDirectional.y, with.rawDirectional.z, rawDirectionalOk ? "ok" : "MISMATCH");
		std::printf("the directional scale     : expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n", with.rawDirectional.x * expectedScale, with.rawDirectional.y * expectedScale, with.rawDirectional.z * expectedScale, with.gatheredDirectional.x, with.gatheredDirectional.y, with.gatheredDirectional.z, scaleOk ? "ok" : "MISMATCH");
		std::printf("the linear lighting switch: expected 1 shader %.6f %s\n", with.enableLinearLighting.x, enableOk ? "ok" : "MISMATCH");
		std::printf("the lighting factor       : at most (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n", expectedFactorBound.x, expectedFactorBound.y, expectedFactorBound.z, with.gatheredFactor.x, with.gatheredFactor.y, with.gatheredFactor.z, upperBoundOk ? "ok" : "MISMATCH");
		std::printf("gathered shadow           : expected (1 0) shader (%.6f %.6f) %s\n", with.gatheredShadow.x, with.gatheredShadow.y, shadowOk ? "ok" : "MISMATCH");
		std::printf("degraded indirect light   : expected (0 0 0) shader (%.6f %.6f %.6f) %s\n",
			without.gatheredIndirect.x, without.gatheredIndirect.y, without.gatheredIndirect.z,
			degradedIndirectOk ? "ok" : "MISMATCH");

		allOk = allOk && indirectOk && decodedIndirectOk && visibilityOk && normalOk && outsideOk
			&& emptyProbeOk && rawAmbientOk && ambientOk && settingsOk && directionalOk && shadowOk && degradedIndirectOk
			&& rawDirectionalOk && scaleOk && upperBoundOk && enableOk;
	}

	// The background cannot reach the particle: the second run binds a COMPLETELY
	// DIFFERENT set of the screen space textures, and every answer has to come back
	// the same.
	{
		bool backgroundOk = true;
		for (UINT i = 0; i < count; ++i) {
			if (std::memcmp(&mainRun[i], &otherTexturesRun[i], sizeof(Output)) != 0) {
				std::printf("  background: case %u answered differently with a different set of screen space textures\n", i);
				backgroundOk = false;
			}
		}
		std::printf("\nthe background does not reach the particle: %s\n", backgroundOk ? "ok" : "MISMATCH");
		allOk = allOk && backgroundOk;
	}

	// The degradation path is the same path: a run with none of the screen space
	// textures bound has to answer like the run with them.
	{
		bool degradedOk = true;
		for (UINT i = 0; i < count; ++i) {
			if (std::memcmp(&mainRun[i], &withoutTextures[i], sizeof(Output)) != 0) {
				std::printf("  degradation: case %u answered differently without the screen space textures\n", i);
				degradedOk = false;
			}
		}
		std::printf("the screen space textures do not change the answer: %s\n", degradedOk ? "ok" : "MISMATCH");
		allOk = allOk && degradedOk;
	}

	// The camera pose cannot change the lighting: the terms the shader gathers with
	// the camera somewhere else have to be the same.
	//
	// The ambient, the directional light and the shadow cannot depend on the camera
	// at all, so they have to be bit for bit the same. The visibility is allowed to
	// move by a rounding: the probe's stand-in grid does not move with the camera,
	// so the position inside it moves and the weights of its cells shift a little.
	{
		const Output& with = mainRun[0];
		const bool cameraOk = SameValue(with.gatheredAmbient, with.otherCameraAmbient)
			&& SameValue(with.gatheredDirectional, with.otherCameraDirectional)
			&& SameValue(with.gatheredShadow, with.otherCameraShadow)
			&& Close(with.gatheredVisibility.x, with.otherCameraVisibility.x);
		std::printf("the camera does not change the terms: %s\n", cameraOk ? "ok" : "MISMATCH");
		allOk = allOk && cameraOk;
	}

	// The screen pixel cannot change the lighting either: the terms the shader
	// gathers at another screen pixel have to be the same, bit for bit.
	{
		const Output& with = mainRun[0];
		const bool pixelOk = SameValue(with.gatheredAmbient, with.otherPixelAmbient)
			&& SameValue(with.gatheredDirectional, with.otherPixelDirectional)
			&& SameValue(with.gatheredShadow, with.otherPixelShadow)
			&& SameValue(with.gatheredIndirect, with.otherPixelIndirect)
			&& SameValue(with.gatheredVisibility.x, with.otherPixelVisibility.x);
		std::printf("the screen pixel does not change the terms: %s\n", pixelOk ? "ok" : "MISMATCH");
		allOk = allOk && pixelOk;
	}

	// ---------------------------------------------------------------------------
	// The linear lighting OFF.
	//
	// The normalisation of the directional light is a RUNTIME decision
	// (Common/Color.hlsli:7: #define ENABLE_LL
	// SharedData::linearLightingSettings.enableLinearLighting), so the probe has
	// to exercise BOTH of its branches.
	//
	// With the linear lighting ON, the scene's directional light carries the PI
	// (Common/Color.hlsli:221-225) and the opaque surfaces cancel it in their BRDF
	// (Common/LightingEval.hlsli:136), so the particle has to cancel it too. With
	// the linear lighting OFF, the light carries NO PI, the surface does not
	// divide by one either (Color::VanillaNormalization() is 1), and the particle
	// has to take the light as it is.
	//
	// This is the only assertion that catches a helper that divides by PI
	// unconditionally: with the linear lighting off, such a helper makes the
	// particle PI times DIMMER than the surface behind it - the other end of the
	// very symptom this run exists for.
	// ---------------------------------------------------------------------------
	{
		// The same settings, with the linear lighting switched off. The offset is
		// the one the discovery found, and the switch is the one the shader reads
		// (SharedData::linearLightingSettings.enableLinearLighting).
		//
		// ONLY that one word changes: everything else - the skylighting settings
		// included - stays exactly as it is, or this would be a different scene and
		// the two runs would not be comparable.
		std::vector<uint8_t> linearLightingOffBytes = featureBytes;
		putUInt(linearLightingOffBytes, (settingsBaseWord + 0) * sizeof(float), 0u); // enableLinearLighting
		if (!writeBlock(featureDataBuffer, linearLightingOffBytes))
			return 1;

		std::vector<Output> linearLightingOffRun(count);
		ID3D11ShaderResourceView* ssgiViews[3] = { aoSRV, shSRV, coCgSRV };
		if (!dispatchAndRead(vertexAoSRV, ssgiViews, probeSRV, linearLightingOffRun))
			return 1;

		const Output& off = linearLightingOffRun[0];

		// The shader really has to see the switch off, or this run tests nothing.
		const bool enableOffOk = Close(0.0f, off.enableLinearLighting.x);
		// The ambient is not corrected either when the linear lighting is off, which
		// is what proves this is a different run and not a repeat of the other one.
		const Vec4 ambientOff = OracleUnproject(kAmbientShR, kAmbientShG, kAmbientShB, Vec4{ 0.0f, 0.0f, 1.0f, 0.0f });
		Vec4 clampedAmbientOff = ambientOff;
		clampedAmbientOff.x = std::max(0.0f, clampedAmbientOff.x);
		clampedAmbientOff.y = std::max(0.0f, clampedAmbientOff.y);
		clampedAmbientOff.z = std::max(0.0f, clampedAmbientOff.z);
		const bool ambientOffOk = Close(clampedAmbientOff, off.gatheredAmbient);
		// THE assertion of this run: the directional light is the scene's own, with
		// NO division - the surface's normalisation is 1 with the linear lighting
		// off, so the particle has to be the irradiance as it is.
		const bool scaleOffOk = Close(off.rawDirectional.x, off.gatheredDirectional.x)
			&& Close(off.rawDirectional.y, off.gatheredDirectional.y)
			&& Close(off.rawDirectional.z, off.gatheredDirectional.z);
		// And it must NOT be the divided one either.
		const bool notDividedOffOk = !Close(off.rawDirectional.x * kInversePi, off.gatheredDirectional.x);
		// The factor a particle in full light gets: the ambient (the sky's
		// visibility scaled) plus the directional irradiance, undivided.
		const Vec4 expectedFactorOff = {
			clampedAmbientOff.x * expectedVisibility + off.rawDirectional.x,
			clampedAmbientOff.y * expectedVisibility + off.rawDirectional.y,
			clampedAmbientOff.z * expectedVisibility + off.rawDirectional.z,
			0.0f };
		const bool factorOffOk = Close(expectedFactorOff.x, off.gatheredFactor.x)
			&& Close(expectedFactorOff.y, off.gatheredFactor.y)
			&& Close(expectedFactorOff.z, off.gatheredFactor.z);

		std::printf("\nlinear lighting off\n");
		std::printf("the switch the shader reads: expected 0 shader %.6f %s\n", off.enableLinearLighting.x, enableOffOk ? "ok" : "MISMATCH");
		std::printf("the ambient is not corrected: expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n",
			clampedAmbientOff.x, clampedAmbientOff.y, clampedAmbientOff.z,
			off.gatheredAmbient.x, off.gatheredAmbient.y, off.gatheredAmbient.z,
			ambientOffOk ? "ok" : "MISMATCH");
		std::printf("the directional is not divided: expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n",
			off.rawDirectional.x, off.rawDirectional.y, off.rawDirectional.z,
			off.gatheredDirectional.x, off.gatheredDirectional.y, off.gatheredDirectional.z,
			scaleOffOk ? "ok" : "MISMATCH");
		std::printf("and it is not the divided one: expected NOT (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n",
			off.rawDirectional.x * kInversePi, off.rawDirectional.y * kInversePi, off.rawDirectional.z * kInversePi,
			off.gatheredDirectional.x, off.gatheredDirectional.y, off.gatheredDirectional.z,
			notDividedOffOk ? "ok" : "MISMATCH");
		std::printf("the lighting factor         : expected (%.6f %.6f %.6f) shader (%.6f %.6f %.6f) %s\n",
			expectedFactorOff.x, expectedFactorOff.y, expectedFactorOff.z,
			off.gatheredFactor.x, off.gatheredFactor.y, off.gatheredFactor.z,
			factorOffOk ? "ok" : "MISMATCH");

		allOk = allOk && enableOffOk && ambientOffOk && scaleOffOk && notDividedOffOk && factorOffOk;
	}

	std::printf("\n%s\n", allOk ? "PROBE: every case matches the expectation and the oracle" : "PROBE: MISMATCH - see the rows above");

	aoSRV->Release();
	aoSRVOther->Release();
	shSRV->Release();
	shSRVOther->Release();
	coCgSRV->Release();
	coCgSRVOther->Release();
	aoTexture->Release();
	aoTextureOther->Release();
	shTexture->Release();
	shTextureOther->Release();
	coCgTexture->Release();
	coCgTextureOther->Release();
	vertexAoSRV->Release();
	vertexAoSRVOther->Release();
	vertexAoTexture->Release();
	vertexAoTextureOther->Release();
	probeSRV->Release();
	probeSRVEmpty->Release();
	probeTexture->Release();
	probeTextureEmpty->Release();
	zeroBuffer->Release();
	readBuffer->Release();
	outUAV->Release();
	outBuffer->Release();
	caseSRV->Release();
	caseBuffer->Release();
	shader->Release();
	context->Release();
	device->Release();
	return allOk ? 0 : 2;
}
