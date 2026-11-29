#ifndef GPUPARTICLES_TRANSMITTANCE_SURFACE_INCLUDED
#define GPUPARTICLES_TRANSMITTANCE_SURFACE_INCLUDED

// 48B per draw, VS/PS b4. Mesh publication is the complete MeshEmitterGpu.publication.
cbuffer TransmittanceSurfaceDraw : register(b4)
{
    float4 surfaceLightTravel;   // xyz: normalized world-space light travel direction
    uint4 surfaceDraw;           // emitter index, flags (WrapU = 2 only), instance count, zero
    uint4 surfaceMeshPublication;
};
static const uint GPUParticles_SurfaceWrapU = 2u;
static const uint GPUParticles_SurfaceMaximumLayers = 32u;

// Geometry adapters output only world-space geometry and coverage. w=0 is an
// invalid corner; the GS rejects the entire input triangle, not just that corner.
struct GPUParticles_SurfaceVertex
{
    float4 positionWS : SV_POSITION;
    float3 uvCoverage : TEXCOORD0;
};
struct GPUParticles_SurfacePixel
{
    float4 position : SV_POSITION;
    float3 uvCoverage : TEXCOORD0;
    nointerpolation uint slice : SV_RenderTargetArrayIndex;
};

void GPUParticles_SetSurfaceVertex(float3 positionWS, float2 uv, float coverage, out GPUParticles_SurfaceVertex vertex)
{
    vertex = (GPUParticles_SurfaceVertex)0;
    float3 uvCoverage = float3(uv, coverage);
    // Bit test is valid both for fixed quad UVs and arbitrary asset/segment UVs.
    if (all(isfinite(positionWS)) && all((asuint(uvCoverage) & 0x7F800000u) != 0x7F800000u)) {
        vertex.positionWS = float4(positionWS, 1);
        vertex.uvCoverage = uvCoverage;
    }
}

// Existing prefix reconstruction starts interpolating Delta[k] at s=k/K.
// Deposit at the next layer boundary (or at the boundary itself when exact).
uint GPUParticles_SurfaceBin(float travelDepth, uint layers)
{
    return (uint)ceil(travelDepth * layers);
}
#endif
