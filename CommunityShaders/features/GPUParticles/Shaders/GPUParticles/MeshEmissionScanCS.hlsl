// Mesh emission pass 2: scan per-block sums (<= 256 blocks = 65,536 triangles)
// and add exclusive block offsets back into the triangle area CDF.
cbuffer MeshEmissionScanCB : register(b0)
{
	uint triangleCount;
	uint blockCount;
	uint2 pad;
};

RWStructuredBuffer<float> triAreaCdf : register(u0);
RWStructuredBuffer<float> blockSums : register(u1);

groupshared float sharedScan[256];
groupshared float sharedOriginal[256];

[numthreads(256, 1, 1)]
void ScanBlocks(uint3 groupThreadID : SV_GroupThreadID)
{
	const uint lid = groupThreadID.x;
	const float val = (lid < blockCount) ? blockSums[lid] : 0.0f;
	sharedOriginal[lid] = val;
	sharedScan[lid] = val;
	GroupMemoryBarrierWithGroupSync();

	[unroll] for (uint offset = 1u; offset < 256u; offset <<= 1u)
	{
		const float addend = (lid >= offset) ? sharedScan[lid - offset] : 0.0f;
		GroupMemoryBarrierWithGroupSync();
		sharedScan[lid] += addend;
		GroupMemoryBarrierWithGroupSync();
	}

	if (lid < blockCount)
		blockSums[lid] = sharedScan[lid] - sharedOriginal[lid];
}

[numthreads(256, 1, 1)]
void AddBlockOffsets(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupID : SV_GroupID)
{
	const uint tid = dispatchThreadID.x;
	if (tid < triangleCount && groupID.x > 0u && groupID.x < blockCount)
		triAreaCdf[tid] += blockSums[groupID.x];
}
