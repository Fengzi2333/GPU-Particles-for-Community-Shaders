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
	float viewDepth : TEXCOORD2;
	float3 positionWS : TEXCOORD3;
	float3 cameraWS : TEXCOORD4;
};

// The blend state is additive, so the pixel shader only has to shape the sprite.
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
	[branch] if (emitter.softness > 0.0) {
		float sceneDepth = SharedData::GetScreenDepth(input.screenUV);
		color *= saturate((sceneDepth - input.viewDepth) / emitter.softness);
	}

	// Optional near fade, which keeps a particle sitting right on the camera from
	// washing the screen out. 0 disables it.
	[branch] if (emitter.softenNearFade > 0.0) {
		color *= saturate(input.viewDepth / emitter.softenNearFade);
	}

	// Fog: attenuate the sprite by the exponential height fog transmittance so
	// distant particles fade into the atmosphere instead of reading as pasted on
	// top of it. Additive particles only need the transmittance (fog.w).
	if (SharedData::exponentialHeightFogSettings.enabled) {
		float4 fog = ExponentialHeightFog::GetExponentialHeightFogNoVolumetric(input.positionWS, input.cameraWS, float3(1.0, 1.0, 1.0));
		color.rgb *= fog.w;
	}
	return color;
}
