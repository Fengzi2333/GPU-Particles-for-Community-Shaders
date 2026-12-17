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
	float4 forceParams;           // x = drag, y = axialAccel, z = turbulenceStrength, w = turbulenceFreq
	float4 shapeOrientation;      // unit quaternion (x,y,z,w); lengthSq == 0 => legacy Direction-derived frame
	float4 collisionParams;       // x = mode (0=Off,1=Bounce,2=Kill), y = restitution, z = tangentialDamping, w = thickness
	float4 forceParams2;          // x = windScale, y = effectiveAirDrag, z = hostFollowFalloff, w = reserved
	float4 hostFollowDeltaAndWeight; // xyz = safeFollowDelta, w = effectiveFollowWeight
};

struct EmitPrefixEntry
{
	uint prefixEnd;
	uint prefixStart;
	uint instanceSlot;
	uint spawnCount;
	uint burstSpawnCount;
	float burstTime;
	uint pad0;
	uint pad1;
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
