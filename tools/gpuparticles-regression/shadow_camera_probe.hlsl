// The causal localisation probe for the GPUParticles' directional shadow term.
//
// WHAT IS UNDER TEST
//
// The GPUParticles pixel shader takes the scene's directional shadow at the
// particle's own position:
//
//   RenderPS.hlsl
//     -> ParticleLighting.hlsli:257   ShadowSampling::GetLightingShadow(positionRelative, detailedShadow)
//       -> VolumetricShadows.hlsli:134  VolumetricShadows::GetVSMShadow2D(position, detailedShadow)
//
// GetVSMShadow2D is the PRODUCTION function. This probe includes the
// PRODUCTION file and calls it; it does NOT re-implement it. There is no copy
// of the helper anywhere in this file: the only other arithmetic here is the
// REPORTING of the terms the helper consumed (the view depth and the light
// space position), and those are taken with the PRODUCTION helpers
// (FrameBuffer::GetShadowDepth, SharedData::GetScreenDepth and the production
// DirectionalShadowLightData out of t98), not with a formula written out here.
//
// The independent oracle lives in the HOST (shadow_camera_probe.cpp), in C++.
//
// WHY IT IS A PIXEL SHADER
//
// The production path is a pixel shader, and it has to be one here as well:
// the directional shadow light data is bound at t98, and a compute shader only
// has thirty two shader resource slots (t0-t31), so a compute shader could not
// read it at all. The game binds the same buffer at slot 98 in a pixel shader
// (CommunityShaders/src/Deferred.cpp:582).
//
// WHAT THE PROBE IS FOR
//
// A Box cloud emitter's particles sit at a FIXED world position, but their
// lighting changes when the player turns the camera. This probe holds
// EVERYTHING but the camera's ViewProj fixed:
//
//   * the absolute world test point          (fixed)
//   * the camera's position                  (fixed)
//   * the light space matrices               (fixed)
//   * the shared shadow map and its content  (fixed)
//   * the cascade split distances            (fixed)
//
// and rotates ONLY the camera's ViewProj. Everything the shader reports is
// written into a small render target: one case per group of six pixels.
//
// The eight pixels of a case carry:
//   0: the shadow the production helper returned, its detailed shadow, the NDC
//      depth and the linear view depth
//   1: the light space position of cascade 0 and cascade 1 (RAW: before the
//      helper's own saturate, so the host can see whether the world to light
//      mapping moves with the camera)
//   2: the rest of cascade 1's light space position and the camera relative
//      position
//   3: the rest of the camera relative position and the world point
//   4: the shared data block's camera data, as the shader reads it
//   5: the cascade split distances, as the shader reads them
//   6: the production's DECOMPOSITION: the shadow map's own reading (the raw
//      VSM), the distance fade's contribution, the raw fade ratio and the
//      cascade selection
//   7: the cascade the production sampled first, whether it blended the two,
//      whether the point is past the last cascade, and the decomposition's own
//      final shadow
//
// The echoed blocks (4 and 5) are there so that a wrong offset in the host's
// constant buffer layout fails the run instead of quietly testing nothing.
//
// The probe is a LOCALISATION instrument, not a verdict: its exit code says
// that the oracle and the shader agree and that the expected observations
// hold. It does NOT say the production code is correct.

#include "Common/SharedData.hlsli"

// The production sampler. The game declares LinearSampler at s0 in its top
// level shaders, and the production Volumetric Shadows helper samples the
// shared shadow map with it.
SamplerState LinearSampler : register(s0);

// The PRODUCTION include chain.
//
//   Common/ShadowSampling.hlsli        - the directional shadow light data
//                                        (the production struct and the
//                                        production t98 buffer) and, with
//                                        VOLUMETRIC_SHADOWS defined, the
//                                        production Volumetric Shadows helper.
//
// The VOLUMETRIC_SHADOWS define is what the game compiles the GPUParticles
// pixel shader with when the volumetric shadows feature is loaded
// (CommunityShaders/src/Features/GPUParticles.cpp:4378).
#define VOLUMETRIC_SHADOWS
#include "Common/ShadowSampling.hlsli"

// One test point. The world point is ABSOLUTE, in the same space the light
// space matrices are given in.
struct ProbeCase
{
	float4 worldPoint;
};

StructuredBuffer<ProbeCase> g_cases : register(t0);

// The number of render target pixels one case occupies.
static const uint kPartsPerCase = 9;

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
	// The pixel's own index: the render target is one pixel per part per case.
	const uint pixel = (uint)(input.position.x);
	const uint caseIndex = pixel / kPartsPerCase;
	const uint part = pixel - caseIndex * kPartsPerCase;

	const float3 worldPoint = g_cases[caseIndex].worldPoint.xyz;

	// The camera relative position, exactly as the particle pass builds it
	// (ParticleLighting.hlsli:256).
	const float3 positionRelative = worldPoint - FrameBuffer::CameraPosAdjust.xyz;

	// THE PRODUCTION CALL. The helper takes the camera relative position and
	// reconstructs the absolute world position itself.
	float detailedShadow = 1.0f;
	const float shadow = VolumetricShadows::GetVSMShadow2D(positionRelative, detailedShadow);

	// THE PRODUCTION DECOMPOSITION. The same helper, taken apart: the shadow map's
	// own reading (the raw VSM, with the cascade selection, the mip and the
	// cascade blend but WITHOUT the distance fade), the distance fade's
	// contribution, and the cascade selection itself.
	//
	// These are the numbers the GPUParticles shadow diagnostic shows in its 'Raw
	// VSM' and 'Distance fade' views, so the probe checks them against the
	// oracle as well - and the decomposition's own final shadow has to be the
	// very number the wrapper above returned, which is what proves the
	// decomposition did not change the production.
	const VolumetricShadows::VSMShadow2DResult vsm = VolumetricShadows::GetVSMShadow2DResult(positionRelative);

	// The terms the helper consumed, reported with the PRODUCTION helpers.
	const float ndcDepth = FrameBuffer::GetShadowDepth(positionRelative);
	const float viewDepth = SharedData::GetScreenDepth(ndcDepth);

	// The light space position of both cascades, with the production matrix and
	// the production expression. These are the RAW positions: the helper's own
	// saturate() is not applied here, so the host can tell whether the world to
	// light mapping moves with the camera.
	const DirectionalShadowLightData lightData = DirectionalShadowLights[0];
	const float3 lightSpace0 = mul(lightData.ShadowProj[0], float4(worldPoint, 1.0)).xyz;
	const float3 lightSpace1 = mul(lightData.ShadowProj[1], float4(worldPoint, 1.0)).xyz;

	if (part == 0u) {
		return float4(shadow, detailedShadow, ndcDepth, viewDepth);
	}
	if (part == 1u) {
		return float4(lightSpace0, lightSpace1.x);
	}
	if (part == 2u) {
		return float4(lightSpace1.y, lightSpace1.z, positionRelative.x, positionRelative.y);
	}
	if (part == 3u) {
		return float4(positionRelative.z, worldPoint.x, worldPoint.y, worldPoint.z);
	}
	if (part == 4u) {
		// The shared data block's camera data, as the shader reads it. The host
		// checks it against what it wrote, so a wrong offset fails the run.
		return SharedData::CameraData;
	}
	if (part == 5u) {
		// The cascade split distances, as the shader reads them.
		return float4(lightData.EndSplitDistances, lightData.StartSplitDistances);
	}
	if (part == 6u) {
		// The production's decomposition: the shadow map's own reading (the raw
		// VSM), the distance fade's contribution, the raw fade ratio and the
		// cascade selection.
		return float4(vsm.rawShadow, vsm.fadeFactor, vsm.fadeRatio, vsm.cascadeSelect);
	}
	// The cascade the production sampled first, whether it blended the two, whether
	// the point is past the last cascade, and the decomposition's own final
	// shadow - which has to be the number the wrapper returned.
	if (part == 7u) {
		return float4((float)vsm.primaryCascade, vsm.blends ? 1.0f : 0.0f, vsm.beyondRange ? 1.0f : 0.0f, vsm.shadow);
	}
	// The COVERAGE: which cascades the production's reading came from (a bit
	// mask: bit 0 is cascade 0, bit 1 is cascade 1), whether each cascade's
	// light space volume reaches the point at all, and the cascade the reading
	// actually came from - derived by the PRODUCTION's own helper from that
	// mask, so the two cannot name different cascades.
	return float4((float)vsm.usedCascades,
		VolumetricShadows::IsInsideShadowMapVolume(lightSpace0) ? 1.0f : 0.0f,
		VolumetricShadows::IsInsideShadowMapVolume(lightSpace1) ? 1.0f : 0.0f,
		(float)VolumetricShadows::GetActualCascade(vsm.usedCascades, vsm.primaryCascade));
}
