#include "GPUParticles/GPUParticles.hlsli"

// Emission pass, step 1 of docs/particle-emission-pool.md section 10. It runs
// before SimulateCS.hlsl every frame and does three things:
//
//   1. turns the per frame spawn count the CPU published into particles, spread
//      along the path the emitter travelled during this frame (section 5.3),
//   2. takes a free pool slot for each of them off that emitter's freelist,
//   3. leaves the spawn position in absolute world space (section 4.2); the
//      camera relative conversion happens in the consumers, so the simulation
//      never mixes two different camera reference frames.
//
// A slot this pass fills is alive, so the simulation advances it in the same frame;
// a slot the simulation frees only becomes available again on the next frame, so
// neither pass can ever see a slot in a half written state.

RWStructuredBuffer<ParticleData> particles : register(u0);
// Free slots of every emitter, partitioned exactly like the slot ranges: emitter i
// owns [slotBase_i, slotBase_i + quota_i) and the entries hold local indices, so the
// pool slot is emitter.slotBase + entry.
RWStructuredBuffer<uint> deadList : register(u1);
// One stack pointer per emitter into deadList. deadCounts[i] counts the free entries
// in emitter i's region, so it starts at that emitter's quota.
RWStructuredBuffer<uint> deadCounts : register(u2);

// Point cloud of the emitter being emitted, bound per emitter at t0 by
// GPUParticles::Draw(). Null for the analytic shapes, which never index it. The entry
// count is EmitterData::pointCount, so this one binding serves every cloud without a
// cloud index or a shared table.
StructuredBuffer<float3> GPUParticles_PointCloud : register(t0);

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Padding0;
	// Mirrors GPUParticles.h:PerFrameData; this pass reads only the timing fields,
	// but the block must stay byte for byte identical to that struct and to the
	// copies in SimulateCS.hlsl / RenderVS.hlsl / CullCS.hlsl.
	float4 GPUParticles_CameraPosAdjust;
	// The projection probe's injected position (docs/particle-emission-pool.md section 17):
	// declared only to keep the block identical to PerFrameData, read only by RenderVS.hlsl.
	float4 GPUParticles_DebugParticlePos;
	// The matrices RenderVS.hlsl projects with, copied verbatim out of the engine's per frame
	// buffer by GPUParticles::Draw() (docs/issues/camera-space-saga.md section 39.11). Declared
	// here for the same reason as the field above: the four shaders that mirror this block must
	// agree byte for byte. This pass reads none of them.
	row_major float4x4 GPUParticles_CameraView;
	row_major float4x4 GPUParticles_CameraProj;
	row_major float4x4 GPUParticles_CameraViewProj;
	row_major float4x4 GPUParticles_CameraViewInverse;
};

// Returned by GPUParticles_AcquireSlot() when the emitter already holds its whole
// quota. Not a valid slot index, so it cannot be confused with a real one.
#define GPUPARTICLES_NO_SLOT 0xFFFFFFFFu

// Pops the top free slot of this emitter's freelist and returns it as a pool slot
// index, or GPUPARTICLES_NO_SLOT when the quota is full, in which case the caller
// drops that particle rather than overwriting a live one (section 6.3).
uint GPUParticles_AcquireSlot()
{
	// The decrement is the pop: the value handed back is the count before it, so 0
	// means there was nothing to take and the decrement has to be undone.
	// InterlockedAdd cannot fail, so the rollback is what keeps two threads that race
	// on the last entry from both inventing a slot. previous is initialised because
	// FXC otherwise flags the out parameter it receives as potentially uninitialised.
	uint previous = 0u;
	InterlockedAdd(deadCounts[emitter.emitterIndex], 0xFFFFFFFFu, previous);
	if (previous == 0) {
		InterlockedAdd(deadCounts[emitter.emitterIndex], 1u);
		return GPUPARTICLES_NO_SLOT;
	}

	return emitter.slotBase + deadList[emitter.slotBase + previous - 1];
}

// Shape kind ids, mirroring GPUParticles::ShapeType.
#define GPUPARTICLES_SHAPE_SPHERE 0u
#define GPUPARTICLES_SHAPE_BOX 1u
#define GPUPARTICLES_SHAPE_CONE 2u
#define GPUPARTICLES_SHAPE_CYLINDER 3u
#define GPUPARTICLES_SHAPE_POINT_CLOUD 4u
#define GPUPARTICLES_SHAPE_MESH 5u

// Shape mode bits, mirroring GPUParticles::kShapeMode*.
#define GPUPARTICLES_SHAPE_VOLUME 1u
#define GPUPARTICLES_SHAPE_SURFACE 2u
#define GPUPARTICLES_SHAPE_SEQUENTIAL 4u

// The emitter's local frame: +Z is direction, so Box, Cone, Cylinder and PointCloud all
// share one orientation convention, and an attachment that rotates direction rotates the
// whole emission volume with it. Sphere ignores the frame.
struct GPUParticles_ShapeFrame
{
	float3 axis;
	float3 tangent;
	float3 bitangent;
};

GPUParticles_ShapeFrame GPUParticles_GetShapeFrame()
{
	GPUParticles_ShapeFrame frame;
	frame.axis = float3(0.0, 0.0, 1.0);
	frame.tangent = float3(1.0, 0.0, 0.0);
	frame.bitangent = float3(0.0, 1.0, 0.0);

	float3 axis = emitter.direction;
	const float lengthSquared = dot(axis, axis);
	axis = lengthSquared > 1e-12 ? axis * rsqrt(lengthSquared) : float3(0.0, 0.0, 1.0);
	frame.axis = axis;

	// The default direction is +Z, and in that case the basis has to be the identity:
	// HalfExtents is authored in world axes for an unauthored Direction. Any other axis
	// is free to rotate the two lateral axes as long as the frame stays right handed.
	if (abs(axis.z) > 0.999) {
		frame.tangent = float3(1.0, 0.0, 0.0);
		frame.bitangent = axis.z > 0.0 ? float3(0.0, 1.0, 0.0) : float3(0.0, -1.0, 0.0);
	} else {
		frame.tangent = normalize(cross(float3(0.0, 0.0, 1.0), axis));
		frame.bitangent = cross(axis, frame.tangent);
	}

	return frame;
}

float3 GPUParticles_ToWorldOffset(float3 a_local)
{
	const GPUParticles_ShapeFrame frame = GPUParticles_GetShapeFrame();
	return frame.tangent * a_local.x + frame.bitangent * a_local.y + frame.axis * a_local.z;
}

// --- Sphere -------------------------------------------------------------------------
float3 GPUParticles_SampleSphereVolume(uint seed)
{
	return GPUParticles_RandomPointInSphere(seed) * emitter.radius;
}

float3 GPUParticles_SampleSphereSurface(uint seed)
{
	const float3 offset = GPUParticles_RandomPointInSphere(seed);
	const float lengthSquared = dot(offset, offset);
	return (lengthSquared > 1e-12 ? offset * rsqrt(lengthSquared) : float3(0.0, 0.0, 1.0)) * emitter.radius;
}

// --- Box ----------------------------------------------------------------------------
float3 GPUParticles_SampleBoxVolume(uint seed)
{
	const float3 local = (float3(GPUParticles_Rand(seed), GPUParticles_Rand(seed), GPUParticles_Rand(seed)) * 2.0 - 1.0) * emitter.halfExtents;
	return GPUParticles_ToWorldOffset(local);
}

float3 GPUParticles_SampleBoxSurface(uint seed)
{
	const float3 extents = max(emitter.halfExtents, float3(1e-5, 1e-5, 1e-5));
	float3 local = (float3(GPUParticles_Rand(seed), GPUParticles_Rand(seed), GPUParticles_Rand(seed)) * 2.0 - 1.0) * extents;

	// Pick a face by its area, not uniformly: a long thin box would otherwise put most
	// of its samples on the small end caps. The three face pairs contribute
	// 2 * y*z, 2 * x*z and 2 * x*y respectively.
	const float areaX = extents.y * extents.z;
	const float areaY = extents.x * extents.z;
	const float areaZ = extents.x * extents.y;
	const float pick = GPUParticles_Rand(seed) * (2.0 * (areaX + areaY + areaZ));

	if (pick < areaX)
		local.x = -extents.x;
	else if (pick < 2.0 * areaX)
		local.x = extents.x;
	else if (pick < 2.0 * areaX + areaY)
		local.y = -extents.y;
	else if (pick < 2.0 * areaX + 2.0 * areaY)
		local.y = extents.y;
	else if (pick < 2.0 * areaX + 2.0 * areaY + areaZ)
		local.z = -extents.z;
	else
		local.z = extents.z;

	return GPUParticles_ToWorldOffset(local);
}

// --- Cone ---------------------------------------------------------------------------
// Base at the emitter origin, apex at +Z * height, base radius = radius.
float3 GPUParticles_SampleConeVolume(uint seed)
{
	const float height = max(emitter.shapeHeight, 1e-5);
	// Volume density grows with the square of the height, so h = H * cbrt(u) is uniform.
	const float h = height * pow(GPUParticles_Rand(seed), 1.0 / 3.0);
	const float radiusAtHeight = emitter.radius * (h / height);
	const float r = radiusAtHeight * sqrt(GPUParticles_Rand(seed));
	const float phi = GPUParticles_Rand(seed) * 6.28318530718;
	return GPUParticles_ToWorldOffset(float3(r * cos(phi), r * sin(phi), h));
}

float3 GPUParticles_SampleConeSurface(uint seed)
{
	const float height = max(emitter.shapeHeight, 1e-5);
	// Lateral surface area grows with the square of the height, so h = H * sqrt(u).
	const float h = height * sqrt(GPUParticles_Rand(seed));
	const float radiusAtHeight = emitter.radius * (h / height);
	const float phi = GPUParticles_Rand(seed) * 6.28318530718;
	return GPUParticles_ToWorldOffset(float3(radiusAtHeight * cos(phi), radiusAtHeight * sin(phi), h));
}

// --- Cylinder -----------------------------------------------------------------------
float3 GPUParticles_SampleCylinderVolume(uint seed)
{
	const float h = emitter.shapeHeight * GPUParticles_Rand(seed);
	const float r = emitter.radius * sqrt(GPUParticles_Rand(seed));
	const float phi = GPUParticles_Rand(seed) * 6.28318530718;
	return GPUParticles_ToWorldOffset(float3(r * cos(phi), r * sin(phi), h));
}

float3 GPUParticles_SampleCylinderSurface(uint seed)
{
	const float radius = max(emitter.radius, 1e-5);
	const float height = max(emitter.shapeHeight, 1e-5);
	const float lateralArea = 6.28318530718 * radius * height;
	const float capArea = 3.14159265359 * radius * radius;

	// Pick lateral or one of the two caps by area, so the density is uniform per unit
	// area rather than per region.
	const float pick = GPUParticles_Rand(seed) * (lateralArea + 2.0 * capArea);
	if (pick < lateralArea) {
		const float h = height * GPUParticles_Rand(seed);
		const float phi = GPUParticles_Rand(seed) * 6.28318530718;
		return GPUParticles_ToWorldOffset(float3(radius * cos(phi), radius * sin(phi), h));
	}

	const float capRadius = radius * sqrt(GPUParticles_Rand(seed));
	const float phi = GPUParticles_Rand(seed) * 6.28318530718;
	const float h = pick < lateralArea + capArea ? 0.0 : height;
	return GPUParticles_ToWorldOffset(float3(capRadius * cos(phi), capRadius * sin(phi), h));
}

// --- Point cloud --------------------------------------------------------------------
float3 GPUParticles_SamplePointCloud(uint seed, uint spawnIndex, bool a_surface)
{
	// A missing / empty cloud falls back to the analytic sphere rather than spawning at
	// the origin, which would collapse the whole emitter onto one point.
	if (emitter.pointCount == 0u)
		return GPUParticles_SampleSphereVolume(seed);

	uint index = 0u;
	if ((emitter.shapeMode & GPUPARTICLES_SHAPE_SEQUENTIAL) != 0u)
		index = spawnIndex % emitter.pointCount;
	else
		index = min((uint)(GPUParticles_Rand(seed) * emitter.pointCount), emitter.pointCount - 1u);

	float3 local = GPUParticles_PointCloud[index] * emitter.shapeScale;
	// Surface: exactly on the authored point. Volume: a jitter sphere around it, which is
	// what turns a dot pattern into a cloud with thickness.
	if (!a_surface)
		local += GPUParticles_RandomPointInSphere(seed) * emitter.shapeJitter;

	return GPUParticles_ToWorldOffset(local);
}

// --- Dispatch -----------------------------------------------------------------------
float3 GPUParticles_SampleShapeVolume(uint shapeType, uint seed, uint spawnIndex)
{
	switch (shapeType) {
	case GPUPARTICLES_SHAPE_BOX:
		return GPUParticles_SampleBoxVolume(seed);
	case GPUPARTICLES_SHAPE_CONE:
		return GPUParticles_SampleConeVolume(seed);
	case GPUPARTICLES_SHAPE_CYLINDER:
		return GPUParticles_SampleCylinderVolume(seed);
	case GPUPARTICLES_SHAPE_POINT_CLOUD:
		return GPUParticles_SamplePointCloud(seed, spawnIndex, false);
	default:
		return GPUParticles_SampleSphereVolume(seed);
	}
}

float3 GPUParticles_SampleShapeSurface(uint shapeType, uint seed, uint spawnIndex)
{
	switch (shapeType) {
	case GPUPARTICLES_SHAPE_BOX:
		return GPUParticles_SampleBoxSurface(seed);
	case GPUPARTICLES_SHAPE_CONE:
		return GPUParticles_SampleConeSurface(seed);
	case GPUPARTICLES_SHAPE_CYLINDER:
		return GPUParticles_SampleCylinderSurface(seed);
	case GPUPARTICLES_SHAPE_POINT_CLOUD:
		return GPUParticles_SamplePointCloud(seed, spawnIndex, true);
	default:
		return GPUParticles_SampleSphereSurface(seed);
	}
}

// The one shape entry point the emission code calls. shapeMode is a mask, so content can
// ask for a volume, a surface, or both; when both bits are set each particle picks one
// with surfaceBias. The choice consumes a separate seed so it cannot correlate with the
// first random number the sampler itself uses.
float3 GPUParticles_SampleShape(uint seed, uint spawnIndex)
{
	const uint mode = emitter.shapeMode;
	const uint both = GPUPARTICLES_SHAPE_VOLUME | GPUPARTICLES_SHAPE_SURFACE;
	uint selectionSeed = seed ^ 0x9E3779B9u;
	const bool surface = (mode & both) == both ?
	                         (GPUParticles_Rand(selectionSeed) < emitter.surfaceBias) :
	                         ((mode & GPUPARTICLES_SHAPE_SURFACE) != 0u);

	return surface ? GPUParticles_SampleShapeSurface(emitter.shapeType, seed, spawnIndex) :
	                 GPUParticles_SampleShapeVolume(emitter.shapeType, seed, spawnIndex);
}

// Builds one freshly spawned particle at the given world space origin.
ParticleData GPUParticles_Spawn(uint seed, float3 worldOrigin, uint spawnIndex)
{
	ParticleData particle;

	// Shape offset is in world space too, so the particle keeps absolute world coordinates
	// all the way through the pipeline.
	particle.position = worldOrigin + GPUParticles_SampleShape(seed, spawnIndex);
	particle.velocity = GPUParticles_RandomConeDirection(seed, emitter.direction, emitter.spread) * lerp(emitter.speedMinMax.x, emitter.speedMinMax.y, GPUParticles_Rand(seed));

	particle.maxLife = lerp(emitter.lifeMin, emitter.lifeMax, GPUParticles_Rand(seed));
	// Staggering the first life value spreads the deaths out instead of retiring a
	// whole batch of particles at once.
	particle.life = particle.maxLife * GPUParticles_Rand(seed) * 0.05;

	// Per particle variation on top of the emitter level birth/death curves.
	particle.size = lerp(0.75, 1.25, GPUParticles_Rand(seed));
	float brightness = lerp(0.85, 1.15, GPUParticles_Rand(seed));
	particle.color = float3(brightness, brightness, brightness);

	particle.emitterIndex = emitter.emitterIndex;
	particle.padding = 0.0;

	return particle;
}

[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	// Thread j spawns particle j of this frame. The dispatch is sized from
	// emitter.spawnCount, so this guard only trims the last group.
	uint spawnIndex = dispatchThreadID.x;
	if (spawnIndex >= emitter.spawnCount)
		return;

	// Fraction of the frame this particle is born at. Spreading the spawns across the
	// frame instead of stacking them on one instant is what keeps a fast moving
	// emitter from leaving a string of identical points behind (section 5.3).
	float t = (spawnIndex + 0.5) / max(emitter.spawnCount, 1u);

	uint slotIndex = GPUParticles_AcquireSlot();
	if (slotIndex == GPUPARTICLES_NO_SLOT)
		return;

	// Depends on the slot, the frame and the spawn index, so a recycled slot still
	// gets fresh random values every time while staying deterministic.
	uint seed = slotIndex * 1973u + GPUParticles_FrameIndex * 9277u + spawnIndex * 6151u + 26699u;

	// Interpolated in world space: the camera relative origin moves every frame the
	// camera does, so interpolating there would drag the particles along with the
	// view instead of following the emitter (section 4.2).
	ParticleData particle = GPUParticles_Spawn(seed, lerp(emitter.prevPosition, emitter.position, t), spawnIndex);

	// A particle born at the end of the frame has experienced almost none of it, so
	// its life starts behind the ones born at the start and catches up during this
	// frame's SimulateCS.hlsl step (section 5.3).
	particle.life -= (1.0 - t) * GPUParticles_DeltaTimeAndTime.x;

	// position stays in absolute world space here: SimulateCS.hlsl integrates it in
	// that same space, so a moving camera never leaks into the particle motion. The
	// camera relative conversion is done by the consumers (RenderVS.hlsl and
	// CullCS.hlsl), each subtracting PerFrameData::cameraPosAdjust - our own per frame
	// block, filled by GPUParticles::Draw() - and NOT FrameBuffer::CameraPosAdjust out
	// of the engine's register(b12) block, which is not guaranteed to hold the active
	// camera for those stages (docs/particle-emission-pool.md section 28).
	particles[slotIndex] = particle;
}
