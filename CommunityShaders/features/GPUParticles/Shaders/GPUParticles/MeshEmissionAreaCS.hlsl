// Mesh emission pass 1: compute triangle surface areas, filter non-finite or
// degenerate faces, and perform an intra-block inclusive scan (256 triangles/block).
cbuffer MeshEmissionScanCB : register(b0)
{
	uint triangleCount;
	uint blockCount;
	uint2 pad;
};

ByteAddressBuffer meshEmitVertices : register(t0);
RWStructuredBuffer<float> triAreaCdf : register(u0);
RWStructuredBuffer<float> blockSums : register(u1);

groupshared float sharedArea[256];

[numthreads(256, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupThreadID : SV_GroupThreadID, uint3 groupID : SV_GroupID)
{
	const uint tid = dispatchThreadID.x;
	const uint lid = groupThreadID.x;

	float area = 0.0f;
	if (tid < triangleCount) {
		const uint byteBase = tid * 36u;
		const float3 v0 = asfloat(meshEmitVertices.Load3(byteBase + 0u));
		const float3 v1 = asfloat(meshEmitVertices.Load3(byteBase + 12u));
		const float3 v2 = asfloat(meshEmitVertices.Load3(byteBase + 24u));
		if (all(isfinite(v0)) && all(isfinite(v1)) && all(isfinite(v2))) {
			const float3 crossProd = cross(v1 - v0, v2 - v0);
			const float lenSq = dot(crossProd, crossProd);
			if (isfinite(lenSq) && lenSq > 1e-16f) {
				const float a = 0.5f * sqrt(lenSq);
				if (isfinite(a) && a >= 1e-8f)
					area = a;
			}
		}
	}

	sharedArea[lid] = area;
	GroupMemoryBarrierWithGroupSync();

	[unroll] for (uint offset = 1u; offset < 256u; offset <<= 1u)
	{
		const float addend = (lid >= offset) ? sharedArea[lid - offset] : 0.0f;
		GroupMemoryBarrierWithGroupSync();
		sharedArea[lid] += addend;
		GroupMemoryBarrierWithGroupSync();
	}

	if (tid < triangleCount)
		triAreaCdf[tid] = sharedArea[lid];

	if (lid == 255u && groupID.x < blockCount)
		blockSums[groupID.x] = sharedArea[255u];
}
