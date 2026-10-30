// The host of the GPUParticles material stage diagnostic regression.
//
// It runs the probe shader (material_diagnostics_probe.hlsl) on a WARP device. The shader
// includes the PRODUCTION helpers - the material contract and the diagnostic's
// expectations and verdict - so the code under test is the code the game runs.
//
// The oracle lives HERE, and it is INDEPENDENT: its own expectations, its own verdict and
// its own tolerances, written out in C++ and never calling the shader's helpers. The case
// table carries a hand written expectation as well. All three have to agree:
//
//   the hand written expectation (what the case is about)
//   the oracle's verdict          (the criterion, computed here)
//   the shader's verdict          (the criterion, as the game runs it)
//
// A disagreement in any of them fails the run: the exit code is the assertion result.
//
// Nothing here touches game data, MO2 or a real DDS. The samples are numbers chosen to
// cover the cases the diagnostic has to get right.

// d3d11.h pulls in Windows.h, whose max/min macros would break std::max below.
#define NOMINMAX
#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")

// The layouts below have to match the probe shader's byte for byte. The float4 members
// are 16 byte aligned on both sides, so the structures are 80 bytes each.
struct alignas(16) Vec4
{
	float x, y, z, w;
};

struct alignas(16) Case
{
	Vec4 sample;
	Vec4 tint;
	float softNear;
	float fog;
	unsigned mode;
	unsigned stage;
	unsigned input;
	unsigned fixedPalette;
	unsigned fault;
	// The padding brings the structure to exactly 80 bytes, which is what the shader's
	// structure has to be as well: the two sides index the case table with their own
	// stride, and a stride that does not match reads the wrong case.
	unsigned pad0;
	unsigned pad1;
	unsigned pad2;
	unsigned pad3;
	unsigned pad4;
};

struct alignas(16) Output
{
	Vec4 verdict;
	Vec4 source;
	Vec4 tintStage;
	Vec4 fadeStage;
	Vec4 finalStage;
	// What the shader read out of the case table, checked against what was sent.
	Vec4 rawSample;
	Vec4 rawTint;
	Vec4 rawControl;
};

// The two sides index the case table with their own stride. These sizes are the
// contract: if the host's layout and the shader's layout disagree, the shader reads
// the wrong case and every verdict below is meaningless.
static_assert(sizeof(Case) == 80, "the case table must be 80 bytes on both sides");
static_assert(sizeof(Output) == 128, "the output table must be 128 bytes on both sides");

// The verdict colours, as the diagnostic draws them.
static const Vec4 VERDICT_OK = { 0.0f, 1.0f, 0.0f, 0.0f };
static const Vec4 VERDICT_BAD = { 1.0f, 0.0f, 0.0f, 0.0f };
static const Vec4 VERDICT_NO_COVERAGE = { 0.0f, 0.0f, 1.0f, 0.0f };
// The answer for a stage with no independent expectation: magenta, which is none of
// the three verdict colours, so it cannot be read as a verdict.
static const Vec4 VERDICT_NOT_JUDGED = { 1.0f, 0.0f, 1.0f, 0.0f };

// The modes and stages, as the diagnostic numbers them.
enum
{
	MODE_STRAIGHT = 1,
	MODE_LOCAL = 2,
	MODE_CUMULATIVE = 3,
};

enum
{
	STAGE_SAMPLE = 0,
	STAGE_TINT = 1,
	STAGE_FADE = 2,
	STAGE_FOG = 3,
};

enum
{
	INPUT_REAL = 0,
	INPUT_FIXED = 1,
};

enum
{
	FAULT_NONE = 0,
	FAULT_FADE_RGB_ONLY = 1,
	FAULT_FADE_ALPHA_ONLY = 2,
	FAULT_TINT_TWICE = 3,
	FAULT_TINY_DEVIATION = 4,
	FAULT_REAL_DEVIATION = 5,
	FAULT_COVERAGE_OUT_OF_TURN = 6,
};

// ---------------------------------------------------------------------------
// The oracle. Its own arithmetic, its own tolerances, no call into the shader.
// ---------------------------------------------------------------------------

static const float ORACLE_ABS_TOLERANCE = 0.002f;
static const float ORACLE_REL_TOLERANCE = 0.02f;
static const float ORACLE_REL_FLOOR = 0.01f;
static const float ORACLE_COVERAGE_EPSILON = 0.001f;

static bool IsFinite(float a_value)
{
	return (a_value == a_value) && (std::fabs(a_value) <= 3.0e38f);
}

// NaN is not equal to itself, so a value comparison would report the layout as broken
// for the cases that carry one. The bits are what has to match.
static bool SameValue(float a, float b)
{
	return std::memcmp(&a, &b, sizeof(float)) == 0;
}

static bool IsFinite4(const Vec4& a_value)
{
	return IsFinite(a_value.x) && IsFinite(a_value.y) && IsFinite(a_value.z) && IsFinite(a_value.w);
}

static bool Mismatch(float a_actual, float a_expected)
{
	const float difference = std::fabs(a_actual - a_expected);
	if (difference <= ORACLE_ABS_TOLERANCE)
		return false;
	const float magnitude = std::max(std::fabs(a_actual), std::fabs(a_expected));
	if (magnitude <= ORACLE_REL_FLOOR)
		return false;
	return difference > ORACLE_REL_TOLERANCE * magnitude;
}

static bool MismatchColour(const Vec4& a_actual, const Vec4& a_expected)
{
	return Mismatch(a_actual.x, a_expected.x)
		|| Mismatch(a_actual.y, a_expected.y)
		|| Mismatch(a_actual.z, a_expected.z);
}

// The colour key stage: the sample's premultiplied colour times the tint's colour and
// the tint's alpha; the coverage times the tint's alpha.
static Vec4 ExpectTint(const Vec4& a_sample, const Vec4& a_tint)
{
	Vec4 expected;
	expected.x = a_sample.x * a_tint.x * a_tint.w;
	expected.y = a_sample.y * a_tint.y * a_tint.w;
	expected.z = a_sample.z * a_tint.z * a_tint.w;
	expected.w = a_sample.w * a_tint.w;
	return expected;
}

static Vec4 Scale(const Vec4& a_value, float a_factor)
{
	Vec4 scaled;
	scaled.x = a_value.x * a_factor;
	scaled.y = a_value.y * a_factor;
	scaled.z = a_value.z * a_factor;
	scaled.w = a_value.w * a_factor;
	return scaled;
}

// The verdict, from the criterion.
static Vec4 Verdict(const Vec4& a_actual, const Vec4& a_expected)
{
	if (!IsFinite4(a_actual) || !IsFinite4(a_expected))
		return VERDICT_BAD;
	if (Mismatch(a_actual.w, a_expected.w))
		return VERDICT_BAD;
	if (a_expected.w <= ORACLE_COVERAGE_EPSILON)
		return VERDICT_NO_COVERAGE;
	if (MismatchColour(a_actual, a_expected))
		return VERDICT_BAD;
	return VERDICT_OK;
}

// The stage's own colour, recovered from the premultiplied value.
static Vec4 StraightColour(const Vec4& a_premultiplied)
{
	if (!IsFinite4(a_premultiplied))
		return VERDICT_BAD;
	if (a_premultiplied.w <= ORACLE_COVERAGE_EPSILON)
		return { 0.0f, 0.0f, 0.0f, 0.0f };
	return { a_premultiplied.x / a_premultiplied.w, a_premultiplied.y / a_premultiplied.w, a_premultiplied.z / a_premultiplied.w, 0.0f };
}

// The expectation for one case, from the stage values the probe reported.
//
//   local      the stage applied its own factor to the value it actually received
//   cumulative the whole chain, re-derived from the source
//
// The sample has NO expectation: it is the source of the chain, so there is nothing to
// compare it against. The error modes therefore do not apply to it, and the diagnostic
// answers "not judged" instead of a verdict that would always agree.
static Vec4 OracleExpectation(const Case& a_case, const Output& a_output)
{
	const Vec4 expectedTint = ExpectTint(a_output.source, a_case.tint);
	if (a_case.mode == MODE_LOCAL) {
		if (a_case.stage == STAGE_TINT)
			return expectedTint;
		if (a_case.stage == STAGE_FADE)
			return Scale(a_output.tintStage, a_case.softNear);
		return Scale(a_output.fadeStage, a_case.fog);
	}
	if (a_case.stage == STAGE_TINT)
		return expectedTint;
	if (a_case.stage == STAGE_FADE)
		return Scale(expectedTint, a_case.softNear);
	return Scale(Scale(expectedTint, a_case.softNear), a_case.fog);
}

// The stage's actual value, as the probe reported it.
static Vec4 OracleActual(const Case& a_case, const Output& a_output)
{
	switch (a_case.stage) {
	case STAGE_TINT:
		return a_output.tintStage;
	case STAGE_FADE:
		return a_output.fadeStage;
	case STAGE_FOG:
		return a_output.finalStage;
	default:
		return a_output.source;
	}
}

// The verdict the oracle expects for one case.
static Vec4 OracleVerdictForCase(const Case& a_case, const Output& a_output)
{
	if (a_case.mode == MODE_STRAIGHT)
		return StraightColour(OracleActual(a_case, a_output));
	// The sample in an error mode: no independent expectation, so no verdict.
	if (a_case.stage == STAGE_SAMPLE)
		return VERDICT_NOT_JUDGED;
	return Verdict(OracleActual(a_case, a_output), OracleExpectation(a_case, a_output));
}

// ---------------------------------------------------------------------------
// The case table. The expectation is written out by hand for every case.
// ---------------------------------------------------------------------------

struct NamedCase
{
	const char* name;
	Case c;
	Vec4 expected;
};

static Case MakeCase(const Vec4& a_sample, const Vec4& a_tint, float a_softNear, float a_fog,
	unsigned a_mode, unsigned a_stage, unsigned a_input, unsigned a_palette, unsigned a_fault)
{
	Case c{};
	c.sample = a_sample;
	c.tint = a_tint;
	c.softNear = a_softNear;
	c.fog = a_fog;
	c.mode = a_mode;
	c.stage = a_stage;
	c.input = a_input;
	c.fixedPalette = a_palette;
	c.fault = a_fault;
	return c;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string binPath = argc > 1 ? argv[1] : "material_diagnostics_probe.bin";

	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();

	const Vec4 WHITE = { 1.0f, 1.0f, 1.0f, 1.0f };
	// A premultiplied sprite: the colour is already multiplied by the coverage.
	const Vec4 SAMPLE_A = { 0.5f, 0.25f, 0.125f, 0.5f };
	const Vec4 SAMPLE_B = { 0.4f, 0.2f, 0.1f, 0.5f };
	// A non white colour key with an alpha of its own.
	const Vec4 TINT = { 0.8f, 0.6f, 0.4f, 0.5f };
	const Vec4 ZERO = { 0.0f, 0.0f, 0.0f, 0.0f };

	const std::vector<NamedCase> cases = {
		// The straight colour views.
		{ "straight / the sample", MakeCase(SAMPLE_A, WHITE, 1.0f, 1.0f, MODE_STRAIGHT, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), { 1.0f, 0.5f, 0.25f, 0.0f } },
		{ "straight / after the colour key", MakeCase(SAMPLE_A, WHITE, 1.0f, 1.0f, MODE_STRAIGHT, STAGE_TINT, INPUT_REAL, 0, FAULT_NONE), { 1.0f, 0.5f, 0.25f, 0.0f } },
		{ "straight / after the fade", MakeCase(SAMPLE_A, WHITE, 1.0f, 1.0f, MODE_STRAIGHT, STAGE_FADE, INPUT_REAL, 0, FAULT_NONE), { 1.0f, 0.5f, 0.25f, 0.0f } },
		{ "straight / after the fog", MakeCase(SAMPLE_A, WHITE, 1.0f, 1.0f, MODE_STRAIGHT, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), { 1.0f, 0.5f, 0.25f, 0.0f } },
		// A colour key with an alpha of its own: the tint's alpha scales the colour and
		// the coverage, and the tint's colour survives in the straight colour.
		{ "straight / a tinted sprite", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_STRAIGHT, STAGE_TINT, INPUT_REAL, 0, FAULT_NONE), { 0.64f, 0.24f, 0.08f, 0.0f } },
		{ "straight / the fade keeps the colour", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_STRAIGHT, STAGE_FADE, INPUT_REAL, 0, FAULT_NONE), { 0.64f, 0.24f, 0.08f, 0.0f } },
		{ "straight / the fog keeps the colour", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_STRAIGHT, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), { 0.64f, 0.24f, 0.08f, 0.0f } },
		// No coverage: the premultiplied representation holds no colour there.
		{ "straight / zero coverage reads black", MakeCase(ZERO, WHITE, 1.0f, 1.0f, MODE_STRAIGHT, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), { 0.0f, 0.0f, 0.0f, 0.0f } },
		// The fixed input: a constant colour with the sprite's real alpha.
		{ "straight / the fixed colour, red", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_STRAIGHT, STAGE_SAMPLE, INPUT_FIXED, 1, FAULT_NONE), { 1.0f, 0.0f, 0.0f, 0.0f } },
		{ "straight / the fixed colour, red, tinted", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_STRAIGHT, STAGE_TINT, INPUT_FIXED, 1, FAULT_NONE), { 0.8f, 0.0f, 0.0f, 0.0f } },
		{ "straight / the fixed colour, white", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_STRAIGHT, STAGE_SAMPLE, INPUT_FIXED, 0, FAULT_NONE), { 1.0f, 1.0f, 1.0f, 0.0f } },
		{ "straight / the fixed colour, green", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_STRAIGHT, STAGE_SAMPLE, INPUT_FIXED, 2, FAULT_NONE), { 0.0f, 1.0f, 0.0f, 0.0f } },
		// A value that is not finite cannot be judged.
		{ "straight / a NaN sample is red", MakeCase({ nan, 0.0f, 0.0f, 0.5f }, WHITE, 1.0f, 1.0f, MODE_STRAIGHT, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), VERDICT_BAD },
		{ "straight / an infinite sample is red", MakeCase({ inf, 0.0f, 0.0f, 0.5f }, WHITE, 1.0f, 1.0f, MODE_STRAIGHT, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), VERDICT_BAD },

		// The sample has NO independent expectation: it is the source of the chain, so
		// there is nothing to compare it against. The error modes must not answer with a
		// verdict there, and above all not with a green one - a green would read as
		// "this stage agrees" while nothing was checked. The panel does not offer the
		// sample in the error modes and the CPU moves the stage to the colour key; these
		// cases pin the shader's refusal for an inconsistent flag combination.
		{ "local / the sample is not judged", MakeCase(SAMPLE_A, WHITE, 1.0f, 1.0f, MODE_LOCAL, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), VERDICT_NOT_JUDGED },
		{ "cumulative / the sample is not judged", MakeCase(SAMPLE_A, WHITE, 1.0f, 1.0f, MODE_CUMULATIVE, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), VERDICT_NOT_JUDGED },
		{ "cumulative / the sample is not judged, not even for a green sprite", MakeCase({ 0.2f, 0.5f, 0.1f, 0.5f }, WHITE, 1.0f, 1.0f, MODE_CUMULATIVE, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), VERDICT_NOT_JUDGED },
		// The same with a colour key and a fade, so that the sample and the chain
		// expectation really differ: without the guard this case would answer with a
		// RED, and with a plain white tint it would answer with a vacuous GREEN. Neither
		// is a verdict.
		{ "cumulative / the sample is not judged, with a colour key and a fade", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_CUMULATIVE, STAGE_SAMPLE, INPUT_REAL, 0, FAULT_NONE), VERDICT_NOT_JUDGED },

		// The clean path: every stage agrees with its expectation.
		{ "local / the colour key agrees", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_LOCAL, STAGE_TINT, INPUT_REAL, 0, FAULT_NONE), VERDICT_OK },
		{ "local / the fade agrees with itself", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_LOCAL, STAGE_FADE, INPUT_REAL, 0, FAULT_NONE), VERDICT_OK },
		{ "local / the fog agrees", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_LOCAL, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), VERDICT_OK },
		{ "cumulative / the colour key agrees", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_CUMULATIVE, STAGE_TINT, INPUT_REAL, 0, FAULT_NONE), VERDICT_OK },
		{ "cumulative / the fade agrees", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_CUMULATIVE, STAGE_FADE, INPUT_REAL, 0, FAULT_NONE), VERDICT_OK },
		{ "cumulative / the fog agrees", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), VERDICT_OK },
		{ "local / the fixed input agrees", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_LOCAL, STAGE_TINT, INPUT_FIXED, 1, FAULT_NONE), VERDICT_OK },
		{ "cumulative / the fixed input agrees", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_CUMULATIVE, STAGE_FOG, INPUT_FIXED, 1, FAULT_NONE), VERDICT_OK },

		// No coverage is not an error: the premultiplied colour is zero there, and
		// comparing zero with zero would be reading the zero as a mistake.
		{ "local / zero coverage is not an error", MakeCase(ZERO, WHITE, 1.0f, 1.0f, MODE_LOCAL, STAGE_TINT, INPUT_REAL, 0, FAULT_NONE), VERDICT_NO_COVERAGE },
		{ "cumulative / zero coverage is not an error", MakeCase(ZERO, WHITE, 1.0f, 1.0f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), VERDICT_NO_COVERAGE },
		{ "cumulative / a near zero coverage is not an error", MakeCase({ 0.0f, 0.0f, 0.0f, 0.0005f }, WHITE, 1.0f, 1.0f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), VERDICT_NO_COVERAGE },

		// A value that is not finite is red, whatever the stage.
		{ "cumulative / a NaN tint is red", MakeCase(SAMPLE_A, { nan, 1.0f, 1.0f, 1.0f }, 1.0f, 1.0f, MODE_CUMULATIVE, STAGE_TINT, INPUT_REAL, 0, FAULT_NONE), VERDICT_BAD },
		{ "cumulative / a NaN fade is red", MakeCase(SAMPLE_A, WHITE, nan, 1.0f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), VERDICT_BAD },
		{ "cumulative / an infinite fade is red", MakeCase(SAMPLE_A, WHITE, inf, 1.0f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_NONE), VERDICT_BAD },

		// The injected mistakes. These are what the criterion has to DETECT.
		{ "local / the RGB-only fade is caught", MakeCase(SAMPLE_A, WHITE, 0.5f, 1.0f, MODE_LOCAL, STAGE_FOG, INPUT_REAL, 0, FAULT_FADE_RGB_ONLY), VERDICT_BAD },
		{ "cumulative / the RGB-only fade is caught", MakeCase(SAMPLE_A, WHITE, 0.5f, 1.0f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_FADE_RGB_ONLY), VERDICT_BAD },
		{ "cumulative / the RGB-only fade is not a colour key error", MakeCase(SAMPLE_A, WHITE, 0.5f, 1.0f, MODE_CUMULATIVE, STAGE_TINT, INPUT_REAL, 0, FAULT_FADE_RGB_ONLY), VERDICT_OK },
		{ "local / the coverage-only fade is caught", MakeCase(SAMPLE_A, WHITE, 0.5f, 1.0f, MODE_LOCAL, STAGE_FOG, INPUT_REAL, 0, FAULT_FADE_ALPHA_ONLY), VERDICT_BAD },
		{ "cumulative / the coverage-only fade is caught", MakeCase(SAMPLE_A, WHITE, 0.5f, 1.0f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_FADE_ALPHA_ONLY), VERDICT_BAD },
		{ "local / the doubled colour key is caught", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_LOCAL, STAGE_TINT, INPUT_REAL, 0, FAULT_TINT_TWICE), VERDICT_BAD },
		{ "cumulative / the doubled colour key is caught", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_CUMULATIVE, STAGE_TINT, INPUT_REAL, 0, FAULT_TINT_TWICE), VERDICT_BAD },
		{ "cumulative / the doubled colour key is caught at the fog", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_TINT_TWICE), VERDICT_BAD },
		// The documented limit of the stage-local comparison: it starts from the colour
		// key result the production path produced, so a colour key that went wrong is
		// invisible to it. The cumulative comparison is the one that sees it.
		{ "local / the doubled colour key is NOT caught at the fog", MakeCase(SAMPLE_B, TINT, 0.7f, 0.6f, MODE_LOCAL, STAGE_FOG, INPUT_REAL, 0, FAULT_TINT_TWICE), VERDICT_OK },
		// The tolerance: a deviation inside it is not a mistake, one outside it is.
		{ "local / a tiny deviation stays green", MakeCase({ 0.5f, 0.5f, 0.5f, 1.0f }, WHITE, 1.0f, 1.0f, MODE_LOCAL, STAGE_FOG, INPUT_REAL, 0, FAULT_TINY_DEVIATION), VERDICT_OK },
		{ "local / a real deviation is caught", MakeCase({ 0.5f, 0.5f, 0.5f, 1.0f }, WHITE, 1.0f, 1.0f, MODE_LOCAL, STAGE_FOG, INPUT_REAL, 0, FAULT_REAL_DEVIATION), VERDICT_BAD },
		// A coverage that should not be there is red, even where the coverage is so
		// small that the colour cannot be judged at all: the "no coverage" answer must
		// not hide a coverage that does not match.
		{ "cumulative / a coverage out of turn is red, not blue", MakeCase({ 0.0f, 0.0f, 0.0f, 0.0005f }, WHITE, 1.0f, 1.0f, MODE_CUMULATIVE, STAGE_FOG, INPUT_REAL, 0, FAULT_COVERAGE_OUT_OF_TURN), VERDICT_BAD },
	};

	// The D3D side: a WARP device, the cases in, the results out.
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
	D3D_FEATURE_LEVEL level{};
	std::printf("probe: creating the device (WARP)\n");
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context);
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

	ID3D11ComputeShader* nullShader = nullptr;
	ID3D11ShaderResourceView* nullSRV = nullptr;
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	context->CSSetShader(shader, nullptr, 0);
	context->CSSetShaderResources(0, 1, &caseSRV);
	context->CSSetUnorderedAccessViews(0, 1, &outUAV, nullptr);
	context->Dispatch((count + 63) / 64, 1, 1);
	context->CSSetShader(nullShader, nullptr, 0);
	context->CSSetShaderResources(0, 1, &nullSRV);
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	context->CopyResource(readBuffer, outBuffer);

	std::vector<Output> results(count);
	hr = context->Map(readBuffer, 0, D3D11_MAP_READ, 0, &mapped);
	if (FAILED(hr)) {
		std::printf("Map(read) failed: 0x%08lx\n", hr);
		return 1;
	}
	std::memcpy(results.data(), mapped.pData, sizeof(Output) * count);
	context->Unmap(readBuffer, 0);

	// The three answers have to agree.
	std::printf("\n%-48s %-22s %-22s %-22s %s\n", "case", "expected", "oracle", "shader", "result");
	bool allOk = true;
	for (UINT i = 0; i < count; ++i) {
		const Case& c = cases[i].c;
		const Output& o = results[i];

		Vec4 oracle = OracleVerdictForCase(c, o);

		// The straight colour is a number, so it is compared with a tolerance: the
		// shader's division and the oracle's division are the same operation, but the
		// hardware is allowed to round it differently.
		const bool straight = (c.mode == MODE_STRAIGHT);
		const auto close = [&](const Vec4& a, const Vec4& b) {
			if (!straight)
				return a.x == b.x && a.y == b.y && a.z == b.z;
			return std::fabs(a.x - b.x) <= 1e-4f
				&& std::fabs(a.y - b.y) <= 1e-4f
				&& std::fabs(a.z - b.z) <= 1e-4f;
		};

		const bool expectedOk = close(cases[i].expected, o.verdict);
		const bool oracleOk = close(cases[i].expected, oracle);
		const bool shaderOk = close(oracle, o.verdict);
		// The shader has to have read the case it was sent: a stride that does not match
		// would make every verdict above meaningless.
		const bool layoutOk = SameValue(o.rawSample.x, c.sample.x) && SameValue(o.rawSample.y, c.sample.y)
			&& SameValue(o.rawSample.z, c.sample.z) && SameValue(o.rawSample.w, c.sample.w)
			&& SameValue(o.rawTint.x, c.tint.x) && SameValue(o.rawTint.y, c.tint.y)
			&& SameValue(o.rawTint.z, c.tint.z) && SameValue(o.rawTint.w, c.tint.w)
			&& o.rawControl.x == static_cast<float>(c.mode) && o.rawControl.y == static_cast<float>(c.stage)
			&& o.rawControl.z == static_cast<float>(c.input) && o.rawControl.w == static_cast<float>(c.fixedPalette);
		const bool ok = expectedOk && oracleOk && shaderOk && layoutOk;
		allOk = allOk && ok;

		char expectedText[64];
		char oracleText[64];
		char shaderText[64];
		std::snprintf(expectedText, sizeof(expectedText), "%.3f %.3f %.3f", cases[i].expected.x, cases[i].expected.y, cases[i].expected.z);
		std::snprintf(oracleText, sizeof(oracleText), "%.3f %.3f %.3f", oracle.x, oracle.y, oracle.z);
		std::snprintf(shaderText, sizeof(shaderText), "%.3f %.3f %.3f", o.verdict.x, o.verdict.y, o.verdict.z);
		std::printf("%-48s %-22s %-22s %-22s %s\n", cases[i].name, expectedText, oracleText, shaderText,
			ok ? "ok" : (!layoutOk ? "LAYOUT_MISMATCH"
				: (expectedOk ? (oracleOk ? "SHADER_MISMATCH" : "ORACLE_MISMATCH") : "EXPECTATION_MISMATCH")));
	}

	std::printf("\n%s\n", allOk ? "PROBE: every case matches the expectation and the oracle" : "PROBE: MISMATCH - see the rows above");
	context->Release();
	device->Release();
	return allOk ? 0 : 2;
}
