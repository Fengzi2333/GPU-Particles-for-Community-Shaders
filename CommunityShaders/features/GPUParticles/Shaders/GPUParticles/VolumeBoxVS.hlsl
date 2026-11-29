#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/VolumeCommon.hlsli"
#include "GPUParticles/VolumeIntegration.hlsli"

// Instanced OBB bounding box vertex shader for real-time Route 2 volume rendering.
// Renders back faces (CULL_FRONT + DepthClipEnable=FALSE) so pixels are shaded
// only inside each cloud's projected footprint, both outside and inside the volume.

struct VolumeBoxInstance
{
	row_major float4x4 uvwToNormalizedWorld;
	uint4 info; // x = metadataIndex, y = particleSlot, z = flipWinding (det < 0)
};

cbuffer VolumeBoxCB : register(b0)
{
	row_major float4x4 volumeViewProj; // column-vector forward matrix (P * V * relWorld)
	float4 boxEye;
	uint4 boxControl; // x = instanceCount
};

StructuredBuffer<ParticleData> volumeParticles : register(t0);
StructuredBuffer<EmitterRenderData> emitterRenderData : register(t1);
StructuredBuffer<GPUParticlesVolumeMetadata> volumeMetadata : register(t2);
StructuredBuffer<VolumeBoxInstance> volumeInstances : register(t3);

struct VolumeVSOutput
{
	float4 position : SV_POSITION;
	nointerpolation uint2 metaAndSlot : TEXCOORD0;
};

static const float3 kCubeCorners[8] = {
	float3(0.0f, 0.0f, 0.0f),
	float3(1.0f, 0.0f, 0.0f),
	float3(1.0f, 1.0f, 0.0f),
	float3(0.0f, 1.0f, 0.0f),
	float3(0.0f, 0.0f, 1.0f),
	float3(1.0f, 0.0f, 1.0f),
	float3(1.0f, 1.0f, 1.0f),
	float3(0.0f, 1.0f, 1.0f)
};

// Clockwise outward-facing triangles (culled when CULL_FRONT is active, rendering back faces).
static const uint kCubeIndices[36] = {
	0, 3, 2, 0, 2, 1, // -Z
	4, 5, 6, 4, 6, 7, // +Z
	0, 1, 5, 0, 5, 4, // -Y
	3, 7, 6, 3, 6, 2, // +Y
	0, 4, 7, 0, 7, 3, // -X
	1, 2, 6, 1, 6, 5  // +X
};

VolumeVSOutput main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
	VolumeVSOutput output;
	output.position = float4(0.0f, 0.0f, 0.0f, 0.0f);
	output.metaAndSlot = uint2(0u, 0u);

	if (instanceID >= boxControl.x || vertexID >= 36u)
		return output;

	const VolumeBoxInstance inst = volumeInstances[instanceID];
	const uint metaIdx = inst.info.x;
	const uint slot = inst.info.y;
	const GPUParticlesVolumeMetadata m = volumeMetadata[metaIdx];
	const EmitterRenderData r = emitterRenderData[m.slots.z];
	const ParticleData p = volumeParticles[slot];

	if (p.maxLife <= 0.0f || p.life >= p.maxLife || p.life < 0.0f)
		return output;

	const float lengthReference = GPUParticles_SampleCurve4(r.sizeKeys, p.life / p.maxLife).x * p.size;
	if (!(lengthReference > 0.0f) || !GPUParticles_VolumeFinite(lengthReference))
		return output;

	// Swap triangle vertices 1 and 2 when uvwToNormalizedWorld has negative determinant.
	uint idxPos = vertexID;
	if (inst.info.z != 0u) {
		const uint triMod = vertexID % 3u;
		if (triMod == 1u)
			idxPos = vertexID + 1u;
		else if (triMod == 2u)
			idxPos = vertexID - 1u;
	}

	const float3 uvwCorner = kCubeCorners[kCubeIndices[idxPos]];
	const float3 localPos = mul(float4(uvwCorner, 1.0f), inst.uvwToNormalizedWorld).xyz * lengthReference;
	const float3 relWorld = (p.position + localPos) - boxEye.xyz;

	output.position = mul(volumeViewProj, float4(relWorld, 1.0f));
	output.metaAndSlot = uint2(metaIdx, slot);
	return output;
}
