#ifndef GPUPARTICLES_SCENE_LIGHT_CONTRACT_INCLUDED
#define GPUPARTICLES_SCENE_LIGHT_CONTRACT_INCLUDED

static const uint GPUPARTICLES_RECEIVE_LIGHTS_OTHER = 0u; // Default: receive cross-emitter particle lights, block same-emitter self-illumination
static const uint GPUPARTICLES_RECEIVE_LIGHTS_ALL   = 1u; // Receive all particle lights except own particle slot (avoids distance == 0 singularity)
static const uint GPUPARTICLES_RECEIVE_LIGHTS_OFF   = 2u; // Disable all GPU-injected particle scene lights

static const uint GPUPARTICLES_CACHE_MODE_AUTO          = 0u;
static const uint GPUPARTICLES_CACHE_MODE_FRUSTUM_PROXY = 1u;
static const uint GPUPARTICLES_CACHE_MODE_VERTEX_DIRECT = 2u;
static const uint GPUPARTICLES_CACHE_MODE_LOCAL_ATLAS   = 3u;

static const uint GPUPARTICLES_LIGHT_CHANNEL_ENGINE           = 0x01u;
static const uint GPUPARTICLES_LIGHT_CHANNEL_DEFAULT_PARTICLE = 0x02u;
static const uint GPUPARTICLES_LIGHT_CHANNEL_ALL              = 0xFFu;

static const uint GPUPARTICLES_SAFE_FLOAT_EXP_TAG  = 0x3F800000u; // IEEE 754 [1.0, 2.0): never denormal, inf, or NaN
static const uint GPUPARTICLES_SAFE_FLOAT_EXP_MASK = 0xFF800000u;
static const uint GPUPARTICLES_SAFE_PAYLOAD_MASK   = 0x007FFFFFu;

struct GPUParticles_SceneLightOwner
{
	uint emitterIndex;
	uint particleSlot;
	uint channelMask; // 8-bit light channel bitmask carried by the injected particle light
	uint flags;       // reserved
};

struct GPUParticles_LocalAtlasResolvedBounds
{
	float4 aabbMin; // xyz = world min, w = validFlag (> 0.5)
	float4 aabbMax; // xyz = world max, w = voxelSize
};

struct GPUParticles_LightReceiverIdentity
{
	uint emitterIndex;
	uint particleSlot;
	uint policy;
	uint flags;              // bit0: hasEmitter, bit1: hasSlot, bit2: hasExplicitChannelMask
	uint receiveChannelMask; // 8-bit receiver light channel mask (0xFF = accept all)
};

bool GPUParticles_HasPackedLightControl(float encoded)
{
	return (asuint(encoded) & GPUPARTICLES_SAFE_FLOAT_EXP_MASK) == GPUPARTICLES_SAFE_FLOAT_EXP_TAG;
}

uint GPUParticles_DecodeLightPayload(float encoded)
{
	uint bits = asuint(encoded);
	if ((bits & GPUPARTICLES_SAFE_FLOAT_EXP_MASK) == GPUPARTICLES_SAFE_FLOAT_EXP_TAG)
		return bits & GPUPARTICLES_SAFE_PAYLOAD_MASK;
	// Legacy scalar fallback (0, 1, 2) used by existing probes/fixtures: keep default mask 0x03 (engine + default particle).
	uint v = isfinite(encoded) ? (uint)round(max(encoded, 0.0f)) : GPUPARTICLES_RECEIVE_LIGHTS_OTHER;
	uint policy = v <= 2u ? v : GPUPARTICLES_RECEIVE_LIGHTS_OTHER;
	return policy | ((GPUPARTICLES_LIGHT_CHANNEL_ENGINE | GPUPARTICLES_LIGHT_CHANNEL_DEFAULT_PARTICLE) << 8u);
}

uint GPUParticles_DecodeReceiveLights(float encoded)
{
	uint policy = GPUParticles_DecodeLightPayload(encoded) & 3u;
	return policy <= 2u ? policy : GPUPARTICLES_RECEIVE_LIGHTS_OTHER;
}

uint GPUParticles_DecodeLightCacheMode(float encoded)
{
	return (GPUParticles_DecodeLightPayload(encoded) >> 2u) & 3u;
}

bool GPUParticles_DecodeEmitsLight(float encoded)
{
	return (GPUParticles_DecodeLightPayload(encoded) & (1u << 4u)) != 0u;
}

bool GPUParticles_DecodeIsMesh(float encoded)
{
	return GPUParticles_HasPackedLightControl(encoded)
		? ((GPUParticles_DecodeLightPayload(encoded) & (1u << 5u)) != 0u)
		: false;
}

bool GPUParticles_DecodeAuthoredLit(float encoded)
{
	return (GPUParticles_DecodeLightPayload(encoded) & (1u << 6u)) != 0u;
}

uint GPUParticles_DecodeReceiveChannelMask(float encoded)
{
	return (GPUParticles_DecodeLightPayload(encoded) >> 8u) & 0xFFu;
}

// 0 means no local atlas slot assigned; non-zero value is (slotIndex + 1).
uint GPUParticles_DecodeLocalAtlasSlotPlusOne(float encoded)
{
	return (GPUParticles_DecodeLightPayload(encoded) >> 16u) & 0x7Fu;
}

// Bit 16 marks an explicit packed channel mask so raw 0/1/2 values remain valid for existing fixtures.
uint GPUParticles_PackReceiverWord(float encoded)
{
	uint policy = GPUParticles_DecodeReceiveLights(encoded);
	uint mask = GPUParticles_DecodeReceiveChannelMask(encoded);
	return (policy & 3u) | ((mask & 0xFFu) << 8u) | (1u << 16u);
}

void GPUParticles_DecodeReceiverWord(uint word, out uint policy, out uint receiveChannelMask)
{
	if ((word & (1u << 16u)) != 0u) {
		uint p = word & 3u;
		policy = p <= 2u ? p : GPUPARTICLES_RECEIVE_LIGHTS_OTHER;
		receiveChannelMask = (word >> 8u) & 0xFFu;
	} else {
		policy = word <= 2u ? word : GPUPARTICLES_RECEIVE_LIGHTS_OTHER;
		receiveChannelMask = GPUPARTICLES_LIGHT_CHANNEL_ALL;
	}
}

uint GPUParticles_EffectiveClusteredLights(uint cpuClustered, uint maxGpuClustered, StructuredBuffer<uint> totalCountBuf)
{
	uint n = 0u, s = 0u;
	totalCountBuf.GetDimensions(n, s);
	uint clampedMax = min(max(maxGpuClustered, cpuClustered), 1024u);
	if (clampedMax <= cpuClustered || n == 0u)
		return min(cpuClustered, 1024u);
	return clamp(totalCountBuf[0], cpuClustered, clampedMax);
}

uint GPUParticles_EffectiveReceiverChannelMask(GPUParticles_LightReceiverIdentity receiver)
{
	return (receiver.flags & 4u) != 0u ? receiver.receiveChannelMask : GPUPARTICLES_LIGHT_CHANNEL_ALL;
}

bool GPUParticles_AcceptEngineLight(GPUParticles_LightReceiverIdentity receiver)
{
	uint mask = GPUParticles_EffectiveReceiverChannelMask(receiver);
	return (mask & GPUPARTICLES_LIGHT_CHANNEL_ENGINE) != 0u;
}

bool GPUParticles_AcceptSceneLight(
	uint lightIndex,
	GPUParticles_LightReceiverIdentity receiver,
	uint ownerCapacity,
	StructuredBuffer<GPUParticles_SceneLightOwner> owners)
{
	if (receiver.policy == GPUPARTICLES_RECEIVE_LIGHTS_OFF)
		return false;
	uint n = 0u, s = 0u;
	owners.GetDimensions(n, s);
	uint limit = min(n, ownerCapacity);
	if (lightIndex >= limit)
		return false; // Fail-closed when owner metadata is unavailable
	GPUParticles_SceneLightOwner owner = owners[lightIndex];
	if ((owner.channelMask & GPUParticles_EffectiveReceiverChannelMask(receiver)) == 0u)
		return false;
	if ((receiver.flags & 2u) != 0u && owner.particleSlot == receiver.particleSlot)
		return false;
	if (receiver.policy == GPUPARTICLES_RECEIVE_LIGHTS_OTHER &&
		(receiver.flags & 1u) != 0u && owner.emitterIndex == receiver.emitterIndex)
		return false;
	return true;
}

bool GPUParticles_RouteSegCToVertex(float encoded)
{
	if (GPUParticles_DecodeLocalAtlasSlotPlusOne(encoded) != 0u)
		return false;
	uint policy = GPUParticles_DecodeReceiveLights(encoded);
	if (policy == GPUPARTICLES_RECEIVE_LIGHTS_OFF)
		return false;
	uint cacheMode = GPUParticles_DecodeLightCacheMode(encoded);
	uint receiveMask = GPUParticles_DecodeReceiveChannelMask(encoded);
	bool emitsLight = GPUParticles_DecodeEmitsLight(encoded);
	bool wantsCustomParticleChannel = (receiveMask & ~(GPUPARTICLES_LIGHT_CHANNEL_ENGINE | GPUPARTICLES_LIGHT_CHANNEL_DEFAULT_PARTICLE)) != 0u;
	bool wantsOtherOnlyWithEmit = (policy == GPUPARTICLES_RECEIVE_LIGHTS_OTHER) && emitsLight;
	bool wantsVertexDirectParticles = (cacheMode == GPUPARTICLES_CACHE_MODE_VERTEX_DIRECT) && ((receiveMask & ~GPUPARTICLES_LIGHT_CHANNEL_ENGINE) != 0u);
	return wantsVertexDirectParticles || wantsOtherOnlyWithEmit || wantsCustomParticleChannel;
}

#endif
