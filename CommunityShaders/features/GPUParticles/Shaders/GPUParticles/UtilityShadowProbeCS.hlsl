// Diagnostic only. b2 is the reflected Utility PerGeometry contract; b12 is
// the actual draw's PerFrame buffer. Never bound by a shipping particle PS.
#include "Common/FrameBuffer.hlsli"
cbuffer PerGeometry : register(b2)
{
    float4 AlphaTestRef : packoffset(c2);
    float4x3 ShadowMapProj[3] : packoffset(c16);
};
cbuffer Probe : register(b0)
{
    float4 Anchor;
    column_major float4x4 DescriptorTransform;
    uint4 Available;
};
Texture2DArray<float> MainDepth : register(t0);
Texture2DArray<float> EsramDepth : register(t1);
Texture2D<float2> Moments : register(t2);
SamplerState LinearClamp : register(s0);
RWStructuredBuffer<float4> Result : register(u0);
float ReadMain(float2 uv) { return MainDepth.SampleLevel(LinearClamp, float3(uv, 0), 0); }
float ReadEsram(float2 uv) { return EsramDepth.SampleLevel(LinearClamp, float3(uv, 0), 0); }
[numthreads(1,1,1)]
void main()
{
    float3 official = mul(transpose(ShadowMapProj[0]), float4(Anchor.xyz - FrameBuffer::CameraPosAdjust.xyz, 1));
    float3 vsm = mul(DescriptorTransform, float4(Anchor.xyz, 1)).xyz;
    Result[0] = float4(official, 1);
    Result[1] = float4(vsm, 1);
    Result[2] = float4(official - vsm, AlphaTestRef.y);
    Result[3] = float4(FrameBuffer::CameraPosAdjust.xyz, 1);
    Result[4] = Available.x ? float4(ReadMain(official.xy), ReadMain(vsm.xy), 0, 1) : float4(0,0,0,0);
    Result[5] = Available.y ? float4(ReadEsram(official.xy), ReadEsram(vsm.xy), 0, 1) : float4(0,0,0,0);
    float2 mo = Available.z ? Moments.SampleLevel(LinearClamp, official.xy, 1) : 0;
    float2 mv = Available.z ? Moments.SampleLevel(LinearClamp, vsm.xy, 1) : 0;
    Result[6] = float4(mo, mo.y-mo.x*mo.x, Available.z);
    Result[7] = float4(mv, mv.y-mv.x*mv.x, Available.z);
    Result[8] = float4(ShadowMapProj[0][0], 1);
    Result[9] = float4(ShadowMapProj[0][1], 1);
    Result[10] = float4(ShadowMapProj[0][2], 1);
    Result[11] = float4(ShadowMapProj[0][3], 1);
}
