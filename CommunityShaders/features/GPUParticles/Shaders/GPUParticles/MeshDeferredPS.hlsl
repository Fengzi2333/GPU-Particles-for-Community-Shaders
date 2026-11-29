// Source adapter only: native Lighting owns the sole light loop and eight MRTs.
#define GPUPARTICLES_MESH_SURFACE 1
#ifndef PSHADER
#define PSHADER 1
#endif
#ifndef DEFERRED
#define DEFERRED 1
#endif
#ifndef TRUE_PBR
#define TRUE_PBR 1
#endif
#include "Lighting.hlsl"
