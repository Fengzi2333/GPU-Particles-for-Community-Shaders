#include "Common/SharedData.hlsli"

// Compile both valid orders of the common-header consumers.
#ifndef CLUSTER_PROBE_SURFACE
#include "LightLimitFix/LightLimitFix.hlsli"
#else
#include "Common/SurfaceMetallicRoughness.hlsli"
#define GPUPARTICLES_POINT_SURFACE
#define GPUPARTICLES_POINT_CONTEXT , SurfaceMetallicRoughness::Material material, float3 normalWS, float3 viewWS
#define GPUPARTICLES_POINT_ARGUMENTS , material, normalWS, viewWS
#endif
#include "GPUParticles/PointLighting.hlsli"
#ifdef CLUSTER_PROBE_SURFACE
#include "LightLimitFix/LightLimitFix.hlsli"
#define PROBE_DIFFUSE(value) (value).diffuse
#else
#define PROBE_DIFFUSE(value) (value)
#endif

// Cluster does not read the draw publication; Prepare is outside this probe.
static const uint4 MeshSurfaceSourcePublication = 0;
#include "GPUParticles/MeshNativeReceiver.hlsli"

struct ProbeCase { float4 raster; float4 world; };
struct ProbeResult { uint4 indices; uint4 native; float4 gather; float4 admitted; };
StructuredBuffer<ProbeCase> ProbeCases : register(t0);
RWStructuredBuffer<ProbeResult> ProbeResults : register(u0);

[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    ProbeCase sample = ProbeCases[id.x];
    float3 world = sample.world.xyz;
    ProbeResult result = (ProbeResult)0;
    uint rasterIndex = 0xdecafbad, pointIndex, nativeIndex;
    bool rasterOK = LightLimitFix::GetClusterIndex(sample.raster.xy, sample.raster.z, rasterIndex);
    bool pointOK = GPUParticles_PointCluster(world, pointIndex);
    bool nativeOK = MeshNativeReceiver::Cluster(world, 96, nativeIndex);
    result.indices = uint4(rasterOK, rasterIndex, pointOK, pointIndex);
    result.native.xy = uint2(nativeOK, nativeIndex);
#ifdef CLUSTER_PROBE_SURFACE
    SurfaceMetallicRoughness::Material material = SurfaceMetallicRoughness::CreateMaterial(1, 0, .5, 1, .04);
    float3 normalWS = float3(0,0,1), viewWS = normalWS;
#endif
    result.gather.xyz = PROBE_DIFFUSE(GPUParticles_GatherPointLighting(world GPUPARTICLES_POINT_ARGUMENTS));
    // Independent of grid/list and traversal: red, green, blue identify the
    // three admitted lamps. The blue lamp is outside the producer's cluster list.
    [unroll] for (uint i = 0; i < 3; ++i)
        result.admitted.xyz += PROBE_DIFFUSE(GPUParticles_PointLight(i, world, 0 GPUPARTICLES_POINT_ARGUMENTS));
    ProbeResults[id.x] = result;
}
