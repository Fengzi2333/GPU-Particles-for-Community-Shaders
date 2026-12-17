#include "Common/SharedData.hlsli"
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/ParticleSceneLightContract.hlsli"
#include "GPUParticles/ParticleFade.hlsli"

// The material stage diagnostics: the independent expectations the material stages are
// judged against, and the verdict they are drawn in. The file is separate from
// ParticleFade.hlsli on purpose - it must not call the helpers it is judging.
#include "GPUParticles/MaterialDiagnostics.hlsli"

// Retain the shared lighting sampler name. The opt-in particle scene-fog
// path aliases its own lookup to the explicitly bound linear clamp (s1).
SamplerState SampColorSampler : register(s0);

// The sprite's sampler.
//
// An inline ("static") sampler state block is NOT baked into the shader by fxc
// for shader model 5: the compiler gives it a register of its own (s1, after the
// fog sampler at s0) and the runtime reads the state from whatever is bound
// THERE, so the inline block left the sprite sampling an unbound slot, which
// returns zero. The state therefore lives on the C++ side: GPUParticles::Draw
// binds a MIN_MAG_MIP_LINEAR / CLAMP sampler at s1 for the particle pass
// (docs/issues/texture-array.md).
//
// It is declared HERE rather than further down, because the lighting helper below
// pulls in Common/ShadowSampling.hlsli and the volumetric shadow map is read with a
// sampler called LinearSampler - the same convention the engine's own shaders
// follow (Lighting.hlsl, Particle.hlsl). HLSL resolves a resource at its
// declaration, so the alias has to point at a sampler that already exists.
SamplerState GPUParticles_LinearClamp : register(s1);
#define GPUPARTICLES_MATERIAL_SAMPLER
#define GPUParticles_MaterialSampler GPUParticles_LinearClamp
#ifdef GPUPARTICLES_RIBBON_RENDER
SamplerState GPUParticles_RibbonWrap : register(s2);
#define GPUPARTICLES_MATERIAL_SAMPLE(tex, coordinates) (ribbonTile ? tex.SampleGrad(GPUParticles_RibbonWrap, coordinates, uvDx, uvDy) : tex.Sample(GPUParticles_MaterialSampler, coordinates))
#endif
#include "GPUParticles/MaterialInputs.hlsli"

// The lighting. The shadow map is read with the particle pass's own linear clamp
// sampler, which is exactly what a variance shadow map wants.
//
// The shadow diagnostics come inside this block: they read the directional shadow
// light data, which the shared shadow sampling header declares, and that header
// reads the shadow map with the sampler the alias points at.
#define LinearSampler GPUParticles_LinearClamp
#include "GPUParticles/ParticleLighting.hlsli"
#include "GPUParticles/ShadowDiagnostics.hlsli"
#undef LinearSampler

#include "GPUParticles/ParticleSceneFog.hlsli"

cbuffer ParticleProxyCB : register(b9)
{
	row_major float4x4 GPUParticles_ProxyView;
	row_major float4x4 GPUParticles_ProxyProjection;
	float4 GPUParticles_ProxyCamera;
	float4 GPUParticles_ProxyDepth;     // x=near, y=far, z=thirdPerson, w=enableLinearLighting
	float4 GPUParticles_ProxyUvScale;   // xyz=active/alloc, w=lightGamma
	float4 GPUParticles_ProxyHalfTexel; // xyz=0.5/alloc, w=pointLightMult
	uint4 GPUParticles_ProxyInfo;       // x=clusteredCount, y=maxGpuClustered, z=ownerCapacity, w=proxyFlags
};
Texture3D<float3> GPUParticles_SceneProxyIrradiance : register(t24);
Texture3D<float4> GPUParticles_SceneProxyDirection : register(t25);
Texture3D<float3> GPUParticles_ParticleProxyIrradiance : register(t26);
Texture3D<float4> GPUParticles_ParticleProxyDirection : register(t27);
Texture3D<float3> GPUParticles_LocalAtlasIrradiance : register(t47);
Texture3D<float4> GPUParticles_LocalAtlasDirection : register(t48);
StructuredBuffer<GPUParticles_LocalAtlasResolvedBounds> GPUParticles_LocalAtlasBounds : register(t49);

float3 GPUParticles_ApplyProxyDirWrap(float3 irradiance, float4 dirSample, float3 sphereNormalWS, float dirWrap)
{
	if (dirWrap <= 1e-4f)
		return irradiance;
	float dirLen = length(dirSample.xyz);
	if (dirLen <= 1e-4f)
		return irradiance;
	float3 netDir = dirSample.xyz / dirLen;
	float hemi = saturate((dot(sphereNormalWS, netDir) + 1.0f) * 0.5f);
	return irradiance * lerp(1.0f, hemi, saturate(dirWrap) * saturate(dirSample.w));
}

float3 GPUParticles_EvaluateProxyPointLighting(float3 samplePosWS, float3 cameraWS, float2 particleUV, float4 surfaceNormalWS, EmitterRenderData renderData, float rawDirWrap)
{
	uint proxyFlags = GPUParticles_ProxyInfo.w;
	if ((proxyFlags & (1u | 2u | 16u)) == 0u || !all(isfinite(samplePosWS)))
		return 0.0f.xxx;

	float dirWrap = saturate(rawDirWrap);
	float3 sphereN = float3(0.0f, 0.0f, 1.0f);
	if (surfaceNormalWS.w < -0.5f) {
		dirWrap = 0.0f;
	} else if (dirWrap > 1e-4f) {
		float3 viewDir = cameraWS - samplePosWS;
		if (surfaceNormalWS.w > 0.5f) {
			float nLenSq = dot(surfaceNormalWS.xyz, surfaceNormalWS.xyz);
			if (all(isfinite(surfaceNormalWS.xyz)) && nLenSq > 1e-8f) {
				sphereN = surfaceNormalWS.xyz * rsqrt(nLenSq);
				if (dot(sphereN, viewDir) < 0.0f)
					sphereN = -sphereN;
			} else {
				dirWrap = 0.0f;
			}
		} else {
			float viewLenSq = dot(viewDir, viewDir);
			float3 facingN = (viewLenSq > 1e-8f) ? (viewDir * rsqrt(viewLenSq)) : float3(0.0f, 0.0f, 1.0f);
			float3 refAxis = abs(facingN.z) < 0.99f ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
			float3 rightAxis = normalize(cross(refAxis, facingN));
			float3 upAxis = cross(facingN, rightAxis);
			float2 centeredUV = particleUV * 2.0f - 1.0f;
			sphereN = normalize(facingN * sqrt(max(0.04f, 1.0f - saturate(dot(centeredUV, centeredUV)))) + rightAxis * centeredUV.x + upAxis * centeredUV.y);
		}
	}

	uint localSlotPlusOne = GPUParticles_DecodeLocalAtlasSlotPlusOne(renderData.lightParams.z);
	if (localSlotPlusOne > 0u && (proxyFlags & 16u) != 0u) {
		uint boundsCount = 0u, boundsStride = 0u;
		GPUParticles_LocalAtlasBounds.GetDimensions(boundsCount, boundsStride);
		uint slot = localSlotPlusOne - 1u;
		if (slot < min(boundsCount, 64u)) {
			GPUParticles_LocalAtlasResolvedBounds bounds = GPUParticles_LocalAtlasBounds[slot];
			if (bounds.aabbMin.w > 0.5f) {
				float3 extent = max(bounds.aabbMax.xyz - bounds.aabbMin.xyz, 1e-4f.xxx);
				float3 localUvw = saturate((samplePosWS - bounds.aabbMin.xyz) / extent);
				float3 brickOrigin = float3(slot & 3u, (slot >> 2u) & 3u, slot >> 4u) * 16.0f;
				float3 atlasUvw = (brickOrigin + 0.5f + localUvw * 15.0f) / 64.0f;
				float3 localIrr = GPUParticles_LocalAtlasIrradiance.SampleLevel(GPUParticles_LinearClamp, atlasUvw, 0).rgb;
				float4 localDir = GPUParticles_LocalAtlasDirection.SampleLevel(GPUParticles_LinearClamp, atlasUvw, 0);
				float3 wrapped = GPUParticles_ApplyProxyDirWrap(localIrr, localDir, sphereN, dirWrap);
				return all(isfinite(wrapped)) ? max(wrapped, 0.0f.xxx) : 0.0f.xxx;
			}
		}
	}

	if ((proxyFlags & 3u) == 0u || !all(isfinite(GPUParticles_ProxyDepth.xy)) ||
		GPUParticles_ProxyDepth.x <= 0.0f || GPUParticles_ProxyDepth.y <= GPUParticles_ProxyDepth.x ||
		any(GPUParticles_ProxyUvScale.xyz <= 0.0f))
		return 0.0f.xxx;

	float3 view = mul(GPUParticles_ProxyView, float4(samplePosWS - GPUParticles_ProxyCamera.xyz, 1.0f)).xyz;
	if (!all(isfinite(view)) || view.z <= GPUParticles_ProxyDepth.x || view.z >= GPUParticles_ProxyDepth.y)
		return 0.0f.xxx;
	float4 clip = mul(GPUParticles_ProxyProjection, float4(view, 1.0f));
	if (!all(isfinite(clip)) || clip.w <= 1e-6f)
		return 0.0f.xxx;

	float2 uv = clip.xy / clip.w * float2(0.5f, -0.5f) + 0.5f;
	if (any(uv <= 0.0f) || any(uv >= 1.0f))
		return 0.0f.xxx;

	float zNorm = log(view.z / GPUParticles_ProxyDepth.x) / log(GPUParticles_ProxyDepth.y / GPUParticles_ProxyDepth.x);
	float3 minUVW = GPUParticles_ProxyHalfTexel.xyz;
	float3 maxUVW = max(GPUParticles_ProxyUvScale.xyz - minUVW, minUVW);
	float3 proxyUVW = clamp(float3(uv, zNorm) * GPUParticles_ProxyUvScale.xyz, minUVW, maxUVW);

	uint receivePolicy = GPUParticles_DecodeReceiveLights(renderData.lightParams.z);
	uint receiveMask = GPUParticles_DecodeReceiveChannelMask(renderData.lightParams.z);
	bool routeParticleToVS = GPUParticles_RouteSegCToVertex(renderData.lightParams.z);

	float3 totalIrradiance = 0.0f.xxx;
	if ((proxyFlags & 1u) != 0u && (receiveMask & GPUPARTICLES_LIGHT_CHANNEL_ENGINE) != 0u) {
		float3 sceneIrr = GPUParticles_SceneProxyIrradiance.SampleLevel(GPUParticles_LinearClamp, proxyUVW, 0).rgb;
		float4 sceneDir = GPUParticles_SceneProxyDirection.SampleLevel(GPUParticles_LinearClamp, proxyUVW, 0);
		totalIrradiance += GPUParticles_ApplyProxyDirWrap(sceneIrr, sceneDir, sphereN, dirWrap);
	}
	if (!routeParticleToVS && (proxyFlags & 2u) != 0u &&
		receivePolicy != GPUPARTICLES_RECEIVE_LIGHTS_OFF &&
		(receiveMask & GPUPARTICLES_LIGHT_CHANNEL_DEFAULT_PARTICLE) != 0u) {
		float3 particleIrr = GPUParticles_ParticleProxyIrradiance.SampleLevel(GPUParticles_LinearClamp, proxyUVW, 0).rgb;
		float4 particleDir = GPUParticles_ParticleProxyDirection.SampleLevel(GPUParticles_LinearClamp, proxyUVW, 0);
		totalIrradiance += GPUParticles_ApplyProxyDirWrap(particleIrr, particleDir, sphereN, dirWrap);
	}
	return all(isfinite(totalIrradiance)) ? max(totalIrradiance, 0.0f.xxx) : 0.0f.xxx;
}

float3 GPUParticles_SampleSceneProxyHeatmap(float3 samplePosWS)
{
	if ((GPUParticles_ProxyInfo.w & 1u) == 0u || !all(isfinite(samplePosWS)) ||
		!all(isfinite(GPUParticles_ProxyDepth.xy)) || GPUParticles_ProxyDepth.x <= 0.0f ||
		GPUParticles_ProxyDepth.y <= GPUParticles_ProxyDepth.x || any(GPUParticles_ProxyUvScale.xyz <= 0.0f))
		return float3(0.0f, 0.6f, 0.6f);
	float3 view = mul(GPUParticles_ProxyView, float4(samplePosWS - GPUParticles_ProxyCamera.xyz, 1.0f)).xyz;
	if (!all(isfinite(view)) || view.z <= GPUParticles_ProxyDepth.x || view.z >= GPUParticles_ProxyDepth.y)
		return float3(0.0f, 0.6f, 0.6f);
	float4 clip = mul(GPUParticles_ProxyProjection, float4(view, 1.0f));
	if (!all(isfinite(clip)) || clip.w <= 1e-6f)
		return float3(0.0f, 0.6f, 0.6f);
	float2 uv = clip.xy / clip.w * float2(0.5f, -0.5f) + 0.5f;
	if (any(uv <= 0.0f) || any(uv >= 1.0f))
		return float3(0.0f, 0.6f, 0.6f);
	float zNorm = log(view.z / GPUParticles_ProxyDepth.x) / log(GPUParticles_ProxyDepth.y / GPUParticles_ProxyDepth.x);
	float3 minUVW = GPUParticles_ProxyHalfTexel.xyz;
	float3 maxUVW = max(GPUParticles_ProxyUvScale.xyz - minUVW, minUVW);
	float3 proxyUVW = clamp(float3(uv, zNorm) * GPUParticles_ProxyUvScale.xyz, minUVW, maxUVW);
	float3 heat = GPUParticles_SceneProxyIrradiance.SampleLevel(GPUParticles_LinearClamp, proxyUVW, 0).rgb;
	return all(isfinite(heat)) ? saturate(heat) : float3(0.0f, 0.6f, 0.6f);
}

float3 GPUParticles_ProxyRoutingDebugColor(EmitterRenderData renderData)
{
	if (renderData.lightParams.x <= 0.0f)
		return float3(0.25f, 0.25f, 0.25f);
	uint proxyFlags = GPUParticles_ProxyInfo.w;
	if (GPUParticles_DecodeLocalAtlasSlotPlusOne(renderData.lightParams.z) > 0u && (proxyFlags & 16u) != 0u)
		return float3(0.10f, 0.90f, 0.20f); // Green: LocalLightAtlas3D
	if (GPUParticles_RouteSegCToVertex(renderData.lightParams.z))
		return float3(0.95f, 0.85f, 0.10f); // Yellow: SceneProxy3D + VS Seg C
	uint receivePolicy = GPUParticles_DecodeReceiveLights(renderData.lightParams.z);
	uint receiveMask = GPUParticles_DecodeReceiveChannelMask(renderData.lightParams.z);
	if (receivePolicy != GPUPARTICLES_RECEIVE_LIGHTS_OFF &&
		(receiveMask & GPUPARTICLES_LIGHT_CHANNEL_DEFAULT_PARTICLE) != 0u &&
		(proxyFlags & 2u) != 0u)
		return float3(0.85f, 0.20f, 0.90f); // Magenta: SceneProxy3D + ParticleProxy3D
	if ((receiveMask & GPUPARTICLES_LIGHT_CHANNEL_ENGINE) != 0u && (proxyFlags & 1u) != 0u)
		return float3(0.15f, 0.45f, 0.95f); // Blue: SceneProxy3D only
	return float3(0.10f, 0.10f, 0.10f);
}

// The pixel shader no longer needs the emitter block: the grouped draw renders
// several emitters at once, so there is no single emitter whose constant buffer
// could be bound here. Everything the shader needs about the emitter - the
// sprite's slice in the texture array, the soft particle distances, the sprite's
// size inside its slice - is looked up in the render data by the index the
// vertex shader passed along.
//
// The per emitter path (the additive one) reads the same buffer the same way,
// so there is one sprite path for both.

// The per frame block, the same one RenderVS.hlsl declares (and the same bytes
// GPUParticles::PerFrameData uploads). Only the first 16 bytes matter here: the soft particle
// UV probe rides in the spare dword after the frame index, so the offsets have to match the
// C++ struct. Nothing below the flag is read, which is why the declaration stops there.
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	/** Bit 0 of PerFrameData's spare dword; see GPUParticles::kPerFrameFlagSoftUVPositionCS. */
	uint GPUParticles_Flags;
};

// Bit 0 asks for the scene depth to be sampled with the rasterizer's own position instead of
// the vertex shader's screen UV.
static const uint GPUPARTICLES_FLAG_SOFT_UV_POSITION_CS = 1u;

// The material diagnostics. They ride in the same spare dword, in the bits the probes above
// do not use (bits 0-6 are taken: the soft UV probe, the projection probe in bits 1-4, the
// terrain view projection and the magenta tint), and they change what this shader does with
// the sprite - never how the frame is composited. The C++ side is GPUParticles.h.
static const uint GPUPARTICLES_FLAG_DIAG_WHITE_RGB = 1u << 7;
static const uint GPUPARTICLES_FLAG_DIAG_IGNORE_ALPHA = 1u << 8;
static const uint GPUPARTICLES_FLAG_DIAG_BYPASS_TINT = 1u << 9;
static const uint GPUPARTICLES_FLAG_DIAG_BYPASS_FADE = 1u << 10;
static const uint GPUPARTICLES_FLAG_DIAG_BYPASS_FOG = 1u << 11;
static const uint GPUPARTICLES_FLAG_DIAG_STRAIGHT_OUTPUT = 1u << 12;
// The view: what the shader draws instead of the material. Two bits.
static const uint GPUPARTICLES_DIAG_VIEW_SHIFT = 13u;
static const uint GPUPARTICLES_DIAG_VIEW_MASK = 0x3u;
static const uint GPUPARTICLES_DIAG_VIEW_NORMAL = 0u;
static const uint GPUPARTICLES_DIAG_VIEW_RGB = 1u;
static const uint GPUPARTICLES_DIAG_VIEW_ALPHA = 2u;
// How many times the texture's alpha is applied to the COLOUR. Two bits.
static const uint GPUPARTICLES_DIAG_ALPHA_SHIFT = 15u;
static const uint GPUPARTICLES_DIAG_ALPHA_MASK = 0x3u;

// The material STAGE diagnostics. They ride in the same spare dword, in the bits above the
// legacy material diagnostics (which end at bit 16), so no GPU field is added and no buffer
// grows.
//
// They are a separate group from the legacy diagnostics, and the two are MUTUALLY
// EXCLUSIVE: while a stage diagnostic is on, the legacy switches are ignored. A legacy
// switch left switched on must not be able to quietly change the baseline the stage
// diagnostic measures - the whole point of the comparison is that the baseline is the
// shipping path.
//
// The mode: what the diagnostic shows. Two bits.
static const uint GPUPARTICLES_STAGEDIAG_MODE_SHIFT = 17u;
static const uint GPUPARTICLES_STAGEDIAG_MODE_MASK = 0x3u;
static const uint GPUPARTICLES_STAGEDIAG_MODE_OFF = 0u;
static const uint GPUPARTICLES_STAGEDIAG_MODE_STRAIGHT = 1u;   // the stage's own colour
static const uint GPUPARTICLES_STAGEDIAG_MODE_LOCAL = 2u;      // the stage-local error
static const uint GPUPARTICLES_STAGEDIAG_MODE_CUMULATIVE = 3u; // the error of the whole chain
// The stage the diagnostic observes. Two bits.
static const uint GPUPARTICLES_STAGEDIAG_STAGE_SHIFT = 19u;
static const uint GPUPARTICLES_STAGEDIAG_STAGE_MASK = 0x3u;
// The input: the sprite's own colour, or a fixed colour carrying the sprite's real alpha.
// One bit.
static const uint GPUPARTICLES_STAGEDIAG_INPUT_SHIFT = 21u;
static const uint GPUPARTICLES_STAGEDIAG_INPUT_MASK = 0x1u;
static const uint GPUPARTICLES_STAGEDIAG_INPUT_REAL = 0u;
static const uint GPUPARTICLES_STAGEDIAG_INPUT_FIXED = 1u;
// The fixed colour. Two bits.
static const uint GPUPARTICLES_STAGEDIAG_FIXED_SHIFT = 22u;
static const uint GPUPARTICLES_STAGEDIAG_FIXED_MASK = 0x3u;

// The colour SOURCE of the material: the sprite's own RGB or the emitter's colour key.
// Bit 24 of the same spare dword, above the material stage diagnostics (which end at bit
// 23). The C++ side is GPUParticles::Settings::UseTextureColor. It is a shipping setting,
// not a diagnostic, so it is not part of the mutual exclusion below.
static const uint GPUPARTICLES_FLAG_USE_TEXTURE_COLOUR = 1u << 24;

// The SHADOW diagnostics. They ride in the same spare dword, in the bits above the
// colour source flag (bit 24), so no GPU field is added and no buffer grows.
//
// They are a third group, next to the legacy material diagnostics and the material
// stage diagnostics, and they are MUTUALLY EXCLUSIVE with both of them: a shadow
// diagnostic replaces the material entirely, so a material switch left switched on
// must not be able to change what it shows.
//
// The mode: what the diagnostic shows. Three bits.
static const uint GPUPARTICLES_SHADOWDIAG_MODE_SHIFT = 25u;
static const uint GPUPARTICLES_SHADOWDIAG_MODE_MASK = 0x7u;
static const uint GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE = 1u << 29;

// Every emitter's sprite lives in one texture array, one slice per distinct
// texture file. The grouped draw binds the array and samples the slice the
// particle's emitter owns, which is what lets several emitters - with
// different sprites - share a single draw.
Texture2DArray<float4> particleTextures : register(t0);

// The per emitter render data, one entry per emitter, indexed by the emitter
// index the vertex shader passed along. See EmitterRenderData in GPUParticles.hlsli.
StructuredBuffer<EmitterRenderData> emitterRenderData : register(t1);

// Clip probe. The screen-space probe in GPUParticles.cpp locates the cloud through a 24x14
// brightness grid, so it cannot resolve better than about a hundred pixels; this buffer publishes
// the view space position the VERTEX shader computed, which is the number the CPU prediction is
// directly comparable with. It has to be written here rather than in the vertex shader because
// D3D11 exposes no vertex stage UAV slot, and the pixel's own position is a better measurement
// anyway: it is the post viewport transform value, so it also covers anything the viewport does to
// the projection.
//
// It is a byte address buffer rather than a structured one because the payload is four floats and
// publishing them must not tear: InterlockedExchange on a uint4 writes all 128 bits atomically, so
// the x, y, z and w in the log always come from ONE fragment. Occupies a free slot
// (t0 is the particle texture, u0 the fog path).
//
// The probe is a DIAGNOSTIC, and a pixel shader that writes to a UAV is not free: D3D11 has to run
// the depth test before the shader, so the early-Z rejection is gone for the whole particle pass,
// and every fragment that overlaps the same address serialises on it. That cost belongs to the
// probe, not to the shipping draw, so the whole thing lives behind GPUPARTICLES_CLIP_PROBE and
// only the probe variant of this shader carries it (docs/issues/performance.md).
#ifdef GPUPARTICLES_CLIP_PROBE
RWByteAddressBuffer GPUParticles_ClipProbe : register(u1);
// Written flag, at word offset 4. Kept separate from the payload so the sentinel written into the
// payload before the draw cannot be confused with a real reading of zero.
RWByteAddressBuffer GPUParticles_ClipProbeFlag : register(u2);

// Publishes one fragment's view space position and its rasterised pixel.
//
// The NDC of the quad CENTRE (screenUV comes from the pre-expansion clip position in the
// vertex shader), so pixel = (ndc * 0.5 + 0.5) * displaySize. Every fragment of the quad
// writes the same value, so no nearest-fragment/corner ambiguity can creep in.
void PublishClipProbe(float2 a_screenUV, float2 a_positionCS)
{
	const float2 centreNdc = float2(a_screenUV.x * 2.0 - 1.0, 1.0 - a_screenUV.y * 2.0);
	GPUParticles_ClipProbe.Store(0, asuint(centreNdc.x));
	GPUParticles_ClipProbe.Store(4, asuint(centreNdc.y));
	// The pixel this fragment actually rasterised to, stored next to the centre NDC above:
	// if the sprite were drawn where the centre says, these must lie inside its extent.
	GPUParticles_ClipProbe.Store(8, asuint(a_positionCS.x));
	GPUParticles_ClipProbe.Store(12, asuint(a_positionCS.y));
	GPUParticles_ClipProbeFlag.Store(0, 1u);
}
#endif // GPUPARTICLES_CLIP_PROBE

// The sprite's sampler.
//
// An inline ("static") sampler state block is NOT baked into the shader by fxc
// for shader model 5: the compiler gives it a register of its own (s1, after the
// fog sampler at s0) and the runtime reads the state from whatever is bound
// THERE, so the inline block left the sprite sampling an unbound slot, which
// returns zero. The state therefore lives on the C++ side: GPUParticles::Draw
// binds a MIN_MAG_MIP_LINEAR / CLAMP sampler at s1 for the particle pass
// (docs/issues/texture-array.md).
//
// The sampler itself is declared at the top of this file, before the lighting
// helper: the shadow map is read with it, and HLSL resolves a resource at its
// declaration.

#if defined(GPUPARTICLES_TRANSPARENT_MOTION) && GPUPARTICLES_TRANSPARENT_MOTION == 1 && !defined(GPUPARTICLES_CLIP_PROBE) && !defined(GPUPARTICLES_NO_SPRITE_PS_ENTRY)
#define GPUPARTICLES_SPRITE_MOTION
#endif

struct PSInput
{
	float4 positionCS : SV_POSITION;
	float2 uv : TEXCOORD0;
	float4 color : COLOR0;
	float2 screenUV : TEXCOORD1;
	float3 positionWS : TEXCOORD2;
	float3 cameraWS : TEXCOORD3;
	float3 viewPos : TEXCOORD4;
	// Which emitter this particle belongs to, passed along by the vertex shader.
	nointerpolation uint emitterIndex : TEXCOORD5;
	// The particle's own world position, the centre of the billboard. The vertex shader
	// reads it out of the per particle buffer and every vertex of the quad carries the
	// same value, so it arrives here unchanged: it is the point the shadow and the
	// sky's visibility are taken at.
	float3 particleCenterWS : TEXCOORD6;
#ifdef GPUPARTICLES_RIBBON_RENDER
	float3 pointLighting : TEXCOORD7;
	nointerpolation uint ribbonTile : TEXCOORD8;
#else
	nointerpolation float3 pointLighting : TEXCOORD7;
#endif
	float4 surfaceNormalWS : TEXCOORD15;
#ifdef GPUPARTICLES_SPRITE_MOTION
	float3 motionVelocityWS : TEXCOORD14;
#endif
};

// The shader produces a premultiplied material. OM selects additive (ONE / ONE)
// or sorted alpha composition (ONE / INV_SRC_ALPHA) without a shader permutation.
float4 GPUParticles_ShadeSprite(PSInput input)
{
#ifdef GPUPARTICLES_RIBBON_RENDER
	// Evaluate derivatives before diagnostics, source selection or any divergent branch.
	float2 ribbonDx=ddx(input.uv), ribbonDy=ddy(input.uv);
#endif
	// TEMPORARY probe (panel: "Debug: tint particles magenta"): whatever turns magenta on screen
	// is what this draw produced, which settles "is the bright blob ours" without any log.
	if ((GPUParticles_Flags & 64u) != 0u) {
#ifdef GPUPARTICLES_CLIP_PROBE
		// Write the probe on this path too, otherwise the tint hides exactly the numbers that
		// locate the sprite: centre NDC in x,y and this fragment's rasterised pixel in z,w.
		PublishClipProbe(input.screenUV, input.positionCS.xy);
#endif
		return float4(1.0, 0.0, 1.0, 1.0);
	}

	// Everything about the emitter this particle belongs to. The grouped draw has no
	// per emitter constant buffer, so it all comes out of the render data.
	const EmitterRenderData renderData = emitterRenderData[input.emitterIndex];
	const uint flags = GPUParticles_Flags;

	// The material stage diagnostics (GPUParticles::MaterialStageDiagnostics). They are a
	// separate group from the legacy material diagnostics below, and the two are mutually
	// exclusive: while a stage diagnostic is on, the legacy switches are ignored, so a
	// legacy switch left switched on cannot quietly change the baseline that the stage
	// diagnostic measures.
	const uint stageDiagMode = (flags >> GPUPARTICLES_STAGEDIAG_MODE_SHIFT) & GPUPARTICLES_STAGEDIAG_MODE_MASK;
	const uint stageDiagStage = (flags >> GPUPARTICLES_STAGEDIAG_STAGE_SHIFT) & GPUPARTICLES_STAGEDIAG_STAGE_MASK;
	const uint stageDiagInput = (flags >> GPUPARTICLES_STAGEDIAG_INPUT_SHIFT) & GPUPARTICLES_STAGEDIAG_INPUT_MASK;
	const uint stageDiagFixed = (flags >> GPUPARTICLES_STAGEDIAG_FIXED_SHIFT) & GPUPARTICLES_STAGEDIAG_FIXED_MASK;
	// The shadow diagnostics are a third group, and they are mutually exclusive with
	// the two material groups: a shadow diagnostic replaces the material entirely, so
	// a material switch left switched on must not be able to change what it shows.
	// The C++ side does not pack the material flags while a shadow diagnostic runs
	// either, so the guarantee does not rest on this side alone.
	const uint shadowDiagMode = (flags >> GPUPARTICLES_SHADOWDIAG_MODE_SHIFT) & GPUPARTICLES_SHADOWDIAG_MODE_MASK;
	const bool shadowDiagActive = (shadowDiagMode != GPUPARTICLES_SHADOWDIAG_MODE_OFF);
	const bool stageDiagActive = (stageDiagMode != GPUPARTICLES_STAGEDIAG_MODE_OFF) && !shadowDiagActive;
	// The legacy diagnostics only run when no other diagnostic is running.
	const bool legacyDiagnostics = !stageDiagActive && !shadowDiagActive;
	const uint sources = (uint)renderData.materialParams.y;

	// The sprite's own colour and its coverage, in the premultiplied representation the
	// loader prepared: the colour is already multiplied by the alpha, and the alpha IS the
	// coverage. One sample for both kinds of emitter, so the material below is composed
	// the same way either way.
	float4 sample;
	if ((sources & (MATERIAL_PREPARED_BASE | MATERIAL_PREPARED_OPACITY)) != 0u && renderData.slotParams.x != 0xFFFFFFFFu) {
		// The sprite's slice of the texture array, and the part of it the sprite
		// covers. Every sprite is resampled to the array's slice size, so the sprite
		// fills its slice and the UV only carries the emitter's own scale.
		//
		// The array holds ONE slice per sprite: the premultiplied representation. The
		// straight one is not kept - a straight alpha sample of the same sprite would
		// be filtered apart from its alpha again, which is what put the dark band around
		// a sprite (docs/issues/blending-modes.md).
		const uint slice = renderData.slotParams.x;
		const float2 spriteUV = input.uv * renderData.uvScale.xy;
#ifdef GPUPARTICLES_RIBBON_RENDER
		sample = input.ribbonTile != 0 ? particleTextures.SampleGrad(GPUParticles_RibbonWrap, float3(spriteUV, slice), ribbonDx*renderData.uvScale.xy, ribbonDy*renderData.uvScale.xy) : particleTextures.Sample(GPUParticles_LinearClamp, float3(spriteUV, slice));
#else
		sample = particleTextures.Sample(GPUParticles_LinearClamp, float3(spriteUV, slice));
#endif
	} else {
		sample = 0.0f.xxxx; // No prepared sprite source; constants/radial/new DDS resolve below.
	}

	GPUParticlesMaterialInputs inputs = GPUParticles_SampleMaterial(renderData.materialBaseOpacity,
		renderData.materialEmission, renderData.materialParams.x, renderData.materialTextureIndices, input.uv,
		(legacyDiagnostics && (flags & GPUPARTICLES_FLAG_DIAG_BYPASS_TINT) != 0u) ? 1.0f.xxxx : input.color,
		(flags & GPUPARTICLES_FLAG_USE_TEXTURE_COLOUR) != 0u &&
			!(legacyDiagnostics && (flags & GPUPARTICLES_FLAG_DIAG_WHITE_RGB) != 0u), sources, sample
#ifdef GPUPARTICLES_RIBBON_RENDER
		, input.ribbonTile != 0, ribbonDx, ribbonDy
#endif
		);
	// The historical stage oracle starts at the RESOLVED input, not at source selection.
	// Its premultiplied reference is diagnostic bookkeeping only; normal composition uses inputs.
	sample = float4(inputs.baseColor * inputs.opacity, inputs.opacity);

	// The shadow diagnostics. They draw the scene's directional shadow instead of the
	// material, so they come BEFORE the material is composed: the colour key, the
	// lighting, the fades and the fog all change what is on screen, and a diagnostic
	// that went through them would be measuring its own switches.
	//
	// The shadow value is the PRODUCTION's: the production lighting gather is called
	// here and its shadow term is what is shown. The diagnostic does not compute a
	// second shadow (see ShadowDiagnostics.hlsli).
	if (shadowDiagActive) {
#ifdef GPUPARTICLES_CLIP_PROBE
		// Publish the probe on this path too, otherwise the shadow diagnostic hides
		// exactly the numbers that locate the sprite.
		PublishClipProbe(input.screenUV, input.positionCS.xy);
#endif
		const ParticleLightingTerms lightingTerms = GPUParticles_GatherLightingTerms(
			input.particleCenterWS,
			input.cameraWS,
			input.positionCS.xy,
			renderData.lightParams.y);
		const ShadowDiagnosticTerms shadowTerms = GPUParticles_GatherShadowDiagnostics(
			input.particleCenterWS,
			GPUParticles_ShadowFactor(lightingTerms),
			renderData.lightParams.y);
		const float3 diagnosticColour = GPUParticles_ShadowDiagnosticColour(shadowDiagMode, shadowTerms);
		// The coverage is the sprite's OWN: the diagnostic bypasses the colour key,
		// so the emitter's alpha does not scale it. The colour rides on the
		// coverage, the way every other material does, so the sprite's shape
		// survives the diagnostic and the blend state stays the emitter's own.
		return float4(diagnosticColour * sample.a, sample.a);
	}

	// The fixed input: the sprite's REAL sampled alpha, with a constant colour in place of
	// its own. It is applied to the sample BEFORE the material is composed, so every value
	// the stage diagnostic judges is a real production value computed from the fixed
	// input - not a copy the diagnostic built for itself.
	if (stageDiagActive && stageDiagInput == GPUPARTICLES_STAGEDIAG_INPUT_FIXED) {
		sample = GPUParticles_StageDiagFixedInput(sample, stageDiagFixed);
	}

	// The diagnostic views show the SAMPLE as it was fetched: the colour key, the fade, the
	// fog and every switch below are left out, so the view is the untouched reference the
	// switches are compared against.
	const uint view = (flags >> GPUPARTICLES_DIAG_VIEW_SHIFT) & GPUPARTICLES_DIAG_VIEW_MASK;
	if (legacyDiagnostics && view != GPUPARTICLES_DIAG_VIEW_NORMAL) {
#ifdef GPUPARTICLES_CLIP_PROBE
		PublishClipProbe(input.screenUV, input.positionCS.xy);
#endif
		if (view == GPUPARTICLES_DIAG_VIEW_RGB) {
			// The sprite's own colour, recovered from the premultiplied sample. It is drawn
			// opaque, so the blend cannot dim it again.
			return float4(GPUParticles_RecoverStraightRGB(sample), 1.0);
		}
		// The sprite's coverage, as grey. Opaque for the same reason: the alpha has to be
		// readable on its own, not multiplied by the blend.
		return float4(sample.a, sample.a, sample.a, 1.0);
	}

	// The diagnostics that change the SAMPLE. They come before the material below, and
	// they change one thing each.

	// The texture's alpha is ignored: the coverage becomes one and the colour becomes the
	// sprite's own colour, recovered from the premultiplied sample. The colour of a fully
	// transparent pixel is not in that representation, so it cannot be recovered - the
	// sample reads black there.
	if (legacyDiagnostics && (flags & GPUPARTICLES_FLAG_DIAG_IGNORE_ALPHA) != 0u) {
		sample = float4(GPUParticles_RecoverStraightRGB(sample), 1.0);
	}

	// The sprite's colour is replaced with white and its coverage is kept. In the
	// premultiplied representation white IS the coverage, so the colour becomes the alpha
	// itself. This is the comparison that tells a dark rim caused by the sprite's own
	// colour from one caused by its coverage.
	//
	// The replacement itself is NOT here: it IS the emitter's colour mode of the colour
	// source below, so that mode does it and this switch only asks for it. One
	// implementation is what keeps the two from disagreeing - and the switch wins over
	// the global one, because a diagnostic that asks for the emitter's colour must not be
	// answered with the sprite's colour.

	// How many times the texture's alpha is applied to the COLOUR. The coverage is not
	// touched: this axis answers "how much of the darkening is the alpha applied to the
	// colour", nothing else. Once is the shipping path (the colour arrives premultiplied),
	// none undoes that multiply, and twice applies it a second time - which is what the old
	// straight alpha path did and what darkened a sprite's rim.
	//
	// This axis only has something to say when the sprite's RGB is in the material at all,
	// i.e. in the sprite's own colour mode below: in the emitter's colour mode the
	// sprite's RGB is dropped, so how often its alpha was applied to it cannot show.
	const uint alphaCount = (flags >> GPUPARTICLES_DIAG_ALPHA_SHIFT) & GPUPARTICLES_DIAG_ALPHA_MASK;
	if (legacyDiagnostics) {
		if (alphaCount == 0u) {
			sample.rgb = GPUParticles_RecoverStraightRGB(sample);
		} else if (alphaCount == 2u) {
			sample.rgb *= sample.a;
		}
	}

	// The tint: the emitter's colour key curve, which the vertex shader has already scaled
	// by the particle's own colour.
	float4 tint = float4(1, 1, 1, input.color.a);
	if (legacyDiagnostics && (flags & GPUPARTICLES_FLAG_DIAG_BYPASS_TINT) != 0u) {
		// The colour key is bypassed: the sprite keeps its own colour.
		tint = float4(1.0, 1.0, 1.0, 1.0);
	}

	// Source choice happened once in GPUParticles_SampleMaterial. The input below is
	// already selected straight colour / coverage; curve RGB is not multiplied again.
	// Historical diagnostic overrides judge this resolved input, not asset selection.

	// The material: premultiplied colour, coverage in the alpha. The same for every
	// emitter and every blend mode.
	const uint inputDiagnosticMask = GPUPARTICLES_FLAG_DIAG_WHITE_RGB | GPUPARTICLES_FLAG_DIAG_IGNORE_ALPHA |
		GPUPARTICLES_FLAG_DIAG_BYPASS_TINT;
	if (stageDiagActive || (legacyDiagnostics && ((flags & inputDiagnosticMask) != 0u || alphaCount != 1u))) {
		inputs.baseColor = GPUParticles_DecodePreparedColor(sample);
		inputs.opacity = sample.a;
	}
	if (stageDiagActive) inputs.emission = 0.0f.xxx;
	float4 material = 0.0f.xxxx;

	// The colour key result, kept for the stage diagnostic. This is the REAL value the
	// production path produced - the diagnostic judges it, it does not rebuild it.
	float4 tintStage;

	// The scene lighting. It sits between the compose and the fades: a sprite that
	// fades out or fades into the fog has to fade from its LIT colour, and the fog
	// colour itself is a lit colour.
	//
	// The lighting only moves the RGB. The alpha is the coverage and it does not
	// change at all, so the premultiplied invariant holds and the fades, the fog and
	// the blend behave exactly as they did before.
	//
	// The stage diagnostic measures the chain compose -> fade -> fog, and the lighting
	// is not part of that chain: the diagnostic runs without it, so its judgement
	// cannot depend on a segment it does not know about.
	//
	// The lighting is gathered at the PARTICLE'S CENTRE and with the world's up, so
	// nothing in it depends on where the camera is: the same particle has the same
	// brightness whether the player looks up, down or straight ahead.
	//
	// An emitter that takes no scene lighting AND emits no light of its own skips the
	// whole thing, which is also what keeps the cost of the lighting off the frame of
	// a scene that does not use it. An emitter that only emits still needs the
	// application below, so the two conditions are separate.
	float3 lightingFactor = 1.0f.xxx;
	GPUParticlesMaterialInputs composeInputs = inputs;
	float composeLit = stageDiagActive ? 0.0f : renderData.lightParams.x;
	const uint proxyDebugMode = (GPUParticles_ProxyInfo.w >> 8u) & 7u;
	if (!stageDiagActive && (GPUParticles_Flags & GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE) == 0u && proxyDebugMode != 0u) {
		const float coverage = saturate(inputs.opacity * tint.a);
		if (coverage < 1e-3f) discard;
		float3 debugRgb = 0.0f.xxx;
		if (proxyDebugMode == 1u) {
			if (renderData.lightParams.x > 0.0f) {
				const float effectiveDirWrap = renderData.materialParams.w;
				const float3 proxyPointLighting = GPUParticles_EvaluateProxyPointLighting(
					input.positionWS, input.cameraWS, input.uv, input.surfaceNormalWS, renderData, effectiveDirWrap);
				debugRgb = max(0.0f.xxx, input.pointLighting + proxyPointLighting);
			}
		} else if (proxyDebugMode == 2u) {
			debugRgb = GPUParticles_ProxyRoutingDebugColor(renderData);
		} else if (proxyDebugMode == 3u) {
			debugRgb = GPUParticles_SampleSceneProxyHeatmap(input.positionWS);
		}
		if (!all(isfinite(debugRgb))) discard;
		return float4(debugRgb * coverage, coverage * (1.0f - saturate(renderData.materialParams.z)));
	}
	if (!stageDiagActive && (GPUParticles_Flags & GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE) != 0u) {
		lightingFactor = renderData.lightParams.x > 0.0f ? input.pointLighting * saturate(renderData.lightParams.x) : 0.0f.xxx;
		composeInputs.emission = 0.0f.xxx;
		composeLit = 1.0f;
	} else if (!stageDiagActive && renderData.lightParams.x > 0.0f) {
		const ParticleLightingTerms lightingTerms = GPUParticles_GatherLightingTerms(
			input.particleCenterWS, input.cameraWS, input.positionCS.xy, renderData.lightParams.y);
		const float effectiveDirWrap = renderData.materialParams.w;
		const float3 proxyPointLighting = GPUParticles_EvaluateProxyPointLighting(
			input.positionWS, input.cameraWS, input.uv, input.surfaceNormalWS, renderData, effectiveDirWrap);
		lightingFactor = GPUParticles_LightingFactor(lightingTerms, input.pointLighting + proxyPointLighting);
	}
	// The ONLY shipping compose: source resolution, lighting, independent emission, coverage.
	material = GPUParticles_ComposeMaterialInputs(composeInputs, lightingFactor, composeLit, tint.a);
	tintStage = material;

	// Soft particles: fade the sprite out wherever the scene is nearer than the
	// particle itself, so the quad blends into whatever it intersects instead of
	// ending in a hard edge. SharedData::GetScreenDepth linearizes the scene
	// depth into the same view space unit the vertex shader measured in.
	//
	// The particle's own depth is the pixel's own NDC depth, linearized exactly like the scene
	// depth, instead of a view space Z shipped from the vertex shader. SV_POSITION.z is already
	// the post-perspective depth of this pixel - the depth buffer holds that very value, because
	// the occlusion pass hands this same SV_POSITION to the depth test - so both sides go through
	// one linearization and one meaning of "distance from the camera". A view space Z depends on
	// the handedness of the view space, and the wrong sign is invisible until the fade silently
	// stops fading: the version that shipped negated the Z, produced a negative depth, and left
	// every sprite saturated. Lighting.hlsl resolves its terrain blending depth the same way
	// (SharedData::GetScreenDepth(input.Position.z)).
	const float particleDepth = SharedData::GetScreenDepth(input.positionCS.z);

	// Every source that dims the sprite contributes a factor here, and the factor scales
	// the MATERIAL - its colour and its coverage together. The sprite's straight colour
	// stays the same and only its coverage falls, so the sprite dissolves into what is
	// behind it instead of sinking into it.
	float fade = 1.0f;

	// The two fades' factors, kept apart so that the stage diagnostic can look at the
	// soft / near stage on its own. The ACCUMULATION is unchanged: the same multiplies, in
	// the same order, into the same one factor, and the material is still covered once at
	// the end. Only the bookkeeping is new, and only the diagnostic reads it.
	float softFactor = 1.0f;
	float nearFactor = 1.0f;
	float fogFactor = 1.0f;

	// The soft particle fade and the near fade. The legacy diagnostic can bypass both of
	// them, so they are collected here and multiplied into the one factor. A stage
	// diagnostic ignores that bypass: it measures the shipping path's own fade.
	if (!legacyDiagnostics || (flags & GPUPARTICLES_FLAG_DIAG_BYPASS_FADE) == 0u) {
		[branch] if (renderData.softParams.x > 0.0) {
			// Where the scene depth is read from. The default is the rasterizer's own position:
			// GPUParticles::Draw sets a full screen viewport on the main render target, so
			// positionCS.xy in a pixel shader is exactly the coordinate the depth texture is laid
			// out in, and the read cannot drift away from the pixel being shaded. The alternative,
			// the vertex shader's FrameBuffer::ViewToUV, is resolved from the unpadded quad and
			// shipped misaligned - a Softness that barely moves anything and a bright spot shaped
			// like the player in the middle of the cluster (docs/PLAN.md section 31.9 #1) - so it
			// stays only as the probe the panel switches to for one comparison.
			float sceneDepth;
			[branch] if ((GPUParticles_Flags & GPUPARTICLES_FLAG_SOFT_UV_POSITION_CS) != 0u) {
				// int2() truncates the pixel centre coordinate to the texel it belongs to.
				sceneDepth = SharedData::GetScreenDepth(SharedData::DepthTexture.Load(int3(int2(input.positionCS.xy), 0)).x);
			} else {
				sceneDepth = SharedData::GetScreenDepth(input.screenUV);
			}
			softFactor = saturate((sceneDepth - particleDepth) / renderData.softParams.x);
			fade *= softFactor;
		}

		// Optional near fade, which keeps a particle sitting right on the camera from
		// washing the screen out. 0 disables it.
		[branch] if (renderData.softParams.y > 0.0) {
			nearFactor = saturate(particleDepth / renderData.softParams.y);
			fade *= nearFactor;
		}
	}

	// Use the fragment's camera-relative position, not the billboard centre or
	// the depth of the background. The existing fade and diagnostic both use T.
	if (!legacyDiagnostics || (flags & GPUPARTICLES_FLAG_DIAG_BYPASS_FOG) == 0u) {
		if (SharedData::exponentialHeightFogSettings.enabled) {
			fogFactor = GPUParticles_SceneFogTransmittance(input.positionWS - input.cameraWS, input.cameraWS);
			fade *= fogFactor;
		}
	}

	// The fade scales the material: the premultiplied colour and the coverage together, so
	// the sprite's straight colour survives and only its coverage falls. Both blend modes
	// take the same premultiplied colour - ONE / ONE adds it, ONE / INV_SRC_ALPHA
	// composites it over the frame - so the fade does not have to know which of the two it
	// is drawing for.
	material = GPUParticles_ApplyCoverage(material, fade);

#ifdef GPUPARTICLES_CLIP_PROBE
	// Clip probe. Publishes the view space position the vertex shader computed plus positionCS.w, so
	// all four numbers in the log come from the same fragment and none of them has to be inverted
	// before it can be compared with the CPU prediction. Earlier layouts and why they were abandoned:
	//   * two InterlockedMax calls took max x from one corner and max y from another, so the pair was
	//     never a point;
	//   * InterlockedMin with the key in the high bits could never beat the cleared value 0, so the
	//     first fragment won forever and the reading stuck at (0,0);
	//   * the pixel in one word and the depth in another, the depth by a plain store, put the two back
	//     into different fragments.
	//
	// Shader model 5 has no 128 bit atomic (fxc exposes neither uint4 InterlockedExchange nor a 64 bit
	// form), so this is a plain per word store. Tearing is not a concern in the mode this probe is read
	// in: with the projection probe pinned to the emitter centre every fragment of the emitter writes
	// the same value, so whichever thread writes last writes the right one. In the modes where
	// particles differ the value is still a real fragment's view position, which is all this readout
	// claims to be. The buffer is cleared to a NaN sentinel before the draw, so a frame in which
	// nothing was drawn reports nan rather than a plausible zero.
	PublishClipProbe(input.screenUV, input.positionCS.xy);
#endif

	// The material stage diagnostics.
	//
	// The final material above is the REAL one - the production path's own value, not a
	// copy the diagnostic built for itself - so the fog stage is judged against the
	// material the game actually draws.
	//
	// The fade stage's value does not exist in the production path: it applies the soft /
	// near fade and the fog as ONE accumulated factor, so there is no "after the fade"
	// value to read. It is RECONSTRUCTED here - the colour key result times the soft /
	// near factor - and it is labelled as a reconstruction wherever it is shown.
	if (stageDiagActive) {
		const float softNear = softFactor * nearFactor;
		const float4 fadeStage = GPUParticles_StageDiagExpectFade(tintStage, softNear);
		const float3 verdict = GPUParticles_StageDiagnosticColour(
			sample, tint, tintStage, fadeStage, material, softNear, fogFactor,
			stageDiagMode, stageDiagStage);
		// Opaque, so the verdict is readable on its own. The blend state is the emitter's
		// own and is NOT changed: under Alpha the opaque verdict replaces the background
		// where it is drawn, under Additive it is added to it. This is a measurement, not
		// the final picture.
		return float4(verdict, 1.0);
	}

	// The material is already premultiplied: the blend state takes it as it is. ONE / ONE
	// adds it to the frame (the additive emitters), ONE / INV_SRC_ALPHA composites it over
	// the frame (the alpha emitters). Which of the two it is has nothing to do with the
	// material any more - the material is the same for both.
	float4 outputColor = material;
	if (legacyDiagnostics && (flags & GPUPARTICLES_FLAG_DIAG_STRAIGHT_OUTPUT) != 0u) {
		// The diagnostic's straight colour: the material's colour divided by its coverage,
		// which is what the sprite would look like if the shader did not premultiply it.
		// Only for the comparison - the shipping path always hands the blend a
		// premultiplied colour.
		outputColor.rgb = GPUParticles_RecoverStraightRGB(material);
	}
	const float additivity = saturate(renderData.materialParams.z);
	outputColor.a *= (1.0f - additivity);
	if (!all(isfinite(outputColor)) || max(max(outputColor.r, max(outputColor.g, outputColor.b)), outputColor.a) < 1e-4f) {
		discard;
	}
	return outputColor;
}

#ifndef GPUPARTICLES_NO_SPRITE_PS_ENTRY
#ifdef GPUPARTICLES_SPRITE_MOTION
#include "GPUParticles/ParticleMotion.hlsli"

GPUParticles_MotionTargets main(PSInput input)
{
	float4 color = GPUParticles_ShadeSprite(input);
	return GPUParticles_ApplyMotion(color, input.positionWS, input.cameraWS,
		GPUParticles_MotionDisplacement(input.motionVelocityWS, GPUParticles_DeltaTimeAndTime.x),
		(GPUParticles_Flags & GPUParticles_MotionDrawFlag) != 0u);
}
#else
// The clip probe occupies u1/u2, so it must keep the single color target.
float4 main(PSInput input) : SV_TARGET
{
	return GPUParticles_ShadeSprite(input);
}
#endif
#endif
