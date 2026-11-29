Texture2D<float4> motionTexture : register(t0);

float4 main(float4 position : SV_POSITION) : SV_TARGET
{
	const float2 mv = motionTexture.Load(int3(int2(position.xy), 0)).xy;
	const float2 scaled = mv * 50.0f;
	const float mag = saturate(length(scaled));
	const float3 dirColor = float3(
		saturate(scaled.x) + saturate(-scaled.y) * 0.5f,
		saturate(scaled.y) + saturate(-scaled.x) * 0.5f,
		saturate(-scaled.x) + saturate(-scaled.y) * 0.5f);
	return float4(lerp(float3(0.05f, 0.05f, 0.08f), dirColor, mag), lerp(0.65f, 0.95f, mag));
}
