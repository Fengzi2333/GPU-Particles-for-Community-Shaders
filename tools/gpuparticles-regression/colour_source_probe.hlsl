// The offline regression for the GPUParticles colour source.
//
// It includes the PRODUCTION helper with the same include root the game uses:
//   GPUParticles/ParticleFade.hlsli - the material contract (SelectColourSource,
//                                      ComposeMaterial, ApplyCoverage)
// so the code under test is the code the game runs and not a copy of it. The probe does
// NOT re-implement the selection: it calls the shipping helper, exactly as RenderPS.hlsl
// calls it.
//
// The host (colour_source_probe.cpp) holds an INDEPENDENT oracle: its own arithmetic for
// the selection and for the compose, written out in C++ and never calling the shader's
// helpers. The probe reports the selected sample, the selected tint, the material and the
// material after the fade; the oracle computes what it expects, and the case table carries
// a hand written expectation as well. All three have to agree.
//
// What the cases cover:
//   * a non white sprite and a non white emitter, in both modes
//   * the alpha: the coverage is the same in both modes, and the emitter's alpha still
//     fades in both modes
//   * a zero coverage: nothing, and no NaN
//   * an emitter without a sprite: the emitter's colour is kept
//   * the legacy "ignore DDS RGB" diagnostic: it wins over the global switch
//   * the stage diagnostic's fixed input: it survives the emitter's colour mode

#include "GPUParticles/ParticleFade.hlsli"

struct Case
{
	float4 sample;          // the premultiplied sample
	float4 tint;            // the colour key
	float fade;             // the fade factor, applied after the colour key
	uint requested;          // the global switch asked for the sprite's own colour
	uint hasSprite;          // the emitter has a real sprite
	uint overrideToEmitter;  // the legacy "ignore DDS RGB" diagnostic
	uint keepSource;         // the stage diagnostic's fixed input has to survive
	// The padding brings the structure to exactly 80 bytes, which is a multiple of 16:
	// the host packs the cases the same way, and a stride that both sides agree on is
	// what keeps the shader from reading the wrong case.
	//
	// The padding has to be REAL fields, not just the tail of the structure: HLSL sizes a
	// structure by its members and does not round the total up to 16 bytes, while the host's
	// C++ structure is 16 byte aligned and therefore padded. The two sides only agree when
	// the members themselves already fill the stride.
	uint pad0;
	uint pad1;
	uint pad2;
	uint pad3;
	uint pad4;
	uint pad5;
	uint pad6;
};

struct Output
{
	// What the shader actually read out of the case table. The host checks it against
	// the case it sent, so a stride that does not match shows up as a layout error
	// rather than as a mysterious mismatch.
	float4 rawSample;
	float4 rawTint;
	float4 selectedSample;
	float4 selectedTint;
	float4 material;
	float4 finalMaterial;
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

	// The sample and the tint, exactly as the pixel shader has them when the colour
	// source is decided: the sample is the sprite as it was fetched, the tint is the
	// emitter's colour key.
	float4 sample = c.sample;
	float4 tint = c.tint;

	// The PRODUCTION selection, exactly as RenderPS.hlsl calls it.
	GPUParticles_SelectColourSource(
		sample,
		tint,
		c.requested != 0u,
		c.hasSprite != 0u,
		c.overrideToEmitter != 0u,
		c.keepSource != 0u);

	// The PRODUCTION material and the PRODUCTION coverage.
	float4 material = GPUParticles_ComposeMaterial(sample, tint);
	float4 finalMaterial = GPUParticles_ApplyCoverage(material, c.fade);

	Output o;
	o.rawSample = c.sample;
	o.rawTint = c.tint;
	o.selectedSample = sample;
	o.selectedTint = tint;
	o.material = material;
	o.finalMaterial = finalMaterial;
	g_out[id.x] = o;
}
