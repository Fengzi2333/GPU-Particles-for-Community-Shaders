#if defined(SKINNED)
#include "Common/Skinned.hlsli"
#endif

struct VS_INPUT
{
	float4 Position : POSITION0;
#if defined(SKINNED)
	float2 TexCoord0 : TEXCOORD0;
#if !defined(MODELSPACENORMALS)
	float4 Normal : NORMAL0;
	float4 Bitangent : BINORMAL0;
#endif
#if defined(VC)
	float4 Color : COLOR0;
#endif
	float4 BoneWeights : BLENDWEIGHT0;
	float4 BoneIndices : BLENDINDICES0;
#endif
};

struct VS_OUTPUT
{
	float3 PositionWS : POSITION0;
};

cbuffer PerGeometry : register(b2)
{
	row_major float3x4 World : packoffset(c0);
};

cbuffer VS_PerFrame : register(b12)
{
	float4 CameraPosAdjust : packoffset(c40);
};

cbuffer CaptureOriginCB : register(b5)
{
	float4 CaptureWorldEye; // w > 0.5f => use CaptureWorldEye.xyz (first-person); else CameraPosAdjust.xyz
};

VS_OUTPUT main(VS_INPUT input)
{
	VS_OUTPUT output;
	precise float4 inputPos = float4(input.Position.xyz, 1.0f);
#if defined(SKINNED)
	precise int4 actualIndices = 765.01.xxxx * input.BoneIndices.xyzw;
	float3x4 worldMatrix = Skinned::GetBoneTransformMatrix(Bones, actualIndices, CameraPosAdjust.xyz, input.BoneWeights);
	precise float3 worldPosRel = mul(inputPos, transpose(worldMatrix));
#else
	precise float3 worldPosRel = mul(World, inputPos);
#endif
	float3 originWS = CaptureWorldEye.w > 0.5f ? CaptureWorldEye.xyz : CameraPosAdjust.xyz;
	output.PositionWS = worldPosRel + originWS;
	return output;
}
