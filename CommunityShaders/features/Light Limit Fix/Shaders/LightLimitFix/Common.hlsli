#ifndef __LLF_COMMON_DEPENDENCY_HLSL__
#define __LLF_COMMON_DEPENDENCY_HLSL__

#define NUMTHREAD_X 16
#define NUMTHREAD_Y 16
#define NUMTHREAD_Z 4
#define GROUP_SIZE (NUMTHREAD_X * NUMTHREAD_Y * NUMTHREAD_Z)
#define MAX_CLUSTER_LIGHTS 256

namespace LightFlags
{
	static const uint PortalStrict = (1 << 0);
	static const uint Shadow = (1 << 1);
	static const uint Simple = (1 << 2);

	static const uint Initialised = (1 << 8);
	static const uint Disabled = (1 << 9);
	static const uint InverseSquare = (1 << 10);
	static const uint Linear = (1 << 11);
}

struct ClusterAABB
{
	float4 minPoint;
	float4 maxPoint;
};

struct LightGrid
{
	uint offset;
	uint lightCount;
	uint pad0[2];
};

struct Light
{
	float3 color;
	float fade;
	float radius;
	float invRadius;
	float fadeZone;
	float sizeBias;
	float4 positionWS;
	uint4 roomFlags;
	uint lightFlags;
	uint shadowLightIndex;
	uint pad0;
	uint pad1;
};

/// Maps caller-prepared raster UV and view depth to a bounded logarithmic cluster index.
/// The caller owns camera/frustum policy; rejection leaves clusterIndex unchanged.
bool TryGetLogarithmicClusterIndex(in float2 uv, in float z, in float nearPlane, in float farPlane,
	in uint3 clusterSize, inout uint clusterIndex)
{
	uint clusterZ = log(z / nearPlane) * clusterSize.z / log(farPlane / nearPlane);
	uint3 cluster = uint3(uint2(uv * clusterSize.xy), clusterZ);
	if (any(cluster >= clusterSize))
		return false;

	clusterIndex = cluster.x + (clusterSize.x * cluster.y) + (clusterSize.x * clusterSize.y * cluster.z);
	return true;
}

#endif  //__LLF_COMMON_DEPENDENCY_HLSL__