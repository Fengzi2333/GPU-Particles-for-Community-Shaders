#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/EmitCommon.hlsli"
#ifdef GPUPARTICLES_RIBBON_CHAIN
#include "GPUParticles/Ribbon.hlsli"
RWStructuredBuffer<RibbonBirthReceipt> RibbonBirthReceipts : register(u3);
#endif
#ifdef GPUPARTICLES_CROSS_BILLBOARD
#define GPUPARTICLES_CROSS_UPDATE
#include "GPUParticles/CrossBillboard.hlsli"
#endif

#ifdef GPUPARTICLES_MESH
#if defined(GPUPARTICLES_CROSS_BILLBOARD) || defined(GPUPARTICLES_RIBBON_CHAIN)
#error Mesh emission uses its own optional sidecar variant
#endif
#include "GPUParticles/MeshUpdate.hlsli"
#endif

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

// Optional world-space reference velocity, sampled once at the source. b7 is
// explicitly null for ordinary emissions; no previous or camera state is inferred.
cbuffer EmitterNativeVelocityCB : register(b7)
{
	float4 GPUParticles_NativeBirthVelocity;
};

cbuffer EmitSubFrameCB : register(b6)
{
	uint GPUParticles_BurstSpawnCount;
	float GPUParticles_BurstTime;
	uint2 GPUParticles_EmitSubFramePad;
};

// Optional Mesh surface emission data (t1/t2/t3/t4/b5; null when Shape != Mesh).
cbuffer MeshEmissionCB : register(b5)
{
	uint GPUParticles_MeshEmitTriCount;
	uint GPUParticles_MeshEmitFlags; // bit0=active, bit1=useSurfaceNormal, bit2=applyTransform
	float GPUParticles_MeshEmitNormalSmooth;
	float GPUParticles_MeshEmitNormalSmoothRadius;
	row_major float4x4 GPUParticles_MeshEmitTransform;
};
ByteAddressBuffer GPUParticles_MeshEmitVertices : register(t1);
StructuredBuffer<float> GPUParticles_MeshEmitAreaCdf : register(t2);
StructuredBuffer<uint> GPUParticles_MeshEmitSmoothKeys : register(t3);
StructuredBuffer<int> GPUParticles_MeshEmitSmoothAccum : register(t4);

uint GPUParticles_PackCellKey(int3 cell)
{
	return 0x80000000u |
		(asuint(cell.x) & 1023u) |
		((asuint(cell.y) & 1023u) << 10u) |
		((asuint(cell.z) & 1023u) << 20u);
}

uint GPUParticles_HashCell(int3 cell)
{
	uint h = asuint(cell.x) * 73856093u ^ asuint(cell.y) * 19349663u ^ asuint(cell.z) * 83492791u;
	h ^= h >> 16u;
	h *= 0x7feb352du;
	h ^= h >> 15u;
	h *= 0x846ca68bu;
	h ^= h >> 16u;
	return h;
}

uint GPUParticles_FindCellSlot(int3 cell)
{
	static const uint kSmoothHashMask = 32767u;
	static const uint kSmoothMaxProbes = 12u;
	uint key = GPUParticles_PackCellKey(cell);
	uint bucket = GPUParticles_HashCell(cell) & kSmoothHashMask;
	uint foundSlot = 0xFFFFFFFFu;
	[loop]
	for (uint probe = 0u; probe < kSmoothMaxProbes; ++probe)
	{
		uint stored = GPUParticles_MeshEmitSmoothKeys[bucket];
		if (stored == key)
		{
			foundSlot = bucket;
			break;
		}
		if (stored == 0u)
			break;
		bucket = (bucket + 1u) & kSmoothHashMask;
	}
	return foundSlot;
}

float3 GPUParticles_SampleSpatialSmoothNormal(float3 localPos, float3 faceNormal, float smoothRadius)
{
	float radius = max(smoothRadius, 0.5f);
	float h = radius * (2.0f / 3.0f);
	float r2 = radius * radius;
	int3 c0 = int3(floor(localPos / h + 0.5f));
	float3 accumN = 0.0f.xxx;

	[loop]
	for (uint nIdx = 0u; nIdx < 27u; ++nIdx)
	{
		int dx = int(nIdx % 3u) - 1;
		int dy = int((nIdx / 3u) % 3u) - 1;
		int dz = int(nIdx / 9u) - 1;
		int3 cell = c0 + int3(dx, dy, dz);
		float3 diff = localPos - float3(cell) * h;
		float d2 = dot(diff, diff);
		if (d2 < r2)
		{
			uint slot = GPUParticles_FindCellSlot(cell);
			if (slot != 0xFFFFFFFFu)
			{
				uint baseIdx = slot * 3u;
				float3 cellAcc = float3(
					GPUParticles_MeshEmitSmoothAccum[baseIdx + 0u],
					GPUParticles_MeshEmitSmoothAccum[baseIdx + 1u],
					GPUParticles_MeshEmitSmoothAccum[baseIdx + 2u]);
				float accLenSq = dot(cellAcc, cellAcc);
				if (accLenSq > 1e-6f)
				{
					float3 cellDir = cellAcc * rsqrt(accLenSq);
					if (dot(cellDir, faceNormal) > -0.25f)
					{
						float t = 1.0f - d2 / r2;
						accumN += cellAcc * (t * t);
					}
				}
			}
		}
	}

	float3 result = faceNormal;
	float accumLenSq = dot(accumN, accumN);
	if (accumLenSq > 1e-6f)
	{
		float3 candidate = accumN * rsqrt(accumLenSq);
		if (dot(candidate, faceNormal) > 0.05f)
			result = candidate;
	}
	return result;
}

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

uint GPUParticles_AcquireSlot()
{
	return GPUParticles_AcquireSlotInRange(deadList, deadCounts, emitter.slotBase, emitter.maxParticles, emitter.emitterIndex);
}

// --- Point cloud --------------------------------------------------------------------
float3 GPUParticles_SamplePointCloud(uint seed, uint spawnIndex, bool a_surface)
{
	// A missing / empty cloud falls back to the analytic sphere rather than spawning at
	// the origin, which would collapse the whole emitter onto one point.
	float3 result = 0.0f.xxx;
	if (emitter.pointCount == 0u) {
		result = GPUParticles_SampleSphereVolume(seed, emitter.radius);
	} else {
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
		result = GPUParticles_ToWorldOffset(local, emitter.direction);
	}
	return result;
}

// --- Mesh surface (area-weighted CDF + Osada barycentric sampling) ------------------
bool GPUParticles_SampleMeshSurface(inout uint seed, out float3 outPosWS, out float3 outNormalWS)
{
	outPosWS = 0.0f.xxx;
	outNormalWS = float3(0.0f, 0.0f, 1.0f);
	if ((GPUParticles_MeshEmitFlags & 1u) == 0u || GPUParticles_MeshEmitTriCount == 0u)
		return false;

	uint vertBytes = 0u, cdfCount = 0u, cdfStride = 0u;
	GPUParticles_MeshEmitVertices.GetDimensions(vertBytes);
	GPUParticles_MeshEmitAreaCdf.GetDimensions(cdfCount, cdfStride);
	const uint triCount = min(GPUParticles_MeshEmitTriCount, min(vertBytes / 36u, cdfCount));
	if (triCount == 0u)
		return false;

	const float totalArea = GPUParticles_MeshEmitAreaCdf[triCount - 1u];
	if (!isfinite(totalArea) || totalArea <= 1e-6f)
		return false;

	const float target = GPUParticles_Rand(seed) * totalArea;
	uint lo = 0u;
	uint hi = triCount - 1u;
	[loop] while (lo < hi)
	{
		const uint mid = lo + ((hi - lo) >> 1u);
		if (GPUParticles_MeshEmitAreaCdf[mid] < target)
			lo = mid + 1u;
		else
			hi = mid;
	}

	const uint byteBase = lo * 36u;
	const float3 v0 = asfloat(GPUParticles_MeshEmitVertices.Load3(byteBase + 0u));
	const float3 v1 = asfloat(GPUParticles_MeshEmitVertices.Load3(byteBase + 12u));
	const float3 v2 = asfloat(GPUParticles_MeshEmitVertices.Load3(byteBase + 24u));
	if (!all(isfinite(v0)) || !all(isfinite(v1)) || !all(isfinite(v2)))
		return false;

	const float r1 = sqrt(GPUParticles_Rand(seed));
	const float r2 = GPUParticles_Rand(seed);
	const float b0 = 1.0f - r1;
	const float b1 = r1 * (1.0f - r2);
	const float b2 = r1 * r2;
	float3 localPos = v0 * b0 + v1 * b1 + v2 * b2;

	const float3 rawNormal = cross(v1 - v0, v2 - v0);
	const float normalLenSq = dot(rawNormal, rawNormal);
	float3 faceNormal = normalLenSq > 1e-12f ? rawNormal * rsqrt(normalLenSq) : float3(0.0f, 0.0f, 1.0f);
	float3 localNormal = faceNormal;
	const float smoothFactor = saturate(GPUParticles_MeshEmitNormalSmooth);
	if (smoothFactor > 0.0f)
	{
		const float3 smoothNormal = GPUParticles_SampleSpatialSmoothNormal(
			localPos, faceNormal, GPUParticles_MeshEmitNormalSmoothRadius);
		const float3 blendedRaw = lerp(faceNormal, smoothNormal, smoothFactor);
		const float blendedLenSq = dot(blendedRaw, blendedRaw);
		localNormal = blendedLenSq > 1e-12f ? blendedRaw * rsqrt(blendedLenSq) : faceNormal;
	}
	if (emitter.shapeJitter > 0.0f)
		localPos += localNormal * (GPUParticles_Rand(seed) * emitter.shapeJitter);

	if ((GPUParticles_MeshEmitFlags & 4u) != 0u) {
		outPosWS = mul(GPUParticles_MeshEmitTransform, float4(localPos, 1.0f)).xyz;
		const float3 xfNormal = mul((float3x3)GPUParticles_MeshEmitTransform, localNormal);
		const float xfLenSq = dot(xfNormal, xfNormal);
		outNormalWS = xfLenSq > 1e-12f ? xfNormal * rsqrt(xfLenSq) : float3(0.0f, 0.0f, 1.0f);
	} else {
		outPosWS = localPos;
		outNormalWS = localNormal;
	}
	return all(isfinite(outPosWS)) && all(isfinite(outNormalWS));
}

float3 GPUParticles_SampleShape(uint seed, uint spawnIndex)
{
	float3 offset = 0.0f.xxx;
	if (emitter.shapeType == GPUPARTICLES_SHAPE_POINT_CLOUD) {
		const uint both = GPUPARTICLES_SHAPE_VOLUME | GPUPARTICLES_SHAPE_SURFACE;
		uint selectionSeed = seed ^ 0x9E3779B9u;
		const bool surface = (emitter.shapeMode & both) == both ?
		                         (GPUParticles_Rand(selectionSeed) < emitter.surfaceBias) :
		                         ((emitter.shapeMode & GPUPARTICLES_SHAPE_SURFACE) != 0u);
		offset = GPUParticles_SamplePointCloud(seed, spawnIndex, surface);
	} else {
		GPUParticles_AnalyticShapeParams shape;
		shape.shapeType = emitter.shapeType;
		shape.shapeMode = emitter.shapeMode;
		shape.radius = emitter.radius;
		shape.shapeHeight = emitter.shapeHeight;
		shape.halfExtents = emitter.halfExtents;
		shape.surfaceBias = emitter.surfaceBias;
		shape.direction = emitter.direction;
		shape.shapeOrientation = float4(0.0, 0.0, 0.0, 0.0);
		offset = GPUParticles_SampleAnalyticShape(shape, seed);
	}
	return offset;
}

// Builds one freshly spawned particle at the given world space origin.
ParticleData GPUParticles_Spawn(uint seed, float3 worldOrigin, uint spawnIndex, float subFrameT)
{
	float3 spawnPosition = worldOrigin;
	float3 spawnAxis = emitter.direction;
	if (emitter.shapeType == GPUPARTICLES_SHAPE_MESH) {
		float3 meshPosWS = 0.0f.xxx;
		float3 meshNormalWS = emitter.direction;
		if (GPUParticles_SampleMeshSurface(seed, meshPosWS, meshNormalWS)) {
			spawnPosition = meshPosWS + (worldOrigin - emitter.position);
			if ((GPUParticles_MeshEmitFlags & 2u) != 0u)
				spawnAxis = meshNormalWS;
		} else {
			spawnPosition = worldOrigin + GPUParticles_SampleSphereSurface(seed, emitter.radius);
		}
	} else {
		spawnPosition = worldOrigin + GPUParticles_SampleShape(seed, spawnIndex);
	}

	GPUParticles_BirthParams birth;
	birth.position = spawnPosition;
	birth.spawnAxis = spawnAxis;
	birth.spread = emitter.spread;
	birth.speedMin = emitter.speedMinMax.x;
	birth.speedMax = emitter.speedMinMax.y;
	birth.nativeBirthVelocity = GPUParticles_NativeBirthVelocity;
	birth.lifeMin = emitter.lifeMin;
	birth.lifeMax = emitter.lifeMax;
	birth.sizeJitterRange = emitter.sizeKeys[0].y;
	birth.emitterIndex = emitter.emitterIndex;
	birth.deltaTime = GPUParticles_DeltaTimeAndTime.x;
	birth.subFrameT = subFrameT;
	return GPUParticles_BuildParticle(birth, seed);
}
[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	// Thread j spawns particle j of this frame. The dispatch is sized from
	// emitter.spawnCount, so this guard only trims the last group.
#ifdef GPUPARTICLES_MESH
	uint meshMainCount, meshMainStride, meshFreeCount, meshFreeStride, meshCounterCount, meshCounterStride;
	particles.GetDimensions(meshMainCount, meshMainStride);
	deadList.GetDimensions(meshFreeCount, meshFreeStride);
	deadCounts.GetDimensions(meshCounterCount, meshCounterStride);
	if (!GPUParticles_MeshCanUpdate(emitter, GPUParticles_FrameIndex, meshMainCount, meshFreeCount, meshCounterCount)) return;
	if (deadCounts[emitter.emitterIndex] > emitter.maxParticles) return;
#endif
	uint spawnIndex = dispatchThreadID.x;
	if (spawnIndex >= emitter.spawnCount)
		return;

	uint slotIndex = GPUParticles_AcquireSlot();
#ifdef GPUPARTICLES_RIBBON_CHAIN
	RibbonBirthReceipt receipt;
	receipt.slot = slotIndex;
	receipt.valid = slotIndex != GPUPARTICLES_NO_SLOT ? 1u : 0u;
	receipt.sequence = RibbonAdd(RibbonEmitter.birth.xy, spawnIndex);
	RibbonBirthReceipts[RibbonEmitter.ranges.x + spawnIndex] = receipt;
#endif
	if (slotIndex == GPUPARTICLES_NO_SLOT)
		return;

	// Depends on the slot, the frame and the spawn index, so a recycled slot still
	// gets fresh random values every time while staying deterministic.
	uint seed = slotIndex * 1973u + GPUParticles_FrameIndex * 9277u + spawnIndex * 6151u + 26699u;
	// Fraction of the frame this particle is born at (section 5.3). Keep Ribbon chains
	// uniform so adjacent chain nodes never collapse onto each other.
#ifdef GPUPARTICLES_RIBBON_CHAIN
	float t = (spawnIndex + 0.5) / max(emitter.spawnCount, 1u);
#else
	float t = 0.0f;
	uint pointBursts = min(GPUParticles_BurstSpawnCount, emitter.spawnCount);
	if (spawnIndex < pointBursts) {
		t = saturate(GPUParticles_BurstTime);
	} else {
		uint rateIdx = spawnIndex - pointBursts;
		uint rateCount = max(emitter.spawnCount - pointBursts, 1u);
		uint jitterSeed = seed ^ 0xA511E9B3u;
		t = (float(rateIdx) + GPUParticles_Rand(jitterSeed)) / float(rateCount);
	}
#endif

	// Interpolated in world space: the camera relative origin moves every frame the
	// camera does, so interpolating there would drag the particles along with the
	// view instead of following the emitter (section 4.2).
	ParticleData particle = GPUParticles_Spawn(seed, lerp(emitter.prevPosition, emitter.position, t), spawnIndex, t);
	float preSimulationTime = GPUParticles_SubFramePreTime(GPUParticles_DeltaTimeAndTime.x, t);

	// position stays in absolute world space here: SimulateCS.hlsl integrates it in
	// that same space, so a moving camera never leaks into the particle motion. The
	// camera relative conversion is done by the consumers (RenderVS.hlsl and
	// CullCS.hlsl), each subtracting PerFrameData::cameraPosAdjust - our own per frame
	// block, filled by GPUParticles::Draw() - and NOT FrameBuffer::CameraPosAdjust out
	// of the engine's register(b12) block, which is not guaranteed to hold the active
	// camera for those stages (docs/particle-emission-pool.md section 28).
#ifdef GPUPARTICLES_CROSS_BILLBOARD
	uint auxiliaryIndex;
	if (GPUParticles_CrossIndex(slotIndex, auxiliaryIndex))
		GPUParticles_CrossStates[auxiliaryIndex] = GPUParticles_CrossBirthState(
			GPUParticles_CrossEmitter, particle.velocity, seed, preSimulationTime);
#endif
#ifdef GPUPARTICLES_MESH
	uint meshAuxiliaryIndex;
	if (GPUParticles_MeshUpdateIndex(slotIndex, meshAuxiliaryIndex)) {
		GPUParticles_MeshStates[meshAuxiliaryIndex] = MeshBirthState(GPUParticles_MeshEmitter, particle.velocity, seed,
			preSimulationTime, GPUParticles_MeshExpectedPublication);
	}
#endif
	particles[slotIndex] = particle;
}
