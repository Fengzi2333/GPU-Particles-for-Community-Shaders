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
		constexpr size_t kMinV1Size = offsetof(GPUParticlesDynamicOverrides, worldTransform);
		if (!IsControlPlaneReady() || !a_overrides || a_overrides->structSize < kMinV1Size)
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
		if (a_overrides->structSize >= sizeof(GPUParticlesDynamicOverrides)) {
			for (int i = 0; i < 16; ++i)
				ov.worldTransform[i] = a_overrides->worldTransform[i];
			ov.hasWorldTransform = (a_overrides->hasWorldTransform != 0);
		}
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

bool GPUParticles::ResolveDynamicHostPosition(const GPUParticlesKernel::InstanceRecord& a_rec, float3& a_outPos, RE::NiMatrix3* a_outRotation, const void** a_outNodeIdentity) const
{
	if (a_outNodeIdentity)
		*a_outNodeIdentity = nullptr;
	if (a_rec.overrides.hasWorldTransform) {
		float pos[3]{};
		float cols[3][3]{};
		if (!GPUParticlesKernel::ExtractRigidBasisFromRowMajor4x4(a_rec.overrides.worldTransform, pos, cols))
			return false;
		a_outPos = float3(pos[0], pos[1], pos[2]);
		if (a_outRotation) {
			for (size_t r = 0; r < 3; ++r) {
				for (size_t c = 0; c < 3; ++c) {
					a_outRotation->entry[r][c] = cols[c][r];
				}
			}
		}
		return true;
	}
	if (a_rec.hostKind == GPUParticlesKernel::HostKind::WorldPosition || a_rec.overrides.hasWorldPos) {
		a_outPos = float3(a_rec.overrides.worldPos[0], a_rec.overrides.worldPos[1], a_rec.overrides.worldPos[2]);
		return true;
	}
	auto ref = GPUParticlesControlPlane::RawHandleToRef(a_rec.targetHandle);
	if (!ref)
		return false;

	RE::NiAVObject* root = nullptr;
	if ((a_rec.hostKind == GPUParticlesKernel::HostKind::ObjectRefNode ||
			a_rec.hostKind == GPUParticlesKernel::HostKind::ActiveEffectTriple) &&
		!a_rec.nodeName.empty()) {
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
				if (a_outRotation)
					*a_outRotation = node->world.rotate;
				if (a_outNodeIdentity)
					*a_outNodeIdentity = node;
				return true;
			}
		}
	}

	if (a_outRotation || a_outNodeIdentity) {
		if (!root)
			root = ref->Get3D();
		if (a_outRotation && root)
			*a_outRotation = root->world.rotate;
		if (a_outNodeIdentity)
			*a_outNodeIdentity = root;
	}
	const auto p = ref->GetPosition();
	a_outPos = float3(p.x, p.y, p.z);
	return true;
}

void GPUParticles::PrepareAndRunDynamicBatchedUpdate(
	ID3D11DeviceContext* a_context,
	float a_simDt,
	bool a_paused,
	const std::vector<GPUParticlesKernel::PendingSlabClear>& a_clears,
	bool a_fullWipe,
	const GPUParticlesNativeInputs::Inputs::Update* a_nativeUpdate)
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

	auto canRunStaticGpuEmitter = [&](uint32_t a_emitterIndex) -> bool {
		if (a_emitterIndex >= emitters.size())
			return false;
		const auto& def = emitters[a_emitterIndex];
		if (def.quota == 0u ||
			def.contactBase != UINT32_MAX ||
			def.contact.IsNativePick() ||
			!emitBatchedCB || !simulateBatchedCB) {
			return false;
		}
		const bool isAnalytic = GPUParticlesBatch::IsAnalyticFastPath(static_cast<uint32_t>(def.shape.type));
		if (def.renderMode == RenderMode::Billboard || def.renderMode == RenderMode::Volume)
			return simulateBatchedCS != nullptr && (isAnalytic ? (emitBatchedCS != nullptr) : (emitCS != nullptr));
		if (def.renderMode == RenderMode::Ribbon) {
			return def.ribbon.source == GPUParticlesRibbon::SourceKind::ParticleChain &&
				ribbonRuntime.available && ribbonRuntime.emit != nullptr &&
				def.ribbonDense < ribbonRuntime.flows.size() &&
				globals::state && ribbonRuntime.flows[def.ribbonDense].data.publication.x == globals::state->frameCount &&
				simulateBatchedCS != nullptr;
		}
		if (def.renderMode == RenderMode::CrossBillboard)
			return CrossReady() && crossStateBuffer != nullptr && crossStateBuffer->uav != nullptr &&
				simulateBatchedCrossCS != nullptr && (isAnalytic ? (emitBatchedCrossCS != nullptr) : (crossEmitCS != nullptr));
		if (def.renderMode == RenderMode::Mesh) {
			if (!MeshReady(a_emitterIndex)) {
				emitters[a_emitterIndex].pendingManualBursts = 0;
				emitters[a_emitterIndex].lastSpawnCount = 0;
				return false;
			}
			return meshRuntime && meshRuntime->committed && meshRuntime->states &&
				meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex) &&
				meshRuntime->states->StateUAV() != nullptr && meshRuntime->states->MetaSRV() != nullptr &&
				meshRuntime->states->PublicationCB() != nullptr &&
				simulateBatchedMeshCS != nullptr &&
				(isAnalytic ? (emitBatchedMeshCS != nullptr) : (meshRuntime->states->EmitShader() != nullptr));
		}
		return false;
	};

	bool hasPinnedStatic = false;
	if (!a_paused && a_simDt > 0.0f) {
		for (uint32_t ei = 0; ei < static_cast<uint32_t>(emitters.size()); ++ei) {
			if (canRunStaticGpuEmitter(ei)) {
				hasPinnedStatic = true;
				break;
			}
		}
	}
	const bool hasDynamicLive = (dynamicSuperblocks > 0 && runtimeKernel.ActiveOrDrainingCount() > 0);
	depthCollisionDemand = false;
	if (!hasPinnedStatic && !hasDynamicLive)
		return;

	// Build unified InstanceSimData table: [0..staticCount-1] pinned static + [staticCount..simTableCapacity-1] dynamic.
	const uint32_t staticCount = static_cast<uint32_t>(emitters.size());
	const auto& instances = runtimeKernel.Instances();
	const uint32_t instanceCapacity = (dynamicSuperblocks > 0) ? static_cast<uint32_t>(instances.size()) : 0u;
	const uint32_t simTableCapacity = staticCount + instanceCapacity;
	dynamicSimDataScratch.resize(simTableCapacity);
	{
		GPUParticlesBatch::InstancePoseEntry defaultPose{};
		defaultPose.curRot[3] = 1.0f;
		defaultPose.prevRot[3] = 1.0f;
		instancePoseScratch.assign(simTableCapacity, defaultPose);
	}
	if (hasDynamicLive)
		dynamicRenderDataScratch.resize(instanceCapacity);

	struct ResolvedInstanceFrame
	{
		bool isStatic = false;
		uint32_t staticIndex = UINT32_MAX;
		uint32_t dynamicSlot = UINT32_MAX;
		uint32_t globalInstanceId = UINT32_MAX;
		uint32_t presetIndex = UINT32_MAX;
		const EmitterDefinition* def = nullptr;
		RenderMode mode = RenderMode::Billboard;
		uint32_t slotBase = 0;
		uint32_t logicalQuota = 0;
		uint32_t deadCountIndex = 0;
		float3 worldPos{};
		float3 prevWorldPos{};
		float3 resolvedDirection{};
		float3 resolvedGravity{};
		float3 inheritedVelocity{};
		bool nativeVelocityValid = false;
		float3 prevSmoothedNodeVelocity{};
		float3 nextSmoothedNodeVelocity{};
		const void* prevNodeIdentity = nullptr;
		const void* currentNodeIdentity = nullptr;
		bool hadPrevPos = false;
		bool poseDiscontinuous = false;
		bool forceDiscontinuous = false;
		float3 safeFollowDelta{};
		float effectiveFollowWeight = 0.0f;
		bool isNamedBoneHost = false;
		bool useHostRotateDirection = false;
		bool isLocalSpace = false;
		float4 curHostRot{ 0.0f, 0.0f, 0.0f, 1.0f };
		float4 prevHostRot{ 0.0f, 0.0f, 0.0f, 1.0f };
		bool hasPrevHostRot = false;
		float4 shapeOrientation{ 0.0f, 0.0f, 0.0f, 0.0f };
		bool useShapeOrientation = false;
		GPUParticlesKernel::EmissionClockState nextClock{};
		uint32_t spawnCount = 0;
		uint32_t pointBurstCount = 0;
		float burstTime = 1.0f;
		uint64_t uncappedRequested = 0;
		float conservativeRadius = 32.0f;
		uint32_t ribbonDense = UINT32_MAX;
		uint32_t ribbonMaxSamples = 1u;
		uint32_t ribbonSlotQuota = 0u;
		bool isCrossWithSidecar = false;
		bool isMeshWithSidecar = false;
		bool isCpuNativeContact = false;
		bool isDrainOnly = false;
		bool activeForSim = true;
		float rateScale = 1.0f;
		float emissiveScale = 1.0f;
		float sizeJitterRange = 0.0f;
		uint32_t litReceivePolicy = 0u;
		uint32_t litReceiveMask = 0xFFu;
		uint32_t litCacheMode = 0u;
		float litAmount = 0.0f;
	};

	auto resolveInstanceFrame = [&](ResolvedInstanceFrame& frame, bool canEmit, float surfaceArea,
									const RE::ObjectRefHandle& nativeSource, uint64_t existingParticleBursts, bool blockSceneEventBursts,
									const RE::NiMatrix3* rotationMatrix, uint32_t simEmitterId) {
		const auto& def = *frame.def;
		const float motionDt = (!a_paused && a_simDt > 0.0f) ? a_simDt : 0.0f;
		const HostMotionResult motion = EvaluateHostMotion(
			frame.worldPos, frame.prevWorldPos, frame.hadPrevPos, motionDt,
			frame.currentNodeIdentity, frame.prevNodeIdentity, frame.prevSmoothedNodeVelocity,
			frame.forceDiscontinuous);
		frame.poseDiscontinuous = motion.discontinuous;
		frame.prevWorldPos = motion.effectivePrevPos;
		const float travelDistance = motion.travelDistance;
		if (canEmit) {
			if (def.triggerEvent.kind == GPUParticlesNativeInputs::TriggerEvent::AnimEvent && nativeSource)
				EnsureActorAnimEventSink(nativeSource);
			const bool canCheckEvent = static_cast<bool>(def.triggerEvent) &&
				(nativeSource || def.triggerEvent.kind == GPUParticlesNativeInputs::TriggerEvent::ModEvent);
			const uint32_t sceneEventBursts = (!blockSceneEventBursts && a_nativeUpdate && def.burstCount && canCheckEvent) ?
				a_nativeUpdate->ManualBursts(def.triggerEvent, nativeSource) : 0u;
			const uint64_t manualBurst = existingParticleBursts +
				static_cast<uint64_t>(sceneEventBursts) * static_cast<uint64_t>(def.burstCount);
			const auto sched = AdvanceEmissionSchedule(
				def, frame.nextClock, a_simDt, travelDistance, surfaceArea,
				frame.rateScale, frame.logicalQuota, manualBurst);
			frame.spawnCount = sched.totalSpawnCount;
			frame.pointBurstCount = sched.pointBurstCount;
			frame.burstTime = sched.burstTime;
			frame.uncappedRequested = sched.uncappedRateCount + sched.autoBurst + sched.manualBurst;
		}
		frame.isLocalSpace = (def.simulationSpace == EmitterDefinition::SimulationSpace::Local);
		if (rotationMatrix) {
			frame.curHostRot = MatrixToUnitQuat(*rotationMatrix);
		} else if (frame.isLocalSpace && frame.hasPrevHostRot) {
			frame.curHostRot = frame.prevHostRot;
		} else {
			frame.curHostRot = float4(0.0f, 0.0f, 0.0f, 1.0f);
		}
		frame.safeFollowDelta = float3(0.0f, 0.0f, 0.0f);
		frame.effectiveFollowWeight = 0.0f;
		if (!frame.isLocalSpace && def.hostFollowWeight > 0.0f &&
			!a_paused && a_simDt > 1e-4f && frame.hadPrevPos && !frame.poseDiscontinuous) {
			const float3 rawDelta = frame.worldPos - frame.prevWorldPos;
			const float lenSq = rawDelta.LengthSquared();
			if (std::isfinite(lenSq) && lenSq <= def.hostFollowMaxStep * def.hostFollowMaxStep) {
				frame.safeFollowDelta = rawDelta;
				frame.effectiveFollowWeight = def.hostFollowWeight;
			}
		}
		{
			auto& pose = instancePoseScratch[frame.globalInstanceId];
			pose.curPos[0] = frame.worldPos.x;
			pose.curPos[1] = frame.worldPos.y;
			pose.curPos[2] = frame.worldPos.z;
			const bool prevValid = frame.hadPrevPos && !a_paused && !frame.poseDiscontinuous;
			pose.prevPos[0] = frame.prevWorldPos.x;
			pose.prevPos[1] = frame.prevWorldPos.y;
			pose.prevPos[2] = frame.prevWorldPos.z;
			pose.prevPos[3] = prevValid ? 1.0f : 0.0f;
			if (!frame.isLocalSpace && frame.effectiveFollowWeight > 0.0f) {
				pose.curPos[3] = -1.0f;
				pose.curRot[0] = frame.safeFollowDelta.x / a_simDt;
				pose.curRot[1] = frame.safeFollowDelta.y / a_simDt;
				pose.curRot[2] = frame.safeFollowDelta.z / a_simDt;
				pose.curRot[3] = frame.effectiveFollowWeight;
				pose.prevRot[0] = def.hostFollowFalloff;
				pose.prevRot[1] = a_simDt;
				pose.prevRot[2] = 0.0f;
				pose.prevRot[3] = 0.0f;
			} else {
				pose.curPos[3] = frame.isLocalSpace ? 1.0f : 0.0f;
				pose.curRot[0] = frame.curHostRot.x;
				pose.curRot[1] = frame.curHostRot.y;
				pose.curRot[2] = frame.curHostRot.z;
				pose.curRot[3] = frame.curHostRot.w;
				const float4 pRot = (prevValid && frame.hasPrevHostRot) ? frame.prevHostRot : frame.curHostRot;
				pose.prevRot[0] = pRot.x;
				pose.prevRot[1] = pRot.y;
				pose.prevRot[2] = pRot.z;
				pose.prevRot[3] = pRot.w;
			}
		}
		if (frame.isLocalSpace) {
			frame.resolvedDirection = def.direction;
			frame.resolvedGravity = RotateByQuatInverse(frame.curHostRot, def.gravity);
			frame.inheritedVelocity = float3(0.0f, 0.0f, 0.0f);
			frame.nativeVelocityValid = false;
			frame.nextSmoothedNodeVelocity = float3(0.0f, 0.0f, 0.0f);
		} else {
			frame.resolvedDirection = def.direction;
			frame.resolvedGravity = def.gravity;
			const bool rotateDir = frame.isStatic ? def.attachRotateDirection : frame.useHostRotateDirection;
			if (rotationMatrix && rotateDir) {
				const auto rotate = [rotationMatrix](const float3& a_vector) {
					const RE::NiPoint3 rotated = (*rotationMatrix) * RE::NiPoint3(a_vector.x, a_vector.y, a_vector.z);
					return float3(rotated.x, rotated.y, rotated.z);
				};
				const float3 rotatedDirection = rotate(def.direction);
				const float directionLength = rotatedDirection.Length();
				frame.resolvedDirection = directionLength > 1e-6f ? rotatedDirection / directionLength : def.direction;
			}
			frame.nextSmoothedNodeVelocity = (!a_paused && a_simDt > 0.0f) ?
				motion.nextSmoothedNodeVelocity :
				float3(0.0f, 0.0f, 0.0f);
			if (def.sourceVelocityScale != 0.0f) {
				const bool useNodeDelta = (def.velocitySource == EmitterDefinition::VelocitySourceMode::NodeDelta) ||
					(def.velocitySource == EmitterDefinition::VelocitySourceMode::Auto && frame.isNamedBoneHost);
				if (useNodeDelta) {
					const float3 scaled = frame.nextSmoothedNodeVelocity * def.sourceVelocityScale;
					if (scaled.LengthSquared() > 1e-8f) {
						frame.inheritedVelocity = scaled;
						frame.nativeVelocityValid = true;
					}
				} else if (a_nativeUpdate && nativeSource) {
					const auto velocity = a_nativeUpdate->InheritedVelocity(nativeSource, def.sourceVelocityScale);
					if (velocity != GPUParticlesNativeInputs::Velocity{}) {
						frame.inheritedVelocity = float3(velocity.x, velocity.y, velocity.z);
						frame.nativeVelocityValid = true;
					}
				}
			}
		}
		auto& sim = dynamicSimDataScratch[frame.globalInstanceId];
		sim.positionAndRadius[0] = frame.isLocalSpace ? 0.0f : frame.worldPos.x;
		sim.positionAndRadius[1] = frame.isLocalSpace ? 0.0f : frame.worldPos.y;
		sim.positionAndRadius[2] = frame.isLocalSpace ? 0.0f : frame.worldPos.z;
		sim.positionAndRadius[3] = def.radius;
		sim.prevPositionAndSpread[0] = frame.isLocalSpace ? 0.0f : frame.prevWorldPos.x;
		sim.prevPositionAndSpread[1] = frame.isLocalSpace ? 0.0f : frame.prevWorldPos.y;
		sim.prevPositionAndSpread[2] = frame.isLocalSpace ? 0.0f : frame.prevWorldPos.z;
		sim.prevPositionAndSpread[3] = def.spread;
		sim.directionAndSpeedMin[0] = frame.resolvedDirection.x;
		sim.directionAndSpeedMin[1] = frame.resolvedDirection.y;
		sim.directionAndSpeedMin[2] = frame.resolvedDirection.z;
		sim.directionAndSpeedMin[3] = def.speedMin;
		sim.gravityAndSpeedMax[0] = frame.resolvedGravity.x;
		sim.gravityAndSpeedMax[1] = frame.resolvedGravity.y;
		sim.gravityAndSpeedMax[2] = frame.resolvedGravity.z;
		sim.gravityAndSpeedMax[3] = def.speedMax;
		sim.lifeAndShapeBias[0] = def.lifeMin;
		sim.lifeAndShapeBias[1] = def.lifeMax;
		sim.lifeAndShapeBias[2] = def.shape.surfaceBias;
		sim.lifeAndShapeBias[3] = def.shape.height;
		sim.halfExtentsAndJitter[0] = def.shape.halfExtents.x;
		sim.halfExtentsAndJitter[1] = def.shape.halfExtents.y;
		sim.halfExtentsAndJitter[2] = def.shape.halfExtents.z;
		sim.halfExtentsAndJitter[3] = def.shape.jitter;
		if (frame.nativeVelocityValid) {
			sim.nativeBirthVelocity[0] = frame.inheritedVelocity.x;
			sim.nativeBirthVelocity[1] = frame.inheritedVelocity.y;
			sim.nativeBirthVelocity[2] = frame.inheritedVelocity.z;
			sim.nativeBirthVelocity[3] = 1.0f;
		}
		sim.slotParams[0] = frame.slotBase;
		sim.slotParams[1] = frame.logicalQuota;
		sim.slotParams[2] = frame.globalInstanceId;
		sim.slotParams[3] = frame.deadCountIndex;
		frame.shapeOrientation = ResolveShapeOrientationQuat(
			def.shape,
			frame.isLocalSpace ? false : (frame.isStatic ? def.attachRotateDirection : frame.useHostRotateDirection),
			frame.isLocalSpace ? nullptr : rotationMatrix,
			frame.useShapeOrientation);
		sim.shapeParams[0] = static_cast<uint32_t>(def.shape.type);
		sim.shapeParams[1] = (def.shape.mode & 0xFFFFu) | ((static_cast<uint32_t>(def.velocityMode) & 3u) << 16u);
		sim.shapeParams[2] = frame.spawnCount;
		sim.shapeParams[3] = simEmitterId;
		sim.overrides[0] = frame.rateScale;
		sim.overrides[1] = frame.emissiveScale;
		sim.overrides[2] = frame.activeForSim ? 1.0f : 0.0f;
		sim.overrides[3] = frame.sizeJitterRange;
		sim.forceParams[0] = def.drag;
		sim.forceParams[1] = def.axialAccel;
		sim.forceParams[2] = def.turbulenceStrength;
		sim.forceParams[3] = def.turbulenceFreq;
		sim.shapeOrientation[0] = frame.shapeOrientation.x;
		sim.shapeOrientation[1] = frame.shapeOrientation.y;
		sim.shapeOrientation[2] = frame.shapeOrientation.z;
		sim.shapeOrientation[3] = frame.shapeOrientation.w;
		if (def.contact.mode != GPUParticlesContact::Mode::Off && !frame.isCpuNativeContact && !frame.isLocalSpace) {
			sim.collisionParams[0] = static_cast<float>(static_cast<uint32_t>(def.contact.mode));
			sim.collisionParams[1] = def.contact.restitution;
			sim.collisionParams[2] = def.contact.tangentialDamping;
			sim.collisionParams[3] = def.contact.thickness;
			depthCollisionDemand = true;
		} else {
			sim.collisionParams[0] = 0.0f;
			sim.collisionParams[1] = 0.0f;
			sim.collisionParams[2] = 0.0f;
			sim.collisionParams[3] = 0.0f;
		}
		sim.forceParams2[0] = def.windScale;
		sim.forceParams2[1] = def.effectiveAirDrag;
		sim.forceParams2[2] = def.hostFollowFalloff;
		sim.forceParams2[3] = 0.0f;
		sim.hostFollowDeltaAndWeight[0] = frame.safeFollowDelta.x;
		sim.hostFollowDeltaAndWeight[1] = frame.safeFollowDelta.y;
		sim.hostFollowDeltaAndWeight[2] = frame.safeFollowDelta.z;
		sim.hostFollowDeltaAndWeight[3] = frame.effectiveFollowWeight;
	};

	std::vector<ResolvedInstanceFrame> resolvedFrames;
	resolvedFrames.reserve(staticCount + instanceCapacity);
	std::vector<float3> staticCurrentWorldPos(staticCount);
	for (uint32_t ei = 0; ei < staticCount; ++ei)
		staticCurrentWorldPos[ei] = emitters[ei].previousWorldPosition;

	if (hasPinnedStatic) {
		for (uint32_t ei = 0; ei < staticCount; ++ei) {
			if (!canRunStaticGpuEmitter(ei))
				continue;
			const auto& def = emitters[ei];
			const bool isRibbonChain = (def.renderMode == RenderMode::Ribbon && def.ribbonDense < ribbonRuntime.flows.size());
			const auto* ribbonData = isRibbonChain ? &ribbonRuntime.flows[def.ribbonDense].data : nullptr;
			const float3 worldPos = ribbonData ?
				float3(ribbonData->currentSource.x, ribbonData->currentSource.y, ribbonData->currentSource.z) :
				ResolveWorldOrigin(def);
			const float3 prevPos = ribbonData ?
				float3(ribbonData->previousSource.x, ribbonData->previousSource.y, ribbonData->previousSource.z) :
				(def.emitterInitialized ? def.previousWorldPosition : worldPos);
			staticCurrentWorldPos[ei] = worldPos;
			const float surfaceArea = def.spawnRateArea > 0.0f ? ResolveEmissionSurfaceArea(def, ei) : 0.0f;
			const auto source = (def.sourceVelocityScale != 0.0f ||
				(def.burstCount && static_cast<bool>(def.triggerEvent))) ?
				NativeEmitterSource(def) : RE::ObjectRefHandle{};
			const bool needHostRot = def.attachRotateDirection ||
				(def.shape.inheritHostRotation == ShapeDefinition::HostRotationMode::On) ||
				(def.simulationSpace == EmitterDefinition::SimulationSpace::Local);
			const RE::NiMatrix3* rotPtr = (def.attachNode && needHostRot) ? &def.attachNode->world.rotate : nullptr;
			const float maxExt = std::max({ def.shape.halfExtents.x, def.shape.halfExtents.y, def.shape.halfExtents.z, def.radius });

			ResolvedInstanceFrame frame{};
			frame.isStatic = true;
			frame.staticIndex = ei;
			frame.globalInstanceId = ei;
			frame.presetIndex = ei;
			frame.def = &def;
			frame.mode = def.renderMode;
			frame.slotBase = def.slotBase;
			frame.logicalQuota = def.quota;
			frame.deadCountIndex = ei;
			frame.worldPos = worldPos;
			frame.prevWorldPos = prevPos;
			frame.nextClock = GPUParticlesKernel::EmissionClockState{ def.emissionAccumulator, def.burstTimer, def.burstsFired };
			frame.hadPrevPos = def.emitterInitialized;
			frame.forceDiscontinuous = isRibbonChain && def.ribbonSourceRebound;
			frame.prevHostRot = def.previousHostRotation;
			frame.hasPrevHostRot = def.hasPreviousHostRotation;
			frame.isNamedBoneHost = (def.attachNode != nullptr);
			frame.currentNodeIdentity = static_cast<const void*>(def.attachNode.get());
			frame.prevNodeIdentity = def.lastNodeIdentity;
			frame.prevSmoothedNodeVelocity = def.smoothedNodeVelocity;
			frame.conservativeRadius = maxExt + std::max(def.speedMax, 0.0f) * std::max(def.lifeMax, 0.0f);
			frame.sizeJitterRange = def.sizeJitter ? std::clamp(def.sizeJitterRange, 0.0f, 0.99f) : 0.0f;
			frame.litReceivePolicy = def.sceneLight.receiveParticleLights;
			frame.litReceiveMask = def.sceneLight.receiveLightMask;
			frame.litCacheMode = def.sceneLight.lightCacheMode;
			frame.litAmount = def.litAmount;
			if (isRibbonChain) {
				frame.ribbonDense = def.ribbonDense;
				frame.ribbonMaxSamples = def.ribbon.maxSamples;
				frame.ribbonSlotQuota = ribbonData->ranges.w;
			}
			resolveInstanceFrame(
				frame, true, surfaceArea, source,
				static_cast<uint64_t>(def.pendingManualBursts) * static_cast<uint64_t>(def.burstCount),
				isRibbonChain && def.ribbonSourceRebound, rotPtr, ei);
			resolvedFrames.push_back(frame);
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
		RE::NiMatrix3 hostRotation{};
		const void* hostNodeIdentity = nullptr;
		const bool needHostRotation = rec.rotateDirection ||
			rec.overrides.hasWorldTransform ||
			(def->shape.inheritHostRotation == ShapeDefinition::HostRotationMode::On) ||
			(def->simulationSpace == EmitterDefinition::SimulationSpace::Local);
		bool hasHostRotation = false;
		if (!ResolveDynamicHostPosition(rec, worldPos, needHostRotation ? &hostRotation : nullptr, &hostNodeIdentity)) {
			if (rec.state == GPUParticlesKernel::InstanceState::Active) {
				runtimeKernel.MarkHostLost(rec.token, hostLostClears);
			}
			if (rec.hasLastWorldPos) {
				worldPos = float3(rec.lastWorldPos[0], rec.lastWorldPos[1], rec.lastWorldPos[2]);
			} else {
				continue;
			}
		} else if (needHostRotation) {
			hasHostRotation = rec.overrides.hasWorldTransform ||
				(rec.hostKind != GPUParticlesKernel::HostKind::WorldPosition && !rec.overrides.hasWorldPos && rec.targetHandle != 0u);
		}

		const bool hadPrevPos = rec.hasLastWorldPos;
		const float3 prevPos = hadPrevPos ? float3(rec.lastWorldPos[0], rec.lastWorldPos[1], rec.lastWorldPos[2]) : worldPos;
		rec.lastWorldPos[0] = worldPos.x;
		rec.lastWorldPos[1] = worldPos.y;
		rec.lastWorldPos[2] = worldPos.z;
		rec.hasLastWorldPos = true;

		RE::ObjectRefHandle dynSource{};
		if (!rec.overrides.hasWorldTransform && rec.hostKind != GPUParticlesKernel::HostKind::WorldPosition && !rec.overrides.hasWorldPos && rec.targetHandle != 0u) {
			std::memcpy(&dynSource, &rec.targetHandle, sizeof(uint32_t));
		}

		const uint32_t logicalQuota = rec.EffectiveQuota();
		const bool isCpuNativeContact = (rec.simBackend == GPUParticlesKernel::SimBackend::CpuNativePick);
		const bool isDrainOnly = (rec.simBackend == GPUParticlesKernel::SimBackend::DrainOnly);
		const bool canEmit = !isCpuNativeContact && !isDrainOnly &&
			rec.state == GPUParticlesKernel::InstanceState::Active && rec.overrides.active && !a_paused && a_simDt > 0.0f;
		const float surfaceArea = def->spawnRateArea > 0.0f ? ResolveEmissionSurfaceArea(*def, presetIndex) : 0.0f;
		const uint32_t globalInstanceId = DynamicInstanceBase() + slot;
		const float maxExt = std::max({ def->shape.halfExtents.x, def->shape.halfExtents.y, def->shape.halfExtents.z, def->radius });

		ResolvedInstanceFrame frame{};
		frame.isStatic = false;
		frame.dynamicSlot = slot;
		frame.globalInstanceId = globalInstanceId;
		frame.presetIndex = presetIndex;
		frame.def = def;
		frame.mode = def->renderMode;
		frame.slotBase = rec.slab.slotBase;
		frame.logicalQuota = logicalQuota;
		frame.deadCountIndex = dynamicDeadCountBase + slot;
		frame.worldPos = worldPos;
		frame.prevWorldPos = prevPos;
		frame.nextClock = rec.emissionClock;
		frame.conservativeRadius = maxExt + std::max(def->speedMax, 0.0f) * std::max(def->lifeMax, 0.0f);
		frame.isCpuNativeContact = isCpuNativeContact;
		frame.isDrainOnly = isDrainOnly;
		frame.activeForSim = (rec.state == GPUParticlesKernel::InstanceState::Active && rec.overrides.active);
		frame.rateScale = rec.overrides.rateScale;
		frame.emissiveScale = rec.overrides.emissiveScale;
		frame.sizeJitterRange = def->sizeJitter ? std::clamp(def->sizeJitterRange, 0.0f, 0.99f) : 0.0f;
		frame.litReceivePolicy = def->sceneLight.receiveParticleLights;
		frame.litReceiveMask = def->sceneLight.receiveLightMask;
		frame.litCacheMode = def->sceneLight.lightCacheMode;
		frame.litAmount = def->litAmount;
		frame.hadPrevPos = hadPrevPos;
		frame.prevHostRot = float4(rec.prevHostRotation[0], rec.prevHostRotation[1], rec.prevHostRotation[2], rec.prevHostRotation[3]);
		frame.hasPrevHostRot = rec.hasPrevHostRotation;
		frame.isNamedBoneHost = ((rec.hostKind == GPUParticlesKernel::HostKind::ObjectRefNode ||
			rec.hostKind == GPUParticlesKernel::HostKind::ActiveEffectTriple) && !rec.nodeName.empty());
		frame.currentNodeIdentity = hostNodeIdentity;
		frame.prevNodeIdentity = rec.lastNodeIdentity;
		frame.prevSmoothedNodeVelocity = float3(rec.smoothedNodeVelocity[0], rec.smoothedNodeVelocity[1], rec.smoothedNodeVelocity[2]);
		frame.useHostRotateDirection = rec.rotateDirection || rec.overrides.hasWorldTransform;

		resolveInstanceFrame(
			frame, canEmit, surfaceArea, dynSource,
			static_cast<uint64_t>(rec.pendingBurstCount), false,
			hasHostRotation ? &hostRotation : nullptr, globalInstanceId);

		if (isCpuNativeContact && !a_paused && a_simDt > 0.0f) {
			rec.smoothedNodeVelocity[0] = frame.nextSmoothedNodeVelocity.x;
			rec.smoothedNodeVelocity[1] = frame.nextSmoothedNodeVelocity.y;
			rec.smoothedNodeVelocity[2] = frame.nextSmoothedNodeVelocity.z;
			rec.lastNodeIdentity = frame.currentNodeIdentity;
		}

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
			frame.isCrossWithSidecar = true;
		} else {
			participant.crossPlanes = 0u;
		}
		if (def->renderMode == RenderMode::Mesh &&
			rec.sidecarKind == GPUParticlesKernel::SidecarKind::MeshState &&
			rec.sidecarSlab.valid && rec.sidecarSlab.quota >= rec.slab.quota &&
			MeshReady(presetIndex) && presetIndex < meshRuntime->drawRows.size()) {
			participant.meshTriangles = meshRuntime->drawRows[presetIndex].y;
			frame.isMeshWithSidecar = true;
		} else {
			participant.meshTriangles = 0u;
		}
		participant.occlude = EmitterOccluded(*def);
		participant.draining = rec.state == GPUParticlesKernel::InstanceState::Draining;
		participant.isOpaque = (def->blendMode == BlendMode::Opaque);
		participant.localSpace = (def->simulationSpace == EmitterDefinition::SimulationSpace::Local);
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
						if (flowData.mode.x == 1u) {
							frame.ribbonDense = dense;
							frame.ribbonMaxSamples = def->ribbon.maxSamples;
							frame.ribbonSlotQuota = flowData.ranges.w;
						}
					}
					break;
				}
			}
		}
		dynamicRenderParticipants.push_back(participant);
		resolvedFrames.push_back(frame);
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
			e.sceneLight.receiveParticleLights, e.sceneLight.receiveLightMask, staticCurrentWorldPos[ei], conservativeRadius);
	}
	for (const auto& p : dynamicRenderParticipants) {
		if (p.globalInstanceId >= simTableCapacity)
			continue;
		const auto& sim = dynamicSimDataScratch[p.globalInstanceId];
		const auto& pose = instancePoseScratch[p.globalInstanceId];
		const float3 worldPos(pose.curPos[0], pose.curPos[1], pose.curPos[2]);
		const float maxExt = std::max({ sim.halfExtentsAndJitter[0], sim.halfExtentsAndJitter[1], sim.halfExtentsAndJitter[2], sim.positionAndRadius[3] });
		const float conservativeRadius = maxExt + std::max(sim.gravityAndSpeedMax[3], 0.0f) * std::max(sim.lifeAndShapeBias[1], 0.0f);
		assignLocalAtlasSlot(p.globalInstanceId, static_cast<RenderMode>(p.renderMode), p.litAmount, p.lightCacheMode,
			p.receiveParticleLights, p.receiveLightMask, worldPos, conservativeRadius);
	}

	struct BackendPlan
	{
		bool ready = false;
		bool executed = false;
		std::vector<size_t> claimedFrameIndices;
	};
	BackendPlan billboardPlan{};
	BackendPlan crossPlan{};
	BackendPlan meshPlan{};
	BackendPlan ribbonPlan{};

	std::vector<GPUParticlesBatch::InstanceSimData> billboardSimScratch(simTableCapacity);
	std::vector<GPUParticlesBatch::InstanceSimData> crossSimScratch(simTableCapacity);
	std::vector<GPUParticlesBatch::InstanceSimData> meshSimScratch(simTableCapacity);
	for (size_t fi = 0; fi < resolvedFrames.size(); ++fi) {
		const auto& frame = resolvedFrames[fi];
		if (!frame.isStatic && frame.isCpuNativeContact)
			continue;
		if (frame.mode == RenderMode::Ribbon) {
			if (frame.ribbonDense < ribbonRuntime.flows.size() && frame.ribbonSlotQuota > 0u) {
				billboardSimScratch[frame.globalInstanceId] = dynamicSimDataScratch[frame.globalInstanceId];
				billboardSimScratch[frame.globalInstanceId].shapeParams[2] = 0u;
				billboardSimScratch[frame.globalInstanceId].slotParams[1] = frame.ribbonSlotQuota;
				ribbonPlan.claimedFrameIndices.push_back(fi);
			}
			continue;
		}
		if (frame.isStatic ? (frame.mode == RenderMode::CrossBillboard) : frame.isCrossWithSidecar) {
			crossSimScratch[frame.globalInstanceId] = dynamicSimDataScratch[frame.globalInstanceId];
			crossPlan.claimedFrameIndices.push_back(fi);
		} else if (frame.isStatic ? (frame.mode == RenderMode::Mesh) : frame.isMeshWithSidecar) {
			meshSimScratch[frame.globalInstanceId] = dynamicSimDataScratch[frame.globalInstanceId];
			meshPlan.claimedFrameIndices.push_back(fi);
		} else {
			billboardSimScratch[frame.globalInstanceId] = dynamicSimDataScratch[frame.globalInstanceId];
			billboardPlan.claimedFrameIndices.push_back(fi);
		}
	}

	std::vector<uint32_t> billboardDedicatedSlots;
	dynamicTotalFastSpawns = GPUParticlesBatch::BatchFrameBuilder::BuildEmitPrefixTable(
		billboardSimScratch, dynamicEmitPrefixScratch, billboardDedicatedSlots);
	GPUParticlesBatch::BatchFrameBuilder::BuildActiveSlabTable(
		billboardSimScratch, dynamicActiveSlabsScratch);

	std::vector<uint32_t> crossDedicatedSlots;
	const uint32_t crossTotalSpawns = GPUParticlesBatch::BatchFrameBuilder::BuildEmitPrefixTable(
		crossSimScratch, dynamicCrossEmitPrefixScratch, crossDedicatedSlots);
	GPUParticlesBatch::BatchFrameBuilder::BuildActiveSlabTable(
		crossSimScratch, dynamicCrossActiveSlabsScratch);

	std::vector<uint32_t> meshDedicatedSlots;
	const uint32_t meshTotalSpawns = GPUParticlesBatch::BatchFrameBuilder::BuildEmitPrefixTable(
		meshSimScratch, dynamicMeshEmitPrefixScratch, meshDedicatedSlots);
	GPUParticlesBatch::BatchFrameBuilder::BuildActiveSlabTable(
		meshSimScratch, dynamicMeshActiveSlabsScratch);

	std::vector<size_t> globalIdToFrameIndex(simTableCapacity, SIZE_MAX);
	for (size_t fi = 0; fi < resolvedFrames.size(); ++fi) {
		const uint32_t gid = resolvedFrames[fi].globalInstanceId;
		if (gid < simTableCapacity)
			globalIdToFrameIndex[gid] = fi;
	}
	auto backfillEmitPrefixBurst = [&](std::vector<GPUParticlesBatch::EmitPrefixEntry>& prefixTable) {
		for (auto& entry : prefixTable) {
			if (entry.instanceSlot < globalIdToFrameIndex.size()) {
				const size_t fi = globalIdToFrameIndex[entry.instanceSlot];
				if (fi < resolvedFrames.size()) {
					entry.burstSpawnCount = resolvedFrames[fi].pointBurstCount;
					entry.burstTime = resolvedFrames[fi].burstTime;
				}
			}
		}
	};
	backfillEmitPrefixBurst(dynamicEmitPrefixScratch);
	backfillEmitPrefixBurst(dynamicCrossEmitPrefixScratch);
	backfillEmitPrefixBurst(dynamicMeshEmitPrefixScratch);

	if (dynamicActiveSlabsScratch.empty() && dynamicCrossActiveSlabsScratch.empty() && dynamicMeshActiveSlabsScratch.empty() && ribbonPlan.claimedFrameIndices.empty())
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

		if (GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::InstancePoseEntry>(instancePoseBuffer, instancePoseCapacity, simTableCapacity, "GPUParticles::InstancePoses")) {
			GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::InstancePoseEntry>(
				*instancePoseBuffer, std::span<const GPUParticlesBatch::InstancePoseEntry>(instancePoseScratch), GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);
			poseTableUploadedThisFrame = true;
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

	billboardPlan.ready = !dynamicActiveSlabsScratch.empty() && dynamicActiveSlabsBuffer && dynamicActiveSlabsBuffer->srv &&
		(dynamicTotalFastSpawns == 0u || (emitBatchedCS && emitBatchedCB && dynamicEmitPrefixBuffer && dynamicEmitPrefixBuffer->srv)) &&
		(billboardDedicatedSlots.empty() || (emitCS && emitterCB && perFrameCB)) &&
		simulateBatchedCS && simulateBatchedCB;
	crossPlan.ready = !dynamicCrossActiveSlabsScratch.empty() && crossAvailable && crossStateBuffer && crossStateBuffer->uav &&
		dynamicCrossActiveSlabsBuffer && dynamicCrossActiveSlabsBuffer->srv &&
		UploadCrossSnapshot(false) && crossEmitterBuffer && crossEmitterBuffer->srv &&
		(crossTotalSpawns == 0u || (emitBatchedCrossCS && emitBatchedCB && dynamicCrossEmitPrefixBuffer && dynamicCrossEmitPrefixBuffer->srv)) &&
		(crossDedicatedSlots.empty() || (crossEmitCS && crossEmitterCB && emitterCB && perFrameCB)) &&
		simulateBatchedCrossCS && simulateBatchedCB;
	meshPlan.ready = !dynamicMeshActiveSlabsScratch.empty() && meshRuntime && meshRuntime->committed && meshRuntime->states &&
		meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex) &&
		meshRuntime->states->StateUAV() && meshRuntime->states->MetaSRV() && meshRuntime->states->PublicationCB() &&
		dynamicMeshActiveSlabsBuffer && dynamicMeshActiveSlabsBuffer->srv &&
		(meshTotalSpawns == 0u || (emitBatchedMeshCS && emitBatchedCB && dynamicMeshEmitPrefixBuffer && dynamicMeshEmitPrefixBuffer->srv)) &&
		(meshDedicatedSlots.empty() || (meshRuntime->states->EmitShader() && emitterCB && perFrameCB)) &&
		simulateBatchedMeshCS && simulateBatchedCB;
	ribbonPlan.ready = !ribbonPlan.claimedFrameIndices.empty() && billboardPlan.ready &&
		ribbonRuntime.available && ribbonRuntime.emit && emitterCB && perFrameCB;

	if (meshSceneCapture.HasActiveTargets())
		meshSceneCapture.FinalizeForEmit(globals::d3d::device, a_context, meshEmission);

	ID3D11UnorderedAccessView* uavs[3] = { particleBuffer->uav.get(), deadListBuffer->uav.get(), deadCountBuffer->uav.get() };
	ID3D11UnorderedAccessView* nullUavs[3] = { nullptr, nullptr, nullptr };

	auto dispatchDedicatedEmit = [&](const ResolvedInstanceFrame& frame, uint32_t spawnCount, ID3D11ComputeShader* shader,
									 bool bindCrossSidecar, bool bindMeshSidecar) -> bool {
		if (!shader || spawnCount == 0u || !emitterCB || !perFrameCB)
			return false;
		const auto& def = *frame.def;
		const float3 emitOrigin = frame.isLocalSpace ? float3(0.0f, 0.0f, 0.0f) :
			(frame.effectiveFollowWeight > 0.0f ?
				float3(
					std::lerp(frame.prevWorldPos.x, frame.worldPos.x, 1.0f - frame.effectiveFollowWeight),
					std::lerp(frame.prevWorldPos.y, frame.worldPos.y, 1.0f - frame.effectiveFollowWeight),
					std::lerp(frame.prevWorldPos.z, frame.worldPos.z, 1.0f - frame.effectiveFollowWeight)) :
				frame.worldPos);
		EmitterData emitterData = BuildEmitterData(def, emitOrigin, frame.globalInstanceId, frame.slotBase, spawnCount);
		emitterData.prevPosition = frame.isLocalSpace ? float3(0.0f, 0.0f, 0.0f) : frame.prevWorldPos;
		emitterData.direction = frame.resolvedDirection;
		emitterData.gravity = frame.resolvedGravity;
		emitterData.maxParticles = (frame.mode == RenderMode::Ribbon) ? frame.ribbonSlotQuota : frame.logicalQuota;
		try {
			emitterCB->Update(emitterData);
		} catch (const std::exception& error) {
			if (bindMeshSidecar && meshRuntime && meshRuntime->states)
				meshRuntime->states->Invalidate("Mesh dedicated-emit CB upload failed");
			logger::warn("[GPU Particles] Dedicated emit CB upload failed: {}", error.what());
			return false;
		}

		ID3D11Buffer* cbs[2] = { emitterCB->CB(), perFrameCB->CB() };
		a_context->CSSetConstantBuffers(0, 2, cbs);

		ID3D11Buffer* nativeVelocityCb = nullptr;
		if (frame.nativeVelocityValid) {
			try {
				if (!nativeBirthVelocityAttempted) {
					nativeBirthVelocityAttempted = true;
					nativeBirthVelocityBuffer = std::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>(), "GPUParticles::NativeBirthVelocity");
				}
				if (nativeBirthVelocityBuffer) {
					nativeBirthVelocityBuffer->Update(float4(frame.inheritedVelocity.x, frame.inheritedVelocity.y, frame.inheritedVelocity.z, 1.0f));
					nativeVelocityCb = nativeBirthVelocityBuffer->CB();
				}
			} catch (...) {
				nativeBirthVelocityBuffer.reset();
			}
		}
		ID3D11Buffer* subFrameCb = nullptr;
		if (frame.pointBurstCount > 0u) {
			try {
				if (!emitSubFrameAttempted) {
					emitSubFrameAttempted = true;
					emitSubFrameBuffer = std::make_unique<ConstantBuffer>(ConstantBufferDesc<EmitSubFrameCBData>(), "GPUParticles::EmitSubFrame");
				}
				if (emitSubFrameBuffer) {
					emitSubFrameBuffer->Update(EmitSubFrameCBData{ frame.pointBurstCount, frame.burstTime, {} });
					subFrameCb = emitSubFrameBuffer->CB();
				}
			} catch (...) {
				emitSubFrameBuffer.reset();
			}
		}
		ID3D11Buffer* subAndVelCbs[2] = { subFrameCb, nativeVelocityCb };
		a_context->CSSetConstantBuffers(6, 2, subAndVelCbs);

		ID3D11ShaderResourceView* cloudViews[1] = { def.shape.pointCloud ? def.shape.pointCloud->srv.get() : nullptr };
		a_context->CSSetShaderResources(0, 1, cloudViews);

		bool boundMeshEmission = false;
		if (def.shape.type == ShapeType::Mesh) {
			if (def.shape.meshSource == MeshShapeSource::Scene) {
				std::shared_ptr<GPUParticlesMeshEmission::Surface> sceneSurface;
				DirectX::XMFLOAT4X4 sceneTransform{};
				bool sceneApplyTransform = false;
				if (meshSceneCapture.ResolveForEmit(frame.presetIndex, sceneSurface, sceneTransform, sceneApplyTransform) && sceneSurface) {
					if (def.shape.meshNormalSmooth > 0.0f &&
						(!sceneSurface->hasSmoothField || std::abs(sceneSurface->builtSmoothRadius - def.shape.meshNormalSmoothRadius) > 1e-3f)) {
						meshEmission.ComputeSmoothNormals(globals::d3d::device, a_context, *sceneSurface, def.shape.meshNormalSmoothRadius);
					}
					boundMeshEmission = meshEmission.BindForEmit(
						globals::d3d::device, a_context, *sceneSurface, sceneTransform,
						def.shape.meshUseSurfaceNormal, sceneApplyTransform, def.shape.meshNormalSmooth, def.shape.meshNormalSmoothRadius);
				}
			} else if (frame.presetIndex < meshEmissionSurfaces.size()) {
				const auto& meshSurface = meshEmissionSurfaces[frame.presetIndex];
				if (meshSurface && meshRuntime && meshSurface->generation == meshRuntime->generation) {
					if (def.shape.meshNormalSmooth > 0.0f &&
						(!meshSurface->hasSmoothField || std::abs(meshSurface->builtSmoothRadius - def.shape.meshNormalSmoothRadius) > 1e-3f)) {
						meshEmission.ComputeSmoothNormals(globals::d3d::device, a_context, *meshSurface, def.shape.meshNormalSmoothRadius);
					}
					float3 tangent(1.0f, 0.0f, 0.0f), bitangent(0.0f, 1.0f, 0.0f), axis(0.0f, 0.0f, 1.0f);
					if (frame.useShapeOrientation) {
						const float4 q = frame.shapeOrientation;
						const auto qrot = [&q](const float3& v) {
							const float3 qv(q.x, q.y, q.z);
							const float3 t = float3(
								2.0f * (qv.y * v.z - qv.z * v.y),
								2.0f * (qv.z * v.x - qv.x * v.z),
								2.0f * (qv.x * v.y - qv.y * v.x));
							const float3 c(
								qv.y * t.z - qv.z * t.y,
								qv.z * t.x - qv.x * t.z,
								qv.x * t.y - qv.y * t.x);
							return v + t * q.w + c;
						};
						tangent = qrot(float3(1.0f, 0.0f, 0.0f));
						bitangent = qrot(float3(0.0f, 1.0f, 0.0f));
						axis = qrot(float3(0.0f, 0.0f, 1.0f));
					} else {
						axis = frame.resolvedDirection;
						const float axisLenSq = axis.x * axis.x + axis.y * axis.y + axis.z * axis.z;
						if (axisLenSq > 1e-12f) {
							const float inv = 1.0f / std::sqrt(axisLenSq);
							axis = float3(axis.x * inv, axis.y * inv, axis.z * inv);
						} else {
							axis = float3(0.0f, 0.0f, 1.0f);
						}
						if (std::abs(axis.z) > 0.999f) {
							bitangent = axis.z > 0.0f ? float3(0.0f, 1.0f, 0.0f) : float3(0.0f, -1.0f, 0.0f);
						} else {
							const float3 rawT(-axis.y, axis.x, 0.0f);
							const float tInv = 1.0f / std::sqrt(rawT.x * rawT.x + rawT.y * rawT.y);
							tangent = float3(rawT.x * tInv, rawT.y * tInv, 0.0f);
							bitangent = float3(
								axis.y * tangent.z - axis.z * tangent.y,
								axis.z * tangent.x - axis.x * tangent.z,
								axis.x * tangent.y - axis.y * tangent.x);
						}
					}
					const float3 sc = def.shape.scale;
					const float3 meshOrigin = emitOrigin;
					DirectX::XMFLOAT4X4 meshTransform{
						tangent.x * sc.x, bitangent.x * sc.y, axis.x * sc.z, meshOrigin.x,
						tangent.y * sc.x, bitangent.y * sc.y, axis.y * sc.z, meshOrigin.y,
						tangent.z * sc.x, bitangent.z * sc.y, axis.z * sc.z, meshOrigin.z,
						0.0f,             0.0f,               0.0f,          1.0f
					};
					boundMeshEmission = meshEmission.BindForEmit(
						globals::d3d::device, a_context, *meshSurface, meshTransform,
						def.shape.meshUseSurfaceNormal, true, def.shape.meshNormalSmooth, def.shape.meshNormalSmoothRadius);
				}
			}
		}

		if (bindCrossSidecar) {
			try {
				crossEmitterCB->Update(crossSnapshot[frame.globalInstanceId]);
				ID3D11Buffer* crossConstant = crossEmitterCB->CB();
				a_context->CSSetConstantBuffers(2, 1, &crossConstant);
				ID3D11UnorderedAccessView* crossOutput = crossStateBuffer->uav.get();
				a_context->CSSetUnorderedAccessViews(3, 1, &crossOutput, nullptr);
			} catch (const std::exception& error) {
				crossAvailable = false;
				if (boundMeshEmission)
					meshEmission.UnbindForEmit(a_context);
				ID3D11ShaderResourceView* nullCloud[1] = { nullptr };
				a_context->CSSetShaderResources(0, 1, nullCloud);
				ID3D11Buffer* nullSubAndVel[2] = { nullptr, nullptr };
				a_context->CSSetConstantBuffers(6, 2, nullSubAndVel);
				ID3D11Buffer* nullCbs[2] = { nullptr, nullptr };
				a_context->CSSetConstantBuffers(0, 2, nullCbs);
				logger::error("[GPU Particles] Cross dedicated emitter upload failed: {}", error.what());
				return false;
			}
		}

		if (bindMeshSidecar) {
			const bool boundOk = frame.isStatic ?
				meshRuntime->states->BindEmitter(a_context, frame.staticIndex, meshMainGeneration, updateTiming.frameIndex) :
				meshRuntime->states->BindDynamicEmitter(a_context, meshRuntime->frameMetadata[frame.globalInstanceId], meshMainGeneration, updateTiming.frameIndex);
			if (!boundOk) {
				if (boundMeshEmission)
					meshEmission.UnbindForEmit(a_context);
				ID3D11ShaderResourceView* nullCloud[1] = { nullptr };
				a_context->CSSetShaderResources(0, 1, nullCloud);
				ID3D11Buffer* nullSubAndVel[2] = { nullptr, nullptr };
				a_context->CSSetConstantBuffers(6, 2, nullSubAndVel);
				ID3D11Buffer* nullCbs[2] = { nullptr, nullptr };
				a_context->CSSetConstantBuffers(0, 2, nullCbs);
				return false;
			}
		}

		a_context->CSSetShader(shader, nullptr, 0);
		a_context->Dispatch((spawnCount + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);

		if (boundMeshEmission)
			meshEmission.UnbindForEmit(a_context);
		ID3D11ShaderResourceView* nullCloud[1] = { nullptr };
		a_context->CSSetShaderResources(0, 1, nullCloud);
		ID3D11Buffer* nullSubAndVel[2] = { nullptr, nullptr };
		a_context->CSSetConstantBuffers(6, 2, nullSubAndVel);
		ID3D11Buffer* nullCbs[2] = { nullptr, nullptr };
		a_context->CSSetConstantBuffers(0, 2, nullCbs);
		if (bindCrossSidecar) {
			ID3D11Buffer* nullCrossCb = nullptr;
			a_context->CSSetConstantBuffers(2, 1, &nullCrossCb);
		}
		if (bindMeshSidecar) {
			ID3D11Buffer* nullMeshCbs[2] = { nullptr, nullptr };
			a_context->CSSetConstantBuffers(2, 2, nullMeshCbs);
		}
		return true;
	};

	// Phase 1 (Emit): Billboard batched + dedicated emits, and sharded ParticleChain Ribbon emits (before any Simulate).
	a_context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);

	if (billboardPlan.ready && dynamicTotalFastSpawns > 0 && emitBatchedCS && emitBatchedCB && dynamicEmitPrefixBuffer && dynamicEmitPrefixBuffer->srv) {
		EmitBatchedCBData emitCb{ dynamicTotalFastSpawns, static_cast<uint32_t>(dynamicEmitPrefixScratch.size()), updateTiming.frameIndex, a_simDt };
		emitBatchedCB->Update(emitCb);
		ID3D11Buffer* cbs[1] = { emitBatchedCB->CB() };
		ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicEmitPrefixBuffer->srv.get() };
		a_context->CSSetShader(emitBatchedCS.get(), nullptr, 0);
		a_context->CSSetConstantBuffers(0, 1, cbs);
		a_context->CSSetShaderResources(0, 2, srvs);
		a_context->Dispatch((dynamicTotalFastSpawns + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);
	}

	if (billboardPlan.ready && !billboardDedicatedSlots.empty()) {
		ID3D11ShaderResourceView* nullBatchedSrvs[2] = { nullptr, nullptr };
		a_context->CSSetShaderResources(0, 2, nullBatchedSrvs);
		for (const uint32_t gid : billboardDedicatedSlots) {
			if (gid >= globalIdToFrameIndex.size())
				continue;
			const size_t fi = globalIdToFrameIndex[gid];
			if (fi >= resolvedFrames.size())
				continue;
			const auto& frame = resolvedFrames[fi];
			dispatchDedicatedEmit(frame, frame.spawnCount, emitCS.get(), false, false);
		}
	}

	if (ribbonPlan.ready) {
		ID3D11ShaderResourceView* nullBatchedSrvs[2] = { nullptr, nullptr };
		a_context->CSSetShaderResources(0, 2, nullBatchedSrvs);
		for (const size_t fi : ribbonPlan.claimedFrameIndices) {
			const auto& frame = resolvedFrames[fi];
			uint32_t ribbonSpawns = frame.spawnCount;
			if (!BeginDynamicRibbonBirths(frame.ribbonDense, frame.ribbonMaxSamples, frame.uncappedRequested, ribbonSpawns))
				continue;
			if (ribbonSpawns > 0u) {
				dispatchDedicatedEmit(frame, ribbonSpawns, ribbonRuntime.emit.get(), false, false);
			}
		}
		ID3D11UnorderedAccessView* nullReceiptUav[1] = { nullptr };
		a_context->CSSetUnorderedAccessViews(3, 1, nullReceiptUav, nullptr);
		a_context->CSSetShader(nullptr, nullptr, 0);
	}

	// Phase 2 (Simulate): unified SimulateBatchedCS across all Billboards, Volumes, ParticleChain Ribbons, Cross, and Mesh.
	const bool wantAtlasReduction = !frameLocalAtlasSlots.empty();
	bool atlasReductionPrepared = false;
	if (wantAtlasReduction && (!dynamicActiveSlabsScratch.empty() || !dynamicCrossActiveSlabsScratch.empty())) {
		atlasReductionPrepared = lightProxy.PrepareLocalAtlasReduction(
			globals::d3d::device, a_context, instanceLocalAtlasSlotPlusOne, !a_paused && a_simDt > 0.0f);
	}
	const uint32_t localAtlasSlotCountForSim = atlasReductionPrepared ? static_cast<uint32_t>(frameLocalAtlasSlots.size()) : 0u;

	if (billboardPlan.ready || crossPlan.ready || meshPlan.ready)
		depthCollision.UpdateSimCB(a_paused);

	if (billboardPlan.ready) {
		SimulateBatchedCBData simCb{ a_simDt, static_cast<uint32_t>(dynamicActiveSlabsScratch.size()), localAtlasSlotCountForSim, static_cast<float>(simTimeSeconds),
			{ frameWorldWind.x, frameWorldWind.y, frameWorldWind.z, 0.0f } };
		simulateBatchedCB->Update(simCb);
		ID3D11Buffer* cbs[2] = { simulateBatchedCB->CB(), depthCollision.SimCB() };
		ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicActiveSlabsBuffer->srv.get() };
		ID3D11ShaderResourceView* poseAndDepthSrvs[2] = { InstancePoseSRV(), depthCollision.LinearDepthSRV() };
		a_context->CSSetShader(simulateBatchedCS.get(), nullptr, 0);
		a_context->CSSetConstantBuffers(0, 2, cbs);
		a_context->CSSetShaderResources(0, 2, srvs);
		a_context->CSSetShaderResources(4, 2, poseAndDepthSrvs);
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
		ID3D11ShaderResourceView* nullPoseAndDepthSrvs[2] = { nullptr, nullptr };
		ID3D11Buffer* nullDepthCb[1] = { nullptr };
		a_context->CSSetShaderResources(4, 2, nullPoseAndDepthSrvs);
		a_context->CSSetConstantBuffers(1, 1, nullDepthCb);
		billboardPlan.executed = true;
	}

	if (crossPlan.ready) {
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

		if (!crossDedicatedSlots.empty()) {
			ID3D11ShaderResourceView* nullCrossLoopSrvs[3] = { nullptr, nullptr, nullptr };
			a_context->CSSetShaderResources(0, 3, nullCrossLoopSrvs);
			for (const uint32_t gid : crossDedicatedSlots) {
				if (gid >= globalIdToFrameIndex.size())
					continue;
				const size_t fi = globalIdToFrameIndex[gid];
				if (fi >= resolvedFrames.size())
					continue;
				const auto& frame = resolvedFrames[fi];
				dispatchDedicatedEmit(frame, frame.spawnCount, crossEmitCS.get(), true, false);
			}
			a_context->CSSetUnorderedAccessViews(3, 1, crossUav, nullptr);
			a_context->CSSetShaderResources(2, 1, crossEmitterSrv);
		}

		if (simulateBatchedCrossCS && simulateBatchedCB && dynamicCrossActiveSlabsBuffer && dynamicCrossActiveSlabsBuffer->srv) {
			SimulateBatchedCBData simCb{ a_simDt, static_cast<uint32_t>(dynamicCrossActiveSlabsScratch.size()), localAtlasSlotCountForSim, static_cast<float>(simTimeSeconds),
				{ frameWorldWind.x, frameWorldWind.y, frameWorldWind.z, 0.0f } };
			simulateBatchedCB->Update(simCb);
			ID3D11Buffer* cbs[2] = { simulateBatchedCB->CB(), depthCollision.SimCB() };
			ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicCrossActiveSlabsBuffer->srv.get() };
			ID3D11ShaderResourceView* poseAndDepthSrvs[2] = { InstancePoseSRV(), depthCollision.LinearDepthSRV() };
			a_context->CSSetShader(simulateBatchedCrossCS.get(), nullptr, 0);
			a_context->CSSetConstantBuffers(0, 2, cbs);
			a_context->CSSetShaderResources(0, 2, srvs);
			a_context->CSSetShaderResources(4, 2, poseAndDepthSrvs);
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
			ID3D11ShaderResourceView* nullPoseAndDepthSrvs[2] = { nullptr, nullptr };
			ID3D11Buffer* nullDepthCb[1] = { nullptr };
			a_context->CSSetShaderResources(4, 2, nullPoseAndDepthSrvs);
			a_context->CSSetConstantBuffers(1, 1, nullDepthCb);
			crossPlan.executed = true;
		}

		ID3D11UnorderedAccessView* nullCrossUav[1] = { nullptr };
		ID3D11ShaderResourceView* nullCrossSrv[1] = { nullptr };
		a_context->CSSetUnorderedAccessViews(3, 1, nullCrossUav, nullptr);
		a_context->CSSetShaderResources(2, 1, nullCrossSrv);
	}

	if (meshPlan.ready) {
		ID3D11UnorderedAccessView* meshUav[1] = { meshRuntime->states->StateUAV() };
		ID3D11ShaderResourceView* meshMetaSrv[1] = { meshRuntime->states->MetaSRV() };
		ID3D11Buffer* meshPubCb[1] = { meshRuntime->states->PublicationCB() };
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

		if (!meshDedicatedSlots.empty()) {
			ID3D11ShaderResourceView* nullMeshLoopSrvs[3] = { nullptr, nullptr, nullptr };
			ID3D11Buffer* nullMeshPubCb[1] = { nullptr };
			a_context->CSSetShaderResources(0, 3, nullMeshLoopSrvs);
			a_context->CSSetConstantBuffers(3, 1, nullMeshPubCb);
			for (const uint32_t gid : meshDedicatedSlots) {
				if (gid >= globalIdToFrameIndex.size())
					continue;
				const size_t fi = globalIdToFrameIndex[gid];
				if (fi >= resolvedFrames.size())
					continue;
				const auto& frame = resolvedFrames[fi];
				dispatchDedicatedEmit(frame, frame.spawnCount, meshRuntime->states->EmitShader(), false, true);
			}
			a_context->CSSetUnorderedAccessViews(3, 1, meshUav, nullptr);
			a_context->CSSetShaderResources(2, 1, meshMetaSrv);
			a_context->CSSetConstantBuffers(3, 1, meshPubCb);
		}

		if (simulateBatchedMeshCS && simulateBatchedCB && dynamicMeshActiveSlabsBuffer && dynamicMeshActiveSlabsBuffer->srv) {
			SimulateBatchedCBData simCb{ a_simDt, static_cast<uint32_t>(dynamicMeshActiveSlabsScratch.size()), 0u, static_cast<float>(simTimeSeconds),
				{ frameWorldWind.x, frameWorldWind.y, frameWorldWind.z, 0.0f } };
			simulateBatchedCB->Update(simCb);
			ID3D11Buffer* cbs[2] = { simulateBatchedCB->CB(), depthCollision.SimCB() };
			ID3D11ShaderResourceView* srvs[2] = { dynamicSimDataBuffer->srv.get(), dynamicMeshActiveSlabsBuffer->srv.get() };
			ID3D11ShaderResourceView* poseAndDepthSrvs[2] = { InstancePoseSRV(), depthCollision.LinearDepthSRV() };
			a_context->CSSetShader(simulateBatchedMeshCS.get(), nullptr, 0);
			a_context->CSSetConstantBuffers(0, 2, cbs);
			a_context->CSSetShaderResources(0, 2, srvs);
			a_context->CSSetShaderResources(4, 2, poseAndDepthSrvs);
			a_context->Dispatch(static_cast<uint32_t>(dynamicMeshActiveSlabsScratch.size()), 1u, 1u);
			ID3D11ShaderResourceView* nullPoseAndDepthSrvs[2] = { nullptr, nullptr };
			ID3D11Buffer* nullDepthCb[1] = { nullptr };
			a_context->CSSetShaderResources(4, 2, nullPoseAndDepthSrvs);
			a_context->CSSetConstantBuffers(1, 1, nullDepthCb);
			meshPlan.executed = true;
		}

		ID3D11UnorderedAccessView* nullMeshUav[1] = { nullptr };
		ID3D11ShaderResourceView* nullMeshSrv[1] = { nullptr };
		ID3D11Buffer* nullMeshCb[1] = { nullptr };
		a_context->CSSetUnorderedAccessViews(3, 1, nullMeshUav, nullptr);
		a_context->CSSetShaderResources(2, 1, nullMeshSrv);
		a_context->CSSetConstantBuffers(3, 1, nullMeshCb);
	}

	ID3D11ShaderResourceView* nullSrvs[2] = { nullptr, nullptr };
	a_context->CSSetShaderResources(0, 2, nullSrvs);
	a_context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);

	// Phase 3 (Post-Simulate / Topology Commit): prune expired nodes & link sharded birth receipts for all active ParticleChain Ribbons.
	if (ribbonPlan.ready && billboardPlan.executed) {
		for (const size_t fi : ribbonPlan.claimedFrameIndices) {
			FinishDynamicRibbonChain(resolvedFrames[fi].ribbonDense);
		}
		ribbonPlan.executed = true;
	}

	// Commit phase: only commit clocks, origins, and batch-ownership flags for plans that executed.
	const bool diagnosticFrame = updatePanelVisible && (updateTiming.frameIndex % 30) == 0;
	auto commitExecutedPlan = [&](const BackendPlan& plan) {
		if (!plan.executed)
			return;
		for (const size_t fi : plan.claimedFrameIndices) {
			const auto& frame = resolvedFrames[fi];
			if (frame.isStatic) {
				auto& def = emitters[frame.staticIndex];
				if (diagnosticFrame) {
					const float travelDistance = (frame.worldPos - frame.prevWorldPos).Length();
					logger::info("[GPU Particles] DIAGE emitter={} file='{}' name='{}' position=({:.2f},{:.2f},{:.2f}) prevPosition=({:.2f},{:.2f},{:.2f}) spawnCount={} travel={:.2f} quota={}",
						frame.staticIndex, def.fileName, def.name,
						frame.worldPos.x, frame.worldPos.y, frame.worldPos.z,
						frame.prevWorldPos.x, frame.prevWorldPos.y, frame.prevWorldPos.z,
						frame.spawnCount, travelDistance, frame.logicalQuota);
					if (def.attachNode) {
						const RE::NiPoint3 nodeWorld = def.attachNode->world.translate;
						const float3 nodePosition(nodeWorld.x, nodeWorld.y, nodeWorld.z);
						const auto* nodeRtti = def.attachNode->GetRTTI();
						logger::info("[GPU Particles] DIAGA emitter={} file='{}' source={} node='{}' <{}> world=({:.2f}, {:.2f}, {:.2f}) origin=({:.2f}, {:.2f}, {:.2f}) delta={:.4f} rotate={}",
							frame.staticIndex, def.fileName, NodeSourceName(def.attachSource),
							def.attachNode->name.c_str(),
							(nodeRtti && nodeRtti->GetName()) ? nodeRtti->GetName() : "NiAVObject",
							nodePosition.x, nodePosition.y, nodePosition.z,
							frame.worldPos.x, frame.worldPos.y, frame.worldPos.z,
							(frame.worldPos - nodePosition).Length(), def.attachRotateDirection);
					}
				}
				def.emissionAccumulator = frame.nextClock.accumulator;
				def.burstTimer = frame.nextClock.burstTimer;
				def.burstsFired = frame.nextClock.burstsFired;
				def.pendingManualBursts = 0;
				def.lastSpawnCount = frame.spawnCount;
				def.previousWorldPosition = frame.worldPos;
				def.emitterInitialized = true;
				def.previousHostRotation = frame.curHostRot;
				def.hasPreviousHostRotation = true;
				def.smoothedNodeVelocity = frame.nextSmoothedNodeVelocity;
				def.lastNodeIdentity = frame.currentNodeIdentity;
			} else if (frame.dynamicSlot < mutableInstances.size()) {
				auto& rec = mutableInstances[frame.dynamicSlot];
				rec.emissionClock = frame.nextClock;
				rec.pendingBurstCount = 0;
				rec.prevHostRotation[0] = frame.curHostRot.x;
				rec.prevHostRotation[1] = frame.curHostRot.y;
				rec.prevHostRotation[2] = frame.curHostRot.z;
				rec.prevHostRotation[3] = frame.curHostRot.w;
				rec.hasPrevHostRotation = true;
				rec.smoothedNodeVelocity[0] = frame.nextSmoothedNodeVelocity.x;
				rec.smoothedNodeVelocity[1] = frame.nextSmoothedNodeVelocity.y;
				rec.smoothedNodeVelocity[2] = frame.nextSmoothedNodeVelocity.z;
				rec.lastNodeIdentity = frame.currentNodeIdentity;
			}
		}
	};
	commitExecutedPlan(billboardPlan);
	commitExecutedPlan(crossPlan);
	commitExecutedPlan(meshPlan);
	commitExecutedPlan(ribbonPlan);
}

void GPUParticles::DrawDynamicUnsortedFallback(ID3D11DeviceContext* a_context)
{
	if (!a_context || !renderVSBatchedSlabs || !renderPS || !particleBuffer ||
		!emitterRenderDataBuffer || !emitterRenderDataBuffer->srv)
		return;

	std::vector<GPUParticlesBatch::ActiveSlabChunk> pureDynamicBillboardChunks;
	for (const auto& p : dynamicRenderParticipants) {
		if (p.renderMode == static_cast<uint32_t>(RenderMode::Billboard) &&
			p.crossPlanes == 0u && p.meshTriangles == 0u &&
			p.quota > 0u && p.slotBase != UINT32_MAX) {
			for (uint32_t off = 0u; off < p.quota; off += GPUParticlesBatch::kSlabChunkSize) {
				pureDynamicBillboardChunks.push_back(GPUParticlesBatch::ActiveSlabChunk{ p.slotBase + off, p.globalInstanceId });
			}
		}
	}
	if (pureDynamicBillboardChunks.empty())
		return;

	try {
		if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
				dynamicFallbackDrawSlabsBuffer, dynamicFallbackDrawSlabsCapacity,
				static_cast<uint32_t>(pureDynamicBillboardChunks.size()), "GPUParticles::DynamicFallbackDrawSlabs")) {
			return;
		}
		GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
			*dynamicFallbackDrawSlabsBuffer,
			std::span<const GPUParticlesBatch::ActiveSlabChunk>(pureDynamicBillboardChunks),
			GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
	} catch (...) {
		return;
	}
	ID3D11ShaderResourceView* slabsSrv = dynamicFallbackDrawSlabsBuffer ? dynamicFallbackDrawSlabsBuffer->srv.get() : nullptr;
	const uint32_t chunkCount = static_cast<uint32_t>(pureDynamicBillboardChunks.size());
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
