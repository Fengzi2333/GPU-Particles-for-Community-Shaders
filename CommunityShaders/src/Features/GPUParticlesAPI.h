#pragma once

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

#define GPUPARTICLES_API_VERSION 1u
#define GPUPARTICLES_MSG_QUERY_INTERFACE 0x47505550u /* 'GPUP' */
#define GPUPARTICLES_INVALID_TOKEN 0ull

enum GPUParticlesHostKind : uint32_t
{
	GPUPARTICLES_HOST_WORLD_POSITION = 0u,
	GPUPARTICLES_HOST_OBJECT_REF = 1u,
	GPUPARTICLES_HOST_OBJECT_NODE = 2u,
	GPUPARTICLES_HOST_ACTIVE_EFFECT = 3u
};

typedef struct GPUParticlesSpawnDesc
{
	uint32_t structSize;
	const char* presetName;
	uint32_t hostKind;
	uint32_t targetRefHandle;
	const char* nodeName;
	uint16_t effectUniqueId;
	uint16_t reserved0;
	uint32_t effectFormId;
	const char* tag;
	float worldPos[3];
	float durationSeconds;
} GPUParticlesSpawnDesc;

typedef struct GPUParticlesDynamicOverrides
{
	uint32_t structSize;
	float rateScale;
	float colorTint[4];
	float emissiveScale;
	float worldPos[3];
	uint8_t hasWorldPos;
	uint8_t active;
	uint8_t reserved[2];
	/* v1.1+ extension (backward-compatible via structSize):
	 * DirectXMath row-vector 4x4 matrix:
	 *   row 0 (m[0..2])  = local X axis
	 *   row 1 (m[4..6])  = local Y axis
	 *   row 2 (m[8..10]) = local Z axis
	 *   row 3 (m[12..14]) = world translation
	 * Only rigid translation and orthonormalized rotation are consumed (scale is ignored). */
	float worldTransform[16];
	uint8_t hasWorldTransform;
	uint8_t reserved2[3];
} GPUParticlesDynamicOverrides;

typedef struct GPUParticlesAPI_v1
{
	uint32_t version;
	uint32_t structSize;
	bool (*IsReady)() noexcept;
	uint64_t (*SpawnInstance)(const GPUParticlesSpawnDesc* desc) noexcept;
	bool (*SetDynamicOverrides)(uint64_t token, const GPUParticlesDynamicOverrides* overrides) noexcept;
	bool (*TriggerBurst)(uint64_t token, uint32_t count) noexcept;
	bool (*StopInstance)(uint64_t token, bool drain) noexcept;
} GPUParticlesAPI_v1;

typedef struct GPUParticlesQueryInterfacePayload
{
	uint32_t requestedVersion;
	uint32_t structSize;
	const GPUParticlesAPI_v1* outApi;
} GPUParticlesQueryInterfacePayload;

#ifdef __cplusplus
}
#endif
