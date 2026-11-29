#include "Common/FrameBuffer.hlsli"
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/MeshShadowGeometry.hlsli"

cbuffer EmitterCB : register(b0) { EmitterData emitter; };
cbuffer MeshSunProjectionCB : register(b1)
{
    column_major float4x4 shadowFromWorld; // native descriptor: absolute world -> texture UV and window depth
    float4 shadowXYToClip;                // xy = scale, zw = offset (viewport and mip-relative)
    float4 shadowDepthToClip;             // x = scale, y = offset, z = native near-clamp flag
};
cbuffer MeshSunDrawCB : register(b4)
{
    uint4 meshPublication;
    uint4 meshControl;                    // x = quota * triangle count, yzw = 0
};

struct Output
{
    float4 position : SV_Position;
    float valid : SV_ClipDistance0;
};

Output main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
    Output result;
    result.position = float4(0, 0, 0, 1);
    result.valid = -1;
    float3 center, extent;
    float2 uv;
    float age;
    if (any(meshControl.yzw != 0) || !MeshShadowVertex(emitter, meshPublication, meshControl.x, vertexID, instanceID, center, extent, uv, age))
        return result;
    // Use the engine's already-bound cascade PerFrame (b12), identical to Utility.hlsl RENDER_SHADOWMAP.
    // Keep the local scaled extent out of the large-world position subtraction.
    precise float3 centerRel = center - FrameBuffer::CameraPosAdjust.xyz;
    precise float4 positionCS = mul(FrameBuffer::CameraViewProj, float4(centerRel, 1.0f))
                              + mul(FrameBuffer::CameraViewProj, float4(extent, 0.0f));
    if (!all(isfinite(positionCS)) || !(positionCS.w > 0.0f))
        return result;
    if (shadowDepthToClip.z != 0)
        positionCS.z = max(0.0f, positionCS.z); // same near-plane rule as Utility's RENDER_SHADOWMAP_CLAMPED
    result.position = positionCS;
    result.valid = 1.0f;
    return result;
}
