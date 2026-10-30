// The offline regression for the GPUParticles material stage diagnostics.
//
// It includes the PRODUCTION helpers with the same include root the game uses:
//   GPUParticles/ParticleFade.hlsli      - the material contract (ComposeMaterial,
//                                          ApplyCoverage)
//   GPUParticles/MaterialDiagnostics.hlsli - the diagnostic's expectations and verdict
// so the code under test is the code the game runs and not a copy of it.
//
// The host (material_diagnostics_probe.cpp) holds an INDEPENDENT oracle: its own
// expectations and its own verdict, written out in C++ and never calling the shader's
// helpers. The probe reports the stage values it computed AND the verdict it reached;
// the oracle computes the verdict it expects from those values, and the case table
// carries a hand written expectation. All three have to agree.
//
// The FAULT column injects a deliberate mistake into the "actual" side - the side that
// stands for the production path - so that the criterion is shown to DETECT it:
//   0 = none
//   1 = the fade scales the COLOUR but not the coverage (the rim darkening)
//   2 = the fade scales the COVERAGE but not the colour
//   3 = the colour key applies its factor twice
//   4 = the final colour is off by a little (inside the tolerance)
//   5 = the final colour is off by more (outside the tolerance)
//   6 = the final coverage is off, where there should be (almost) none

#include "GPUParticles/ParticleFade.hlsli"
#include "GPUParticles/MaterialDiagnostics.hlsli"

struct Case
{
	float4 sample;     // the premultiplied sample
	float4 tint;       // the colour key
	float softNear;    // the soft and near fade factor
	float fog;         // the fog factor
	uint mode;         // 1 = the straight colour, 2 = the local error, 3 = the cumulative error
	uint stage;        // 0 = the sample, 1 = the colour key, 2 = the fade, 3 = the fog
	uint input;        // 0 = the sprite's own colour, 1 = the fixed colour
	uint fixedPalette; // 0 white, 1 red, 2 green, 3 blue
	uint fault;        // the injected mistake, see the header
	// The padding brings the structure to exactly 80 bytes, which is a multiple of 16:
	// the host packs the cases the same way, and a stride that both sides agree on is
	// what keeps the shader from reading the wrong case.
	uint pad0;
	uint pad1;
	uint pad2;
	uint pad3;
	uint pad4;
};

struct Output
{
	float4 verdict;
	float4 source;
	float4 tintStage;
	float4 fadeStage;
	float4 finalStage;
	// What the shader actually read out of the case table. The host checks it against
	// the case it sent, so a stride that does not match shows up as a layout error
	// rather than as a mysterious mismatch.
	float4 rawSample;
	float4 rawTint;
	float4 rawControl; // mode, stage, input, fixedPalette
};

StructuredBuffer<Case> g_cases : register(t0);
RWStructuredBuffer<Output> g_out : register(u0);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	// The dispatch is rounded up to whole groups, so the last group runs past the end of
	// the case table. The bounds come from the buffer itself, not from a constant.
	uint count;
	uint stride;
	g_cases.GetDimensions(count, stride);
	if (id.x >= count)
		return;

	Case c = g_cases[id.x];

	// The source: the sample, or the fixed input - the fixed colour carrying the
	// sample's real alpha. This is the same substitution the pixel shader makes BEFORE it
	// composes the material, so the values below are the production values.
	float4 source = c.sample;
	if (c.input == 1u)
		source = GPUParticles_StageDiagFixedInput(source, c.fixedPalette);

	// The "actual" side: the PRODUCTION helpers, exactly as the pixel shader calls them.
	float4 tintStage = GPUParticles_ComposeMaterial(source, c.tint);
	float4 finalStage;
	if (c.fault == 1u) {
		// The fade scales the colour but not the coverage.
		finalStage = float4(tintStage.rgb * (c.softNear * c.fog), tintStage.a);
	} else if (c.fault == 2u) {
		// The fade scales the coverage but not the colour.
		finalStage = float4(tintStage.rgb, tintStage.a * (c.softNear * c.fog));
	} else if (c.fault == 3u) {
		// The colour key applies its factor twice: the classic extra darkening.
		float4 doubled = GPUParticles_ComposeMaterial(source, c.tint);
		doubled.rgb = doubled.rgb * c.tint.rgb * c.tint.a;
		tintStage = doubled;
		finalStage = GPUParticles_ApplyCoverage(doubled, c.softNear * c.fog);
	} else if (c.fault == 4u) {
		finalStage = GPUParticles_ApplyCoverage(tintStage, c.softNear * c.fog);
		finalStage.rgb += 0.001f;
	} else if (c.fault == 5u) {
		finalStage = GPUParticles_ApplyCoverage(tintStage, c.softNear * c.fog);
		finalStage.rgb += 0.02f;
	} else if (c.fault == 6u) {
		finalStage = GPUParticles_ApplyCoverage(tintStage, c.softNear * c.fog);
		finalStage.a = 0.05f;
	} else {
		finalStage = GPUParticles_ApplyCoverage(tintStage, c.softNear * c.fog);
	}

	// The fade stage: a RECONSTRUCTION, because the production path applies the fade and
	// the fog as one accumulated factor. The pixel shader does the same.
	float4 fadeStage = GPUParticles_StageDiagExpectFade(tintStage, c.softNear);

	float3 verdict = GPUParticles_StageDiagnosticColour(
		source, c.tint, tintStage, fadeStage, finalStage, c.softNear, c.fog, c.mode, c.stage);

	Output o;
	o.verdict = float4(verdict, 1.0);
	o.source = source;
	o.tintStage = tintStage;
	o.fadeStage = fadeStage;
	o.finalStage = finalStage;
	o.rawSample = c.sample;
	o.rawTint = c.tint;
	o.rawControl = float4(c.mode, c.stage, c.input, c.fixedPalette);
	g_out[id.x] = o;
}
