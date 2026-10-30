#ifndef __GPUPARTICLES_MATERIALDIAGNOSTICS_HLSLI__
#define __GPUPARTICLES_MATERIALDIAGNOSTICS_HLSLI__

// The material STAGE diagnostics: the independent arithmetic the material stages are
// judged against, and the verdict the pixel shader draws.
//
// The material is a chain of stages:
//
//   sample -> colour key (tint) -> soft / near fade -> fog -> the blend
//
// and every stage after the sample multiplies the material by a factor. A stage that
// multiplies once is correct; a stage that multiplies twice, or that multiplies the
// colour and not the coverage, darkens the sprite. These diagnostics exist to tell those
// cases apart.
//
// THREE RULES. They are the whole design, and every function below obeys them.
//
// 1. THE EXPECTATIONS ARE WRITT OUT HERE, BY HAND. They are NOT taken from
//    ParticleFade.hlsli. GPUParticles_ComposeMaterial and GPUParticles_ApplyCoverage are
//    the code under test: an expectation built by calling them would compare the code
//    with itself and always agree, whatever the code did. The formulas below are the same
//    arithmetic written out again, so a mistake in the production helper shows up as a
//    disagreement instead of being copied into the expectation.
//
// 2. THE "ACTUAL" VALUE COMES FROM THE PRODUCTION PATH. The values handed to the
//    functions below are the ones the production path produced: the material after the
//    colour key, and the FINAL material after the accumulated fade. The one exception is
//    the fade stage, which the production path does not keep - it applies the soft / near
//    fade and the fog as ONE accumulated factor - so the fade stage's value is a
//    RECONSTRUCTION (the colour key result times the fade factor), and it is labelled as
//    such everywhere it is shown.
//
// 3. NORMAL MODE RUNS NONE OF THIS. Every function here is called from the diagnostic
//    branch of the pixel shader only. The shipping path does not divide, does not compute
//    a residual and does not evaluate a tolerance.
//
// THE TWO EXPECTATIONS, AND HOW THEY DIFFER
//
//   LOCAL      the stage applied its own factor to the value it actually received:
//              actual[N] vs actual[N-1] * factor[N]
//   CUMULATIVE the whole chain from the source matches:
//              actual[N] vs source -> tint -> fade -> fog
//
// A local comparison cannot see a mistake made EARLIER in the chain: if the colour key
// applied its factor twice, the fade stage still receives "whatever came before" and
// applies its own factor to it correctly. The cumulative comparison re-derives the whole
// chain from the sample, so it does see that. The two are complementary: the local one
// says "this stage went wrong", the cumulative one says "the chain up to here is wrong".
//
// Per stage, with S = the sample (or the fixed input), T = the tint, P = the colour key
// result, F = the soft / near fade factor and G = the fog factor:
//
//   stage   actual (what the shader has)              local expectation            cumulative expectation
//   sample  S                                        not judged                  not judged
//   tint    P = ComposeMaterial(S, T)                 S.rgb*T.rgb*T.a, S.a*T.a     the same
//   fade    P*F  (RECONSTRUCTION)                     P*F                          E_tint*F
//   fog     the FINAL material, via ApplyCoverage     P*F*G                        E_tint*F*G
//
// Three rows have to be read with care:
//
//   - The sample row has NO expectation. The sample is the SOURCE of the chain, so
//     comparing it with itself always agrees, and an always-agreeing comparison is not
//     a verdict. The panel therefore offers the sample only in the straight colour
//     view, and the error modes start at the colour key.
//
//   - The fade row's actual value IS the reconstruction, so its LOCAL comparison agrees
//     with itself. The panel therefore does not offer the fade stage for the local
//     comparison; the cumulative one is the meaningful check there, because it re-derives
//     the colour key from the sample and sees a colour key that went wrong.
//
//   - The fog row is the one that measures the real thing: its actual value is the final
//     material the shipping path produced, and the local expectation is P*F*G, i.e. the
//     accumulated expectation of the material after the colour key, the fade and the fog.
//
// WHAT A VERDICT DOES NOT PROVE: the criteria compare the stages of the MATERIAL. They do
// NOT prove that the fade factor, the depth or the fog amount are the right numbers, they
// say nothing about the semantics of the DDS the sprite came from, and they say nothing
// about the blend state, about overlapping sprites or about the post process. A green
// verdict means "the material stages agree with each other", not "the sprite looks right".

// The stage the diagnostic observes.
static const uint GPUPARTICLES_STAGEDIAG_STAGE_SAMPLE = 0u;
static const uint GPUPARTICLES_STAGEDIAG_STAGE_TINT = 1u;
static const uint GPUPARTICLES_STAGEDIAG_STAGE_FADE = 2u;
static const uint GPUPARTICLES_STAGEDIAG_STAGE_FOG = 3u;

// The colours the verdict is drawn in.
//
//   green  the stage agrees with its expectation
//   red    the stage does not agree, or a value is not finite
//   blue   the expected coverage is (near) zero, so there is no colour to judge
float3 GPUParticles_StageDiagVerdictOk()
{
	return float3(0.0f, 1.0f, 0.0f);
}

float3 GPUParticles_StageDiagVerdictMismatch()
{
	return float3(1.0f, 0.0f, 0.0f);
}

float3 GPUParticles_StageDiagVerdictNoCoverage()
{
	return float3(0.0f, 0.0f, 1.0f);
}

// The answer for a stage that has NO independent expectation at all.
//
// The sample is the SOURCE of the chain, so there is nothing to compare it against:
// comparing the sample with itself always agrees, and an always-agreeing comparison
// looks like a verdict that proves nothing. The panel does not offer the sample in
// the error modes and the CPU moves the stage to the colour key, so this is the
// safety net for an inconsistent flag combination.
//
// It is magenta on purpose: magenta is none of the three verdict colours, so it can
// never be read as "agrees", "disagrees" or "no coverage". It must NOT be a green:
// green means "this stage agrees with its expectation", and there is no expectation
// here to agree with.
float3 GPUParticles_StageDiagVerdictNotJudged()
{
	return float3(1.0f, 0.0f, 1.0f);
}

// How far two numbers may differ before the comparison calls it a mismatch.
//
// The absolute term is the floor: below it the two numbers are the same for every purpose
// that matters here. A float32 pipeline carries a few units in the last place, and the
// expectation and the production path do not associate their multiplies the same way, so
// an exact comparison would report a difference where there is none.
//
// The relative term only applies above the floor. Two nearly zero numbers have no
// meaningful ratio, and comparing them relatively would measure the noise of a division
// by zero - which is exactly what this diagnostic must not do.
static const float GPUPARTICLES_STAGEDIAG_ABS_TOLERANCE = 0.002f;
static const float GPUPARTICLES_STAGEDIAG_REL_TOLERANCE = 0.02f;
static const float GPUPARTICLES_STAGEDIAG_REL_FLOOR = 0.01f;

// Below this coverage the colour carries no information. In the premultiplied
// representation a pixel with no coverage has no colour either - it is zero there - so
// both the actual and the expected colour are zero, and comparing them would only measure
// zero against zero. The recovery of the straight colour uses the same threshold, so the
// two answers agree: where there is no coverage there is no colour to show.
static const float GPUPARTICLES_STAGEDIAG_COVERAGE_EPSILON = 0.001f;

// Is the number finite? NaN is the only value that is not equal to itself, and an
// infinity is the only value whose magnitude is larger than any finite float; both
// comparisons below are false for a NaN, so one of them would be enough. Both are kept so
// that a compiler which assumes there are no NaNs cannot fold the check away.
//
// The bound is 3.0e38 rather than the largest finite float: a literal at the very top of
// the range risks being rounded to an infinity by the parser, and a material value that
// large cannot come out of this chain anyway.
bool GPUParticles_StageDiagIsFinite(float a_value)
{
	return (a_value == a_value) && (abs(a_value) <= 3.0e38f);
}

bool GPUParticles_StageDiagIsFinite4(float4 a_value)
{
	return GPUParticles_StageDiagIsFinite(a_value.x)
		&& GPUParticles_StageDiagIsFinite(a_value.y)
		&& GPUParticles_StageDiagIsFinite(a_value.z)
		&& GPUParticles_StageDiagIsFinite(a_value.w);
}

// Do the two numbers differ enough to call it a mismatch?
bool GPUParticles_StageDiagMismatch(float a_actual, float a_expected)
{
	const float difference = abs(a_actual - a_expected);
	if (difference <= GPUPARTICLES_STAGEDIAG_ABS_TOLERANCE)
		return false;
	// A relative comparison only says something when the numbers are big enough for it.
	const float magnitude = max(abs(a_actual), abs(a_expected));
	if (magnitude <= GPUPARTICLES_STAGEDIAG_REL_FLOOR)
		return false;
	return difference > GPUPARTICLES_STAGEDIAG_REL_TOLERANCE * magnitude;
}

bool3 GPUParticles_StageDiagMismatch3(float3 a_actual, float3 a_expected)
{
	const float3 difference = abs(a_actual - a_expected);
	const float3 magnitude = max(abs(a_actual), abs(a_expected));
	const bool3 overAbsolute = difference > GPUPARTICLES_STAGEDIAG_ABS_TOLERANCE;
	const bool3 bigEnough = magnitude > GPUPARTICLES_STAGEDIAG_REL_FLOOR;
	const bool3 overRelative = difference > GPUPARTICLES_STAGEDIAG_REL_TOLERANCE * magnitude;
	return overAbsolute & bigEnough & overRelative;
}

// The colour key stage: the sample's premultiplied colour times the tint's colour and the
// tint's alpha; the coverage times the tint's alpha.
//
// Written out instead of calling GPUParticles_ComposeMaterial - see rule 1 at the top of
// this file. The order of the multiplies is the production helper's, so the two agree to
// the last bit when the production helper is right.
float4 GPUParticles_StageDiagExpectTint(float4 a_sample, float4 a_tint)
{
	float4 expected;
	expected.rgb = a_sample.rgb * a_tint.rgb * a_tint.a;
	expected.a = a_sample.a * a_tint.a;
	return expected;
}

// The fade stage: the value that came in, scaled by the soft and near fade factor.
float4 GPUParticles_StageDiagExpectFade(float4 a_before, float a_softNear)
{
	return a_before * a_softNear;
}

// The fog stage: the value that came in, scaled by the fog transmittance.
float4 GPUParticles_StageDiagExpectFog(float4 a_before, float a_fog)
{
	return a_before * a_fog;
}

// The fixed colours the diagnostic can use instead of the sprite's own colour.
//
// The colour is a constant, so whatever the stage chain does to it is visible directly:
// a darkening that shows up here belongs to the chain and not to the sprite's pixels.
float3 GPUParticles_StageDiagFixedRGB(uint a_palette)
{
	if (a_palette == 1u)
		return float3(1.0f, 0.0f, 0.0f);
	if (a_palette == 2u)
		return float3(0.0f, 1.0f, 0.0f);
	if (a_palette == 3u)
		return float3(0.0f, 0.0f, 1.0f);
	return float3(1.0f, 1.0f, 1.0f);
}

// The fixed input: the sprite's REAL sampled alpha, and the fixed colour premultiplied by
// it. The alpha is the sprite's own, so the shape of the sprite does not change - only
// its colour does, and the stages after it can be read off directly.
float4 GPUParticles_StageDiagFixedInput(float4 a_sample, uint a_palette)
{
	return float4(GPUParticles_StageDiagFixedRGB(a_palette) * a_sample.a, a_sample.a);
}

// The stage's own colour, recovered from a premultiplied value.
//
// Where the coverage is (near) zero the premultiplied representation holds no colour: it
// is zero there, and no division brings it back. The result is black, and that is a
// statement about the representation and NOT an error - the error verdict reports the
// no-coverage case in blue instead of in red.
float3 GPUParticles_StageDiagStraightColour(float4 a_premultiplied)
{
	if (a_premultiplied.a <= GPUPARTICLES_STAGEDIAG_COVERAGE_EPSILON)
		return float3(0.0f, 0.0f, 0.0f);
	return a_premultiplied.rgb / a_premultiplied.a;
}

// The verdict for one stage: the colour the diagnostic draws.
//
// The coverage is judged FIRST and on its own. A coverage that does not match is a
// failure even where the colour cannot be judged at all, so the "no coverage" answer can
// never hide it.
float3 GPUParticles_StageDiagVerdict(float4 a_actual, float4 a_expected)
{
	// A value that is not finite cannot be judged: something in the chain produced a NaN
	// or an infinity, and that is a failure in its own right.
	if (!GPUParticles_StageDiagIsFinite4(a_actual) || !GPUParticles_StageDiagIsFinite4(a_expected))
		return GPUParticles_StageDiagVerdictMismatch();

	if (GPUParticles_StageDiagMismatch(a_actual.a, a_expected.a))
		return GPUParticles_StageDiagVerdictMismatch();

	// Where the expected coverage is (near) zero there is no colour to compare: both the
	// actual and the expected colour are zero there. Reporting that as a failure would be
	// reading the zero as an error.
	if (a_expected.a <= GPUPARTICLES_STAGEDIAG_COVERAGE_EPSILON)
		return GPUParticles_StageDiagVerdictNoCoverage();

	if (any(GPUParticles_StageDiagMismatch3(a_actual.rgb, a_expected.rgb)))
		return GPUParticles_StageDiagVerdictMismatch();

	return GPUParticles_StageDiagVerdictOk();
}

// The stage diagnostic: what the pixel shader draws instead of the material.
//
// a_source      the sample as it entered the material (the fixed input, when that is the
//               selected input)
// a_tint        the tint the colour key applies
// a_tintStage   the REAL material after the colour key (GPUParticles_ComposeMaterial)
// a_fadeStage   the RECONSTRUCTION of the fade stage: a_tintStage * a_softNear
// a_finalStage  the REAL final material, after the accumulated fade
// a_softNear    the soft and near fade factor
// a_fog         the fog factor
// a_mode        1 = the straight colour, 2 = the local error, 3 = the cumulative error
// a_stage       0 = the sample, 1 = the colour key, 2 = the fade, 3 = the fog
float3 GPUParticles_StageDiagnosticColour(
	float4 a_source,
	float4 a_tint,
	float4 a_tintStage,
	float4 a_fadeStage,
	float4 a_finalStage,
	float a_softNear,
	float a_fog,
	uint a_mode,
	uint a_stage)
{
	// The stage's actual value.
	float4 actual;
	if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_TINT)
		actual = a_tintStage;
	else if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_FADE)
		actual = a_fadeStage;
	else if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_FOG)
		actual = a_finalStage;
	else
		actual = a_source;

	if (a_mode == 1u) {
		// The stage's own colour, recovered from the premultiplied value.
		if (!GPUParticles_StageDiagIsFinite4(actual))
			return GPUParticles_StageDiagVerdictMismatch();
		return GPUParticles_StageDiagStraightColour(actual);
	}

	// The error modes. The SAMPLE has no independent expectation - it IS the source of
	// the chain - so there is nothing to compare it against. The panel does not offer
	// it in these modes and the CPU moves the stage to the colour key; if the
	// combination arrives anyway, the answer is "not judged" in magenta, which is
	// never a green "everything agrees".
	if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_SAMPLE)
		return GPUParticles_StageDiagVerdictNotJudged();

	float4 expected;
	if (a_mode == 2u) {
		// The LOCAL expectation: the stage applied its own factor to the value it
		// actually received.
		if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_TINT) {
			expected = GPUParticles_StageDiagExpectTint(a_source, a_tint);
		} else if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_FADE) {
			// NOTE: the fade stage's actual value IS this product (it is a
			// reconstruction), so this comparison agrees with itself. The panel does not
			// offer the fade stage for the local comparison.
			expected = GPUParticles_StageDiagExpectFade(a_tintStage, a_softNear);
		} else {
			// The final material against the accumulated expectation: the colour key
			// result, times the soft and near fade, times the fog.
			expected = GPUParticles_StageDiagExpectFog(
				GPUParticles_StageDiagExpectFade(a_tintStage, a_softNear), a_fog);
		}
	} else {
		// The CUMULATIVE expectation: the whole chain, re-derived from the sample.
		const float4 expectedTint = GPUParticles_StageDiagExpectTint(a_source, a_tint);
		if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_TINT) {
			expected = expectedTint;
		} else if (a_stage == GPUPARTICLES_STAGEDIAG_STAGE_FADE) {
			expected = GPUParticles_StageDiagExpectFade(expectedTint, a_softNear);
		} else {
			expected = GPUParticles_StageDiagExpectFog(
				GPUParticles_StageDiagExpectFade(expectedTint, a_softNear), a_fog);
		}
	}

	return GPUParticles_StageDiagVerdict(actual, expected);
}

#endif  // __GPUPARTICLES_MATERIALDIAGNOSTICS_HLSLI__
