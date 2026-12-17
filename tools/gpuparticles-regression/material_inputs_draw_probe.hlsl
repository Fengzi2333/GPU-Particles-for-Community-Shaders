// Test-only geometry, NOT a replacement material shader. RenderPS is compiled unchanged.
// The table type comes from the same production header RenderPS includes.
#include "GPUParticles/GPUParticles.hlsli"
StructuredBuffer<EmitterRenderData> renderData : register(t1);
cbuffer DrawControl : register(b0)
{
	uint faultIndex;
	uint quarterUV;
	uint2 unused;
};
struct Output
{
	float4 positionCS: SV_POSITION;
	float2 uv: TEXCOORD0;
	float4 color: COLOR0;
	float2 screenUV: TEXCOORD1;
	float3 positionWS: TEXCOORD2;
	float3 cameraWS: TEXCOORD3;
	float3 viewPos: TEXCOORD4;
	nointerpolation uint emitterIndex: TEXCOORD5;
	float3 particleCenterWS: TEXCOORD6;
	nointerpolation float3 pointLighting: TEXCOORD7;
	float4 surfaceNormalWS: TEXCOORD15;
};
Output main(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
	const float2 corners[6] = { float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1) };
	Output o = (Output)0;
	o.positionCS = float4(-1.0f + instance + corners[vertex].x, -1.0f + 2.0f * corners[vertex].y, .5f, 1);
	o.uv = quarterUV != 0 ? .25f.xx : .5f.xx;
	o.screenUV = .5f.xx;
	o.emitterIndex = faultIndex != 0 ? 0 : instance;
	o.color = renderData[o.emitterIndex].colorKeys[0];
	return o;
}
// Reflection-only entry checks the C++ mirror against the PRODUCTION HLSL struct.
cbuffer LayoutProof : register(b3) { EmitterRenderData layout; };
float4 layoutmain(uint vertex : SV_VertexID) : SV_POSITION
{
	return layout.sizeKeys[vertex % 4] + layout.colorKeys[vertex % 4] + layout.position + layout.softParams + float4(layout.slotParams) + layout.uvScale + layout.lightParams + layout.materialBaseOpacity + layout.materialEmission + layout.materialParams + float4(layout.materialTextureIndices);
}
