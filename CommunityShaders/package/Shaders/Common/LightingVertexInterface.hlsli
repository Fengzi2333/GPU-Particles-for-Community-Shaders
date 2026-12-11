#ifndef LIGHTING_VERTEX_INTERFACE_INCLUDED
#define LIGHTING_VERTEX_INTERFACE_INCLUDED

struct VS_OUTPUT
{
	float4 Position: SV_POSITION0;
#if (defined(PROJECTED_UV) && !defined(SKINNED)) || defined(LANDSCAPE)
	float4
#else
	float2
#endif  // (defined (PROJECTED_UV) && !defined(SKINNED)) || defined(LANDSCAPE)
		TexCoord0: TEXCOORD0;

#if defined(WORLD_MAP)
	float3 InputPosition: TEXCOORD4;
#endif

#if defined(SKINNED) || !defined(MODELSPACENORMALS)
	float3 TBN0: TEXCOORD1;
	float3 TBN1: TEXCOORD2;
	float3 TBN2: TEXCOORD3;
#endif  // defined(SKINNED) || !defined(MODELSPACENORMALS)
#if defined(EYE)
	float3 EyeNormal: TEXCOORD6;
#elif defined(LANDSCAPE)
	float4 LandBlendWeights1: TEXCOORD6;
	float4 LandBlendWeights2: TEXCOORD7;
#elif defined(PROJECTED_UV) && !defined(SKINNED)
	float3 TexProj: TEXCOORD7;
#endif  // EYE

	float4 WorldPosition: POSITION1;
	float4 PreviousWorldPosition: POSITION2;
	float4 Color: COLOR0;
	float4 FogParam: COLOR1;

	float3 ModelPosition: TEXCOORD12;
#if defined(GPUPARTICLES_MESH_SURFACE)
	nointerpolation uint3 MeshParticleIdentity: TEXCOORD13; // x: slot, y: emitterIndex, z: receivePolicy
	nointerpolation uint MeshMaterialIndex: TEXCOORD14;
	nointerpolation uint2 MeshFlags: TEXCOORD15; // x valid Mesh=1, y negative determinant=1
	float3 MeshLinearTint: COLOR2; // particle/lifecycle linear RGB only; asset vertex RGBA stays in COLOR0
#endif
};

typedef VS_OUTPUT PS_INPUT;
#endif
