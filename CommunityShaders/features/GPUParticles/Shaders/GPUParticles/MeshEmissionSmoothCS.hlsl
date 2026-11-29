// Spatial radius normal field accumulation for Mesh surface emission.
// Single-pass GPU spatial hash accumulation with adaptive triangle subdivision.

cbuffer SmoothCB : register(b0)
{
	uint GPUParticles_SmoothTriCount;
	uint GPUParticles_SmoothPad0;
	float GPUParticles_SmoothCellSize;
	float GPUParticles_SmoothPad1;
};

ByteAddressBuffer GPUParticles_SmoothVertices : register(t0);
RWStructuredBuffer<uint> GPUParticles_SmoothHashKeysRW : register(u0);
RWStructuredBuffer<int> GPUParticles_SmoothHashAccumRW : register(u1);

static const uint kSmoothHashBuckets = 32768u; // power of 2
static const uint kSmoothHashMask = 32767u;
static const uint kSmoothMaxProbes = 12u;
static const float kSmoothFixedScale = 16384.0f;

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

void GPUParticles_LoadTriangle(uint triIdx, out float3 v0, out float3 v1, out float3 v2)
{
	uint baseByte = triIdx * 36u;
	uint3 r0 = GPUParticles_SmoothVertices.Load3(baseByte + 0u);
	uint3 r1 = GPUParticles_SmoothVertices.Load3(baseByte + 12u);
	uint3 r2 = GPUParticles_SmoothVertices.Load3(baseByte + 24u);
	v0 = asfloat(r0);
	v1 = asfloat(r1);
	v2 = asfloat(r2);
}

uint GPUParticles_InsertOrFindCellSlot(int3 cell)
{
	uint key = GPUParticles_PackCellKey(cell);
	uint bucket = GPUParticles_HashCell(cell) & kSmoothHashMask;
	uint foundSlot = 0xFFFFFFFFu;
	[loop]
	for (uint probe = 0u; probe < kSmoothMaxProbes; ++probe)
	{
		uint existing = GPUParticles_SmoothHashKeysRW[bucket];
		if (existing == key)
		{
			foundSlot = bucket;
			break;
		}
		if (existing == 0u)
		{
			uint prev = 0u;
			InterlockedCompareExchange(GPUParticles_SmoothHashKeysRW[bucket], 0u, key, prev);
			if (prev == 0u || prev == key)
			{
				foundSlot = bucket;
				break;
			}
		}
		bucket = (bucket + 1u) & kSmoothHashMask;
	}
	return foundSlot;
}

[numthreads(64, 1, 1)]
void AccumulateNormals(uint3 dtid : SV_DispatchThreadID)
{
	uint triIdx = dtid.x;
	if (triIdx < GPUParticles_SmoothTriCount)
	{
		float3 v0, v1, v2;
		GPUParticles_LoadTriangle(triIdx, v0, v1, v2);

		float3 crossN = cross(v1 - v0, v2 - v0);
		float lenSq = dot(crossN, crossN);
		if (lenSq > 1e-12f)
		{
			float len = sqrt(lenSq);
			float area = 0.5f * len;
			float3 faceN = crossN / len;

			float h = max(GPUParticles_SmoothCellSize, 0.33333334f);
			float e0 = length(v1 - v0);
			float e1 = length(v2 - v1);
			float e2 = length(v0 - v2);
			float maxEdge = max(e0, max(e1, e2));

			if (maxEdge <= h)
			{
				float sampleWeight = clamp(area / (h * h), 1e-4f, 4.0f);
				int3 qn = int3(round(faceN * (sampleWeight * kSmoothFixedScale)));
				float3 p = (v0 + v1 + v2) * (1.0f / 3.0f);
				int3 cell = int3(floor(p / h + 0.5f));
				uint slot = GPUParticles_InsertOrFindCellSlot(cell);
				if (slot != 0xFFFFFFFFu)
				{
					uint baseIdx = slot * 3u;
					InterlockedAdd(GPUParticles_SmoothHashAccumRW[baseIdx + 0u], qn.x);
					InterlockedAdd(GPUParticles_SmoothHashAccumRW[baseIdx + 1u], qn.y);
					InterlockedAdd(GPUParticles_SmoothHashAccumRW[baseIdx + 2u], qn.z);
				}
			}
			else
			{
				uint N = clamp(uint(ceil(maxEdge / h)), 2u, 6u);
				uint sampleCount = ((N + 1u) * (N + 2u)) >> 1u;
				float invN = 1.0f / float(N);

				float sampleWeight = clamp((area / (h * h)) / float(sampleCount), 1e-4f, 4.0f);
				int3 qn = int3(round(faceN * (sampleWeight * kSmoothFixedScale)));

				[loop]
				for (uint i = 0u; i <= N; ++i)
				{
					float b1 = float(i) * invN;
					[loop]
					for (uint j = 0u; j <= (N - i); ++j)
					{
						float b2 = float(j) * invN;
						float b0 = 1.0f - b1 - b2;
						float3 p = v0 * b0 + v1 * b1 + v2 * b2;
						int3 cell = int3(floor(p / h + 0.5f));
						uint slot = GPUParticles_InsertOrFindCellSlot(cell);
						if (slot != 0xFFFFFFFFu)
						{
							uint baseIdx = slot * 3u;
							InterlockedAdd(GPUParticles_SmoothHashAccumRW[baseIdx + 0u], qn.x);
							InterlockedAdd(GPUParticles_SmoothHashAccumRW[baseIdx + 1u], qn.y);
							InterlockedAdd(GPUParticles_SmoothHashAccumRW[baseIdx + 2u], qn.z);
						}
					}
				}
			}
		}
	}
}
