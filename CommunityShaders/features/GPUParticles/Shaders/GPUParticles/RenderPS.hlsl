#include "Common/SharedData.hlsli"
#include "GPUParticles/GPUParticles.hlsli"

// Required by ExponentialHeightFog.hlsli (SampleVolumetricFog). It has to be
// declared before that include: HLSL resolves global resources in source
// order and SampleVolumetricFog references this sampler. We only take the
// NoVolumetric fog path, which never actually samples it.
SamplerState SampColorSampler : register(s0);

#include "ExponentialHeightFog/ExponentialHeightFog.hlsli"

// The pixel shader needs the emitter block for textureIndex (and, once soft
// particles land, for the depth fade distances), so the C++ side binds it here
// as well as to the vertex shader.
cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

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

Texture2D<float4> particleTexture : register(t0);

// A static sampler: it is baked into the shader, so no sampler state has to be
// created on the C++ side and none can be left bound either.
SamplerState GPUParticles_LinearClamp
{
	Filter = MIN_MAG_MIP_LINEAR;
	AddressU = Clamp;
	AddressV = Clamp;
};

struct PSInput
{
	float4 positionCS : SV_POSITION;
	float2 uv : TEXCOORD0;
	float4 color : COLOR0;
	float2 screenUV : TEXCOORD1;
	float3 positionWS : TEXCOORD2;
	float3 cameraWS : TEXCOORD3;
};

// The sprite is shaped here and composited by the blend state, which is additive by
// default and ONE / INV_SRC_ALPHA for the premultiplied mode. Only the premultiplied
// variant has anything to do beyond shaping the sprite, so the two paths share one
// function and differ in the last statement (see GPUPARTICLES_PREMULTIPLIED).
float4 main(PSInput input) : SV_TARGET
{
	float4 color = input.color;

	if (emitter.textureIndex != 0xFFFFFFFFu) {
		color *= particleTexture.Sample(GPUParticles_LinearClamp, input.uv);
	} else {
		// Fallback for emitters without a texture: a soft radial falloff keeps
		// the quad from reading as a hard square.
		float2 centred = input.uv * 2.0 - 1.0;
		float falloff = saturate(1.0 - dot(centred, centred));
		falloff *= falloff;

		color.rgb *= falloff;
		color.a *= falloff;
	}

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

	[branch] if (emitter.softness > 0.0) {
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
		color *= saturate((sceneDepth - particleDepth) / emitter.softness);
	}

	// Optional near fade, which keeps a particle sitting right on the camera from
	// washing the screen out. 0 disables it.
	[branch] if (emitter.softenNearFade > 0.0) {
		color *= saturate(particleDepth / emitter.softenNearFade);
	}

	// Fog: attenuate the sprite by the exponential height fog transmittance so
	// distant particles fade into the atmosphere instead of reading as pasted on
	// top of it. Additive particles only need the transmittance (fog.w).
	if (SharedData::exponentialHeightFogSettings.enabled) {
		float4 fog = ExponentialHeightFog::GetExponentialHeightFogNoVolumetric(input.positionWS, input.cameraWS, float3(1.0, 1.0, 1.0));
		color.rgb *= fog.w;
	}

	// Premultiplied mode (EmitterDefinition::BlendMode::Premultiplied) is drawn with
	// ONE / INV_SRC_ALPHA, so the colour has to arrive already multiplied by its own
	// alpha. The default additive mode ignores alpha in the blend and takes the colour
	// as it is. This is the only difference between the two compiled variants.
#ifdef GPUPARTICLES_PREMULTIPLIED
	return float4(color.rgb * color.a, color.a);
#else
	return color;
#endif
}
