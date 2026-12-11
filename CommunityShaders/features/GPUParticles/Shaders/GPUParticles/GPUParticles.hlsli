#ifndef __GPUPARTICLES_HLSLI__
#define __GPUPARTICLES_HLSLI__

#include "Common/Random.hlsli"

// Shared GPU particle layout for the GPUParticles feature.
//
// ParticleData lives in a structured buffer: SimulateCS.hlsl writes it through a
// RWStructuredBuffer and RenderVS.hlsl reads it back through a StructuredBuffer.
// EmitterData is uploaded once per emitter into a constant buffer and is shared
// by every particle of that emitter.
//
// IMPORTANT: both structs are mirrored 1:1 by the C++ structs declared in
// src/Features/GPUParticles.h. Keep field order and types in sync - the
// STATIC_ASSERT_ALIGNAS_16 checks on the C++ side only verify the total size.

struct ParticleData
{
	float3 position;     // absolute world space; consumers subtract PerFrameData::cameraPosAdjust
	float life;          // seconds elapsed since spawn
	float3 velocity;     // world space velocity, units per second
	float maxLife;       // total lifetime in seconds (0 = slot never simulated)
	float size;          // per particle size multiplier, randomised at spawn
	float3 color;        // per particle brightness multiplier, randomised at spawn
	uint emitterIndex;   // emitter index; a single emitter for now, kept for later
	float3 padding;      // keeps the struct at 64 bytes
};

// The per emitter data the RENDER path needs.
//
// Why a second struct: EmitterData is a constant buffer, and the constant buffer
// packing rules give a float3 sixteen bytes while a structured buffer gives it
// twelve. The same field list therefore has two different layouts, and a single
// declaration cannot serve both. This one is written for a structured buffer and
// every member is a float4 or a uint4, so it happens to have the same layout as a
// constant buffer would give it - which is what lets the render path read the
// emitters out of one buffer and index them by the particle's emitterIndex.
//
// The render path needs it because several emitters are now drawn in ONE call:
// the vertex shader no longer has a per emitter constant buffer to read, so it
// looks the emitter's curves up here, and the pixel shader looks the sprite's
// texture slice and the soft particle distances up here.
//
// Mirrored by GPUParticles::EmitterRenderData in src/Features/GPUParticles.h.
struct EmitterRenderData
{
	float4 sizeKeys[4];   // four point size curve, same stops as EmitterData::sizeKeys
	float4 colorKeys[4];  // four point RGBA tint curve
	float4 position;      // emission origin in world space; the projection probe reads it
	float4 softParams;    // x = softness (depth fade distance), y = softenNearFade
	uint4 slotParams;     // x = sprite index in the texture array (the slice the shader samples), y = emitter index, z = pool slot base, w = quota
	float4 uvScale;       // x, y = the sprite's size relative to the texture array slice
	// The lighting. x = the lit amount (0 = the sprite is self lit, 1 = the scene's
	// lighting decides its colour), y = the shadow strength (0 = the shadow map is
	// not read at all), z/w reserved. Emission is resolved in materialEmission.
	float4 lightParams;
	float4 materialBaseOpacity;   // offset 208: linear RGB, opacity
	float4 materialEmission;      // offset 224: linear RGB, strength
	float4 materialParams;        // offset 240: reference tau, numeric source flags (bits 0..5), additivity [0..1], reserved
	uint4 materialTextureIndices; // offset 256: base, opacity, optical depth, emission; stride 272
};

struct EmitterData
{
	float3 position;     // emission origin, absolute world space; consumers subtract PerFrameData::cameraPosAdjust
	float radius;        // spawn sphere radius
	float3 direction;    // main emission direction, world space
	float spread;        // 0 = all particles follow direction, 1 = full hemisphere
	float3 gravity;      // constant world space acceleration
	float spawnRate;     // particles per second, time mode emission rate (see EmitCS.hlsl)
	float lifeMin;       // minimum lifetime in seconds
	float lifeMax;       // maximum lifetime in seconds
	float softness;      // depth fade distance in world units, 0 = hard edge
	float softenNearFade; // fade out anything nearer than this, 0 = disabled
	// Four point curves, sampled at t = 0, 1/3, 2/3 and 1. .x of each size key is
	// the size curve stop; sizeKeys[0].y is the effective birth size jitter range in
	// [0.0, 0.99] (0 = disabled / fixed 1.0, 0.25 = default 0.75..1.25). The float4
	// keeps every key on its own 16 byte constant buffer row for shader indexing.
	float4 sizeKeys[4];
	float4 colorKeys[4];
	float2 speedMinMax;  // initial speed range, x = min, y = max
	uint maxParticles;   // per emitter quota: pool slots this emitter owns
	uint textureIndex;   // particle texture slot, 0xFFFFFFFF = procedural sprite
	// Appended for the emission and pool rework, see
	// docs/particle-emission-pool.md section 3.1. Field for field identical to
	// EmitterData in src/Features/GPUParticles.h, which asserts these offsets.
	float3 prevPosition;     // previous frame's emission origin, world space
	float spawnRateDistance; // distance mode: particles per world unit travelled
	uint slotBase;           // first pool slot this emitter owns (hard partition)
	uint maxSpawnPerFrame;   // hard cap on the particles spawned in a single frame
	uint spawnCount;         // particles EmitCS.hlsl should spawn this frame
	uint emitterIndex;       // index into the per emitter freelist heads
	// Data driven shape block. Mirrors GPUParticles.h:ShapeDefinition field for field;
	// EmitCS.hlsl derives the local frame from direction and samples the volume or the
	// surface according to shapeMode. Nothing here is per emitter kind: the same fields
	// describe every shape, and pointCloud entries arrive through EmitCS.hlsl's t0.
	float3 halfExtents;      // Box half extents in the emitter's local frame
	float shapeHeight;       // Cone / Cylinder height along +Z
	float3 shapeScale;       // local scale applied to point cloud entries
	float shapeJitter;       // volume jitter radius around point cloud entries
	uint shapeType;          // 0 Sphere, 1 Box, 2 Cone, 3 Cylinder, 4 PointCloud, 5 Mesh
	uint shapeMode;          // bit0 Volume, bit1 Surface, bit2 Sequential
	float surfaceBias;       // surface probability when both mode bits are set
	uint pointCount;         // point cloud entries; 0 falls back to a sphere
	// Render group bookkeeping. x is the first entry this emitter owns inside its
	// render group's sorted list; the sort passes offset their array accesses with
	// it, which is what lets several emitters share one histogram and one set of
	// per bin counters - and therefore lets the whole group be sorted as one list.
	uint4 groupParams;
};

// Four point, evenly spaced linear curve: keys[i] is the value at t = i / 3.
// Both the size and the colour curve run through this one function, and the C++
// side only parses the keys, so the two sides cannot disagree about how the
// curve is interpolated.
float4 GPUParticles_SampleCurve4(float4 keys[4], float t)
{
	t = saturate(t) * 3.0;
	float segment = min(floor(t), 2.0);
	int index = (int)segment;
	return lerp(keys[index], keys[index + 1], t - segment);
}

// Returns a uniform float in [0, 1) and advances the caller's random state.
// Random::pcg yields 32 random bits; keeping the top 24 leaves the value exactly
// representable in a float mantissa.
float GPUParticles_Rand(inout uint state)
{
	return float(Random::pcg(state) >> 8u) * (1.0 / 16777216.0);
}

// Random point inside the unit sphere. Scaling a random direction by the cube
// root of a uniform radius spreads points evenly through the volume instead of
// clustering them around the centre.
float3 GPUParticles_RandomPointInSphere(inout uint state)
{
	float z = GPUParticles_Rand(state) * 2.0 - 1.0;
	float angle = GPUParticles_Rand(state) * 6.28318530718;
	float r = sqrt(max(1.0 - z * z, 0.0));
	float3 direction = float3(r * cos(angle), r * sin(angle), z);
	return direction * pow(GPUParticles_Rand(state), 1.0 / 3.0);
}

// Random unit vector inside a cone around axis. spread 0 keeps every particle on
// the axis, spread 1 opens the cone up to a full hemisphere.
float3 GPUParticles_RandomConeDirection(inout uint state, float3 axis, float spread)
{
	float3 n = normalize(axis);
	// Any reference axis that is not parallel to n works as a basis seed.
	float3 reference = abs(n.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
	float3 tangent = normalize(cross(reference, n));
	float3 bitangent = cross(n, tangent);

	// Sampling cos(theta) uniformly between the cone limit and 1 distributes the
	// result evenly over the solid angle rather than over the angle itself.
	float cosLimit = lerp(1.0, 0.0, saturate(spread));
	float cosTheta = 1.0 - GPUParticles_Rand(state) * (1.0 - cosLimit);
	float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
	float phi = GPUParticles_Rand(state) * 6.28318530718;

	return normalize(n * cosTheta + (tangent * cos(phi) + bitangent * sin(phi)) * sinTheta);
}

#endif  // __GPUPARTICLES_HLSLI__
