#ifndef __VOLUMETRIC_SHADOWS_HLSLI__
#define __VOLUMETRIC_SHADOWS_HLSLI__

// Variance Shadow Maps (VSM)
// Chebyshev's inequality on filtered depth moments
//
// FORK NOTE (GPUParticles 1-13-0)
//
// GetVSMShadow2D() was split into GetVSMShadow2DResult() - the same arithmetic,
// with the intermediate values kept - plus a thin wrapper. The wrapper computes
// exactly what it computed before, in the same order, so the shipping shadow is
// unchanged; the decomposition exists so the GPUParticles shadow diagnostic can
// read the production's own cascade selection, its own distance fade and its own
// map reading instead of keeping a second copy of those expressions.
// See docs/design/lighting-parameter-audit.md.
//
// FORK NOTE (GPUParticles 1-13-4)
//
// The 2D point lookup no longer reads a cascade the point is not in. The light
// space position is a texture coordinate, so a point outside the map's volume is
// not in the map at all, and the saturate() that clamped it turned the map's
// EDGE into a reading of that point. IsInsideShadowMapVolume() is the one rule
// for the question; the production uses it to decide which cascades it reads,
// and the GPUParticles shadow diagnostic asks it for its coverage view, so the
// two cannot disagree.
//
// The contract of the 2D lookup is now:
//
//   * a cascade is read only when it covers the point;
//   * the two cascades are blended only when BOTH cover it;
//   * with one covering cascade, that one is the reading;
//   * with none, the map is not read and the answer is "not occluded";
//   * the distance fade is applied to the reading exactly as before.
//
// The 3D ray lookup (GetVSMShadow3D) is NOT part of this change: it keeps its
// own saturate() and its own cascade blend.

namespace VolumetricShadows
{
	Texture2D<float2> SharedShadowMap : register(t18);

	static const float VSM_MIN_VARIANCE = 0.00001;
	static const float VSM_BLEEDING_REDUCTION = 0.2;

	// Chebyshev upper bound on P(X >= t)
	// moments.x = mean(z), moments.y = mean(z^2)
	float ComputeVSM(float2 moments, float depth)
	{
		float variance = max(moments.y - moments.x * moments.x, VSM_MIN_VARIANCE);
		float d = depth - moments.x;
		float pMax = variance / (variance + d * d);
		return (depth <= moments.x) ? 1.0 : pMax;
	}

	// Reduces light bleeding by remapping shadow values below a threshold to zero
	float ReduceBleeding(float shadow, float amount)
	{
		return saturate((shadow - amount) / (1.0 - amount));
	}

	// Sample a single cascade for VSM shadow
	float SampleVSMCascade3D(
		uint cascadeIndex,
		float noise,
		uint sampleCount,
		float rcpSampleCount,
		float3 startPositionLS,
		float3 endPositionLS,
		out float firstSample)
	{
		float shadow = 0.0;
		firstSample = 1.0;

		[loop] for (uint k = 0; k < sampleCount; k++)
		{
			float t = (float(k) + noise) * rcpSampleCount;
			float3 samplePosLS = lerp(endPositionLS, startPositionLS, t);

			float2 moments = SharedShadowMap.SampleLevel(LinearSampler, samplePosLS.xy, 1u - cascadeIndex);
			float lit = ComputeVSM(moments, samplePosLS.z);

			// Last to set firstSample is start position
			firstSample = lit;

			shadow += lit;
		}

		return shadow * rcpSampleCount;
	}

	float GetVSMShadow3D(float3 startPosition, float3 endPosition, float noise, uint baseSampleCount, out float surfaceShadow)
	{
		DirectionalShadowLightData directionalShadowLightData = DirectionalShadowLights[0];

		// View-space z — matches the linear cascade split distances from BSShadowDirectionalLight.
		float3 midPosition = (startPosition + endPosition) * 0.5;
		float shadowMapDepth = SharedData::GetScreenDepth(FrameBuffer::GetShadowDepth(midPosition));

		// Cascade projections are world-space; positions come in camera-relative.
		startPosition += FrameBuffer::CameraPosAdjust.xyz;
		endPosition += FrameBuffer::CameraPosAdjust.xyz;

		// Early out beyond cascade range
		if (shadowMapDepth >= directionalShadowLightData.EndSplitDistances.y) {
			surfaceShadow = 1.0;
			return 1.0;
		}

		// Reduce over distance
		float fade = saturate(shadowMapDepth / directionalShadowLightData.EndSplitDistances.y);

		uint sampleCount = max(1, ceil(float(baseSampleCount) * (1.0 - fade)));
		float rcpSampleCount = rcp(sampleCount);

		// Compute cascade blend factor
		float cascadeSelect = saturate((shadowMapDepth - directionalShadowLightData.StartSplitDistances.y) / (directionalShadowLightData.EndSplitDistances.x - directionalShadowLightData.StartSplitDistances.y));

		// Determine which cascade(s) to sample
		uint primaryCascade = uint(cascadeSelect);
		bool needsBlending = (cascadeSelect > 0.0) && (cascadeSelect < 1.0);

		// Transform ray to light space for primary cascade
		float4x4 shadowProj = directionalShadowLightData.ShadowProj[primaryCascade];
		float3 startLS = mul(shadowProj, float4(startPosition, 1)).xyz;
		float3 endLS = mul(shadowProj, float4(endPosition, 1)).xyz;
		startLS.xy = saturate(startLS.xy);
		endLS.xy = saturate(endLS.xy);

		// Sample primary cascade
		float primaryFirstSample;
		float shadow = SampleVSMCascade3D(primaryCascade, noise, sampleCount, rcpSampleCount, startLS, endLS, primaryFirstSample);
		surfaceShadow = primaryFirstSample;

		// Blend with secondary cascade if needed
		[branch] if (needsBlending)
		{
			uint secondaryCascade = 1 - primaryCascade;

			shadowProj = directionalShadowLightData.ShadowProj[secondaryCascade];
			startLS = mul(shadowProj, float4(startPosition, 1)).xyz;
			endLS = mul(shadowProj, float4(endPosition, 1)).xyz;
			startLS.xy = saturate(startLS.xy);
			endLS.xy = saturate(endLS.xy);

			float secondaryFirstSample;
			float shadowBlend = SampleVSMCascade3D(secondaryCascade, noise, sampleCount, rcpSampleCount, startLS, endLS, secondaryFirstSample);
			float blendFactor = smoothstep(0, 1, cascadeSelect);
			shadow = lerp(shadow, shadowBlend, blendFactor);
			surfaceShadow = lerp(surfaceShadow, secondaryFirstSample, blendFactor);
		}

		// Apply distance fade
		float fadeFactor = 1.0 - pow(fade * fade, 8);
		surfaceShadow = lerp(1.0, surfaceShadow, fadeFactor);
		return lerp(1.0, shadow, fadeFactor);
	}

	// The valid range of the light space.
	//
	// The shadow map is a TEXTURE: the light space position is a texture
	// coordinate, x and y are the map's UV and z is its depth, and all three
	// run from zero to one. A point outside that range is not in the map at
	// all, and sampling it would read the map's EDGE - which is a reading of
	// the edge and not of this point.
	//
	// The tolerance keeps a point that sits exactly ON the boundary - which the
	// production's own saturate() would leave alone - from being reported as
	// outside because of a rounding difference.
	static const float VSM_VOLUME_EPSILON = 1e-4f;

	// Is the point inside the shadow map's footprint?
	//
	// This is the ONE rule for that question: the production's cascade
	// selection uses it, and the GPUParticles shadow diagnostic asks it for the
	// coverage view, so the two cannot disagree about which points the map
	// reaches.
	//
	// A point that is not finite is not covered either: its position cannot be
	// a texture coordinate, and a sample of it would be meaningless.
	bool IsInsideShadowMapVolume(float3 a_lightSpace)
	{
		if (any(isnan(a_lightSpace)) || any(isinf(a_lightSpace)))
			return false;
		return all(a_lightSpace >= -VSM_VOLUME_EPSILON) &&
			all(a_lightSpace <= 1.0 + VSM_VOLUME_EPSILON);
	}

	// Sample a single cascade for VSM shadow (2D point sample)
	float SampleVSMCascade2D(uint cascadeIndex, float3 positionLS)
	{
		float2 moments = SharedShadowMap.SampleLevel(LinearSampler, positionLS.xy, 1u - cascadeIndex);
		return ComputeVSM(moments, positionLS.z);
	}

	// The 2D VSM lookup, DECOMPOSED.
	//
	// The shipping path reaches the shadow map through GetVSMShadow2D() below,
	// which is a thin wrapper over this function: the cascade selection, the mip
	// choice, the cascade blend and the distance fade curve all live HERE, once.
	//
	// The GPUParticles shadow diagnostic reads the same decomposition instead of
	// writing its own copy of those expressions (docs/design/lighting-parameter-
	// audit.md). There is therefore a single implementation of the production's
	// arithmetic in the tree, and the diagnostic cannot drift away from the
	// production it is meant to observe.
	//
	// The decomposition IS the production's implementation: GetVSMShadow2D below
	// is a thin wrapper over it, and the GPUParticles shadow diagnostic reads the
	// same numbers. There is therefore ONE copy of the cascade selection, the mip
	// choice, the coverage rule, the cascade blend and the distance fade curve in
	// the tree.
	//
	// It is not a READ ONLY copy of the production: what it computes IS what the
	// production computes. The coverage rule in particular is part of it (see
	// IsInsideShadowMapVolume above): a cascade that does not cover the point is
	// not read at all, and when the PREFERRED cascade does not cover the point
	// the other one is read instead. That rule changed in 1-13-4 - before it,
	// the preferred cascade was read unconditionally and a point outside its
	// footprint was measured against the map's EDGE.
	struct VSMShadow2DResult
	{
		// The linear view depth the helper measured.
		float shadowMapDepth;
		// The raw fade ratio: 0 at the camera, 1 at the last cascade's end.
		float fadeRatio;
		// The blend factor between the two cascades: 0 picks cascade 0, 1 picks
		// cascade 1, and anything in between blends the two.
		float cascadeSelect;
		// The cascade the production sampled first, and whether it also sampled
		// the other one.
		uint primaryCascade;
		bool blends;
		// Which cascades the reading actually came from, as a bit mask: bit 0
		// is cascade 0 and bit 1 is cascade 1. Zero means the map was not read
		// at all - the point is outside the footprint of every cascade the
		// production would have sampled - and the shadow is then the safe
		// "not occluded" answer. A mask of one means only cascade 0 was read and
		// two means only cascade 1 was. That happens in two situations: the two
		// cascades are blended but only one of them covers the point, and the
		// PREFERRED cascade does not cover the point while the other one does.
		uint usedCascades;
		// The point is past the last cascade: the production returns one WITHOUT
		// reading the map at all.
		bool beyondRange;
		// The VSM value with NO distance fade applied: the map's own reading of
		// this point, 0 = fully occluded and 1 = fully lit.
		float rawShadow;
		// The distance fade's contribution: 1 means the map's reading is used as
		// it is, 0 means the map's reading is discarded and the shadow is fully
		// lit. The production's shadow is lerp(1, rawShadow, fadeFactor).
		float fadeFactor;
		// What GetVSMShadow2D reports as its detailed shadow, and what it returns.
		float detailedShadow;
		float shadow;
	};

	// The cascade a reading came from, derived from the mask of the cascades
	// that were read.
	//
	// One is cascade 0 and two is cascade 1, three means both were read - and
	// then the preferred one is the one the blend starts from - and zero means
	// the map was not read at all.
	//
	// It is DERIVED from the mask rather than kept beside it, so the two cannot
	// disagree: there is no second number that could name a cascade the map
	// was not read from.
	uint GetActualCascade(uint a_usedCascades, uint a_primaryCascade)
	{
		if (a_usedCascades == 1u)
			return 0u;
		if (a_usedCascades == 2u)
			return 1u;
		if (a_usedCascades == 3u)
			return a_primaryCascade;
		return 2u;
	}

	VSMShadow2DResult GetVSMShadow2DResult(float3 position)
	{
		// Every member is assigned on every path. The used cascades start at
	// zero - the map is not read until a cascade that covers the point has
	// been found - so that no path can leave a number nobody chose.
	VSMShadow2DResult result;
	result.usedCascades = 0u;
		DirectionalShadowLightData directionalShadowLightData = DirectionalShadowLights[0];

		float shadowMapDepth = SharedData::GetScreenDepth(FrameBuffer::GetShadowDepth(position));
		result.shadowMapDepth = shadowMapDepth;

		// Compute cascade blend factor
		float cascadeSelect = saturate((shadowMapDepth - directionalShadowLightData.StartSplitDistances.y) / (directionalShadowLightData.EndSplitDistances.x - directionalShadowLightData.StartSplitDistances.y));

		// Determine which cascade(s) to sample
		result.cascadeSelect = cascadeSelect;
		result.primaryCascade = uint(cascadeSelect);
		result.blends = (cascadeSelect > 0.0) && (cascadeSelect < 1.0);

		// Early out beyond cascade range
		result.beyondRange = shadowMapDepth >= directionalShadowLightData.EndSplitDistances.y;
		if (result.beyondRange) {
			result.fadeRatio = 1.0;
			result.rawShadow = 1.0;
			result.fadeFactor = 0.0;
			result.detailedShadow = 1.0;
			result.shadow = 1.0;
			return result;
		}

		// Reduce over distance
		float fade = saturate(shadowMapDepth / directionalShadowLightData.EndSplitDistances.y);
		result.fadeRatio = fade;

		// Cascade projections are world-space; position comes in camera-relative.
		float3 positionWS = position + FrameBuffer::CameraPosAdjust.xyz;

		// Transform position to light space for primary cascade
		float3 positionLS = mul(directionalShadowLightData.ShadowProj[result.primaryCascade], float4(positionWS, 1)).xyz;

		// The COVERAGE of the primary cascade. A point outside the cascade's
		// footprint is not in the map: sampling it would read the map's EDGE,
		// and that edge reading is not a measurement of this point. So the
		// cascade is only read when it covers the point.
		//
		// The saturate() below is what the sample itself uses, and it is a
		// no-op for a covered point: it only exists so that a point inside the
		// tolerance cannot address outside the texture.
		const bool primaryCovered = IsInsideShadowMapVolume(positionLS);
		positionLS.xy = saturate(positionLS.xy);

		// The reading. Without a cascade that covers the point there is no
		// reading at all, and the safe answer - the point is not occluded - is
		// one.
		float shadow = 1.0;
		bool primaryUsed = false;
		bool secondaryUsed = false;
		const uint secondaryCascade = 1u - result.primaryCascade;

		if (primaryCovered) {
			shadow = SampleVSMCascade2D(result.primaryCascade, positionLS);
			primaryUsed = true;

			// Blend with secondary cascade if needed
			[branch] if (result.blends)
			{
				float3 secondaryLS = mul(directionalShadowLightData.ShadowProj[secondaryCascade], float4(positionWS, 1)).xyz;
				const bool secondaryCovered = IsInsideShadowMapVolume(secondaryLS);
				secondaryLS.xy = saturate(secondaryLS.xy);

				// The blend is between TWO READINGS, so it is only applied when both
				// cascades cover the point. With one cascade covering it, that one
				// is the reading.
				if (secondaryCovered) {
					float shadowBlend = SampleVSMCascade2D(secondaryCascade, secondaryLS);
					shadow = lerp(shadow, shadowBlend, smoothstep(0, 1, cascadeSelect));
					secondaryUsed = true;
				}
			}
		} else {
			// The PREFERRED cascade does not reach the point. The cascade
			// selection says which cascade is preferred, NOT that the other one
			// is forbidden: the other cascade may well cover the point, and when
			// it does, ITS reading is the reading - with or without a blend.
			//
			// Before 1-13-4 the other cascade was only ever looked at while the
			// two were being blended. A point that only the other cascade
			// covered was therefore answered with the safe "not occluded" one,
			// which is a reading of nothing rather than of that cascade.
			float3 secondaryLS = mul(directionalShadowLightData.ShadowProj[secondaryCascade], float4(positionWS, 1)).xyz;
			const bool secondaryCovered = IsInsideShadowMapVolume(secondaryLS);
			secondaryLS.xy = saturate(secondaryLS.xy);
			if (secondaryCovered) {
				shadow = SampleVSMCascade2D(secondaryCascade, secondaryLS);
				secondaryUsed = true;
			}
		}

		// Which cascades the reading came from.
		result.usedCascades = 0u;
		if (primaryUsed)
			result.usedCascades |= (1u << result.primaryCascade);
		if (secondaryUsed)
			result.usedCascades |= (1u << secondaryCascade);

		// Apply distance fade
		float fadeFactor = 1.0 - pow(fade * fade, 8);
		result.rawShadow = shadow;
		result.fadeFactor = fadeFactor;
		result.detailedShadow = lerp(1.0, ReduceBleeding(shadow, VSM_BLEEDING_REDUCTION), fadeFactor);
		result.shadow = lerp(1.0, shadow, fadeFactor);
		return result;
	}

	float GetVSMShadow2D(float3 position, out float detailedShadow)
	{
		VSMShadow2DResult result = GetVSMShadow2DResult(position);
		detailedShadow = result.detailedShadow;
		return result.shadow;
	}
}

#endif  // __VOLUMETRIC_SHADOWS_HLSLI__
