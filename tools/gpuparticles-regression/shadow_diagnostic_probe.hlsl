// The offline regression for the GPUParticles in-game SHADOW diagnostic.
//
// It includes the PRODUCTION header (features\GPUParticles\Shaders\GPUParticles\
// ShadowDiagnostics.hlsli) with the same include root the game uses, so the code
// under test is the code the game runs and not a copy of it.
//
// The host (shadow_diagnostic_probe.cpp) holds an INDEPENDENT oracle: its own
// matrix arithmetic, its own projection, its own linearisation, its own cascade
// selection, its own range test, its own volume test and its own colour choice,
// all written out in C++ and never calling the shader's helpers. The shader's
// answer and the oracle's answer have to agree, case by case, at every camera
// angle.
//
// WHAT IS NOT UNDER TEST HERE
//
// The shadow VALUE is a case input, not something this probe computes. The
// diagnostic shows the shadow the PRODUCTION returned, and the production's
// shadow is the shadow map's reading - that is the shadow camera probe's
// business (shadow_camera_probe.*), and duplicating the map sampling here would
// only be a second copy of it.
//
// What IS under test here is the diagnostic's own arithmetic: the view depth it
// measures, the cascade it selects, the range it reports, whether the shadow
// map's footprint reaches the point at all, and the colour each of those
// verdicts is drawn in.
//
// WHY IT IS A PIXEL SHADER
//
// The directional shadow light data is bound at t98, and a compute shader only
// has thirty two shader resource slots (t0-t31), so a compute shader could not
// read it at all. The game binds the same buffer at slot 98 in a pixel shader.

#include "Common/SharedData.hlsli"

// The production sampler. The shared shadow sampling header reads the shadow map
// with a sampler called LinearSampler, and HLSL resolves a resource at its
// declaration, so the sampler has to exist before the header is included. The
// probe never samples the map.
SamplerState LinearSampler : register(s0);

// The VOLUMETRIC_SHADOWS define is what the game compiles the particle pixel
// shader with when the volumetric shadows feature is loaded, and the diagnostic's
// availability test is behind it.
#define VOLUMETRIC_SHADOWS
#include "Common/ShadowSampling.hlsli"

#include "GPUParticles/ShadowDiagnostics.hlsli"

// One test case.
struct ProbeCase
{
	// xyz = the absolute world point, w = the shadow value the production returned.
	float4 worldPoint;
	// x = the shadow strength, y = the diagnostic mode.
	float4 params;
};

StructuredBuffer<ProbeCase> g_cases : register(t0);

// The colour cases. The colour function is a PURE function of the terms, so
// the terms are the input: these cases carry synthetic ones, which is the only
// way to check the two new views (the raw VSM and the distance fade) without a
// shadow map - the map's reading is not what those two views are about.
struct ColourCase
{
	// x = the raw VSM, y = the fade factor, z = the shadow, w = the beyond range flag
	float4 values;
	// x = the available flag, y = the diagnostic mode
	float4 flags;
};

StructuredBuffer<ColourCase> g_colourCases : register(t1);

// The number of render target pixels one case occupies.
static const uint kPartsPerCase = 3u;

// The number of colour cases. It is a compile time constant HERE and in the
// host (see kColourCaseCount in shadow_diagnostic_probe.cpp): the colour cases
// come FIRST in the render target, so that the pixel index of a case does not
// depend on how many colour cases there are.
static const uint kColourCaseCount = 8u;

struct VSOutput
{
	float4 position : SV_POSITION;
};

// A quad over the whole render target. The vertex id picks the corner, so no
// vertex buffer is needed.
VSOutput mainVS(uint vertexID : SV_VertexID)
{
	VSOutput output;
	const float2 corner = float2(
		(vertexID & 1u) != 0u ? 1.0f : -1.0f,
		(vertexID & 2u) != 0u ? 1.0f : -1.0f);
	output.position = float4(corner, 0.0f, 1.0f);
	return output;
}

float4 mainPS(VSOutput input) : SV_TARGET0
{
	// The pixel's own index: the render target is one pixel per part per case,
	// and the colour cases come first.
	const uint pixel = (uint)(input.position.x);

	// The colour cases: synthetic terms, and the colour the diagnostic draws
	// for them. This is how the two new views are checked - the raw VSM and the
	// distance fade - together with the two ways a view can say "there is
	// nothing here": red past the last cascade and magenta when the shadow is
	// not available at all.
	if (pixel < kColourCaseCount) {
		const ColourCase c = g_colourCases[pixel];
		ShadowDiagnosticTerms terms;
		terms.shadow = c.values.z;
		terms.viewDepth = 0.0f;
		terms.cascadeSelect = 0.0f;
		terms.primaryCascade = 0u;
		terms.blends = false;
		terms.beyondRange = c.values.w > 0.5f;
		terms.usedCascades = 1u;
		terms.coveredCascade0 = false;
		terms.coveredCascade1 = false;
		terms.available = c.flags.x > 0.5f;
		terms.rawShadow = c.values.x;
		terms.fadeFactor = c.values.y;
		terms.fadeRatio = 0.0f;
		const float3 colour = GPUParticles_ShadowDiagnosticColour((uint)c.flags.y, terms);
		return float4(colour, 1.0f);
	}

	const uint casePixel = pixel - kColourCaseCount;
	const uint caseIndex = casePixel / kPartsPerCase;
	const uint part = casePixel - caseIndex * kPartsPerCase;

	const ProbeCase c = g_cases[caseIndex];
	const uint mode = (uint)c.params.y;

	// THE PRODUCTION CALL. The gather and the colour are the production's own
	// functions, and the shadow value is the one the production returned.
	const ShadowDiagnosticTerms terms = GPUParticles_GatherShadowDiagnostics(
		c.worldPoint.xyz,
		c.worldPoint.w,
		c.params.x);
	const float3 colour = GPUParticles_ShadowDiagnosticColour(mode, terms);

	if (part == 0u) {
		// The shadow, the view depth, the cascade selection and whether the shadow
		// could be read at all.
		return float4(terms.shadow, terms.viewDepth, terms.cascadeSelect, terms.available ? 1.0f : 0.0f);
	}
	if (part == 1u) {
		// The primary cascade, whether the two cascades are blended, whether the
		// point is past the last cascade and whether cascade 0 covers it.
		return float4(
			(float)terms.primaryCascade,
			terms.blends ? 1.0f : 0.0f,
			terms.beyondRange ? 1.0f : 0.0f,
			terms.coveredCascade0 ? 1.0f : 0.0f);
	}
	// Whether cascade 1 covers it, and the colour the diagnostic draws.
	return float4(terms.coveredCascade1 ? 1.0f : 0.0f, colour.x, colour.y, colour.z);
}
