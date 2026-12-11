#ifndef GPUPARTICLES_EMIT_COMMON_INCLUDED
#define GPUPARTICLES_EMIT_COMMON_INCLUDED

#define GPUPARTICLES_NO_SLOT 0xFFFFFFFFu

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

struct GPUParticles_AnalyticShapeParams
{
	uint shapeType;
	uint shapeMode;
	float radius;
	float shapeHeight;
	float3 halfExtents;
	float surfaceBias;
	float3 direction;
};

struct GPUParticles_BirthParams
{
	float3 position;
	float3 spawnAxis;
	float spread;
	float speedMin;
	float speedMax;
	float4 nativeBirthVelocity;
	float lifeMin;
	float lifeMax;
	float sizeJitterRange;
	uint emitterIndex;
	float deltaTime;
	float subFrameT;
};

// Pops one free slot inside [slotBase, slotBase + quota) with bounds verification.
uint GPUParticles_AcquireSlotInRange(
	RWStructuredBuffer<uint> deadList,
	RWStructuredBuffer<uint> deadCounts,
	uint slotBase,
	uint quota,
	uint deadCountIndex)
{
	if (quota == 0u)
		return GPUPARTICLES_NO_SLOT;

	uint available = 0u;
	InterlockedAdd(deadCounts[deadCountIndex], 0u, available);
	if (available > quota)
		return GPUPARTICLES_NO_SLOT;

	[allow_uav_condition]
	while (available != 0u) {
		uint observed = 0u;
		InterlockedCompareExchange(deadCounts[deadCountIndex], available, available - 1u, observed);
		if (observed == available) {
			uint slotIndex = slotBase + deadList[slotBase + available - 1u];
			if (slotIndex < slotBase || slotIndex - slotBase >= quota)
				return GPUPARTICLES_NO_SLOT;
			return slotIndex;
		}
		if (observed > quota)
			return GPUPARTICLES_NO_SLOT;
		available = observed;
	}

	return GPUPARTICLES_NO_SLOT;
}

// Local frame: +Z is direction. When direction is +/-Z (default authored world axis),
// tangent stays +X so unauthored Box halfExtents map 1:1 to world X/Y/Z.
struct GPUParticles_ShapeFrame
{
	float3 axis;
	float3 tangent;
	float3 bitangent;
};

GPUParticles_ShapeFrame GPUParticles_GetShapeFrame(float3 direction)
{
	GPUParticles_ShapeFrame frame;
	frame.axis = float3(0.0, 0.0, 1.0);
	frame.tangent = float3(1.0, 0.0, 0.0);
	frame.bitangent = float3(0.0, 1.0, 0.0);

	const float lengthSquared = dot(direction, direction);
	float3 axis = lengthSquared > 1e-12 ? direction * rsqrt(lengthSquared) : float3(0.0, 0.0, 1.0);
	frame.axis = axis;

	if (abs(axis.z) > 0.999) {
		frame.tangent = float3(1.0, 0.0, 0.0);
		frame.bitangent = axis.z > 0.0 ? float3(0.0, 1.0, 0.0) : float3(0.0, -1.0, 0.0);
	} else {
		frame.tangent = normalize(cross(float3(0.0, 0.0, 1.0), axis));
		frame.bitangent = cross(axis, frame.tangent);
	}

	return frame;
}

float3 GPUParticles_ToWorldOffset(float3 a_local, float3 direction)
{
	const GPUParticles_ShapeFrame frame = GPUParticles_GetShapeFrame(direction);
	return frame.tangent * a_local.x + frame.bitangent * a_local.y + frame.axis * a_local.z;
}

// --- Sphere -------------------------------------------------------------------------
float3 GPUParticles_SampleSphereVolume(uint seed, float radius)
{
	return GPUParticles_RandomPointInSphere(seed) * radius;
}

float3 GPUParticles_SampleSphereSurface(uint seed, float radius)
{
	const float3 offset = GPUParticles_RandomPointInSphere(seed);
	const float lengthSquared = dot(offset, offset);
	return (lengthSquared > 1e-12 ? offset * rsqrt(lengthSquared) : float3(0.0, 0.0, 1.0)) * radius;
}

// --- Box ----------------------------------------------------------------------------
float3 GPUParticles_SampleBoxVolume(uint seed, float3 halfExtents, float3 direction)
{
	const float3 local = (float3(GPUParticles_Rand(seed), GPUParticles_Rand(seed), GPUParticles_Rand(seed)) * 2.0 - 1.0) * halfExtents;
	return GPUParticles_ToWorldOffset(local, direction);
}

float3 GPUParticles_SampleBoxSurface(uint seed, float3 halfExtents, float3 direction)
{
	const float3 extents = max(halfExtents, float3(1e-5, 1e-5, 1e-5));
	float3 local = (float3(GPUParticles_Rand(seed), GPUParticles_Rand(seed), GPUParticles_Rand(seed)) * 2.0 - 1.0) * extents;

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

	return GPUParticles_ToWorldOffset(local, direction);
}

// --- Cone ---------------------------------------------------------------------------
float3 GPUParticles_SampleConeVolume(uint seed, float radius, float shapeHeight, float3 direction)
{
	const float height = max(shapeHeight, 1e-5);
	const float h = height * pow(GPUParticles_Rand(seed), 1.0 / 3.0);
	const float radiusAtHeight = radius * (h / height);
	const float r = radiusAtHeight * sqrt(GPUParticles_Rand(seed));
	const float phi = GPUParticles_Rand(seed) * 6.28318530718;
	return GPUParticles_ToWorldOffset(float3(r * cos(phi), r * sin(phi), h), direction);
}

float3 GPUParticles_SampleConeSurface(uint seed, float radius, float shapeHeight, float3 direction)
{
	const float height = max(shapeHeight, 1e-5);
	const float h = height * sqrt(GPUParticles_Rand(seed));
	const float radiusAtHeight = radius * (h / height);
	const float phi = GPUParticles_Rand(seed) * 6.28318530718;
	return GPUParticles_ToWorldOffset(float3(radiusAtHeight * cos(phi), radiusAtHeight * sin(phi), h), direction);
}

// --- Cylinder -----------------------------------------------------------------------
float3 GPUParticles_SampleCylinderVolume(uint seed, float radius, float shapeHeight, float3 direction)
{
	const float h = shapeHeight * GPUParticles_Rand(seed);
	const float r = radius * sqrt(GPUParticles_Rand(seed));
	const float phi = GPUParticles_Rand(seed) * 6.28318530718;
	return GPUParticles_ToWorldOffset(float3(r * cos(phi), r * sin(phi), h), direction);
}

float3 GPUParticles_SampleCylinderSurface(uint seed, float radiusIn, float shapeHeightIn, float3 direction)
{
	const float radius = max(radiusIn, 1e-5);
	const float height = max(shapeHeightIn, 1e-5);
	const float lateralArea = 6.28318530718 * radius * height;
	const float capArea = 3.14159265359 * radius * radius;

	const float pick = GPUParticles_Rand(seed) * (lateralArea + 2.0 * capArea);
	float3 localPos = 0.0f.xxx;
	if (pick < lateralArea) {
		const float h = height * GPUParticles_Rand(seed);
		const float phi = GPUParticles_Rand(seed) * 6.28318530718;
		localPos = float3(radius * cos(phi), radius * sin(phi), h);
	} else {
		const float capRadius = radius * sqrt(GPUParticles_Rand(seed));
		const float phi = GPUParticles_Rand(seed) * 6.28318530718;
		const float h = pick < lateralArea + capArea ? 0.0 : height;
		localPos = float3(capRadius * cos(phi), capRadius * sin(phi), h);
	}
	return GPUParticles_ToWorldOffset(localPos, direction);
}

float3 GPUParticles_SampleAnalyticShape(GPUParticles_AnalyticShapeParams shape, uint seed)
{
	const uint both = GPUPARTICLES_SHAPE_VOLUME | GPUPARTICLES_SHAPE_SURFACE;
	uint selectionSeed = seed ^ 0x9E3779B9u;
	const bool surface = (shape.shapeMode & both) == both ?
	                         (GPUParticles_Rand(selectionSeed) < shape.surfaceBias) :
	                         ((shape.shapeMode & GPUPARTICLES_SHAPE_SURFACE) != 0u);

	float3 result = 0.0f.xxx;
	if (surface) {
		if (shape.shapeType == GPUPARTICLES_SHAPE_BOX)
			result = GPUParticles_SampleBoxSurface(seed, shape.halfExtents, shape.direction);
		else if (shape.shapeType == GPUPARTICLES_SHAPE_CONE)
			result = GPUParticles_SampleConeSurface(seed, shape.radius, shape.shapeHeight, shape.direction);
		else if (shape.shapeType == GPUPARTICLES_SHAPE_CYLINDER)
			result = GPUParticles_SampleCylinderSurface(seed, shape.radius, shape.shapeHeight, shape.direction);
		else
			result = GPUParticles_SampleSphereSurface(seed, shape.radius);
	} else {
		if (shape.shapeType == GPUPARTICLES_SHAPE_BOX)
			result = GPUParticles_SampleBoxVolume(seed, shape.halfExtents, shape.direction);
		else if (shape.shapeType == GPUPARTICLES_SHAPE_CONE)
			result = GPUParticles_SampleConeVolume(seed, shape.radius, shape.shapeHeight, shape.direction);
		else if (shape.shapeType == GPUPARTICLES_SHAPE_CYLINDER)
			result = GPUParticles_SampleCylinderVolume(seed, shape.radius, shape.shapeHeight, shape.direction);
		else
			result = GPUParticles_SampleSphereVolume(seed, shape.radius);
	}
	return result;
}

float GPUParticles_SubFramePreTime(float deltaTime, float subFrameT)
{
	float safeDt = (isfinite(deltaTime) && deltaTime > 0.0f) ? deltaTime : 0.0f;
	return -(1.0 - subFrameT) * safeDt;
}

// Keep seed by value so sidecars (Cross/Mesh) consume the untouched birth seed.
ParticleData GPUParticles_BuildParticle(GPUParticles_BirthParams params, uint seed)
{
	ParticleData particle;
	particle.position = params.position;

	float3 safeAxis = dot(params.spawnAxis, params.spawnAxis) > 1e-12 ? params.spawnAxis : float3(0.0, 0.0, 1.0);
	float3 dir = GPUParticles_RandomConeDirection(seed, safeAxis, params.spread);
	float speed = lerp(params.speedMin, params.speedMax, GPUParticles_Rand(seed));
	particle.velocity = dir * speed;
	if (params.nativeBirthVelocity.w == 1.0f) {
		float3 inherited = particle.velocity + params.nativeBirthVelocity.xyz;
		if (all(isfinite(inherited)))
			particle.velocity = inherited;
	}

	particle.maxLife = lerp(params.lifeMin, params.lifeMax, GPUParticles_Rand(seed));
	particle.life = particle.maxLife * GPUParticles_Rand(seed) * 0.05;

	float sizeRand = GPUParticles_Rand(seed);
	float jitterRange = clamp(params.sizeJitterRange, 0.0, 0.99);
	particle.size = lerp(1.0 - jitterRange, 1.0 + jitterRange, sizeRand);
	float brightness = lerp(0.85, 1.15, GPUParticles_Rand(seed));
	particle.color = float3(brightness, brightness, brightness);

	particle.life += GPUParticles_SubFramePreTime(params.deltaTime, params.subFrameT);
	particle.emitterIndex = params.emitterIndex;
	particle.padding = 0.0;
	return particle;
}

#endif
