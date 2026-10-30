// The fixed world anchor probe.
//
// ONE file, TWO entry points, because the vertex stage and the pixel stage
// cannot share the include chain: the pixel stage reads the directional shadow
// light data, which lives at t98, and a vertex shader has only sixteen texture
// slots. Util::CompileShader defines VSHADER for a vs_5_0 target and PSHADER
// for a ps_5_0 target, so the stage itself selects the half of the file that
// is compiled.
//
// WHAT IT IS FOR
//
// A fixed world point whose shadow can be watched while the camera only
// rotates. The numbers it publishes are the production's own: the view depth
// comes out of the camera's matrices, the raw light space positions out of the
// directional shadow light data, and the map's reading and the distance fade
// out of the PRODUCTION's decomposition
// (VolumetricShadows::GetVSMShadow2DResult). The probe does not compute a
// second shadow.
//
// WHY IT IS A PASS OF ITS OWN
//
// A pixel shader that writes to a UAV costs its whole pass the early-Z
// rejection (docs/issues/performance.md). The pass that has to keep its
// early-Z is the particle pass, so the probe is a separate pass: one pixel,
// into a one pixel target, after the sprites are drawn. The shipping particle
// draw never binds the probe's UAV.
//
// The numbers leave the GPU through the UAV and a staging buffer, and the
// staging buffer is mapped with DO_NOT_WAIT: a copy that has not reached the
// GPU yet is skipped, never waited for. See GPUParticles::RunShadowAnchorProbe.

#ifdef VSHADER

struct VSOutput
{
	float4 position : SV_POSITION;
};

// An oversized triangle. The three corners (-1, -1), (3, -1) and (-1, 3) cover
// the whole [-1, 1] square, so the single pixel the probe renders is covered no
// matter where the pixel centre falls - a triangle that only covered half the
// square would leave the centre on the hypotenuse's edge.
VSOutput main(uint vertexID : SV_VertexID)
{
	VSOutput output;
	const float2 corner = float2(
		(vertexID == 2u) ? 3.0f : -1.0f,
		(vertexID == 1u) ? 3.0f : -1.0f);
	output.position = float4(corner, 0.0f, 1.0f);
	return output;
}

#else

#include "Common/SharedData.hlsli"

// The production sampler. The shared shadow sampling header reads the shadow
// map with a sampler called LinearSampler, and HLSL resolves a resource at its
// declaration, so the sampler has to exist before the header is included.
SamplerState LinearSampler : register(s0);

// The VOLUMETRIC_SHADOWS define is what the game compiles the particle pixel
// shader with when the volumetric shadows feature is loaded, and the shadow
// helper only exists behind it.
#define VOLUMETRIC_SHADOWS
#include "Common/ShadowSampling.hlsli"

// The diagnostic's own helpers, above all the volume test: the probe reuses
// the production's coverage rule instead of keeping a second copy of it.
#include "GPUParticles/ShadowDiagnostics.hlsli"

// The anchor: the fixed world point the panel captured.
cbuffer AnchorCB : register(b0)
{
	// xyz = the absolute world position, w = 1 when the anchor is valid.
	float4 AnchorWorld;
};

// The numbers the panel prints, one float4 per line of the readout.
//
// The register is u1, not u0: in a PIXEL shader the UAV registers share their
// name space with the render target outputs, so u0 belongs to SV_Target0 and a
// UAV has to start at u1. The clip probe binds its two UAVs at u1 and u2 for
// the same reason.
RWStructuredBuffer<float4> AnchorOutput : register(u1);

struct PSOutput
{
	float4 position : SV_POSITION;
};

float4 main(PSOutput input) : SV_Target0
{
	const DirectionalShadowLightData lightData = DirectionalShadowLights[0];

	// The camera relative position, exactly as the production shadow path builds
	// it: the production takes a camera relative position and adds the camera
	// position back itself.
	const float3 positionRelative = AnchorWorld.xyz - FrameBuffer::CameraPosAdjust.xyz;

	// The production's own decomposition of the 2D VSM lookup: the view depth,
	// the cascade selection, the map's reading and the distance fade.
	const VolumetricShadows::VSMShadow2DResult vsm = VolumetricShadows::GetVSMShadow2DResult(positionRelative);

	// The absolute world position, and the RAW light space positions of both
	// cascades - before the production's saturate(), because a clamped sample
	// is the map's edge and not this point.
	const float3 positionWS = positionRelative + FrameBuffer::CameraPosAdjust.xyz;
	const float3 lightSpace0 = mul(lightData.ShadowProj[0], float4(positionWS, 1.0)).xyz;
	const float3 lightSpace1 = mul(lightData.ShadowProj[1], float4(positionWS, 1.0)).xyz;

	AnchorOutput[0] = float4(vsm.shadowMapDepth, vsm.fadeRatio, vsm.fadeFactor, vsm.cascadeSelect);
	AnchorOutput[1] = float4(vsm.rawShadow, vsm.shadow, vsm.detailedShadow, vsm.beyondRange ? 1.0f : 0.0f);
	AnchorOutput[2] = float4(lightSpace0, GPUParticles_ShadowDiagInsideVolume(lightSpace0) ? 1.0f : 0.0f);
	AnchorOutput[3] = float4(lightSpace1, GPUParticles_ShadowDiagInsideVolume(lightSpace1) ? 1.0f : 0.0f);
	AnchorOutput[4] = float4(lightData.StartSplitDistances, lightData.EndSplitDistances);
	AnchorOutput[5] = float4(FrameBuffer::CameraPosAdjust.xyz, (float)vsm.primaryCascade);
	// z = whether the production would read the map at all this frame. Without
	// directional shadows the production returns one WITHOUT reading the map, so
	// the map's reading below is not the production's number - the panel says so.
	// w = which cascades the production's reading actually came from, as a bit
	// mask: bit 0 is cascade 0 and bit 1 is cascade 1. Zero means the map was not
	// read at all, because the point is outside the footprint of every cascade
	// the production would have sampled.
	AnchorOutput[6] = float4(vsm.blends ? 1.0f : 0.0f, AnchorWorld.w, ShadowSampling::HasDirectionalShadows() ? 1.0f : 0.0f, (float)vsm.usedCascades);

	// The pixel itself is not read: the panel takes the numbers out of the UAV.
	// Magenta, so that a frame in which the probe drew is recognisable in a
	// screenshot.
	return float4(1.0f, 0.0f, 1.0f, 1.0f);
}

#endif
