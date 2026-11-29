// Off surfaces deliberately ignore scene depth. Coverage is separate: the far clear
// value is also a valid covered surface. No sampling, reconstruction or scene min.
#if defined(VSHADER)
float4 main(uint vertexID : SV_VertexID) : SV_Position
{
	// Standard fullscreen triangle, as in CS Menu/BackgroundBlurComposite VS_Main.
	float2 corner = float2((vertexID << 1) & 2, vertexID & 2);
	return float4(corner.x * 2.0f - 1.0f, 1.0f - corner.y * 2.0f, 0.0f, 1.0f);
}
#elif defined(PSHADER)
Texture2D<float> OffDepth : register(t0);
Texture2D<uint> OffCoverage : register(t1);

float main(float4 position : SV_Position) : SV_Depth
{
	// SV_Position is the actual destination texture pixel, including DR viewport
	// origin. UVs relative to the viewport would incorrectly stretch/offset this.
	int2 pixel = int2(position.xy);
	if (OffCoverage.Load(int3(pixel, 0)) != 1u)
		discard;
	return OffDepth.Load(int3(pixel, 0));
}
#endif
