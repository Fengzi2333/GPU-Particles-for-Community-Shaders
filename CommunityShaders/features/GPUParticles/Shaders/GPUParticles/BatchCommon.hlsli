#ifndef GPUPARTICLES_BATCH_COMMON_HLSLI
#define GPUPARTICLES_BATCH_COMMON_HLSLI

struct InstanceSimData
{
	float4 positionAndRadius;     // xyz = position, w = radius
	float4 prevPositionAndSpread; // xyz = prevPosition, w = spread
	float4 directionAndSpeedMin;  // xyz = direction, w = speedMin
	float4 gravityAndSpeedMax;    // xyz = gravity, w = speedMax
	float4 lifeAndShapeBias;      // x = lifeMin, y = lifeMax, z = surfaceBias, w = shapeHeight
	float4 halfExtentsAndJitter;  // xyz = halfExtents, w = shapeJitter
	float4 nativeBirthVelocity;   // xyz = velocity, w = validFlag
	uint4 slotParams;             // x = slotBase, y = quota, z = instanceSlot, w = deadCountIndex
	uint4 shapeParams;            // x = shapeType, y = shapeMode, z = spawnCount, w = reserved
	float4 overrides;             // x = rateScale, y = emissiveScale, z = activeFlag, w = effectiveSizeJitterRange (0 = off, 0.25 = 0.75..1.25)
};

struct EmitPrefixEntry
{
	uint prefixEnd;
	uint prefixStart;
	uint instanceSlot;
	uint spawnCount;
};

struct ActiveSlabChunk
{
	uint chunkBase;
	uint instanceSlot;
};

struct GPUParticles_SlabMeta
{
	uint instanceId;
	uint sidecarSlabBase;
	uint renderMode;
	uint flags;
};

#endif
