// The host of the GPUParticles colour source regression.
//
// It runs the probe shader (colour_source_probe.hlsl) on a WARP device. The shader includes
// the PRODUCTION helper - the material contract - so the code under test is the code the
// game runs.
//
// The oracle lives HERE, and it is INDEPENDENT: its own arithmetic for the selection and
// for the compose, written out in C++ and never calling the shader's helpers. The case
// table carries a hand written expectation as well. All three have to agree:
//
//   the hand written expectation (what the case is about)
//   the oracle's answer           (the criterion, computed here)
//   the shader's answer           (the criterion, as the game runs it)
//
// A disagreement in any of them fails the run: the exit code is the assertion result.
//
// Nothing here touches game data, MO2 or a real DDS. The samples are numbers chosen to
// cover the cases the switch has to get right.

// d3d11.h pulls in Windows.h, whose max/min macros would break std::max below.
#define NOMINMAX
#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")

// The layouts below have to match the probe shader's byte for byte. The float4 members
// are 16 byte aligned on both sides, so the structures are 80 and 96 bytes each.
struct alignas(16) Vec4
{
	float x, y, z, w;
};

struct alignas(16) Case
{
	Vec4 sample;
	Vec4 tint;
	float fade;
	unsigned requested;
	unsigned hasSprite;
	unsigned overrideToEmitter;
	unsigned keepSource;
	// The padding brings the structure to exactly 80 bytes, which is what the shader's
	// structure has to be as well: the two sides index the case table with their own
	// stride, and a stride that does not match reads the wrong case.
	//
	// The members have to fill the stride on their own: HLSL sizes a structure by its
	// members and does not round the total up to 16 bytes, while this one is 16 byte
	// aligned and therefore padded. The two sides only agree when the members already
	// fill the stride.
	unsigned pad0;
	unsigned pad1;
	unsigned pad2;
	unsigned pad3;
	unsigned pad4;
	unsigned pad5;
	unsigned pad6;
};

struct alignas(16) Output
{
	Vec4 rawSample;
	Vec4 rawTint;
	Vec4 selectedSample;
	Vec4 selectedTint;
	Vec4 material;
	Vec4 finalMaterial;
};

// The two sides index the case table with their own stride. These sizes are the
// contract: if the host's layout and the shader's layout disagree, the shader reads the
// wrong case and every answer below is meaningless.
static_assert(sizeof(Case) == 80, "the case table must be 80 bytes on both sides");
static_assert(sizeof(Output) == 96, "the output table must be 96 bytes on both sides");

// ---------------------------------------------------------------------------
// The oracle. Its own arithmetic, no call into the shader.
// ---------------------------------------------------------------------------

// The selection, written out again in C++: the sprite's own colour keeps the sample and
// drops the emitter's RGB, the emitter's colour keeps the tint and drops the sample's RGB
// (the colour becomes the coverage), and the fixed input's colour survives both.
static void OracleSelect(const Case& a_case, Vec4& a_sample, Vec4& a_tint)
{
	Vec4 sample = a_case.sample;
	Vec4 tint = a_case.tint;
	const bool useSpriteColour = (a_case.requested != 0u)
		&& (a_case.hasSprite != 0u)
		&& (a_case.overrideToEmitter == 0u);
	if (useSpriteColour) {
		tint.x = 1.0f;
		tint.y = 1.0f;
		tint.z = 1.0f;
	} else if (a_case.keepSource == 0u) {
		sample.x = sample.w;
		sample.y = sample.w;
		sample.z = sample.w;
	}
	a_sample = sample;
	a_tint = tint;
}

// The material: the premultiplied colour times the tint's colour and the tint's alpha;
//the coverage times the tint's alpha.
static Vec4 OracleCompose(const Vec4& a_sample, const Vec4& a_tint)
{
	Vec4 material;
	material.x = a_sample.x * a_tint.x * a_tint.w;
	material.y = a_sample.y * a_tint.y * a_tint.w;
	material.z = a_sample.z * a_tint.z * a_tint.w;
	material.w = a_sample.w * a_tint.w;
	return material;
}

// The coverage scales the colour and the coverage together.
static Vec4 OracleCoverage(const Vec4& a_material, float a_factor)
{
	Vec4 scaled;
	scaled.x = a_material.x * a_factor;
	scaled.y = a_material.y * a_factor;
	scaled.z = a_material.z * a_factor;
	scaled.w = a_material.w * a_factor;
	return scaled;
}

// How far two numbers may differ. The selection is a handful of assignments and the
// compose is a multiply chain, so the two sides agree to the last bit on any sane
// hardware - but the tolerance keeps a rounding difference from failing the run.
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

// ---------------------------------------------------------------------------
// The case table. The expectation is written out by hand for every case.
// ---------------------------------------------------------------------------

struct NamedCase
{
	const char* name;
	Case c;
	Vec4 expectedSample;
	Vec4 expectedTint;
	Vec4 expectedMaterial;
	Vec4 expectedFinal;
};

static Case MakeCase(const Vec4& a_sample, const Vec4& a_tint, float a_fade,
	unsigned a_requested, unsigned a_hasSprite, unsigned a_overrideToEmitter, unsigned a_keepSource)
{
	Case c{};
	c.sample = a_sample;
	c.tint = a_tint;
	c.fade = a_fade;
	c.requested = a_requested;
	c.hasSprite = a_hasSprite;
	c.overrideToEmitter = a_overrideToEmitter;
	c.keepSource = a_keepSource;
	return c;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string binPath = argc > 1 ? argv[1] : "colour_source_probe.bin";

	// A premultiplied sprite that is NOT white: the straight colour is (0.6, 0.3, 0.15).
	const Vec4 SPRITE = { 0.30f, 0.15f, 0.075f, 0.50f };
	// A colour key that is NOT white and has an alpha of its own.
	const Vec4 TINT = { 0.80f, 0.40f, 0.20f, 0.50f };
	// A colour key that is white, with an alpha of one.
	const Vec4 WHITE_TINT = { 1.0f, 1.0f, 1.0f, 1.0f };
	// The procedural fallback: premultiplied white, so its colour IS its coverage.
	const Vec4 PROCEDURAL = { 0.50f, 0.50f, 0.50f, 0.50f };
	const Vec4 ZERO = { 0.0f, 0.0f, 0.0f, 0.0f };
	const float FADE = 0.70f;

	const std::vector<NamedCase> cases = {
		// The two modes, with a non white sprite and a non white colour key.
		//
		// The sprite's colour: the emitter's RGB is dropped (the tint becomes white) and
		// the sprite's premultiplied RGB stays.
		{ "the sprite's colour", MakeCase(SPRITE, TINT, FADE, 1, 1, 0, 0),
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 1.0f, 1.0f, 1.0f, 0.50f },
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, { 0.105f, 0.0525f, 0.02625f, 0.175f } },
		// The emitter's colour: the sprite's RGB is dropped (the sample's colour becomes
		// its coverage) and the emitter's colour key stays.
		{ "the emitter's colour", MakeCase(SPRITE, TINT, FADE, 0, 1, 0, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.14f, 0.07f, 0.035f, 0.175f } },
		// The coverage is the SAME in both modes: the alpha is never touched by the
		// selection. 0.5 * 0.5 = 0.25 either way.
		{ "the coverage is the same in both modes", MakeCase(SPRITE, TINT, FADE, 1, 1, 0, 0),
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 1.0f, 1.0f, 1.0f, 0.50f },
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, { 0.105f, 0.0525f, 0.02625f, 0.175f } },
		// A white emitter and a coloured sprite: the two modes differ by exactly the
		// sprite's own colour.
		{ "a white emitter / the sprite's colour", MakeCase(SPRITE, WHITE_TINT, FADE, 1, 1, 0, 0),
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 1.0f, 1.0f, 1.0f, 1.0f },
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 0.21f, 0.105f, 0.0525f, 0.35f } },
		{ "a white emitter / the emitter's colour", MakeCase(SPRITE, WHITE_TINT, FADE, 0, 1, 0, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 1.0f, 1.0f, 1.0f, 1.0f },
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.35f, 0.35f, 0.35f, 0.35f } },
		// No fade: the fade is a coverage, and it scales the colour and the coverage
		// together in both modes.
		{ "no fade / the sprite's colour", MakeCase(SPRITE, TINT, 1.0f, 1, 1, 0, 0),
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 1.0f, 1.0f, 1.0f, 0.50f },
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, { 0.15f, 0.075f, 0.0375f, 0.25f } },
		{ "no fade / the emitter's colour", MakeCase(SPRITE, TINT, 1.0f, 0, 1, 0, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.20f, 0.10f, 0.05f, 0.25f } },
		// No coverage: nothing comes out, and nothing comes out as a NaN.
		{ "zero coverage / the sprite's colour", MakeCase(ZERO, TINT, FADE, 1, 1, 0, 0),
			{ 0.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 0.50f },
			{ 0.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 0.0f } },
		{ "zero coverage / the emitter's colour", MakeCase(ZERO, TINT, FADE, 0, 1, 0, 0),
			{ 0.0f, 0.0f, 0.0f, 0.0f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 0.0f } },
		// The emitter's alpha is the lifetime and the fade: it applies in BOTH modes, and
		// an alpha of zero fades the sprite out completely.
		{ "a zero tint alpha / the sprite's colour", MakeCase(SPRITE, { 0.80f, 0.40f, 0.20f, 0.0f }, FADE, 1, 1, 0, 0),
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 1.0f, 1.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 0.0f } },
		{ "a zero tint alpha / the emitter's colour", MakeCase(SPRITE, { 0.80f, 0.40f, 0.20f, 0.0f }, FADE, 0, 1, 0, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.0f },
			{ 0.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 0.0f } },
		// An emitter WITHOUT a sprite: the procedural fallback is a white radial falloff,
		// so it has no colour of its own and keeps the emitter's colour either way.
		{ "no sprite / the switch asks for the sprite's colour", MakeCase(PROCEDURAL, TINT, FADE, 1, 0, 0, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.14f, 0.07f, 0.035f, 0.175f } },
		{ "no sprite / the emitter's colour", MakeCase(PROCEDURAL, TINT, FADE, 0, 0, 0, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.14f, 0.07f, 0.035f, 0.175f } },
		// The legacy "ignore DDS RGB" diagnostic asks for the emitter's colour, so it
		// wins over the switch - and it is not multiplied with it.
		{ "the legacy override wins over the switch", MakeCase(SPRITE, TINT, FADE, 1, 1, 1, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.14f, 0.07f, 0.035f, 0.175f } },
		{ "the legacy override with the switch off", MakeCase(SPRITE, TINT, FADE, 0, 1, 1, 0),
			{ 0.50f, 0.50f, 0.50f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.20f, 0.10f, 0.05f, 0.25f }, { 0.14f, 0.07f, 0.035f, 0.175f } },
		// The stage diagnostic's fixed input is the diagnostic's OWN colour: it survives
		// the emitter's colour mode, and the colour key still applies to it.
		{ "the fixed input survives the emitter's colour mode", MakeCase(SPRITE, TINT, FADE, 0, 1, 0, 1),
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 0.80f, 0.40f, 0.20f, 0.50f },
			{ 0.12f, 0.03f, 0.0075f, 0.25f }, { 0.084f, 0.021f, 0.00525f, 0.175f } },
		{ "the fixed input in the sprite's colour mode", MakeCase(SPRITE, TINT, FADE, 1, 1, 0, 1),
			{ 0.30f, 0.15f, 0.075f, 0.50f }, { 1.0f, 1.0f, 1.0f, 0.50f },
			{ 0.15f, 0.075f, 0.0375f, 0.25f }, { 0.105f, 0.0525f, 0.02625f, 0.175f } },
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
	std::printf("\n%-52s %-26s %-26s %-26s %s\n", "case", "expected", "oracle", "shader", "result");
	bool allOk = true;
	for (UINT i = 0; i < count; ++i) {
		const Case& c = cases[i].c;
		const Output& o = results[i];

		// The oracle's own answer.
		Vec4 oracleSample{};
		Vec4 oracleTint{};
		OracleSelect(c, oracleSample, oracleTint);
		const Vec4 oracleMaterial = OracleCompose(oracleSample, oracleTint);
		const Vec4 oracleFinal = OracleCoverage(oracleMaterial, c.fade);

		const bool sampleOk = Close(cases[i].expectedSample, o.selectedSample)
			&& Close(oracleSample, o.selectedSample);
		const bool tintOk = Close(cases[i].expectedTint, o.selectedTint)
			&& Close(oracleTint, o.selectedTint);
		const bool materialOk = Close(cases[i].expectedMaterial, o.material)
			&& Close(oracleMaterial, o.material);
		const bool finalOk = Close(cases[i].expectedFinal, o.finalMaterial)
			&& Close(oracleFinal, o.finalMaterial);

		// The shader has to have read the case it was sent: a stride that does not match
		// would make every answer above meaningless.
		const bool layoutOk = SameValue(o.rawSample.x, c.sample.x) && SameValue(o.rawSample.y, c.sample.y)
			&& SameValue(o.rawSample.z, c.sample.z) && SameValue(o.rawSample.w, c.sample.w)
			&& SameValue(o.rawTint.x, c.tint.x) && SameValue(o.rawTint.y, c.tint.y)
			&& SameValue(o.rawTint.z, c.tint.z) && SameValue(o.rawTint.w, c.tint.w);

		const bool ok = sampleOk && tintOk && materialOk && finalOk && layoutOk;
		allOk = allOk && ok;

		if (!layoutOk) {
			// The shader read something else: print what it read, so a stride that does not
			// match can be told apart from a wrong answer.
			std::printf("  layout: the shader read sample (%.4f %.4f %.4f %.4f) tint (%.4f %.4f %.4f %.4f), the case says sample (%.4f %.4f %.4f %.4f) tint (%.4f %.4f %.4f %.4f)\n",
				o.rawSample.x, o.rawSample.y, o.rawSample.z, o.rawSample.w,
				o.rawTint.x, o.rawTint.y, o.rawTint.z, o.rawTint.w,
				c.sample.x, c.sample.y, c.sample.z, c.sample.w,
				c.tint.x, c.tint.y, c.tint.z, c.tint.w);
		}

		char expectedText[64];
		char oracleText[64];
		char shaderText[64];
		std::snprintf(expectedText, sizeof(expectedText), "%.4f %.4f %.4f %.4f", cases[i].expectedMaterial.x, cases[i].expectedMaterial.y, cases[i].expectedMaterial.z, cases[i].expectedMaterial.w);
		std::snprintf(oracleText, sizeof(oracleText), "%.4f %.4f %.4f %.4f", oracleMaterial.x, oracleMaterial.y, oracleMaterial.z, oracleMaterial.w);
		std::snprintf(shaderText, sizeof(shaderText), "%.4f %.4f %.4f %.4f", o.material.x, o.material.y, o.material.z, o.material.w);
		std::printf("%-52s %-26s %-26s %-26s %s\n", cases[i].name, expectedText, oracleText, shaderText,
			ok ? "ok" : (!layoutOk ? "LAYOUT_MISMATCH"
				: (!sampleOk ? "SAMPLE_MISMATCH"
					: (!tintOk ? "TINT_MISMATCH"
						: (!materialOk ? "MATERIAL_MISMATCH" : "FINAL_MISMATCH")))));
	}

	std::printf("\n%s\n", allOk ? "PROBE: every case matches the expectation and the oracle" : "PROBE: MISMATCH - see the rows above");
	context->Release();
	device->Release();
	return allOk ? 0 : 2;
}
