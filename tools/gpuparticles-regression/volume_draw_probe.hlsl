#include "GPUParticles/VolumeCommon.hlsli"
cbuffer VolumeLayoutProof : register(b0) { GPUParticlesVolumeMetadata metadata; };
float4 main(uint vertex : SV_VertexID) : SV_POSITION
{
 return metadata.normalizedWorldToUVW[vertex%4]+metadata.atlasOffset+metadata.atlasScale+metadata.dimensions+float4(metadata.slots);
}
