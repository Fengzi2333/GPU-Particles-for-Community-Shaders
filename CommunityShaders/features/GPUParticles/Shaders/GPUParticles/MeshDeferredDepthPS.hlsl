// Same source/material coverage as the native eight-MRT color pass; no lighting.
// GPUPARTICLES_MESH_DEPTH_COVERAGE optionally emits uint 1 for an R8_UINT mask.
#define GPUPARTICLES_MESH_DEPTH 1
#include "GPUParticles/MeshDeferredPS.hlsl"
