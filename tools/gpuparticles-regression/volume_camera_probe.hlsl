// Call the actual production sprite forward projection, with zero size keys so
// vertex 0 remains exactly at the particle center (no test-only camera formula).
#define main GPUParticles_ProductionSpriteMain
#include "GPUParticles/RenderVS.hlsl"
#undef main
#include "GPUParticles/VolumeCommon.hlsli"
// Generated verbatim from production VolumePS's VolumeUnproject function.
#include "volume_camera_unproject_under_test.hlsli"
RWStructuredBuffer<float4> cameraResults : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    VSOutput forward = GPUParticles_ProductionSpriteMain(0, 0);
    float3 ndc = forward.positionCS.xyz / forward.positionCS.w;
    cameraResults[0] = forward.positionCS;
    cameraResults[1] = float4(VolumeUnproject(ndc.xy, ndc.z), 1);
}
