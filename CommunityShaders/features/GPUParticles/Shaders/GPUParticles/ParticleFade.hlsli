#ifndef __GPUPARTICLES_PARTICLEFADE_HLSLI__
#define __GPUPARTICLES_PARTICLEFADE_HLSLI__

// The material contract of the GPUParticles sprite pass.
//
// There is ONE material and every blend mode uses it. The sprite arrives
// PREMULTIPLIED: the loader multiplies the sprite's colour by its alpha once, in linear
// light, BEFORE anything is resampled, so every filter afterwards - the resize and the
// mip chain - averages the colour and the coverage together and the colour stays
// proportional to the coverage (docs/issues/blending-modes.md).
//
//   material.rgb = sample.rgb * tint.rgb * tint.a
//   material.a   = sample.a   * tint.a
//
// The invariant that holds all of this together is
//
//   material.rgb == the sprite's straight colour * material.a
//
// so every coverage factor - the fade, the procedural shape, the fog - has to scale BOTH
// halves of the material. Scaling only the alpha would leave the colour brighter than
// the coverage it belongs to; scaling only the colour would attenuate the sprite twice,
// which is what put the dark band around a sprite before 1-7-4.
//
// The blend state then does nothing but blend: ONE / ONE for the additive emitters and
// ONE / INV_SRC_ALPHA for the alpha ones. Both take the same premultiplied colour, so
// the shader no longer has to know which of the two it is drawing - and the two compiled
// variants of RenderPS.hlsl differ in nothing but the blend state they are bound with.
//
// The offline probe (CommunityShaders/build/ALL/gp-audit) includes this file and runs it
// on the GPU, so the probe tests the same code the game runs instead of a copy of it.

// The colour SOURCE of the material.
//
// The material carries exactly ONE colour: either the sprite's own RGB or the emitter's
// colour key. Which one is decided here, once, and not again further down - so there is
// one compose, one coverage and one blend after it, and the fade, the fog and the blend
// all see the same material either way.
//
//   * the sprite's own colour: the emitter's RGB is dropped and the sprite's RGB is the
//     colour. The emitter's ALPHA still applies: it is the lifetime and the fade, not the
//     colour.
//   * the emitter's colour: the sprite's RGB is dropped and the emitter's colour key is
//     the colour. In the premultiplied representation that means the sample's colour
//     becomes white - and white in that representation IS the coverage - so the material's
//     colour becomes the emitter's colour times the coverage. That is what "the emitter's
//     colour key colours it" means.
//
// The alpha is never touched by the selection, in either mode: the sprite's alpha is the
// coverage and the emitter's alpha is the fade.
//
// The four inputs are the decision, and they are named so that the call site reads as
// prose:
//
//   a_requestedSpriteColour    the global switch asked for the sprite's own colour
//   a_hasSprite                the emitter has a real sprite. The procedural fallback has
//                               none: it is a white radial falloff, so there is no colour
//                               of its own to keep, and it keeps the emitter's colour
//                               either way
//   a_overrideToEmitterColour  the legacy "ignore DDS RGB" diagnostic asks for the
//                               emitter's colour, so it wins over the switch: a diagnostic
//                               that asks for the emitter's colour must not be answered
//                               with the sprite's colour
//   a_keepSourceColour         the source's RGB has to survive even in the emitter's
//                               colour mode. The stage diagnostic's fixed input needs
//                               that: its constant colour is the diagnostic's own, and
//                               replacing it with white would leave the diagnostic with
//                               nothing to tell the stages apart with
void GPUParticles_SelectColourSource(
	inout float4 a_sample,
	inout float4 a_tint,
	bool a_requestedSpriteColour,
	bool a_hasSprite,
	bool a_overrideToEmitterColour,
	bool a_keepSourceColour)
{
	if (a_requestedSpriteColour && a_hasSprite && !a_overrideToEmitterColour) {
		// The sprite's own colour: the emitter's RGB goes, its alpha stays.
		a_tint.rgb = 1.0;
	} else if (!a_keepSourceColour) {
		// The emitter's colour: the sprite's RGB goes.
		a_sample.rgb = a_sample.a;
	}
}

// The material of a sprite: the sampled (premultiplied) colour times the tint.
//
// The tint's own alpha takes part twice, and that is deliberate: it is the emitter's
// colour key, and a colour key with an alpha is a request to fade the sprite out. It
// scales the coverage (the alpha) and the colour (so the sprite does not keep its full
// brightness while it fades), which keeps the invariant above.
float4 GPUParticles_ComposeMaterial(float4 a_sample, float4 a_tint)
{
	float4 material;
	material.rgb = a_sample.rgb * a_tint.rgb * a_tint.a;
	material.a = a_sample.a * a_tint.a;
	return material;
}

// A coverage factor. It scales the premultiplied colour and the coverage together, so
// the invariant survives: the sprite's straight colour stays the same and only its
// coverage falls.
float4 GPUParticles_ApplyCoverage(float4 a_material, float a_coverage)
{
	return a_material * a_coverage;
}

// The sprite's own colour, recovered from the premultiplied sample.
//
// DIAGNOSTIC ONLY. The production path never divides: the colour of a fully transparent
// pixel is not in the premultiplied representation any more - it is zero there, and no
// division brings it back. So this answers "what colour does the sprite have here", and
// it cannot answer "what colour did the file have where it was transparent".
float3 GPUParticles_RecoverStraightRGB(float4 a_premultiplied)
{
	if (a_premultiplied.a <= 1e-4f)
		return float3(0.0, 0.0, 0.0);
	return a_premultiplied.rgb / a_premultiplied.a;
}

#endif  // __GPUPARTICLES_PARTICLEFADE_HLSLI__
