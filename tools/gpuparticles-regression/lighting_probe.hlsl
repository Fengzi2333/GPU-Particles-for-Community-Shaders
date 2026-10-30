// The offline regression for the GPUParticles scene lighting.
//
// It includes the PRODUCTION helpers with the same include root the game uses:
//   GPUParticles/ParticleFade.hlsli     - the material contract (the colour source
//                                         selection and the compose)
//   GPUParticles/ParticleLighting.hlsli - the lighting (the terms, the factor and the
//                                         application)
// so the code under test is the code the game runs and not a copy of it. The probe does
// NOT re-implement any of it: it calls the shipping helpers, exactly as RenderPS.hlsl
// calls them.
//
// The host (lighting_probe.cpp) holds an INDEPENDENT oracle: its own arithmetic for
// the lighting factor and for the application, written out in C++ and never calling the
// shader's helpers. The case table carries a hand written expectation as well. All
// three have to agree.
//
// What the cases cover:
//   * the lit amount 0, 0.5 and 1, each with an emissive amount of 0, 0.5 and 1
//   * the shadow strength: 0 (the shadow is not applied at all) and 1 (it is)
//   * the sky's visibility from the skylighting probe grid, taken with the world's up
//   * the screen space indirect light: it is borrowed from the BACKGROUND pixel, so
//     its weight is zero and the background cannot change the answer. The host binds
//     two DIFFERENT sets of the screen space textures and compares the answers
//   * the alpha: the coverage is the SAME for every lit amount and every emissive
//     amount, because the lighting only moves the colour
//   * both colour sources: the emitter's colour and the sprite's own colour
//   * the ambient: the SH ambient out of the shared data block, the clamp at zero
//     and the composite's own correction on it (Color::Ambient) - with the linear
//     lighting switched ON and a gamma that is not one, so a helper that forgot the
//     correction fails the run instead of passing it vacuously
//   * the directional light's NORMALISATION: the particle applies the surface's own
//     normalisation (Color::VanillaNormalization), because the opaque surfaces
//     cancel the linear lighting's PI in their BRDF and the particle has no BRDF
//     to cancel it with. That normalisation is 1 / PI with the linear lighting ON
//     and 1 with it OFF, so the probe runs BOTH and reports the unscaled value
//     and the normalised one: a helper that divided by PI unconditionally fails
//     the run
//   * the camera: the terms are gathered at the particle's centre with the world's up,
//     so a second camera and a second screen pixel have to produce the same terms.
//     That is the regression for the camera pose: the previous version lit every
//     pixel of a sprite with a normal of its own, and the sprite's brightness
//     changed when the player looked up or down
//   * the terms the shader gathers when the scene has none of the optional inputs:
//     no screen space texture, no probe grid and no shadow map

#include "GPUParticles/ParticleFade.hlsli"

// The shadow map is read with a sampler called LinearSampler, and HLSL resolves a
// resource at its declaration, so the alias has to point at a sampler that already
// exists. The probe never takes a shadow (the shadow strength is 0), so the sampler is
// never read - it only has to exist for the header to compile.
SamplerState GPUParticles_LinearClamp : register(s1);
#define LinearSampler GPUParticles_LinearClamp
#include "GPUParticles/ParticleLighting.hlsli"
#undef LinearSampler

// One case. Everything is a float4 or a uint4, so the structure has the same layout on
// both sides and the padding is explicit.
struct Case
{
	float4 sample;        // the premultiplied sprite sample
	float4 tint;          // the emitter's colour key
	float4 ambient;       // xyz = the SH ambient light
	float4 directional;   // xyz = the directional light's colour
	float4 shadow;        // x = the shadow map's reading, y = the shadow strength
	float4 indirect;      // xyz = the screen space indirect light
	// x = the sky's visibility at the particle's own position. There is no cosine
	// term any more: the directional light is not taken with a normal.
	float4 visibility;
	// x = the emissive amount: how much light the particle makes itself.
	float4 emissive;
	float  litAmount;     // how much of the lighting the emitter takes
	uint   requestedSpriteColour;
	uint   hasSprite;
	uint   overrideToEmitterColour;
	uint   keepSourceColour;
	uint   pad0;
	uint   pad1;
	uint   pad2;
};

// What the probe reports. The fields are float4 all the way down, because HLSL sizes a
// structure by its members and does not round the total up to 16 bytes, while the
// host's structure is 16 byte aligned and therefore padded: the two only agree when
// the members themselves fill the stride.
struct Output
{
	float4 material;         // the composed material, before the lighting
	float4 litMaterial;      // after the lighting
	float4 lightingFactor;   // xyz = the lighting factor
	float4 litAmount;        // x = the lit amount the case asked for
	// The terms the shader gathers from the scene. They do not depend on the case: the
	// probe asks for a fixed position, a fixed pixel and no shadow at all.
	float4 gatheredAmbient;     // xyz = the SH ambient
	float4 gatheredDirectional;  // xyz = the directional light
	float4 gatheredShadow;       // x = the shadow map's reading, y = the shadow strength
	float4 gatheredIndirect;     // xyz = the screen space indirect light
	float4 gatheredVisibility;   // x = the sky's visibility
	// The SH ambient BEFORE the composite's correction on it. The production helper
	// applies max(0, .) and then Color::Ambient(.) to it, and the host needs the
	// uncorrected value to predict what the corrected one has to be.
	float4 rawAmbient;
	// The ambient gamma and the ambient multiplier the shader sees. The host writes
	// them into the feature data block, and reads them back here, so the offset of
	// the settings inside that block can be discovered instead of guessed.
	float4 linearLighting;
	// The case as the shader read it, so the host can tell a layout that does not match
	// apart from a wrong answer.
	float4 rawSample;
	float4 rawTint;
	// The gather at a particle that lies outside the probe array: the sky is fully
	// visible there, whatever the grid holds.
	float4 outsideVisibility;   // x = the sky's visibility
	// The skylighting settings the shader reads, so the host can find out where they
	// live inside the feature data block instead of guessing it.
	float4 skylightingSettings; // x = the array origin's x, y = the minimum visibility
	// The normal the lighting is taken with. It has to be the world's up, and it has
	// to be the SAME normal for the ambient and for the probe's visibility.
	float4 upNormal;
	// The same gather at a DIFFERENT screen pixel. Nothing per pixel enters the
	// lighting any more, so every term has to come back the same.
	float4 otherPixelAmbient;
	float4 otherPixelDirectional;
	float4 otherPixelShadow;
	float4 otherPixelIndirect;
	float4 otherPixelVisibility;
	// The same gather with the CAMERA moved to another place. The lighting is
	// gathered at the particle's centre with the world's up, so the camera cannot
	// change any of it. The camera here is deliberately OFF the world's up axis: a
	// camera facing normal would be the up on that axis and would hide itself.
	float4 otherCameraAmbient;
	float4 otherCameraDirectional;
	float4 otherCameraShadow;
	float4 otherCameraVisibility;
	// The directional light as the scene reports it, BEFORE the particle's own scale
	// is applied to it. The production helper scales it down, and the host has to
	// see both halves of that: the unscaled value and the scaled one.
	float4 rawDirectional;
	// The lighting factor the GATHERED terms produce, through the production
	// GPUParticles_LightingFactor. The terms are gathered with no shadow at all, so
	// this is the factor of a particle that is in full light.
	float4 gatheredFactor;
	// The linear lighting's own switch, as the shader reads it. It is a RUNTIME
	// switch (Common/Color.hlsli:7) and it decides whether the directional light is
	// normalised the way the opaque surfaces normalise it, so the host needs the
	// value the shader really has and not the one it meant to write.
	float4 enableLinearLighting;
};

StructuredBuffer<Case> g_cases : register(t0);
RWStructuredBuffer<Output> g_out : register(u0);

// The points the probe gathers its terms at. They are fixed, so the gathered terms are
// the same for every case and the host can predict them.
//
// The particle's centre is the origin and the camera is a unit above it. The second
// camera is off the up axis, so a normal tied to the camera would be visible in the
// comparison. The second screen pixel is a different texel of the screen space
// textures, so the borrowed term would be visible in the comparison as well.
static const float3 kProbeCenter = float3(0.0f, 0.0f, 0.0f);
static const float3 kProbeCamera = float3(0.0f, 0.0f, 1.0f);
static const float3 kOtherCamera = float3(4.0f, 0.0f, 0.0f);
static const float2 kProbePixel = float2(0.0f, 0.0f);
static const float2 kOtherPixel = float2(1.0f, 1.0f);
// A particle far outside the probe array: the grid does not reach there, so the sky
// is fully visible at its position.
static const float3 kOutsideCenter = float3(100000.0f, 0.0f, 0.0f);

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

	// The PRODUCTION colour source selection and the PRODUCTION compose, exactly as
	// RenderPS.hlsl calls them.
	float4 sample = c.sample;
	float4 tint = c.tint;
	GPUParticles_SelectColourSource(
		sample,
		tint,
		c.requestedSpriteColour != 0u,
		c.hasSprite != 0u,
		c.overrideToEmitterColour != 0u,
		c.keepSourceColour != 0u);
	float4 material = GPUParticles_ComposeMaterial(sample, tint);

	// The PRODUCTION lighting terms and the PRODUCTION factor.
	ParticleLightingTerms terms;
	terms.ambient = c.ambient.xyz;
	terms.directional = c.directional.xyz;
	terms.shadow = c.shadow.x;
	terms.shadowStrength = c.shadow.y;
	terms.indirect = c.indirect.xyz;
	terms.probeVisibility = c.visibility.x;
	const float3 lightingFactor = GPUParticles_LightingFactor(terms);

	// The PRODUCTION application of the lighting to the material.
	const float4 litMaterial = GPUParticles_ApplyLighting(material, lightingFactor, c.litAmount, c.emissive.x);

	// The PRODUCTION terms as they come out of the scene. The shared data block and the
	// per frame block are bound zeroed by the host, so the ambient and the directional
	// light read as zero, and the shadow strength is 0, so the shadow map is not read
	// at all. What is left is the screen space part, which is what the run is about:
	// with the screen space textures bound it carries their value, and without them it
	// degrades to "no indirect light".
	const ParticleLightingTerms gathered = GPUParticles_GatherLightingTerms(
		kProbeCenter,
		kProbeCamera,
		kProbePixel,
		0.0f);

	// The same point at a DIFFERENT screen pixel. The screen space textures hold
	// different values there, so if the borrowed term were still alive this gather
	// would differ from the one above.
	const ParticleLightingTerms otherPixel = GPUParticles_GatherLightingTerms(
		kProbeCenter,
		kProbeCamera,
		kOtherPixel,
		0.0f);

	// The same point with the CAMERA somewhere else. Nothing in the lighting may
	// change: that is the whole point of the model.
	const ParticleLightingTerms otherCamera = GPUParticles_GatherLightingTerms(
		kProbeCenter,
		kOtherCamera,
		kProbePixel,
		0.0f);

	// The same point with the particle outside the probe array.
	const ParticleLightingTerms outside = GPUParticles_GatherLightingTerms(
		kOutsideCenter,
		kProbeCamera,
		kProbePixel,
		0.0f);

	Output o;
	o.material = material;
	o.litMaterial = litMaterial;
	o.lightingFactor = float4(lightingFactor.x, lightingFactor.y, lightingFactor.z, 1.0f);
	o.litAmount = float4(c.litAmount, c.emissive.x, 0.0f, 0.0f);
	o.gatheredAmbient = float4(gathered.ambient.x, gathered.ambient.y, gathered.ambient.z, 0.0f);
	o.gatheredDirectional = float4(gathered.directional.x, gathered.directional.y, gathered.directional.z, 0.0f);
	o.gatheredShadow = float4(gathered.shadow, gathered.shadowStrength, 0.0f, 0.0f);
	o.gatheredIndirect = float4(gathered.indirect.x, gathered.indirect.y, gathered.indirect.z, 1.0f);
	o.gatheredVisibility = float4(gathered.probeVisibility, 0.0f, 0.0f, 0.0f);
	// The directional light as the scene reports it, before the production helper's
	// own scale. The host needs the unscaled value to check that the gathered term
	// is exactly that value divided by PI.
	const float3 rawDirectional = ShadowSampling::GetDirectionalLighting();
	o.rawDirectional = float4(rawDirectional.x, rawDirectional.y, rawDirectional.z, 0.0f);
	// The lighting factor the gathered terms produce, through the production
	// helper. The host does not model it a second time: it checks the factor the
	// game would really apply against the upper bound the scene's own light allows.
	const float3 gatheredLightingFactor = GPUParticles_LightingFactor(gathered);
	o.gatheredFactor = float4(gatheredLightingFactor.x, gatheredLightingFactor.y, gatheredLightingFactor.z, 0.0f);
	// The linear lighting's own switch, as the shader reads it. The host has to
	// know whether the normalisation applies or not, and the only trustworthy
	// answer is the one the shader itself has.
	o.enableLinearLighting = float4(SharedData::linearLightingSettings.enableLinearLighting != 0u ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
	// The uncorrected ambient, so the host can predict the corrected one on its own.
	o.rawAmbient = float4(SharedData::GetAmbient(GPUParticles_UpNormal), 0.0f);
	// The ambient gamma and multiplier as the shader reads them. The host writes a
	// pattern into the feature data block and reads these back to find out where the
	// settings live inside it.
	o.linearLighting = float4(
		SharedData::linearLightingSettings.ambientGamma,
		SharedData::linearLightingSettings.ambientMult,
		0.0f,
		0.0f);
	o.rawSample = c.sample;
	o.rawTint = c.tint;
	o.outsideVisibility = float4(outside.probeVisibility, 0.0f, 0.0f, 0.0f);
	// The skylighting settings, so the host can find out where they live inside the
	// feature data block instead of guessing it.
	//
	// The array's origin is an UNSIGNED, and the host fills the block with a pattern
	// of FLOATS: the word that holds the origin holds the bit pattern of the float
	// whose value is that word's index. Reading it back as a float undoes that.
	o.skylightingSettings = float4(
		asfloat(SharedData::skylightingSettings.ArrayOrigin.x),
		SharedData::skylightingSettings.MinDiffuseVisibility,
		0.0f,
		0.0f);
	// The normal the lighting is taken with.
	o.upNormal = float4(GPUParticles_UpNormal, 0.0f);
	o.otherPixelAmbient = float4(otherPixel.ambient.x, otherPixel.ambient.y, otherPixel.ambient.z, 0.0f);
	o.otherPixelDirectional = float4(otherPixel.directional.x, otherPixel.directional.y, otherPixel.directional.z, 0.0f);
	o.otherPixelShadow = float4(otherPixel.shadow, otherPixel.shadowStrength, 0.0f, 0.0f);
	o.otherPixelIndirect = float4(otherPixel.indirect.x, otherPixel.indirect.y, otherPixel.indirect.z, 1.0f);
	o.otherPixelVisibility = float4(otherPixel.probeVisibility, 0.0f, 0.0f, 0.0f);
	o.otherCameraAmbient = float4(otherCamera.ambient.x, otherCamera.ambient.y, otherCamera.ambient.z, 0.0f);
	o.otherCameraDirectional = float4(otherCamera.directional.x, otherCamera.directional.y, otherCamera.directional.z, 0.0f);
	o.otherCameraShadow = float4(otherCamera.shadow, otherCamera.shadowStrength, 0.0f, 0.0f);
	o.otherCameraVisibility = float4(otherCamera.probeVisibility, 0.0f, 0.0f, 0.0f);
	g_out[id.x] = o;
}
