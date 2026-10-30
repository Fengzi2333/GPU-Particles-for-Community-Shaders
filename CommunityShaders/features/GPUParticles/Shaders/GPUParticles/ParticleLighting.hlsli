#ifndef __GPUPARTICLES_PARTICLELIGHTING_HLSLI__
#define __GPUPARTICLES_PARTICLELIGHTING_HLSLI__

// The scene lighting of the GPUParticles sprites.
//
// The sprites used to be self lit: their colour was whatever the emitter's colour key
// said, and nothing in the scene could change it. A cloud of smoke looked exactly the
// same indoors, in the sun, at night and next to a torch.
//
// This file is the ONE implementation of the lighting. The pixel shader calls it, the
// offline regression probe includes it, and nothing else computes a lighting term.
//
// Every term is evaluated at the PARTICLE'S OWN position, and NONE of them depends on
// where the camera is or what it is looking at:
//
//   * the sky visibility, from the skylighting probe grid, sampled at the particle's
//     own position. It replaces the screen space AO this feature used before: that one
//     described the self occlusion of the OPAQUE SURFACE BEHIND the sprite, so a
//     sprite in front of a wall inherited the wall's shading and read as a coloured
//     mask over the scene (docs/design/particle-lighting.md section 4.4).
//   * the directional light, taken WITHOUT a cosine term. A billboard has no normal
//     of its own, so there is no normal to take one with - the engine's own particles
//     add the sun's colour and the ambient, and nothing else
//     (package/Shaders/Particle.hlsl:341-350). The colour itself is normalised the
//     way the opaque surface behind the sprite normalises it, so the two agree
//     (GPUParticles_DirectionalLightScale).
//   * the SH ambient (SharedData::GetAmbient), taken with the world's up.
//   * the directional shadow (ShadowSampling::GetLightingShadow), taken at the
//     particle's own position.
//
// The one term that could not be evaluated at the particle's own position - the screen
// space indirect light, which is borrowed from the BACKGROUND pixel - is switched off.
// It is the light that reached the surface behind the sprite, not the sprite's own
// light, and it made the sprite change brightness with the camera (the sky behind it
// is bright, the ground behind it is dark). It comes back when T5 replaces its source
// with a gather centred on the particle (docs/design/particle-lighting.md section 4.5).
//
// Every term degrades on its own. The SSGI terms are only compiled in when the SSGI
// feature is loaded, the probe visibility only when the skylighting feature is, and
// the shadow only when the volumetric shadow feature is loaded AND the shadow map is
// actually bound. A missing term leaves every other term alone.
//
// The IBL environment light and the clustered point lights are the two terms that are
// NOT here yet: they need the IBL and the LightLimitFix features, and they are the
// third stage of docs/design/particle-lighting.md.

#include "Common/Color.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/ShadowSampling.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"

#if defined(SKYLIGHTING)
// The skylighting probe grid: the 3D SH grid the feature publishes. The header
// declares it at t50 for a pixel shader - the slot the particle pass binds it in - and
// at the register its includer names for a compute shader.
#include "Skylighting/Skylighting.hlsli"
#endif

// The SSGI inputs, in the registers the deferred composite publishes them in, so the
// particle pass reads the very textures the opaque surfaces were lit with. They are
// only declared when the SSGI feature is loaded: without it the term is not compiled
// in, and a texture that is not there cannot be sampled.
//
// The screen space AO (t10) is NOT among them any more: it describes the opaque
// surface BEHIND the sprite, so it belongs to that surface and not to the particle.
#if defined(SSGI)
Texture2D<float4> GPUParticles_SsgiYTexture : register(t11);
Texture2D<float4> GPUParticles_SsgiCoCgTexture : register(t12);
#endif

// The normal the scene's ambient is taken with: the world's up.
//
// A billboard has no orientation of its own, and the engine's own particles use the
// same convention (package/Shaders/Particle.hlsl:342: GetAmbient(float3(0, 0, 1))).
// It is deliberately NOT the camera facing normal: that one puts the view direction
// into the lighting, and a particle's brightness then changes when the player looks
// up or down (docs/design/particle-lighting.md section 4.8).
static const float3 GPUParticles_UpNormal = float3(0.0f, 0.0f, 1.0f);

// How much of the screen space indirect light is used.
//
// It is borrowed from the BACKGROUND pixel: the screen space gather is centred on the
// surface that was rendered there, not on the particle in front of it, so it is not the
// particle's light and it makes the particle change brightness with the camera (the
// sky behind it is bright, the ground behind it is dark). It is off until T5 replaces
// its source with a gather centred on the particle (docs/design/particle-lighting.md
// section 4.5). The branch is guarded by the constant so the compiler removes the
// texture reads, and the regression probe uses the same switch to assert that the
// background cannot influence the particle.
static const float GPUParticles_SsgiIndirectWeight = 0.0f;

// The normalisation of the directional light.
//
// The scene's directional light is an IRRADIANCE, and in the linear lighting it
// carries a compensation factor of PI: Color::DirectionalLight
// (Common/Color.hlsli:221-225) multiplies it by PI when the linear lighting is on
// and the light is not linear. That PI is there to be cancelled by the Lambertian
// BRDF's own 1 / PI.
//
// The opaque surfaces cancel it, and they cancel it in exactly ONE place: their
// diffuse is
//
//   lightColor * saturate(NdotL) * Color::VanillaNormalization()
//
// (Common/LightingEval.hlsli:136), and
//
//   VanillaNormalization() = ENABLE_LL ? 1.0 / Math::PI : 1.0f
//
// (Common/Color.hlsli:341-344). The particle has no BRDF: the lighting factor is
// multiplied straight into the sprite's colour and nothing divides it afterwards,
// so it has to apply the SAME normalisation itself.
//
// That is why this is Color::VanillaNormalization() and NOT a hard coded 1 / PI:
// ENABLE_LL is a RUNTIME switch and not a compile time define
// (Common/Color.hlsli:7: #define ENABLE_LL
// SharedData::linearLightingSettings.enableLinearLighting). When the linear
// lighting is off, Color::DirectionalLight does NOT multiply the light by PI
// either (Common/Color.hlsli:221-225), so the irradiance the scene hands out
// carries no PI that needs cancelling - and the surface does not divide by one
// either, because VanillaNormalization() is 1 in that configuration. A hard coded
// 1 / PI would therefore make the particle PI times DIMMER than the surface
// behind it there, which is the very symptom the extra PI caused in the other
// configuration.
//
// The goal is to match the DEFERRED COMPOSITE that lights the opaque surfaces, NOT
// the engine's own particles (package/Shaders/Particle.hlsl:341), which add the
// sun's colour at its bare value: the surface behind the sprite is what the sprite
// has to agree with, not the engine's other billboards.
float GPUParticles_DirectionalLightScale()
{
	return Color::VanillaNormalization();
}

// The lighting terms, as they come out of the scene.
//
// A term that is not available carries its neutral value: no indirect light for the
// screen space term, a fully lit shadow for the directional one and a fully visible
// sky for the probe. That is what makes the degradation of one term independent of
// all the others.
struct ParticleLightingTerms
{
	// The SH ambient light, already maxed at zero.
	float3 ambient;
	// The directional light's colour.
	float3 directional;
	// The shadow map's own reading: 1 means the point is fully lit.
	float shadow;
	// How much of that reading is applied: 0 means the shadow is not used at all.
	float shadowStrength;
	// The screen space indirect light.
	float3 indirect;
	// The sky's visibility at the particle's own position: 1 means the sky is fully
	// visible there, and the ambient is not reduced at all.
	float probeVisibility;
};

// The lighting factor: what the sprite's colour is multiplied by.
//
//   ambient * probeVisibility + directional * shadow + indirect * weight
//
// The directional light in that expression is the NORMALISED one: the scene's
// irradiance with the surface's own normalisation applied, so that the particle
// agrees with the opaque surface right behind it
// (GPUParticles_DirectionalLightScale).
//
// There is NO cosine term on the directional light and no normal anywhere in this
// expression. A billboard has no normal of its own, and the one the previous version
// made up - the normal of a sphere standing for the sprite - put the view direction
// into the lighting, so the same particle was brighter when the player looked up
// than when they looked down (docs/design/particle-lighting.md section 4.8). The
// engine's own particles add the sun's colour and the ambient and stop there
// (package/Shaders/Particle.hlsl:341-350).
//
// The probe visibility scales the AMBIENT only: it is the sky's visibility at the
// particle's own position, and the sun reaches the particle by its own route (the
// shadow map), so the two are not multiplied into each other.
//
// The shadow only scales the DIRECTIONAL term: the ambient and the screen space
// indirect light are not in the sun's shadow map, and attenuating them as well would
// darken a particle that stands in a shadowed room twice.
//
// The shadow strength decides how much of the shadow map's reading is applied. At 0 the
// directional light is not shadowed at all - and the shadow map is not even read.
// The shadow the lighting factor applies to the directional light.
//
// The shadow map's reading, scaled by the shadow strength: at 0 the shadow is
// not used at all - the directional light is not darkened - and at 1 the map's
// reading is the factor.
//
// It is its own function so that the shadow diagnostic shows the very value the
// production applies, instead of a second copy of this lerp that could drift
// away from it.
float GPUParticles_ShadowFactor(ParticleLightingTerms a_terms)
{
	return lerp(1.0f, a_terms.shadow, saturate(a_terms.shadowStrength));
}

float3 GPUParticles_LightingFactor(ParticleLightingTerms a_terms)
{
	const float3 directional = a_terms.directional * GPUParticles_ShadowFactor(a_terms);
	return a_terms.ambient * a_terms.probeVisibility
		+ directional
		+ a_terms.indirect * GPUParticles_SsgiIndirectWeight;
}

// The terms, gathered from the scene.
//
// There is NO per pixel input here any more. The previous version took the pixel's
// world position and made a normal out of it - the normal of a sphere standing for
// the sprite - and lit every pixel of a sprite with its own normal. That put the view
// direction into the lighting, and the brightness of a particle changed when the
// player looked up or down (docs/design/particle-lighting.md section 4.8). Everything
// below is gathered at the particle's centre, with the world's up.
//
// The pixel coordinate is the fragment's own screen pixel, which is what the SSGI
// textures are laid out in: the particle pass sets a full screen viewport on the main
// render target, so the rasterizer's position IS the pixel the deferred composite
// indexed the same textures with.
//
// The shadow map wants a CAMERA RELATIVE position: VolumetricShadows::GetVSMShadow2D
// adds the camera position back itself before it projects into the cascade. The
// particle's own position is absolute world space, so the conversion is explicit here -
// without it the shadow lands somewhere else entirely.
ParticleLightingTerms GPUParticles_GatherLightingTerms(
	float3 a_particleCenterWS,
	float3 a_cameraWS,
	float2 a_pixelCoord,
	float a_shadowStrength)
{
	ParticleLightingTerms terms;

	// The ambient light, with the deferred composite's OWN correction on it.
	//
	// The composite gives the opaque surfaces
	//
	//   Color::Ambient(max(0, SharedData::GetAmbient(normalWS)))
	//
	// and the particle has to use the very same expression, or the particle and
	// the wall behind it disagree as soon as the linear lighting is on and the
	// ambient gamma is not the default one. Color::Ambient applies the ambient
	// gamma and the ambient multiplier, so skipping it would leave the particle
	// lit by a different ambient than the surface it stands in front of.
	//
	// The normal is the world's up, the same one the engine's own particles use
	// (package/Shaders/Particle.hlsl:342). Any normal tied to the camera would make
	// the particle's brightness depend on where the player looks.
	//
	// Note that the engine's own particles (package/Shaders/Particle.hlsl) and
	// ShadowSampling::GetAmbientLighting() do NOT apply this layer. That is
	// deliberate here: the goal is to match the DEFERRED COMPOSITE, because that
	// is what the surface behind the particle is made of, not to match the
	// engine's particles.
	terms.ambient = Color::Ambient(max(0.0f, SharedData::GetAmbient(GPUParticles_UpNormal)));
	// The directional light, at the scale the opaque surfaces see it at. The scene
	// hands out an irradiance that carries the linear lighting's PI, and the
	// surfaces cancel that PI in their BRDF; the particle multiplies its lighting
	// factor into the sprite's colour, so it has to cancel the PI itself, with
	// the surface's own normalisation (GPUParticles_DirectionalLightScale).
	terms.directional = ShadowSampling::GetDirectionalLighting() * GPUParticles_DirectionalLightScale();
	terms.shadow = 1.0f;
	terms.shadowStrength = saturate(a_shadowStrength);
	terms.indirect = float3(0.0f, 0.0f, 0.0f);
	terms.probeVisibility = 1.0f;

	if (terms.shadowStrength > 0.0f) {
		float detailedShadow = 1.0f;
		// The shadow is taken at the particle's own position: the particle is a volume,
		// and the shadow of a volume is the shadow of its centre.
		const float3 positionRelative = a_particleCenterWS - FrameBuffer::CameraPosAdjust.xyz;
		terms.shadow = ShadowSampling::GetLightingShadow(positionRelative, detailedShadow);
	}

#if defined(SKYLIGHTING)
	{
		// The sky's visibility at the particle's own position. The probe grid is coarse
		// (about 39 units to a cell), so it is sampled at the particle's centre and
		// not per pixel: the difference between two pixels of one sprite is far below
		// the grid's own resolution.
		//
		// The position goes in RELATIVE TO THE CAMERA: the feature publishes the cell's
		// origin in camera relative space (Skylighting::GetCommonBufferData publishes
		// cellOrigin - eyePos) and the grid's own helper subtracts it from the position
		// it is given. That is the convention the engine's own surfaces and the
		// deferred composite use, and the particle's camera is the same eye position
		// the feature measured its cell with.
		//
		// The normal is the world's up, the same one the ambient is taken with: the
		// visibility is the sky seen from the particle's own direction, and a camera
		// dependent normal would make it change with the view.
		//
		// Indoors the probe has nothing to say - Skylighting::Sample hands back the
		// fallback SH there and the visibility saturates at one. That is the feature's
		// own behaviour, not a special case of the particle pass.
		const float3 positionRelativeToCamera = a_particleCenterWS - a_cameraWS;
		const sh2 probeSH = Skylighting::Sample(positionRelativeToCamera, GPUParticles_UpNormal);
		terms.probeVisibility = Skylighting::EvaluateDiffuse(probeSH, GPUParticles_UpNormal);
	}
#endif

#if defined(SSGI)
	// The borrowed screen space indirect light. The weight is zero, so the whole
	// branch is dead code that the compiler removes - the texture reads cost nothing
	// at run time and the background cannot reach the particle. The branch is kept,
	// because T5 puts a gather centred on the particle back into it
	// (docs/design/particle-lighting.md section 4.5).
	if (GPUParticles_SsgiIndirectWeight > 0.0f) {
		const uint2 pixel = uint2(a_pixelCoord);

		// The indirect light, with the composite's own decode: the SH in the Y texture is
		// convolved with the normal's cosine lobe and the zonal harmonics are
		// hallucinated, and the result is the Y of a YCoCg colour whose chroma comes
		// from the second texture.
		const float4 ssgiIlYSh = GPUParticles_SsgiYTexture[pixel];
		float ssgiIlY = 0.0f;
		// The zonal axis of the hallucination is the normalised band vector, and a SH of
		// all zeroes has no axis: normalising it divides by zero and the irradiance
		// comes out as a NaN, which would take the sprite's colour with it. The DC term
		// is the x of the texture, and it is zero exactly when the screen space GI has
		// nothing to say - a dark scene, or the feature switched off, which clears the
		// texture. The term is dropped then, and that is the degradation path.
		if (abs(ssgiIlYSh.x) > 1e-6f)
			ssgiIlY = SphericalHarmonics::SHHallucinateZH3Irradiance(ssgiIlYSh, GPUParticles_UpNormal);
		const float2 ssgiIlCoCg = GPUParticles_SsgiCoCgTexture[pixel].xy;
		terms.indirect = max(0.0f, Color::YCoCgToRGB(float3(ssgiIlY, ssgiIlCoCg)));
	}
#endif

	return terms;
}

// Applies the lighting to a material.
//
// Only the COLOUR moves. The alpha is the coverage and it does not change at all, so
// the premultiplied invariant
//
//   material.rgb == the sprite's straight colour * material.a
//
// still holds afterwards - with the lit colour as the straight colour. That is what
// keeps the fades, the fog and the blend exactly as they were: a particle that fades
// out fades from its lit colour, and the coverage it covers is the coverage it had.
//
// The lit amount is the emitter's own: 0 leaves the material exactly as it was (the
// sprite is self lit, which is what the feature did before the lighting existed), 1
// makes the scene's lighting the only thing that decides the colour, and anything in
// between is the linear blend of the two.
//
// The emissive term is the particle's OWN light, and it is added to what the scene
// lights: a glowing ember is its own colour plus the light of the scene, not one or
// the other. It rides on the premultiplied colour, so it carries the coverage with
// it (a path through the particle emits in proportion to how much of it there is -
// docs/design/particle-lighting.md section 4.3.3), and no un-premultiply is needed.
float4 GPUParticles_ApplyLighting(float4 a_material, float3 a_lighting, float a_litAmount, float a_emissive)
{
	const float3 factor = lerp(float3(1.0f, 1.0f, 1.0f), a_lighting, saturate(a_litAmount));
	a_material.rgb *= (factor + a_emissive);
	return a_material;
}

#endif  // __GPUPARTICLES_PARTICLELIGHTING_HLSLI__
