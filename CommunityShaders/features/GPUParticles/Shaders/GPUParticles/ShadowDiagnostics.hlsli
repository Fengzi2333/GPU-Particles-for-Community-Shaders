#ifndef __GPUPARTICLES_SHADOWDIAGNOSTICS_HLSLI__
#define __GPUPARTICLES_SHADOWDIAGNOSTICS_HLSLI__

// The in-game SHADOW diagnostics: five views of the scene's directional shadow,
// drawn instead of the sprite's material.
//
// WHAT IS UNDER TEST
//
// The GPUParticles pixel shader takes the scene's directional shadow at the
// PARTICLE'S OWN position:
//
//   RenderPS.hlsl
//     -> ParticleLighting.hlsli  GPUParticles_GatherLightingTerms
//       -> ShadowSampling::GetLightingShadow(positionRelative, detailedShadow)
//         -> VolumetricShadows::GetVSMShadow2D(position, detailedShadow)
//
// The shadow VALUE the visibility view shows is the one the production path
// produced: the diagnostic calls the production gather and reads its shadow
// term. It does NOT compute a second shadow, so the number on screen is the
// number the game lights the particle with.
//
// What the diagnostic adds is the state the production helper keeps to itself:
// which cascade it picked, whether the point is past the last cascade at all,
// and whether the shadow map's footprint even reaches the point. Those are read
// out of the SAME inputs the production helper reads - the per frame block at
// b12, the shared data block at b5 and the directional shadow light data at
// t98 - so the diagnostic and the production cannot disagree about the frame.
//
// THREE RULES. They are the whole design, and every function below obeys them.
//
// 1. THE SHADOW VALUE IS THE PRODUCTION'S. See above.
//
// 2. THE COVERAGE IS JUDGED ON THE RAW LIGHT SPACE POSITION. The production
//    helper clamps the light space XY with saturate() before it samples the
//    map, so a point outside the map's footprint reads the map's EDGE. That is
//    not a reading of this point, and the coverage view must not call it one:
//    the test below is on the position BEFORE the clamp.
//
// 3. NORMAL MODE RUNS NONE OF THIS. Every function here is called from the
//    diagnostic branch of the pixel shader only. The shipping path does not
//    evaluate a cascade, does not test a volume and does not pick a colour.
//
// WHAT THE DIAGNOSTIC DOES NOT SHOW
//
// It says nothing about whether the production's shadow term is CORRECT, and it
// does not change it. It shows what the production read and where it read it
// from, which is what a fixed world point needs when its lighting changes with
// the camera: the view depth, the cascade selection and the distance fade all
// come out of the camera's own view projection, so they move when the camera
// turns (docs/design/lighting-parameter-audit.md).
//
// The shadow map itself is at t18 and is read by the production gather; the
// cascade splits and the light space projections are at t98.
//
// THE TWO NEW VIEWS
//
// 'Raw VSM' and 'Distance fade' split the production's shadow into its two
// factors, because the production returns ONE number and that number hides
// which of the two moved:
//
//   final = lerp(1, raw, fadeFactor)
//
//   raw        the shadow map's own reading of this point, with the cascade
//              selection, the mip and the cascade blend the production uses,
//              but WITHOUT the distance fade
//   fadeFactor the distance fade's contribution: 1 means the map's reading is
//              used as it is, 0 means it is discarded and the shadow is fully lit
//
// Both come out of the PRODUCTION's own decomposition
// (VolumetricShadows::GetVSMShadow2DResult), so they are the production's
// numbers and not a second implementation of them.

#include "Common/SharedData.hlsli"
#include "Common/ShadowSampling.hlsli"

// The views the diagnostic can draw. THREE bits, in the per frame block's spare
// dword; see GPUParticles::kPerFrameFlagShadowDiagModeShift.
static const uint GPUPARTICLES_SHADOWDIAG_MODE_OFF = 0u;
static const uint GPUPARTICLES_SHADOWDIAG_MODE_VISIBILITY = 1u;
static const uint GPUPARTICLES_SHADOWDIAG_MODE_CASCADE = 2u;
static const uint GPUPARTICLES_SHADOWDIAG_MODE_COVERAGE = 3u;
// The shadow map's own reading, with the production's cascade selection, mip and
// blend, but WITHOUT the distance fade.
static const uint GPUPARTICLES_SHADOWDIAG_MODE_RAWVSM = 4u;
// The distance fade's contribution: 1 = the map's reading is used as it is,
// 0 = it is discarded and the shadow is fully lit.
static const uint GPUPARTICLES_SHADOWDIAG_MODE_FADE = 5u;

// The colours the diagnostic is drawn in.
//
//   magenta  there is nothing to show: the shadow is not available this frame.
//            It is deliberately NOT white - a white sprite would read as "fully
//            lit" and hide the very thing the diagnostic is for.
//   green    the near cascade / the point is inside both cascades' light space
//   cyan     the far cascade / the point is inside cascade 0's light space only
//   yellow   the two cascades are blended / the point is inside cascade 1's only
//   red      past the last cascade / the point is inside neither
//
// The two views that use the same colour mean different things there, and each
// view prints its own legend, so they are never mixed up in a screenshot.
float3 GPUParticles_ShadowDiagUnavailable()
{
	return float3(1.0f, 0.0f, 1.0f);
}

float3 GPUParticles_ShadowDiagCascade0()
{
	return float3(0.0f, 1.0f, 0.0f);
}

float3 GPUParticles_ShadowDiagCascade1()
{
	return float3(0.0f, 1.0f, 1.0f);
}

float3 GPUParticles_ShadowDiagBlending()
{
	return float3(1.0f, 1.0f, 0.0f);
}

float3 GPUParticles_ShadowDiagBeyondRange()
{
	return float3(1.0f, 0.0f, 0.0f);
}

float3 GPUParticles_ShadowDiagCoveredBoth()
{
	return float3(0.0f, 1.0f, 0.0f);
}

float3 GPUParticles_ShadowDiagCoveredCascade0()
{
	return float3(0.0f, 1.0f, 1.0f);
}

float3 GPUParticles_ShadowDiagCoveredCascade1()
{
	return float3(1.0f, 1.0f, 0.0f);
}

float3 GPUParticles_ShadowDiagNotCovered()
{
	return float3(1.0f, 0.0f, 0.0f);
}

// The valid range of the light space.
//
// The shadow map is a TEXTURE, so the light space position is a texture
// coordinate: x and y are the map's UV and z is its depth, and all three run
// from zero to one. A point outside that range is not in the map at all.
//
// The RULE is not written out here: it is the production's own
// (VolumetricShadows::IsInsideShadowMapVolume), so the coverage view and the
// production's cascade selection cannot disagree about which points the map
// reaches.
#if defined(VOLUMETRIC_SHADOWS)
bool GPUParticles_ShadowDiagInsideVolume(float3 a_lightSpace)
{
	return VolumetricShadows::IsInsideShadowMapVolume(a_lightSpace);
}
#else
// Without the volumetric shadow variant the production does not read the map
// at all, so there is nothing to cover and the diagnostic shows "unavailable".
bool GPUParticles_ShadowDiagInsideVolume(float3 a_lightSpace)
{
	return false;
}
#endif

// What the diagnostic knows about one particle.
struct ShadowDiagnosticTerms
{
	// The production's shadow: what the lighting factor applies to the directional
	// light. 1 means fully lit, 0 means fully occluded.
	float shadow;
	// The linear view depth the production helper measured, and the cascade
	// selection it made from it.
	float viewDepth;
	float cascadeSelect;
	// The cascade the production sampled first, and whether it also sampled the
	// other one.
	uint primaryCascade;
	bool blends;
	// The point is past the last cascade: the production returns one WITHOUT
	// reading the map at all.
	bool beyondRange;
	// Which cascades the production's reading came from, as a bit mask: bit 0
	// is cascade 0 and bit 1 is cascade 1. Zero means the map was not read:
	// the point is outside the footprint of every cascade the production would
	// have sampled.
	uint usedCascades;
	// Whether the point is inside the valid XYZ range of each cascade's light
	// space. The production's own saturate() on the XY is NOT applied here: a
	// clamped sample is the map's edge, not this point.
	bool coveredCascade0;
	bool coveredCascade1;
	// The shadow map could be read at all this frame.
	bool available;
	// The shadow map's own reading, with the production's cascade selection, its
	// mip and its cascade blend, but WITHOUT the distance fade. Past the last
	// cascade the map is not read at all, and the value is then the production's
	// early out: one.
	float rawShadow;
	// The distance fade's contribution: 1 means the map's reading is used as it
	// is, 0 means it is discarded and the shadow is fully lit. Past the last
	// cascade it is zero, because there is no reading to fade.
	float fadeFactor;
	// The raw fade ratio: 0 at the camera, 1 at the last cascade's end.
	float fadeRatio;
};

// The diagnostic's view of one particle.
//
// The shadow value is the production's: the caller passes in what the production
// lighting gather returned, and this function does not compute a shadow of its
// own.
//
// The rest is read out of the frame's own inputs:
//
//   b12  the per frame block: the camera's view projection and position
//   b5   the shared data block: the camera data the depth is linearised with
//   t98  the directional shadow light data: the cascades' projections and the
//        split distances
//
// The camera relative position is built the way the production shadow path
// builds it - the production helper takes a camera relative position and adds
// the camera position back itself - so the view depth below is the very depth
// the production measured, not a second measurement that happens to be close.
//
// The cascade selection, the range test and the map reading come out of the
// PRODUCTION's own decomposition (VolumetricShadows::GetVSMShadow2DResult), so
// the diagnostic cannot drift away from the production it observes: there is
// one copy of the cascade selection, the mip choice, the cascade blend and the
// distance fade curve in the tree, and the production is what uses it.
ShadowDiagnosticTerms GPUParticles_GatherShadowDiagnostics(
	float3 a_particleCenterWS,
	float a_shadowValue,
	float a_shadowStrength)
{
	ShadowDiagnosticTerms terms;
	terms.shadow = a_shadowValue;
	terms.viewDepth = 0.0f;
	terms.cascadeSelect = 0.0f;
	terms.primaryCascade = 0u;
	terms.blends = false;
	terms.beyondRange = false;
	terms.usedCascades = 0u;
	terms.coveredCascade0 = false;
	terms.coveredCascade1 = false;
	terms.rawShadow = 1.0f;
	terms.fadeFactor = 0.0f;
	terms.fadeRatio = 0.0f;

	// The shadow is only there when the volumetric shadow variant is compiled in,
	// the scene has directional shadows this frame and the emitter's shadow
	// strength says the map is read at all. Without the variant the production
	// helper does not read the map either - it returns one - so there is nothing
	// to show.
#if defined(VOLUMETRIC_SHADOWS)
	terms.available = ShadowSampling::HasDirectionalShadows() && (a_shadowStrength > 0.0f);
#else
	terms.available = false;
#endif

	// The camera relative position, exactly as the production shadow path builds
	// it.
	const float3 positionRelative = a_particleCenterWS - FrameBuffer::CameraPosAdjust.xyz;

#if defined(VOLUMETRIC_SHADOWS)
	// The production's own decomposition of the 2D VSM lookup. The same call the
	// production makes, on the same position, with the same inputs.
	const VolumetricShadows::VSMShadow2DResult vsm = VolumetricShadows::GetVSMShadow2DResult(positionRelative);
	terms.viewDepth = vsm.shadowMapDepth;
	terms.cascadeSelect = vsm.cascadeSelect;
	terms.primaryCascade = vsm.primaryCascade;
	terms.blends = vsm.blends;
	terms.beyondRange = vsm.beyondRange;
	terms.usedCascades = vsm.usedCascades;
	terms.rawShadow = vsm.rawShadow;
	terms.fadeFactor = vsm.fadeFactor;
	terms.fadeRatio = vsm.fadeRatio;
#else
	// Without the variant the production helper does not exist, so there is
	// nothing to read: the view depth is still measured, because it comes from
	// the camera's own matrices and not from the shadow map.
	terms.viewDepth = SharedData::GetScreenDepth(FrameBuffer::GetShadowDepth(positionRelative));
#endif

	// The absolute world position, the way the production helper reconstructs it
	// from the camera relative one.
	const float3 positionWS = positionRelative + FrameBuffer::CameraPosAdjust.xyz;

	// The cascade splits and the light space projections, out of the directional
	// shadow light data.
	const DirectionalShadowLightData lightData = DirectionalShadowLights[0];

	// The RAW light space positions of both cascades. The production clamps the XY
	// before it samples; the coverage test below needs the position BEFORE that
	// clamp, or every point outside the map would read as covered.
	const float3 lightSpace0 = mul(lightData.ShadowProj[0], float4(positionWS, 1.0)).xyz;
	const float3 lightSpace1 = mul(lightData.ShadowProj[1], float4(positionWS, 1.0)).xyz;
	terms.coveredCascade0 = GPUParticles_ShadowDiagInsideVolume(lightSpace0);
	terms.coveredCascade1 = GPUParticles_ShadowDiagInsideVolume(lightSpace1);

	return terms;
}

// The colour the diagnostic draws.
//
// VISIBILITY  the production's shadow, as grey: black is fully occluded, white
//             fully lit.
// CASCADE     which cascade the production sampled, and whether the point is
//             past the last one at all.
// COVERAGE    whether the shadow map's footprint reaches the point at all.
// RAWVSM      the shadow map's own reading, as grey: black is fully occluded by
//             the map, white fully lit by it. The distance fade is NOT applied,
//             so this is the factor the fade multiplies.
// FADE        the distance fade's contribution, as grey: white means the map's
//             reading is used as it is, black means it is discarded and the
//             shadow is fully lit.
//
// The magenta answer comes first and applies to every view: with no shadow map
// there is nothing to show, and showing white would be a lie - white is what a
// fully lit particle looks like.
float3 GPUParticles_ShadowDiagnosticColour(uint a_mode, ShadowDiagnosticTerms a_terms)
{
	if (!a_terms.available)
		return GPUParticles_ShadowDiagUnavailable();

	if (a_mode == GPUPARTICLES_SHADOWDIAG_MODE_VISIBILITY)
		return float3(a_terms.shadow, a_terms.shadow, a_terms.shadow);

	// The two factors of the production's shadow. Past the last cascade the map
	// is not read at all, so neither of them has a value there: the views say so
	// in red rather than showing a number that does not exist.
	if (a_mode == GPUPARTICLES_SHADOWDIAG_MODE_RAWVSM) {
		if (a_terms.beyondRange)
			return GPUParticles_ShadowDiagBeyondRange();
		return float3(a_terms.rawShadow, a_terms.rawShadow, a_terms.rawShadow);
	}

	if (a_mode == GPUPARTICLES_SHADOWDIAG_MODE_FADE) {
		if (a_terms.beyondRange)
			return GPUParticles_ShadowDiagBeyondRange();
		return float3(a_terms.fadeFactor, a_terms.fadeFactor, a_terms.fadeFactor);
	}

	if (a_mode == GPUPARTICLES_SHADOWDIAG_MODE_CASCADE) {
		if (a_terms.beyondRange)
			return GPUParticles_ShadowDiagBeyondRange();
		// The cascades the production ACTUALLY read, not the ones it intended
		// to read: a cascade that does not cover the point is not read at all,
		// and the answer says so.
		if (a_terms.usedCascades == 3u)
			return GPUParticles_ShadowDiagBlending();
		if (a_terms.usedCascades == 1u)
			return GPUParticles_ShadowDiagCascade0();
		if (a_terms.usedCascades == 2u)
			return GPUParticles_ShadowDiagCascade1();
		return GPUParticles_ShadowDiagNotCovered();
	}

	// The coverage. Past the last cascade the map is not read at all, so the
	// point is not covered by anything.
	if (a_terms.beyondRange)
		return GPUParticles_ShadowDiagNotCovered();
	if (a_terms.coveredCascade0 && a_terms.coveredCascade1)
		return GPUParticles_ShadowDiagCoveredBoth();
	if (a_terms.coveredCascade0)
		return GPUParticles_ShadowDiagCoveredCascade0();
	if (a_terms.coveredCascade1)
		return GPUParticles_ShadowDiagCoveredCascade1();
	return GPUParticles_ShadowDiagNotCovered();
}

#endif  // __GPUPARTICLES_SHADOWDIAGNOSTICS_HLSLI__
