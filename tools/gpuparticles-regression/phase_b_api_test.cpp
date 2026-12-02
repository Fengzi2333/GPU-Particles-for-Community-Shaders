#include "GPUParticlesAPI.h"
#include "GPUParticlesRuntimeKernel.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <vector>

// Verify pure-C POD ABI constraints with zero STL/RE/DirectX types.
static_assert(std::is_standard_layout_v<GPUParticlesSpawnDesc>);
static_assert(std::is_standard_layout_v<GPUParticlesDynamicOverrides>);
static_assert(std::is_standard_layout_v<GPUParticlesAPI_v1>);
static_assert(std::is_standard_layout_v<GPUParticlesQueryInterfacePayload>);
static_assert(offsetof(GPUParticlesSpawnDesc, structSize) == 0);
static_assert(offsetof(GPUParticlesDynamicOverrides, structSize) == 0);
static_assert(offsetof(GPUParticlesAPI_v1, version) == 0);
static_assert(offsetof(GPUParticlesQueryInterfacePayload, requestedVersion) == 0);

using namespace GPUParticlesKernel;

namespace
{
	RuntimeKernel g_kernel(32);
	bool g_dataLoaded = false;

	bool MockIsReady() noexcept
	{
		return g_dataLoaded && g_kernel.Archetypes().Snapshot()->Size() > 0;
	}

	uint64_t MockSpawn(const GPUParticlesSpawnDesc* a_desc) noexcept
	{
		if (!MockIsReady() || !a_desc || a_desc->structSize < sizeof(GPUParticlesSpawnDesc) || !a_desc->presetName || !a_desc->presetName[0])
			return GPUPARTICLES_INVALID_TOKEN;
		SpawnRequest req{};
		req.presetName = a_desc->presetName;
		req.hostKind = static_cast<HostKind>(a_desc->hostKind);
		req.targetHandle = a_desc->targetRefHandle;
		if (a_desc->nodeName && a_desc->nodeName[0]) {
			req.nodeName = a_desc->nodeName;
			req.nodeNameHash = HashTag(req.nodeName);
		}
		if (a_desc->tag && a_desc->tag[0]) {
			req.hasTag = true;
			req.tagKey = { a_desc->targetRefHandle, HashTag(a_desc->tag) };
		}
		req.worldPos[0] = a_desc->worldPos[0];
		req.worldPos[1] = a_desc->worldPos[1];
		req.worldPos[2] = a_desc->worldPos[2];
		req.durationSeconds = a_desc->durationSeconds;
		return g_kernel.SpawnInstanceSync(req);
	}

	bool MockOverrides(uint64_t a_token, const GPUParticlesDynamicOverrides* a_ov) noexcept
	{
		if (!MockIsReady() || !a_ov || a_ov->structSize < sizeof(GPUParticlesDynamicOverrides))
			return false;
		DynamicOverrides ov{};
		ov.rateScale = a_ov->rateScale;
		std::memcpy(ov.colorTint, a_ov->colorTint, sizeof(ov.colorTint));
		ov.emissiveScale = a_ov->emissiveScale;
		std::memcpy(ov.worldPos, a_ov->worldPos, sizeof(ov.worldPos));
		ov.hasWorldPos = (a_ov->hasWorldPos != 0);
		ov.active = (a_ov->active != 0);
		return g_kernel.EnqueueOverrides(a_token, ov);
	}

	bool MockBurst(uint64_t a_token, uint32_t a_count) noexcept
	{
		return MockIsReady() && g_kernel.EnqueueBurst(a_token, a_count);
	}

	bool MockStop(uint64_t a_token, bool a_drain) noexcept
	{
		return MockIsReady() && g_kernel.EnqueueStop(a_token, a_drain);
	}
}

int main()
{
	const GPUParticlesAPI_v1 api{
		GPUPARTICLES_API_VERSION,
		sizeof(GPUParticlesAPI_v1),
		&MockIsReady,
		&MockSpawn,
		&MockOverrides,
		&MockBurst,
		&MockStop
	};

	// 1. Before kDataLoaded -> IsReady() == false, SpawnInstance returns kInvalidToken.
	GPUParticlesSpawnDesc desc{};
	desc.structSize = sizeof(desc);
	desc.presetName = "fire_pillar";
	desc.hostKind = GPUPARTICLES_HOST_OBJECT_NODE;
	desc.targetRefHandle = 0x1001u;
	desc.nodeName = "Weapon";
	desc.tag = "sword_flame";
	desc.durationSeconds = -1.0f;

	assert(!api.IsReady());
	assert(api.SpawnInstance(&desc) == GPUPARTICLES_INVALID_TOKEN);

	// 2. After kDataLoaded + pool configured -> same-frame Spawn -> Overrides -> Burst works in FIFO order.
	g_kernel.ConfigurePool(0u, 2u, 0u);
	std::vector<ArchetypeSummary> items{
		ArchetypeSummary{ .name = "fire_pillar", .requestedQuota = 256u, .quantizedQuota = 256u, .lifeMax = 1.0f }
	};
	g_kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));
	g_dataLoaded = true;
	assert(api.IsReady());

	const uint64_t tok = api.SpawnInstance(&desc);
	assert(tok != GPUPARTICLES_INVALID_TOKEN);

	GPUParticlesDynamicOverrides ov{};
	ov.structSize = sizeof(ov);
	ov.rateScale = 1.75f;
	ov.colorTint[0] = 0.2f; ov.colorTint[1] = 0.8f; ov.colorTint[2] = 1.0f; ov.colorTint[3] = 1.0f;
	ov.emissiveScale = 2.0f;
	ov.active = 1;
	assert(api.SetDynamicOverrides(tok, &ov));
	assert(api.TriggerBurst(tok, 48u));

	std::vector<PendingSlabClear> clears;
	bool fullWipe = false;
	g_kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
	const auto* rec = g_kernel.GetRecord(tok);
	assert(rec != nullptr);
	assert(rec->state == InstanceState::Active);
	assert(rec->nodeName == "Weapon");
	assert(rec->overrides.rateScale == 1.75f);
	assert(rec->pendingBurstCount == 48u);

	// 3. Stop(drain=true) -> Draining -> Reaped.
	assert(api.StopInstance(tok, true));
	g_kernel.ConsumeAndAdvance(0.5f, false, clears, fullWipe);
	assert(g_kernel.GetRecord(tok) != nullptr && g_kernel.GetRecord(tok)->state == InstanceState::Draining);
	g_kernel.ConsumeAndAdvance(0.6f, false, clears, fullWipe);
	assert(g_kernel.GetRecord(tok) == nullptr);

	std::printf("PHASE_B_API_TESTS=PASS\n");
	return 0;
}
