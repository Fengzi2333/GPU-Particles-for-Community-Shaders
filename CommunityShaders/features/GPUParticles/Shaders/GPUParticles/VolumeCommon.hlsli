#ifndef GPUPARTICLES_VOLUME_COMMON
#define GPUPARTICLES_VOLUME_COMMON
// Independent metadata: neither the 64B particle nor the 272B material grows.
struct GPUParticlesVolumeMetadata
{
 row_major float4x4 normalizedWorldToUVW;
 float4 atlasOffset;
 float4 atlasScale;
 float4 dimensions;
 uint4 slots; // pool base, quota, emitter index, depth occlusion
};
cbuffer VolumeFrame : register(b2)
{
 row_major float4x4 volumeInverseClip; // row-vector inverse of actual shader projection
 float4 volumeEye;
 float4 volumeViewport; // x/y offset, width/height
 float4 volumeDepthRange; // viewport MinDepth/MaxDepth
 uint4 volumeControl; // metadata count, valid depth, texture-color preference
};
#endif
