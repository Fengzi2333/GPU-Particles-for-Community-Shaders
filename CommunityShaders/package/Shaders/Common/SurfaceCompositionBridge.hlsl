// Fixed output adaptation only. The native material PS and original draw own every
// decal colour evaluation, coverage test and blend; there is no lighting code here.
#if defined(VSHADER)
float4 FullscreenVS(uint vertex : SV_VertexID) : SV_Position
{
	float2 position = float2((vertex << 1) & 2, vertex & 2);
	return float4(position * float2(2, -2) + float2(-1, 1), 0, 1);
}
#else
Texture2D<float4> Source : register(t0);

float InitialiseAO(float4 position : SV_Position) : SV_Target0
{
	// Actual R16_UNORM output conversion preserves the original AO storage contract.
	return Source.Load(int3(int2(position.xy), 0)).r;
}

float ClearSourceAO(float4 position : SV_Position) : SV_Target0
{
	float3 frozen = Source.Load(int3(int2(position.xy), 0)).rgb;
	if (frozen.r != 2.0)
		discard;
	// The Mesh native-source producer has vertexAO=1; inverse AO is zero.
	return 0.0;
}

float4 RestoreSource(float4 position : SV_Position) : SV_Target0
{
	float3 frozen = Source.Load(int3(int2(position.xy), 0)).rgb;
	if (frozen.r != 2.0)
		discard;
	// RG-only write mask: preserve native-blended directional ambient Y in B.
	return float4(2.0, frozen.g, 0, 0);
}

float4 NeutraliseSource(float4 position : SV_Position) : SV_Target0
{
	float3 frozen = Source.Load(int3(int2(position.xy), 0)).rgb;
	if (frozen.r != 2.0)
		discard;
	return float4(2.0, 1.0, 0, 0);
}
#endif
