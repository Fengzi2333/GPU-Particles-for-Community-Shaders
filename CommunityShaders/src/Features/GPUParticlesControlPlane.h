#pragma once

#include <cstring>

namespace GPUParticlesControlPlane
{
	inline uint32_t RefToRawHandle(RE::TESObjectREFR* a_ref) noexcept
	{
		if (!a_ref)
			return 0u;
		const auto handle = a_ref->CreateRefHandle();
		return handle.native_handle();
	}

	inline RE::NiPointer<RE::TESObjectREFR> RawHandleToRef(uint32_t a_rawHandle) noexcept
	{
		if (a_rawHandle == 0u)
			return nullptr;
		static_assert(sizeof(RE::ObjectRefHandle) == sizeof(uint32_t));
		RE::ObjectRefHandle handle{};
		std::memcpy(&handle, &a_rawHandle, sizeof(uint32_t));
		return handle.get();
	}

	inline bool ApiIsReady() noexcept
	{
		return globals::features::gpuParticles.IsControlPlaneReady();
	}

	inline uint64_t ApiSpawn(const GPUParticlesSpawnDesc* a_desc) noexcept
	{
		return globals::features::gpuParticles.ApiSpawnInstance(a_desc);
	}

	inline bool ApiOverrides(uint64_t a_token, const GPUParticlesDynamicOverrides* a_overrides) noexcept
	{
		return globals::features::gpuParticles.ApiSetDynamicOverrides(a_token, a_overrides);
	}

	inline bool ApiBurst(uint64_t a_token, uint32_t a_count) noexcept
	{
		return globals::features::gpuParticles.ApiTriggerBurst(a_token, a_count);
	}

	inline bool ApiStop(uint64_t a_token, bool a_drain) noexcept
	{
		return globals::features::gpuParticles.ApiStopInstance(a_token, a_drain);
	}

	inline bool PapyrusPlayOneShotFn(RE::StaticFunctionTag*, RE::BSFixedString a_preset, RE::TESObjectREFR* a_target, RE::BSFixedString a_nodeName, float a_duration)
	{
		return globals::features::gpuParticles.PapyrusPlayOneShot(
			a_preset.c_str() ? a_preset.c_str() : "",
			a_target,
			a_nodeName.c_str() ? a_nodeName.c_str() : "",
			a_duration);
	}

	inline bool PapyrusPlayOneShotAtPositionFn(RE::StaticFunctionTag*, RE::BSFixedString a_preset, float a_x, float a_y, float a_z, float a_duration)
	{
		return globals::features::gpuParticles.PapyrusPlayOneShotAtPosition(
			a_preset.c_str() ? a_preset.c_str() : "",
			a_x, a_y, a_z, a_duration);
	}

	inline bool PapyrusAttachFn(RE::StaticFunctionTag*, RE::BSFixedString a_preset, RE::TESObjectREFR* a_target, RE::BSFixedString a_nodeName, RE::BSFixedString a_tag)
	{
		return globals::features::gpuParticles.PapyrusAttach(
			a_preset.c_str() ? a_preset.c_str() : "",
			a_target,
			a_nodeName.c_str() ? a_nodeName.c_str() : "",
			a_tag.c_str() ? a_tag.c_str() : "");
	}

	inline bool PapyrusDetachFn(RE::StaticFunctionTag*, RE::TESObjectREFR* a_target, RE::BSFixedString a_tag, bool a_drain)
	{
		return globals::features::gpuParticles.PapyrusDetach(
			a_target,
			a_tag.c_str() ? a_tag.c_str() : "",
			a_drain);
	}

	inline bool PapyrusTriggerBurstFn(RE::StaticFunctionTag*, RE::TESObjectREFR* a_target, RE::BSFixedString a_tag, int32_t a_count)
	{
		return globals::features::gpuParticles.PapyrusTriggerBurst(
			a_target,
			a_tag.c_str() ? a_tag.c_str() : "",
			a_count);
	}
}

uint32_t GPUParticles::ComputeStaticTotalSlots() const
{
	uint32_t total = 0;
	for (const auto& emitter : emitters)
		if (emitter.quota != 0)
			total = std::max(total, emitter.slotBase + emitter.quota);
	return total;
}

uint32_t GPUParticles::ComputeDynamicSuperblocks(uint32_t a_staticSlots) const
{
	const uint32_t capacity = GetParticleCapacity();
	if (capacity < GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots)
		return 0u;
	// Reserve up to kDefaultDynamicSuperblocks (16,384 slots = 1 MiB) while staying within kMaxParticleCapacity.
	const uint32_t maxExtra = (kMaxParticleCapacity > a_staticSlots) ? (kMaxParticleCapacity - a_staticSlots) / GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots : 0u;
	return std::min(kDefaultDynamicSuperblocks, maxExtra);
}

bool GPUParticles::IsControlPlaneReady() const noexcept
{
	return loaded && settings.Enabled && dynamicSuperblocks > 0 && runtimeKernel.Archetypes().Snapshot()->Size() > 0;
}

uint64_t GPUParticles::ApiSpawnInstance(const GPUParticlesSpawnDesc* a_desc) noexcept
{
	try {
		if (!IsControlPlaneReady() || !a_desc || a_desc->structSize < sizeof(GPUParticlesSpawnDesc) || !a_desc->presetName || a_desc->presetName[0] == '\0')
			return GPUPARTICLES_INVALID_TOKEN;

		GPUParticlesKernel::SpawnRequest req{};
		req.presetName = a_desc->presetName;
		switch (a_desc->hostKind) {
		case GPUPARTICLES_HOST_OBJECT_REF:
			req.hostKind = GPUParticlesKernel::HostKind::ObjectRefHandle;
			break;
		case GPUPARTICLES_HOST_OBJECT_NODE:
			req.hostKind = GPUParticlesKernel::HostKind::ObjectRefNode;
			break;
		case GPUPARTICLES_HOST_ACTIVE_EFFECT:
			req.hostKind = GPUParticlesKernel::HostKind::ActiveEffectTriple;
			break;
		default:
			req.hostKind = GPUParticlesKernel::HostKind::WorldPosition;
			break;
		}
		req.targetHandle = a_desc->targetRefHandle;
		if (a_desc->nodeName && a_desc->nodeName[0] != '\0') {
			req.nodeName = a_desc->nodeName;
			req.nodeNameHash = GPUParticlesKernel::HashTag(req.nodeName);
		}
		req.effectKey = { a_desc->targetRefHandle, a_desc->effectUniqueId, a_desc->effectFormId };
		if (a_desc->tag && a_desc->tag[0] != '\0') {
			req.hasTag = true;
			req.tagKey = { a_desc->targetRefHandle, GPUParticlesKernel::HashTag(a_desc->tag) };
		}
		req.worldPos[0] = a_desc->worldPos[0];
		req.worldPos[1] = a_desc->worldPos[1];
		req.worldPos[2] = a_desc->worldPos[2];
		req.hasInitialWorldPos =
			(req.hostKind == GPUParticlesKernel::HostKind::WorldPosition) ||
			(a_desc->worldPos[0] != 0.0f || a_desc->worldPos[1] != 0.0f || a_desc->worldPos[2] != 0.0f);
		if (!req.hasInitialWorldPos && req.targetHandle != 0u) {
			if (auto ref = GPUParticlesControlPlane::RawHandleToRef(req.targetHandle)) {
				const auto p = ref->GetPosition();
				req.worldPos[0] = p.x;
				req.worldPos[1] = p.y;
				req.worldPos[2] = p.z;
				req.hasInitialWorldPos = true;
			}
		}
		req.durationSeconds = a_desc->durationSeconds;
		return runtimeKernel.SpawnInstanceSync(req);
	} catch (...) {
		return GPUPARTICLES_INVALID_TOKEN;
	}
}

bool GPUParticles::ApiSetDynamicOverrides(uint64_t a_token, const GPUParticlesDynamicOverrides* a_overrides) noexcept
{
	try {
		if (!IsControlPlaneReady() || !a_overrides || a_overrides->structSize < sizeof(GPUParticlesDynamicOverrides))
			return false;
		GPUParticlesKernel::DynamicOverrides ov{};
		ov.rateScale = a_overrides->rateScale;
		for (int i = 0; i < 4; ++i)
			ov.colorTint[i] = a_overrides->colorTint[i];
		ov.emissiveScale = a_overrides->emissiveScale;
		for (int i = 0; i < 3; ++i)
			ov.worldPos[i] = a_overrides->worldPos[i];
		ov.hasWorldPos = (a_overrides->hasWorldPos != 0);
		ov.active = (a_overrides->active != 0);
		return runtimeKernel.EnqueueOverrides(a_token, ov);
	} catch (...) {
		return false;
	}
}

bool GPUParticles::ApiTriggerBurst(uint64_t a_token, uint32_t a_count) noexcept
{
	try {
		if (!IsControlPlaneReady())
			return false;
		return runtimeKernel.EnqueueBurst(a_token, a_count);
	} catch (...) {
		return false;
	}
}

bool GPUParticles::ApiStopInstance(uint64_t a_token, bool a_drain) noexcept
{
	try {
		if (!IsControlPlaneReady())
			return false;
		return runtimeKernel.EnqueueStop(a_token, a_drain);
	} catch (...) {
		return false;
	}
}

bool GPUParticles::PapyrusPlayOneShot(std::string_view a_preset, RE::TESObjectREFR* a_target, std::string_view a_nodeName, float a_duration)
{
	if (!IsControlPlaneReady() || a_preset.empty() || !a_target)
		return false;
	const std::string presetStr(a_preset);
	const std::string nodeStr(a_nodeName);
	GPUParticlesSpawnDesc desc{};
	desc.structSize = sizeof(desc);
	desc.presetName = presetStr.c_str();
	desc.hostKind = nodeStr.empty() ? GPUParticlesHostKind::GPUPARTICLES_HOST_OBJECT_REF : GPUParticlesHostKind::GPUPARTICLES_HOST_OBJECT_NODE;
	desc.targetRefHandle = GPUParticlesControlPlane::RefToRawHandle(a_target);
	desc.nodeName = nodeStr.empty() ? nullptr : nodeStr.c_str();
	desc.durationSeconds = (a_duration > 0.0f) ? a_duration : 0.25f;
	const uint64_t token = ApiSpawnInstance(&desc);
	if (token == GPUPARTICLES_INVALID_TOKEN)
		return false;
	if (const auto* arch = runtimeKernel.Archetypes().Snapshot()->Find(presetStr)) {
		if (arch->requestedQuota > 0) {
			const uint32_t burstCount = std::min(arch->requestedQuota, 64u);
			ApiTriggerBurst(token, burstCount);
		}
	}
	return true;
}

bool GPUParticles::PapyrusPlayOneShotAtPosition(std::string_view a_preset, float a_x, float a_y, float a_z, float a_duration)
{
	if (!IsControlPlaneReady() || a_preset.empty())
		return false;
	const std::string presetStr(a_preset);
	GPUParticlesSpawnDesc desc{};
	desc.structSize = sizeof(desc);
	desc.presetName = presetStr.c_str();
	desc.hostKind = GPUParticlesHostKind::GPUPARTICLES_HOST_WORLD_POSITION;
	desc.worldPos[0] = a_x;
	desc.worldPos[1] = a_y;
	desc.worldPos[2] = a_z;
	desc.durationSeconds = (a_duration > 0.0f) ? a_duration : 0.25f;
	const uint64_t token = ApiSpawnInstance(&desc);
	if (token == GPUPARTICLES_INVALID_TOKEN)
		return false;
	if (const auto* arch = runtimeKernel.Archetypes().Snapshot()->Find(presetStr)) {
		if (arch->requestedQuota > 0) {
			ApiTriggerBurst(token, std::min(arch->requestedQuota, 64u));
		}
	}
	return true;
}

bool GPUParticles::PapyrusAttach(std::string_view a_preset, RE::TESObjectREFR* a_target, std::string_view a_nodeName, std::string_view a_tag)
{
	if (!IsControlPlaneReady() || a_preset.empty() || !a_target || a_tag.empty())
		return false;
	const std::string presetStr(a_preset);
	const std::string nodeStr(a_nodeName);
	const std::string tagStr(a_tag);
	GPUParticlesSpawnDesc desc{};
	desc.structSize = sizeof(desc);
	desc.presetName = presetStr.c_str();
	desc.hostKind = nodeStr.empty() ? GPUParticlesHostKind::GPUPARTICLES_HOST_OBJECT_REF : GPUParticlesHostKind::GPUPARTICLES_HOST_OBJECT_NODE;
	desc.targetRefHandle = GPUParticlesControlPlane::RefToRawHandle(a_target);
	desc.nodeName = nodeStr.empty() ? nullptr : nodeStr.c_str();
	desc.tag = tagStr.c_str();
	desc.durationSeconds = -1.0f;
	return ApiSpawnInstance(&desc) != GPUPARTICLES_INVALID_TOKEN;
}

bool GPUParticles::PapyrusDetach(RE::TESObjectREFR* a_target, std::string_view a_tag, bool a_drain)
{
	if (!IsControlPlaneReady() || !a_target || a_tag.empty())
		return false;
	const GPUParticlesKernel::TagKey key{
		GPUParticlesControlPlane::RefToRawHandle(a_target),
		GPUParticlesKernel::HashTag(a_tag) };
	runtimeKernel.EnqueueStopByTag(key, a_drain);
	return true;
}

bool GPUParticles::PapyrusTriggerBurst(RE::TESObjectREFR* a_target, std::string_view a_tag, int32_t a_count)
{
	if (!IsControlPlaneReady() || !a_target || a_tag.empty())
		return false;
	const GPUParticlesKernel::TagKey key{
		GPUParticlesControlPlane::RefToRawHandle(a_target),
		GPUParticlesKernel::HashTag(a_tag) };
	const uint32_t targetRaw = key.targetHandle;
	for (const auto& rec : runtimeKernel.Instances()) {
		if (rec.state == GPUParticlesKernel::InstanceState::Active && rec.hasTag &&
			rec.tagKey.targetHandle == targetRaw && rec.tagKey.tagHash == key.tagHash) {
			uint32_t count = a_count > 0 ? static_cast<uint32_t>(a_count) : 32u;
			return runtimeKernel.EnqueueBurst(rec.token, count);
		}
	}
	return false;
}

const GPUParticlesAPI_v1* GPUParticles::GetAPI() noexcept
{
	static const GPUParticlesAPI_v1 kApi{
		GPUPARTICLES_API_VERSION,
		sizeof(GPUParticlesAPI_v1),
		&GPUParticlesControlPlane::ApiIsReady,
		&GPUParticlesControlPlane::ApiSpawn,
		&GPUParticlesControlPlane::ApiOverrides,
		&GPUParticlesControlPlane::ApiBurst,
		&GPUParticlesControlPlane::ApiStop
	};
	return &kApi;
}

bool GPUParticles::RegisterPapyrusFunctions(RE::BSScript::IVirtualMachine* a_vm)
{
	if (!a_vm)
		return false;
	a_vm->RegisterFunction("PlayOneShot", "GPUParticles", GPUParticlesControlPlane::PapyrusPlayOneShotFn);
	a_vm->RegisterFunction("PlayOneShotAtPosition", "GPUParticles", GPUParticlesControlPlane::PapyrusPlayOneShotAtPositionFn);
	a_vm->RegisterFunction("Attach", "GPUParticles", GPUParticlesControlPlane::PapyrusAttachFn);
	a_vm->RegisterFunction("Detach", "GPUParticles", GPUParticlesControlPlane::PapyrusDetachFn);
	a_vm->RegisterFunction("TriggerBurst", "GPUParticles", GPUParticlesControlPlane::PapyrusTriggerBurstFn);
	logger::info("[GPU Particles] Registered 5 Papyrus native global functions on script 'GPUParticles'");
	return true;
}

bool GPUParticles::ResolveDynamicHostPosition(const GPUParticlesKernel::InstanceRecord& a_rec, float3& a_outPos) const
{
	if (a_rec.hostKind == GPUParticlesKernel::HostKind::WorldPosition || a_rec.overrides.hasWorldPos) {
		a_outPos = float3(a_rec.overrides.worldPos[0], a_rec.overrides.worldPos[1], a_rec.overrides.worldPos[2]);
		return true;
	}
	auto ref = GPUParticlesControlPlane::RawHandleToRef(a_rec.targetHandle);
	if (!ref)
		return false;

	if (a_rec.hostKind == GPUParticlesKernel::HostKind::ObjectRefNode && !a_rec.nodeName.empty()) {
		RE::NiAVObject* root = nullptr;
		if (auto* player = RE::PlayerCharacter::GetSingleton(); ref.get() == player) {
			// Symmetric 1P/3P skeleton resolution (1-33-4).
			const bool thirdPerson = player->Is3rdPersonVisible();
			root = player->Get3D(!thirdPerson);
			if (!root)
				root = player->Get3D(thirdPerson);
		} else {
			root = ref->Get3D();
		}
		if (root) {
			if (auto* node = root->GetObjectByName(a_rec.nodeName)) {
				const auto& p = node->world.translate;
				a_outPos = float3(p.x, p.y, p.z);
				return true;
			}
		}
	}

	const auto p = ref->GetPosition();
	a_outPos = float3(p.x, p.y, p.z);
	return true;
}

bool GPUParticles::IsUnifiedBatchedStaticEmitter(uint32_t a_emitterIndex) const noexcept
{
	if (a_emitterIndex >= emitters.size())
		return false;
	const auto& def = emitters[a_emitterIndex];
	if (def.quota == 0u ||
		!GPUParticlesBatch::IsAnalyticFastPath(static_cast<uint32_t>(def.shape.type)) ||
		def.contactBase != UINT32_MAX ||
		def.contact.mode != GPUParticlesContact::Mode::Off ||
		def.sourceVelocityScale != 0.0f ||
		def.attachRotateDirection ||
		def.triggerEvent != GPUParticlesNativeInputs::TriggerEvent::None) {
		return false;
	}
	if (def.renderMode == RenderMode::Billboard)
		return true;
	if (def.renderMode == RenderMode::CrossBillboard)
		return CrossReady();
	if (def.renderMode == RenderMode::Mesh) {
		return MeshReady(a_emitterIndex) &&
			meshRuntime && meshRuntime->committed && meshRuntime->states &&
			meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex);
	}
	return false;
}

void GPUParticles::PrepareAndRunDynamicBatchedUpdate(
	ID3D11DeviceContext* a_context,
	float a_simDt,
	bool a_paused,
	const std::vector<GPUParticlesKernel::PendingSlabClear>& a_clears,
	bool a_fullWipe)
{
	if (!a_context || !particleBuffer || !deadListBuffer || !deadCountBuffer)
		return;

	if (clearSlabCS && clearSlabCB) {
		if (a_fullWipe && dynamicSuperblocks > 0) {
			ExecuteClearSlab(a_context, dynamicSlotBase,
				dynamicSuperblocks * GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots,
				dynamicDeadCountBase, false);
		}
		for (const auto& clear : a_clears) {
			ExecuteClearSlab(a_context, clear.slotBase, clear.quota, clear.deadCountIndex, clear.resetDeadCount, clear.logicalQuota);
		}
	}

	dynamicSimDataScratch.clear();
	dynamicEmitPrefixScratch.clear();
	dynamicActiveSlabsScratch.clear();
	dynamicRenderDataScratch.clear();
	dynamicRenderParticipants.clear();
	dynamicTotalFastSpawns = 0;
	staticUpdatedByUnifiedBatch.assign(emitters.size(), 0u);

	bool hasPinnedStatic = false;
	if (!a_paused && a_simDt > 0.0f) {
		for (uint32_t ei = 0; ei < static_cast<uint32_t>(emitters.size()); ++ei) {
			if (IsUnifiedBatchedStaticEmitter(ei)) {
				hasPinnedStatic = true;
				break;
			}
		}
	}
	const bool hasDynamicLive = (dynamicSuperblocks > 0 && runtimeKernel.ActiveOrDrainingCount() > 0);
	if (!hasPinnedStatic && !hasDynamicLive)
		return;

	// Build unified InstanceSimData table: [0..staticCount-1] pinned static + [staticCount..simTableCapacity-1] dynamic.
	const uint32_t staticCount = static_cast<uint32_t>(emitters.size());
	const auto& instances = runtimeKernel.Instances();
	const uint32_t instanceCapacity = (dynamicSuperblocks > 0) ? static_cast<uint32_t>(instances.size()) : 0u;
	const uint32_t simTableCapacity = staticCount + instanceCapacity;
	dynamicSimDataScratch.resize(simTableCapacity);
	if (hasDynamicLive)
		dynamicRenderDataScratch.resize(instanceCapacity);

	if (hasPinnedStatic) {
		for (uint32_t ei = 0; ei < staticCount; ++ei) {
			if (!IsUnifiedBatchedStaticEmitter(ei))
				continue;
			auto& def = emitters[ei];
			const float3 worldPos = ResolveWorldOrigin(def);
			if (!def.emitterInitialized) {
				def.previousWorldPosition = worldPos;
				def.emitterInitialized = true;
			}
			const float3 prevPos = def.previousWorldPosition;
			const float travelDistance = (worldPos - prevPos).Length();
			const float surfaceArea = def.spawnRateArea > 0.0f ? ResolveEmissionSurfaceArea(def, ei) : 0.0f;
			const uint64_t manualBurst = static_cast<uint64_t>(def.pendingManualBursts) * static_cast<uint64_t>(def.burstCount);
			def.pendingManualBursts = 0;
			GPUParticlesKernel::EmissionClockState clock{ def.emissionAccumulator, def.burstTimer, def.burstsFired };
			const uint32_t spawnCount = AdvanceEmissionSchedule(
				def, clock, a_simDt, travelDistance, surfaceArea, 1.0f, def.quota, manualBurst).totalSpawnCount;
			def.emissionAccumulator = clock.accumulator;
			def.burstTimer = clock.burstTimer;
			def.burstsFired = clock.burstsFired;
			def.lastSpawnCount = spawnCount;
			def.previousWorldPosition = worldPos;

			auto& sim = dynamicSimDataScratch[ei];
			sim.positionAndRadius[0] = worldPos.x;
			sim.positionAndRadius[1] = worldPos.y;
			sim.positionAndRadius[2] = worldPos.z;
			sim.positionAndRadius[3] = def.radius;
			sim.prevPositionAndSpread[0] = prevPos.x;
			sim.prevPositionAndSpread[1] = prevPos.y;
			sim.prevPositionAndSpread[2] = prevPos.z;
			sim.prevPositionAndSpread[3] = def.spread;
			sim.directionAndSpeedMin[0] = def.direction.x;
			sim.directionAndSpeedMin[1] = def.direction.y;
			sim.directionAndSpeedMin[2] = def.direction.z;
			sim.directionAndSpeedMin[3] = def.speedMin;
			sim.gravityAndSpeedMax[0] = def.gravity.x;
			sim.gravityAndSpeedMax[1] = def.gravity.y;
			sim.gravityAndSpeedMax[2] = def.gravity.z;
			sim.gravityAndSpeedMax[3] = def.speedMax;
			sim.lifeAndShapeBias[0] = def.lifeMin;
			sim.lifeAndShapeBias[1] = def.lifeMax;
			sim.lifeAndShapeBias[2] = def.shape.surfaceBias;
			sim.lifeAndShapeBias[3] = def.shape.height;
			sim.halfExtentsAndJitter[0] = def.shape.halfExtents.x;
			sim.halfExtentsAndJitter[1] = def.shape.halfExtents.y;
			sim.halfExtentsAndJitter[2] = def.shape.halfExtents.z;
			sim.halfExtentsAndJitter[3] = def.shape.jitter;
			sim.slotParams[0] = def.slotBase;
			sim.slotParams[1] = def.quota;
			sim.slotParams[2] = ei;
			sim.slotParams[3] = ei;
			sim.shapeParams[0] = static_cast<uint32_t>(def.shape.type);
			sim.shapeParams[1] = def.shape.mode;
			sim.shapeParams[2] = spawnCount;
			sim.shapeParams[3] = ei;
			sim.overrides[0] = 1.0f;
			sim.overrides[1] = 1.0f;
			sim.overrides[2] = 1.0f;
			sim.overrides[3] = def.sizeJitter ? std::clamp(def.sizeJitterRange, 0.0f, 0.99f) : 0.0f;

			staticUpdatedByUnifiedBatch[ei] = 1u;
		}
	}

	std::vector<GPUParticlesKernel::PendingSlabClear> hostLostClears;
	auto& mutableInstances = runtimeKernel.MutableInstances();

	if (hasDynamicLive) {
		for (uint32_t slot = 0; slot < instanceCapacity; ++slot) {
		auto& rec = mutableInstances[slot];
		if (rec.state != GPUParticlesKernel::InstanceState::Active &&
			rec.state != GPUParticlesKernel::InstanceState::Draining &&
			rec.state != GPUParticlesKernel::InstanceState::PendingAsset)
			continue;

		// Find matching EmitterDefinition for appearance/shape parameters.
		const EmitterDefinition* def = nullptr;
		uint32_t presetIndex = 0xFFFFFFFFu;
		for (uint32_t ei = 0; ei < static_cast<uint32_t>(emitters.size()); ++ei) {
			if (emitters[ei].name == rec.presetName) {
				def = &emitters[ei];
				presetIndex = ei;
				break;
			}
		}
		if (!def)
			continue;

		if (rec.state == GPUParticlesKernel::InstanceState::PendingAsset) {
			if ((def->renderMode == RenderMode::Mesh && MeshReady(presetIndex)) ||
				def->renderMode == RenderMode::Volume) {
				runtimeKernel.PromotePendingAsset(rec.token);
			} else {
				continue;
			}
		}

		float3 worldPos{};
		if (!ResolveDynamicHostPosition(rec, worldPos)) {
			if (rec.state == GPUParticlesKernel::InstanceState::Active) {
				runtimeKernel.MarkHostLost(rec.token, hostLostClears);
			}
			if (rec.hasLastWorldPos) {
				worldPos = float3(rec.lastWorldPos[0], rec.lastWorldPos[1], rec.lastWorldPos[2]);
			} else {
				continue;
			}
		}

		const bool hadPrevPos = rec.hasLastWorldPos;
		const float3 prevPos = hadPrevPos ? float3(rec.lastWorldPos[0], rec.lastWorldPos[1], rec.lastWorldPos[2]) : worldPos;
		rec.lastWorldPos[0] = worldPos.x;
		rec.lastWorldPos[1] = worldPos.y;
		rec.lastWorldPos[2] = worldPos.z;
		rec.hasLastWorldPos = true;

		const uint32_t logicalQuota = rec.EffectiveQuota();
		const bool isCpuNativeContact = (rec.simBackend == GPUParticlesKernel::SimBackend::CpuNativePick);
		const bool isDrainOnly = (rec.simBackend == GPUParticlesKernel::SimBackend::DrainOnly);
		uint32_t spawnCount = 0;
		if (!isCpuNativeContact && !isDrainOnly &&
			rec.state == GPUParticlesKernel::InstanceState::Active && rec.overrides.active && !a_paused && a_simDt > 0.0f) {
			const float travelDistance = hadPrevPos ? (worldPos - prevPos).Length() : 0.0f;
			const float surfaceArea = def->spawnRateArea > 0.0f ? ResolveEmissionSurfaceArea(*def, presetIndex) : 0.0f;
			const uint64_t manualBurst = static_cast<uint64_t>(rec.pendingBurstCount);
			rec.pendingBurstCount = 0;
			spawnCount = AdvanceEmissionSchedule(
				*def, rec.emissionClock, a_simDt, travelDistance, surfaceArea,
				rec.overrides.rateScale, logicalQuota, manualBurst).totalSpawnCount;
		}

		const uint32_t globalInstanceId = DynamicInstanceBase() + slot;
		auto& sim = dynamicSimDataScratch[globalInstanceId];
		sim.positionAndRadius[0] = worldPos.x;
		sim.positionAndRadius[1] = worldPos.y;
		sim.positionAndRadius[2] = worldPos.z;
		sim.positionAndRadius[3] = def->radius;
		sim.prevPositionAndSpread[0] = prevPos.x;
		sim.prevPositionAndSpread[1] = prevPos.y;
		sim.prevPositionAndSpread[2] = prevPos.z;
		sim.prevPositionAndSpread[3] = def->spread;
		sim.directionAndSpeedMin[0] = def->direction.x;
		sim.directionAndSpeedMin[1] = def->direction.y;
		sim.directionAndSpeedMin[2] = def->direction.z;
		sim.directionAndSpeedMin[3] = def->speedMin;
		sim.gravityAndSpeedMax[0] = def->gravity.x;
		sim.gravityAndSpeedMax[1] = def->gravity.y;
		sim.gravityAndSpeedMax[2] = def->gravity.z;
		sim.gravityAndSpeedMax[3] = def->speedMax;
		sim.lifeAndShapeBias[0] = def->lifeMin;
		sim.lifeAndShapeBias[1] = def->lifeMax;
		sim.lifeAndShapeBias[2] = def->shape.surfaceBias;
		sim.lifeAndShapeBias[3] = def->shape.height;
		sim.halfExtentsAndJitter[0] = def->shape.halfExtents.x;
		sim.halfExtentsAndJitter[1] = def->shape.halfExtents.y;
		sim.halfExtentsAndJitter[2] = def->shape.halfExtents.z;
		sim.halfExtentsAndJitter[3] = def->shape.jitter;
		sim.slotParams[0] = rec.slab.slotBase;
		sim.slotParams[1] = logicalQuota;
		sim.slotParams[2] = globalInstanceId;
		sim.slotParams[3] = dynamicDeadCountBase + slot;
		sim.shapeParams[0] = static_cast<uint32_t>(def->shape.type);
		sim.shapeParams[1] = def->shape.mode;
		sim.shapeParams[2] = spawnCount;
		sim.shapeParams[3] = globalInstanceId;
		sim.overrides[0] = rec.overrides.rateScale;
		sim.overrides[1] = rec.overrides.emissiveScale;
		sim.overrides[2] = (rec.state == GPUParticlesKernel::InstanceState::Active && rec.overrides.active) ? 1.0f : 0.0f;
		sim.overrides[3] = def->sizeJitter ? std::clamp(def->sizeJitterRange, 0.0f, 0.99f) : 0.0f;

		auto& rd = dynamicRenderDataScratch[slot];
		for (uint32_t k = 0; k < 4; ++k) {
			rd.sizeKeys[k] = float4(def->sizeKeys[k] * settings.Scale, 0.0f, 0.0f, 0.0f);
			rd.colorKeys[k] = float4(
				def->colorKeys[k].x * rec.overrides.colorTint[0],
				def->colorKeys[k].y * rec.overrides.colorTint[1],
				def->colorKeys[k].z * rec.overrides.colorTint[2],
				def->colorKeys[k].w * rec.overrides.colorTint[3]);
		}
		rd.position = float4(worldPos.x, worldPos.y, worldPos.z, 0.0f);
		rd.softParams = float4(def->softness, def->softenNearFade, 0.0f, 0.0f);
		rd.slotParams = uint4(def->textureIndex, globalInstanceId, rec.slab.slotBase, logicalQuota);
		rd.uvScale = float4(def->uvScale.x, def->uvScale.y, 0.0f, 0.0f);
		rd.lightParams = float4(0.0f, 0.0f,
			EmitterDefinition::PackLightControlPayload(
				def->sceneLight.receiveParticleLights,
				def->sceneLight.lightCacheMode,
				def->sceneLight.emitLight,
				def->renderMode == RenderMode::Mesh,
				def->litAmount > 0.0f,
				def->sceneLight.receiveLightMask),
			0.0f);
		rd.materialBaseOpacity = float4(def->material.baseColor[0], def->material.baseColor[1], def->material.baseColor[2], def->material.opacity);
		rd.materialEmission = float4(def->material.emissionColor[0], def->material.emissionColor[1], def->material.emissionColor[2],
			def->material.emissionStrength * rec.overrides.emissiveScale);
		rd.materialParams = float4(def->material.opticalDepth,
			static_cast<float>(GPUParticlesMaterial::SourceFlags(def->material, def->textureIndex != kNoTexture)), def->additivity, def->sceneLight.dirWrap);
		rd.materialTextureIndices = uint4(def->materialTextureIndices[0], def->materialTextureIndices[1],
			def->materialTextureIndices[2], def->materialTextureIndices[3]);

		GPUParticlesBatch::DynamicRenderParticipant participant{};
		participant.slot = slot;
		participant.globalInstanceId = globalInstanceId;
		participant.slotBase = rec.slab.slotBase;
		participant.quota = logicalQuota;
		participant.renderMode = static_cast<uint32_t>(def->renderMode);
		participant.presetEmitterIndex = presetIndex;
		participant.sidecarKind = static_cast<uint8_t>(rec.sidecarKind);
		participant.sidecarSlabBase = rec.sidecarSlab.valid ? rec.sidecarSlab.slotBase : GPUParticlesBatch::kSlabMetaNoSidecar;
		if (def->renderMode == RenderMode::CrossBillboard &&
			rec.sidecarKind == GPUParticlesKernel::SidecarKind::CrossState &&
			rec.sidecarSlab.valid && rec.sidecarSlab.quota >= rec.slab.quota) {
			participant.crossPlanes = std::max(1u, def->cross.planeCount);
		} else {
			participant.crossPlanes = 0u;
		}
		if (def->renderMode == RenderMode::Mesh &&
			rec.sidecarKind == GPUParticlesKernel::SidecarKind::MeshState &&
			rec.sidecarSlab.valid && rec.sidecarSlab.quota >= rec.slab.quota &&
			MeshReady(presetIndex) && presetIndex < meshRuntime->drawRows.size()) {
			participant.meshTriangles = meshRuntime->drawRows[presetIndex].y;
		} else {
			participant.meshTriangles = 0u;
		}
		participant.occlude = EmitterOccluded(*def);
		participant.draining = rec.state == GPUParticlesKernel::InstanceState::Draining;
		participant.isOpaque = (def->blendMode == BlendMode::Opaque);
		participant.litAmount = def->litAmount;
		participant.receiveParticleLights = def->sceneLight.receiveParticleLights;
		participant.receiveLightMask = def->sceneLight.receiveLightMask;
		participant.lightCacheMode = def->sceneLight.lightCacheMode;
		participant.emitsLight = def->sceneLight.emitLight;
		participant.dirWrap = def->sceneLight.dirWrap;
		if (def->renderMode == RenderMode::Ribbon && ribbonRuntime.available) {
			for (size_t d = 0; d < ribbonRuntime.dynamicBindings.size(); ++d) {
				const auto& b = ribbonRuntime.dynamicBindings[d];
				if (b.active && b.token == rec.token) {
					const uint32_t dense = ribbonRuntime.staticFlowCount + static_cast<uint32_t>(d);
					if (dense < ribbonRuntime.flows.size()) {
						const auto& flowData = ribbonRuntime.flows[dense].data;
						participant.ribbonDense = dense;
						participant.ribbonEntries = flowData.ranges.y * flowData.render.z;
					}
					break;
				}
			}
		}
		dynamicRenderParticipants.push_back(participant);
		}
	}

	if (clearSlabCS && clearSlabCB) {
		for (const auto& clear : hostLostClears) {
			ExecuteClearSlab(a_context, clear.slotBase, clear.quota, clear.deadCountIndex, clear.resetDeadCount, clear.logicalQuota);
		}
	}

	// Partition active instances (pinned static + dynamic) into Billboard vs CrossBillboard vs Mesh buckets.
	// ParticleChain dynamic Ribbons share billboardSimScratch for unified Phase 2 SimulateBatchedCS,
	// while Phase 1 (EmitCS with birth receipts) and Phase 3 (FinishDynamicRibbonChain) bracket it.
	instanceLocalAtlasSlotPlusOne.assign(simTableCapacity, 0u);
	frameLocalAtlasSlots.clear();
	auto assignLocalAtlasSlot = [&](uint32_t globalInstanceId, RenderMode mode, float litAmount, uint32_t cacheMode,
									uint32_t receivePolicy, uint32_t receiveMask, const float3& worldPos, float fallbackRadius) {
		if (globalInstanceId >= simTableCapacity || mode == RenderMode::Volume || mode == RenderMode::Mesh ||
			litAmount <= 0.0f || cacheMode != 3u)
			return;
		if (frameLocalAtlasSlots.size() >= GPUParticlesLightProxy::kMaxLocalAtlasSlots)
			return;
		const uint32_t slotIndex = static_cast<uint32_t>(frameLocalAtlasSlots.size());
		GPUParticlesLightProxy::LocalAtlasSlotInput slotInput{};
		slotInput.fallbackCenterRadius[0] = worldPos.x;
		slotInput.fallbackCenterRadius[1] = worldPos.y;
		slotInput.fallbackCenterRadius[2] = worldPos.z;
		slotInput.fallbackCenterRadius[3] = std::max(fallbackRadius, 32.0f);
		slotInput.config[0] = globalInstanceId;
		slotInput.config[1] = receivePolicy;
		slotInput.config[2] = receiveMask;
		slotInput.config[3] = 0u;
		frameLocalAtlasSlots.push_back(slotInput);
		instanceLocalAtlasSlotPlusOne[globalInstanceId] = slotIndex + 1u;
	};
	for (uint32_t ei = 0; ei < staticCount; ++ei) {
		const auto& e = emitters[ei];
		const float maxExt = std::max({ e.shape.halfExtents.x, e.shape.halfExtents.y, e.shape.halfExtents.z, e.radius });
		const float conservativeRadius = maxExt + std::max(e.speedMax, 0.0f) * std::max(e.lifeMax, 0.0f);
		assignLocalAtlasSlot(ei, e.renderMode, e.litAmount, e.sceneLight.lightCacheMode,
			e.sceneLight.receiveParticleLights, e.sceneLight.receiveLightMask, e.previousWorldPosition, conservativeRadius);
	}
	for (const auto& p : dynamicRenderParticipants) {
		if (p.globalInstanceId >= simTableCapacity)
			continue;
		const auto& sim = dynamicSimDataScratch[p.globalInstanceId];
		const float3 worldPos(sim.positionAndRadius[0], sim.positionAndRadius[1], sim.positionAndRadius[2]);
		const float maxExt = std::max({ sim.halfExtentsAndJitter[0], sim.halfExtentsAndJitter[1], sim.halfExtentsAndJitter[2], sim.positionAndRadius[3] });
		const float conservativeRadius = maxExt + std::max(sim.gravityAndSpeedMax[3], 0.0f) * std::max(sim.lifeAndShapeBias[1], 0.0f);
		assignLocalAtlasSlot(p.globalInstanceId, static_cast<RenderMode>(p.renderMode), p.litAmount, p.lightCacheMode,
			p.receiveParticleLights, p.receiveLightMask, worldPos, conservativeRadius);
	}

	std::vector<GPUParticlesBatch::InstanceSimData> billboardSimScratch(simTableCapacity);
	std::vector<GPUParticlesBatch::InstanceSimData> crossSimScratch(simTableCapacity);
	std::vector<GPUParticlesBatch::InstanceSimData> meshSimScratch(simTableCapacity);
	for (uint32_t ei = 0; ei < staticCount; ++ei) {
		if (staticUpdatedByUnifiedBatch[ei] == 0u)
			continue;
		const auto mode = emitters[ei].renderMode;
		if (mode == RenderMode::CrossBillboard)
			crossSimScratch[ei] = dynamicSimDataScratch[ei];
		else if (mode == RenderMode::Mesh)
			meshSimScratch[ei] = dynamicSimDataScratch[ei];
		else
			billboardSimScratch[ei] = dynamicSimDataScratch[ei];
	}
	bool hasDynamicRibbonChain = false;
	const auto& kernelInstances = runtimeKernel.Instances();
	for (const auto& p : dynamicRenderParticipants) {
		if (p.slot < kernelInstances.size() &&
			kernelInstances[p.slot].simBackend == GPUParticlesKernel::SimBackend::CpuNativePick) {
			// CPU NativeContact owns simulation and publication for CpuNativePick instances;
			// DrainOnly instances still run SimulateBatchedCS (with spawnCount == 0).
			continue;
		}
		if (p.renderMode == static_cast<uint32_t>(RenderMode::Ribbon)) {
			if (p.ribbonDense < ribbonRuntime.flows.size() && ribbonRuntime.flows[p.ribbonDense].data.mode.x == 1u) {
				hasDynamicRibbonChain = true;
				billboardSimScratch[p.globalInstanceId] = dynamicSimDataScratch[p.globalInstanceId];
				billboardSimScratch[p.globalInstanceId].shapeParams[2] = 0u;
				billboardSimScratch[p.globalInstanceId].slotParams[1] = ribbonRuntime.flows[p.ribbonDense].data.ranges.w;
			}
			continue;
		}
		if (p.crossPlanes > 0u && p.sidecarSlabBase != GPUParticlesBatch::kSlabMetaNoSidecar)
			crossSimScratch[p.globalInstanceId] = dynamicSimDataScratch[p.globalInstanceId];
		else if (p.meshTriangles > 0u && p.sidecarSlabBase != GPUParticlesBatch::kSlabMetaNoSidecar)
			meshSimScratch[p.globalInstanceId] = dynamicSimDataScratch[p.globalInstanceId];
		else
			billboardSimScratch[p.globalInstanceId] = dynamicSimDataScratch[p.globalInstanceId];
	}

	std::vector<uint32_t> dedicatedSlots;
	dynamicTotalFastSpawns = GPUParticlesBatch::BatchFrameBuilder::BuildEmitPrefixTable(
		billboardSimScratch, dynamicEmitPrefixScratch, dedicatedSlots);
	GPUParticlesBatch::BatchFrameBuilder::BuildActiveSlabTable(
		billboardSimScratch, dynamicActiveSlabsScratch);

	const uint32_t crossTotalSpawns = GPUParticlesBatch::BatchFrameBuilder::BuildEmitPrefixTable(
		crossSimScratch, dynamicCrossEmitPrefixScratch, dedicatedSlots);
	GPUParticlesBatch::BatchFrameBuilder::BuildActiveSlabTable(
		crossSimScratch, dynamicCrossActiveSlabsScratch);

	const uint32_t meshTotalSpawns = GPUParticlesBatch::BatchFrameBuilder::BuildEmitPrefixTable(
		meshSimScratch, dynamicMeshEmitPrefixScratch, dedicatedSlots);
	GPUParticlesBatch::BatchFrameBuilder::BuildActiveSlabTable(
		meshSimScratch, dynamicMeshActiveSlabsScratch);

	if (dynamicActiveSlabsScratch.empty() && dynamicCrossActiveSlabsScratch.empty() && dynamicMeshActiveSlabsScratch.empty() && !hasDynamicRibbonChain)
		return;

	try {
		if (simTableCapacity == 0 ||
			!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::InstanceSimData>(dynamicSimDataBuffer, dynamicSimDataCapacity, simTableCapacity, "GPUParticles::DynamicSimData"))
			return;
		GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::InstanceSimData>(
			*dynamicSimDataBuffer, std::span<const GPUParticlesBatch::InstanceSimData>(dynamicSimDataScratch), GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);

		if (!dynamicActiveSlabsScratch.empty()) {
			if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(dynamicActiveSlabsBuffer, dynamicActiveSlabsCapacity, static_cast<uint32_t>(dynamicActiveSlabsScratch.size()), "GPUParticles::DynamicActiveSlabs"))
				return;
			GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
				*dynamicActiveSlabsBuffer, std::span<const GPUParticlesBatch::ActiveSlabChunk>(dynamicActiveSlabsScratch), GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
		}

		if (dynamicTotalFastSpawns > 0 && !dynamicEmitPrefixScratch.empty()) {
			if (GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::EmitPrefixEntry>(dynamicEmitPrefixBuffer, dynamicEmitPrefixCapacity, static_cast<uint32_t>(dynamicEmitPrefixScratch.size()), "GPUParticles::DynamicEmitPrefix")) {
				GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::EmitPrefixEntry>(
					*dynamicEmitPrefixBuffer, std::span<const GPUParticlesBatch::EmitPrefixEntry>(dynamicEmitPrefixScratch), GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
			}
		}

		if (!dynamicCrossActiveSlabsScratch.empty()) {
			if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(dynamicCrossActiveSlabsBuffer, dynamicCrossActiveSlabsCapacity, static_cast<uint32_t>(dynamicCrossActiveSlabsScratch.size()), "GPUParticles::DynamicCrossActiveSlabs"))
				dynamicCrossActiveSlabsScratch.clear();
			else
				GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
					*dynamicCrossActiveSlabsBuffer, std::span<const GPUParticlesBatch::ActiveSlabChunk>(dynamicCrossActiveSlabsScratch), GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
		}

		if (crossTotalSpawns > 0 && !dynamicCrossEmitPrefixScratch.empty()) {
			if (GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::EmitPrefixEntry>(dynamicCrossEmitPrefixBuffer, dynamicCrossEmitPrefixCapacity, static_cast<uint32_t>(dynamicCrossEmitPrefixScratch.size()), "GPUParticles::DynamicCrossEmitPrefix")) {
				GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::EmitPrefixEntry>(
					*dynamicCrossEmitPrefixBuffer, std::span<const GPUParticlesBatch::EmitPrefixEntry>(dynamicCrossEmitPrefixScratch), GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
			}
		}

		if (!dynamicMeshActiveSlabsScratch.empty()) {
			if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(dynamicMeshActiveSlabsBuffer, dynamicMeshActiveSlabsCapacity, static_cast<uint32_t>(dynamicMeshActiveSlabsScratch.size()), "GPUParticles::DynamicMeshActiveSlabs"))
				dynamicMeshActiveSlabsScratch.clear();
			else
				GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
					*dynamicMeshActiveSlabsBuffer, std::span<const GPUParticlesBatch::ActiveSlabChunk>(dynamicMeshActiveSlabsScratch), GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
		}

		if (meshTotalSpawns > 0 && !dynamicMeshEmitPrefixScratch.empty()) {
			if (GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::EmitPrefixEntry>(dynamicMeshEmitPrefixBuffer, dynamicMeshEmitPrefixCapacity, static_cast<uint32_t>(dynamicMeshEmitPrefixScratch.size()), "GPUParticles::DynamicMeshEmitPrefix")) {
				GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::EmitPrefixEntry>(
					*dynamicMeshEmitPrefixBuffer, std::span<const GPUParticlesBatch::EmitPrefixEntry>(dynamicMeshEmitPrefixScratch), GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
			}
		}
	} catch (const std::exception& e) {
		logger::warn("[GPU Particles] Dynamic batch buffer upload failed: {}", e.what());
		dynamicActiveSlabsScratch.clear();
		dynamicCrossActiveSlabsScratch.clear();
		dynamicMeshActiveSlabsScratch.clear();
		return;
	}

	if (a_paused || a_simDt <= 0.0f)
		return;

	// Phase 1 (Emit): Billboard batched emit + sharded ParticleChain Ribbon emits (before any Simulate).
	ID3D11UnorderedAccessView* uavs[3] = { particleBuffer->uav.get(), deadListBuffer->uav.get(), deadCountBuffer->uav.get() };
	ID3D11UnorderedAccessView* nullUavs[3] = { nullptr, nullptr, nullptr };
	a_context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);

	if (dynamicTotalFastSpawns > 0 && emitBatchedCS && emitBatchedCB && dynamicEmitPrefixBuffer && dynamicEmitPrefixBuffer->srv) {
		EmitBatchedCBData emitCb{ dynamicTotalFastSpawns, static_cast<uint32_t>(dynamicEmitPrefixScratch.size()), updateTiming.frameIndex, a_simDt };
		emitBatchedCB->Update(emitCb);
		ID3D11Buffer* cbs[1] = { emitBatchedCB->CB() };
		ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicEmitPrefixBuffer->srv.get() };
		a_context->CSSetShader(emitBatchedCS.get(), nullptr, 0);
		a_context->CSSetConstantBuffers(0, 1, cbs);
		a_context->CSSetShaderResources(0, 2, srvs);
		a_context->Dispatch((dynamicTotalFastSpawns + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);
	}

	if (hasDynamicRibbonChain && ribbonRuntime.available && ribbonRuntime.emit && emitterCB && perFrameCB) {
		a_context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
		for (const auto& p : dynamicRenderParticipants) {
			if (p.renderMode != static_cast<uint32_t>(RenderMode::Ribbon) || p.ribbonDense >= ribbonRuntime.flows.size())
				continue;
			const auto& flowData = ribbonRuntime.flows[p.ribbonDense].data;
			if (flowData.mode.x != 1u || p.presetEmitterIndex >= emitters.size())
				continue;
			const auto& sim = dynamicSimDataScratch[p.globalInstanceId];
			const uint32_t requestedSpawns = sim.shapeParams[2];
			uint32_t ribbonSpawns = requestedSpawns;
			const auto& def = emitters[p.presetEmitterIndex];
			if (!BeginDynamicRibbonBirths(p.ribbonDense, def.ribbon.maxSamples, requestedSpawns, ribbonSpawns))
				continue;
			if (ribbonSpawns > 0u) {
				const float3 worldOrigin(sim.positionAndRadius[0], sim.positionAndRadius[1], sim.positionAndRadius[2]);
				EmitterData emitterData = BuildEmitterData(def, worldOrigin, p.globalInstanceId, p.slotBase, ribbonSpawns);
				emitterData.prevPosition = float3(sim.prevPositionAndSpread[0], sim.prevPositionAndSpread[1], sim.prevPositionAndSpread[2]);
				emitterData.maxParticles = flowData.ranges.w;
				emitterCB->Update(emitterData);
				ID3D11Buffer* cbs[2] = { emitterCB->CB(), perFrameCB->CB() };
				a_context->CSSetConstantBuffers(0, 2, cbs);
				a_context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
				a_context->CSSetShader(ribbonRuntime.emit.get(), nullptr, 0);
				a_context->Dispatch((ribbonSpawns + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);
				a_context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
			}
		}
		ID3D11UnorderedAccessView* nullReceiptUav[1] = { nullptr };
		a_context->CSSetUnorderedAccessViews(3, 1, nullReceiptUav, nullptr);
		ID3D11Buffer* nullCbs[2] = { nullptr, nullptr };
		a_context->CSSetConstantBuffers(0, 2, nullCbs);
		a_context->CSSetShader(nullptr, nullptr, 0);
		a_context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	}

	// Phase 2 (Simulate): unified SimulateBatchedCS across all dynamic Billboards and ParticleChain Ribbons.
	const bool wantAtlasReduction = !frameLocalAtlasSlots.empty();
	bool atlasReductionPrepared = false;
	if (wantAtlasReduction && (!dynamicActiveSlabsScratch.empty() || !dynamicCrossActiveSlabsScratch.empty())) {
		atlasReductionPrepared = lightProxy.PrepareLocalAtlasReduction(
			globals::d3d::device, a_context, instanceLocalAtlasSlotPlusOne, !a_paused && a_simDt > 0.0f);
	}
	const uint32_t localAtlasSlotCountForSim = atlasReductionPrepared ? static_cast<uint32_t>(frameLocalAtlasSlots.size()) : 0u;

	if (!dynamicActiveSlabsScratch.empty() && simulateBatchedCS && simulateBatchedCB && dynamicActiveSlabsBuffer && dynamicActiveSlabsBuffer->srv) {
		SimulateBatchedCBData simCb{ a_simDt, static_cast<uint32_t>(dynamicActiveSlabsScratch.size()), { localAtlasSlotCountForSim, 0u } };
		simulateBatchedCB->Update(simCb);
		ID3D11Buffer* cbs[1] = { simulateBatchedCB->CB() };
		ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicActiveSlabsBuffer->srv.get() };
		a_context->CSSetShader(simulateBatchedCS.get(), nullptr, 0);
		a_context->CSSetConstantBuffers(0, 1, cbs);
		a_context->CSSetShaderResources(0, 2, srvs);
		if (atlasReductionPrepared) {
			ID3D11UnorderedAccessView* atlasUav[1] = { lightProxy.LocalAtlasReductionUAV() };
			ID3D11ShaderResourceView* atlasMapSrv[1] = { lightProxy.LocalAtlasInstanceMapSRV() };
			a_context->CSSetUnorderedAccessViews(4, 1, atlasUav, nullptr);
			a_context->CSSetShaderResources(3, 1, atlasMapSrv);
		}
		a_context->Dispatch(static_cast<uint32_t>(dynamicActiveSlabsScratch.size()), 1u, 1u);
		if (atlasReductionPrepared) {
			ID3D11UnorderedAccessView* nullAtlasUav[1] = { nullptr };
			ID3D11ShaderResourceView* nullAtlasMapSrv[1] = { nullptr };
			a_context->CSSetUnorderedAccessViews(4, 1, nullAtlasUav, nullptr);
			a_context->CSSetShaderResources(3, 1, nullAtlasMapSrv);
		}
	}

	if (!dynamicCrossActiveSlabsScratch.empty() && crossAvailable && crossStateBuffer && crossStateBuffer->uav) {
		CreateCrossShaders();
		BuildCrossSnapshot();
		if (UploadCrossSnapshot(false) && crossEmitterBuffer && crossEmitterBuffer->srv) {
			ID3D11UnorderedAccessView* crossUav[1] = { crossStateBuffer->uav.get() };
			a_context->CSSetUnorderedAccessViews(3, 1, crossUav, nullptr);
			ID3D11ShaderResourceView* crossEmitterSrv[1] = { crossEmitterBuffer->srv.get() };
			a_context->CSSetShaderResources(2, 1, crossEmitterSrv);

			if (crossTotalSpawns > 0 && emitBatchedCrossCS && emitBatchedCB && dynamicCrossEmitPrefixBuffer && dynamicCrossEmitPrefixBuffer->srv) {
				EmitBatchedCBData emitCb{ crossTotalSpawns, static_cast<uint32_t>(dynamicCrossEmitPrefixScratch.size()), updateTiming.frameIndex, a_simDt };
				emitBatchedCB->Update(emitCb);
				ID3D11Buffer* cbs[1] = { emitBatchedCB->CB() };
				ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicCrossEmitPrefixBuffer->srv.get() };
				a_context->CSSetShader(emitBatchedCrossCS.get(), nullptr, 0);
				a_context->CSSetConstantBuffers(0, 1, cbs);
				a_context->CSSetShaderResources(0, 2, srvs);
				a_context->Dispatch((crossTotalSpawns + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);
			}

			if (simulateBatchedCrossCS && simulateBatchedCB && dynamicCrossActiveSlabsBuffer && dynamicCrossActiveSlabsBuffer->srv) {
				SimulateBatchedCBData simCb{ a_simDt, static_cast<uint32_t>(dynamicCrossActiveSlabsScratch.size()), { localAtlasSlotCountForSim, 0u } };
				simulateBatchedCB->Update(simCb);
				ID3D11Buffer* cbs[1] = { simulateBatchedCB->CB() };
				ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicCrossActiveSlabsBuffer->srv.get() };
				a_context->CSSetShader(simulateBatchedCrossCS.get(), nullptr, 0);
				a_context->CSSetConstantBuffers(0, 1, cbs);
				a_context->CSSetShaderResources(0, 2, srvs);
				if (atlasReductionPrepared) {
					ID3D11UnorderedAccessView* atlasUav[1] = { lightProxy.LocalAtlasReductionUAV() };
					ID3D11ShaderResourceView* atlasMapSrv[1] = { lightProxy.LocalAtlasInstanceMapSRV() };
					a_context->CSSetUnorderedAccessViews(4, 1, atlasUav, nullptr);
					a_context->CSSetShaderResources(3, 1, atlasMapSrv);
				}
				a_context->Dispatch(static_cast<uint32_t>(dynamicCrossActiveSlabsScratch.size()), 1u, 1u);
				if (atlasReductionPrepared) {
					ID3D11UnorderedAccessView* nullAtlasUav[1] = { nullptr };
					ID3D11ShaderResourceView* nullAtlasMapSrv[1] = { nullptr };
					a_context->CSSetUnorderedAccessViews(4, 1, nullAtlasUav, nullptr);
					a_context->CSSetShaderResources(3, 1, nullAtlasMapSrv);
				}
			}

			ID3D11UnorderedAccessView* nullCrossUav[1] = { nullptr };
			ID3D11ShaderResourceView* nullCrossSrv[1] = { nullptr };
			a_context->CSSetUnorderedAccessViews(3, 1, nullCrossUav, nullptr);
			a_context->CSSetShaderResources(2, 1, nullCrossSrv);
		}
	}

	if (!dynamicMeshActiveSlabsScratch.empty() && meshRuntime && meshRuntime->committed && meshRuntime->states &&
		meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex)) {
		ID3D11UnorderedAccessView* meshUav[1] = { meshRuntime->states->StateUAV() };
		ID3D11ShaderResourceView* meshMetaSrv[1] = { meshRuntime->states->MetaSRV() };
		ID3D11Buffer* meshPubCb[1] = { meshRuntime->states->PublicationCB() };
		if (meshUav[0] && meshMetaSrv[0] && meshPubCb[0]) {
			a_context->CSSetUnorderedAccessViews(3, 1, meshUav, nullptr);
			a_context->CSSetShaderResources(2, 1, meshMetaSrv);
			a_context->CSSetConstantBuffers(3, 1, meshPubCb);

			if (meshTotalSpawns > 0 && emitBatchedMeshCS && emitBatchedCB && dynamicMeshEmitPrefixBuffer && dynamicMeshEmitPrefixBuffer->srv) {
				EmitBatchedCBData emitCb{ meshTotalSpawns, static_cast<uint32_t>(dynamicMeshEmitPrefixScratch.size()), updateTiming.frameIndex, a_simDt };
				emitBatchedCB->Update(emitCb);
				ID3D11Buffer* cbs[1] = { emitBatchedCB->CB() };
				ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicMeshEmitPrefixBuffer->srv.get() };
				a_context->CSSetShader(emitBatchedMeshCS.get(), nullptr, 0);
				a_context->CSSetConstantBuffers(0, 1, cbs);
				a_context->CSSetShaderResources(0, 2, srvs);
				a_context->Dispatch((meshTotalSpawns + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);
			}

			if (simulateBatchedMeshCS && simulateBatchedCB && dynamicMeshActiveSlabsBuffer && dynamicMeshActiveSlabsBuffer->srv) {
				SimulateBatchedCBData simCb{ a_simDt, static_cast<uint32_t>(dynamicMeshActiveSlabsScratch.size()), { 0u, 0u } };
				simulateBatchedCB->Update(simCb);
				ID3D11Buffer* cbs[1] = { simulateBatchedCB->CB() };
				ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicMeshActiveSlabsBuffer->srv.get() };
				a_context->CSSetShader(simulateBatchedMeshCS.get(), nullptr, 0);
				a_context->CSSetConstantBuffers(0, 1, cbs);
				a_context->CSSetShaderResources(0, 2, srvs);
				a_context->Dispatch(static_cast<uint32_t>(dynamicMeshActiveSlabsScratch.size()), 1u, 1u);
			}

			ID3D11UnorderedAccessView* nullMeshUav[1] = { nullptr };
			ID3D11ShaderResourceView* nullMeshSrv[1] = { nullptr };
			ID3D11Buffer* nullMeshCb[1] = { nullptr };
			a_context->CSSetUnorderedAccessViews(3, 1, nullMeshUav, nullptr);
			a_context->CSSetShaderResources(2, 1, nullMeshSrv);
			a_context->CSSetConstantBuffers(3, 1, nullMeshCb);
		}
	}

	ID3D11ShaderResourceView* nullSrvs[2] = { nullptr, nullptr };
	a_context->CSSetShaderResources(0, 2, nullSrvs);
	a_context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);

	// Phase 3 (Post-Simulate / Topology Commit): prune expired nodes & link sharded birth receipts for all active ParticleChain Ribbons.
	if (hasDynamicRibbonChain && ribbonRuntime.available) {
		for (const auto& p : dynamicRenderParticipants) {
			if (p.renderMode != static_cast<uint32_t>(RenderMode::Ribbon) || p.ribbonDense >= ribbonRuntime.flows.size())
				continue;
			if (ribbonRuntime.flows[p.ribbonDense].data.mode.x != 1u)
				continue;
			FinishDynamicRibbonChain(p.ribbonDense);
		}
	}
}

void GPUParticles::DrawDynamicUnsortedFallback(ID3D11DeviceContext* a_context)
{
	if (!a_context || !renderVSBatchedSlabs || !renderPS || !particleBuffer ||
		!emitterRenderDataBuffer || !emitterRenderDataBuffer->srv)
		return;

	ID3D11ShaderResourceView* slabsSrv = (dynamicActiveSlabsBuffer && !dynamicActiveSlabsScratch.empty())
		? dynamicActiveSlabsBuffer->srv.get()
		: nullptr;
	uint32_t chunkCount = slabsSrv ? static_cast<uint32_t>(dynamicActiveSlabsScratch.size()) : 0u;

	const auto& instances = runtimeKernel.Instances();
	std::vector<GPUParticlesBatch::ActiveSlabChunk> combinedChunks;
	bool hasCpuContactBillboard = false;
	for (const auto& p : dynamicRenderParticipants) {
		if (p.renderMode == static_cast<uint32_t>(RenderMode::Billboard) &&
			p.crossPlanes == 0u && p.meshTriangles == 0u &&
			p.quota > 0u && p.slotBase != UINT32_MAX &&
			p.slot < instances.size() &&
			instances[p.slot].simBackend == GPUParticlesKernel::SimBackend::CpuNativePick) {
			if (!hasCpuContactBillboard) {
				hasCpuContactBillboard = true;
				combinedChunks = dynamicActiveSlabsScratch;
			}
			for (uint32_t off = 0u; off < p.quota; off += GPUParticlesBatch::kSlabChunkSize) {
				combinedChunks.push_back(GPUParticlesBatch::ActiveSlabChunk{ p.slotBase + off, p.globalInstanceId });
			}
		}
	}
	if (hasCpuContactBillboard && !combinedChunks.empty()) {
		try {
			if (GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
					dynamicFallbackDrawSlabsBuffer, dynamicFallbackDrawSlabsCapacity,
					static_cast<uint32_t>(combinedChunks.size()), "GPUParticles::DynamicFallbackDrawSlabs")) {
				GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
					*dynamicFallbackDrawSlabsBuffer,
					std::span<const GPUParticlesBatch::ActiveSlabChunk>(combinedChunks),
					GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
				slabsSrv = dynamicFallbackDrawSlabsBuffer->srv.get();
				chunkCount = static_cast<uint32_t>(combinedChunks.size());
			}
		} catch (...) {
			// Fall back to whatever GPU slabs buffer was already prepared.
		}
	}
	if (!slabsSrv || chunkCount == 0u)
		return;

	ID3D11ShaderResourceView* dynPsRenderData[] = { emitterRenderDataBuffer->srv.get() };
	a_context->PSSetShaderResources(1, 1, dynPsRenderData);

	a_context->VSSetShader(renderVSBatchedSlabs.get(), nullptr, 0);
	ID3D11ShaderResourceView* vsViews[3] = {
		particleBuffer->srv.get(),
		slabsSrv,
		emitterRenderDataBuffer->srv.get() };
	a_context->VSSetShaderResources(0, 3, vsViews);

	const uint32_t totalInstances = chunkCount * GPUParticlesBatch::kSlabChunkSize;
	a_context->DrawInstanced(4, totalInstances, 0, 0);

	ID3D11ShaderResourceView* nullVsViews[3] = { nullptr, nullptr, nullptr };
	a_context->VSSetShaderResources(0, 3, nullVsViews);
}
