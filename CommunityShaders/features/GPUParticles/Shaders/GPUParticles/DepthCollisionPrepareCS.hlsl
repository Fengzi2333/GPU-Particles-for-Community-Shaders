Texture2D<float> SrcSceneDepth : register(t0);
RWTexture2D<float> DstLinearDepth : register(u0);

cbuffer DepthPrepareCB : register(b0)
{
	float4 CameraData;            // SharedData::CameraData (x, y, z, w) -> linearZ = w / (-depth * z + x)
	float4 ViewportAndScale;      // x = vpTopLeftX, y = vpTopLeftY, z = vpWidth, w = vpHeight
	uint4 OutputSizeAndSrcSize;   // x = outW, y = outH, z = srcW, w = srcH
};

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	if (dispatchThreadID.x >= OutputSizeAndSrcSize.x || dispatchThreadID.y >= OutputSizeAndSrcSize.y)
		return;

	const float2 uv = (float2(dispatchThreadID.xy) + 0.5f) / float2(OutputSizeAndSrcSize.xy);
	const float2 srcF = ViewportAndScale.xy + uv * ViewportAndScale.zw;
	const int2 maxCoord = max(int2(OutputSizeAndSrcSize.zw) - int2(1, 1), int2(0, 0));
	const int2 srcPx = clamp(int2(floor(srcF)), int2(0, 0), maxCoord);

	const float rawDepth = SrcSceneDepth.Load(int3(srcPx, 0));
	const float denom = max(-rawDepth * CameraData.z + CameraData.x, 1e-5f);
	DstLinearDepth[dispatchThreadID.xy] = CameraData.w / denom;
}
