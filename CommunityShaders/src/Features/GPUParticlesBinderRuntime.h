#pragma once

#include <fstream>
#include <sstream>

namespace GPUParticlesBinderRuntime
{
	inline uint64_t MakeBindingKey(uint32_t a_rawHandle, uint32_t a_ruleIndex, uint8_t a_tagType = 0u) noexcept
	{
		return (static_cast<uint64_t>(a_rawHandle) << 20) |
		       (static_cast<uint64_t>(a_tagType) << 16) |
		       (static_cast<uint64_t>(a_ruleIndex) & 0xFFFFull);
	}

	inline void CollectFormKeywordsLower(RE::TESForm* a_form, std::vector<std::string>& a_out)
	{
		if (!a_form)
			return;
		if (const auto* kwForm = a_form->As<RE::BGSKeywordForm>()) {
			for (uint32_t i = 0; i < kwForm->GetNumKeywords(); ++i) {
				if (const auto kw = kwForm->GetKeywordAt(i); kw.has_value() && kw.value()) {
					if (const char* eid = kw.value()->GetFormEditorID(); eid && eid[0] != '\0') {
						a_out.push_back(GPUParticlesBinder::ToLowerAscii(eid));
					}
				}
			}
		}
	}

	inline void TryRegisterModelFormRef(
		RE::TESObjectREFR* a_ref,
		const std::vector<GPUParticlesBinder::BindingRule>& a_rules,
		GPUParticlesBinder::BindingScheduler& a_scheduler)
	{
		if (!a_ref || a_rules.empty())
			return;
		auto* base = a_ref->GetBaseObject();
		if (!base)
			return;

		const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(a_ref);
		if (rawHandle == 0u)
			return;

		std::string modelPathLower;
		if (const auto* model = base->As<RE::TESModel>(); model && model->model.c_str()) {
			modelPathLower = GPUParticlesBinder::ToLowerAscii(model->model.c_str());
		}
		const uint32_t formId = base->GetFormID();
		const char* eidPtr = base->GetFormEditorID();
		const std::string editorIdLower = (eidPtr && eidPtr[0] != '\0') ? GPUParticlesBinder::ToLowerAscii(eidPtr) : std::string{};
		std::vector<std::string> keywordsLower;
		CollectFormKeywordsLower(base, keywordsLower);

		const auto pos = a_ref->GetPosition();
		for (uint32_t idx = 0; idx < static_cast<uint32_t>(a_rules.size()); ++idx) {
			const auto& rule = a_rules[idx];
			if (!GPUParticlesBinder::MatchesModelForm(rule, modelPathLower, formId, editorIdLower, keywordsLower))
				continue;

			GPUParticlesBinder::DormantBinding binding{};
			binding.bindingKey = MakeBindingKey(rawHandle, idx, 1u);
			binding.ruleIndex = idx;
			binding.priority = rule.priority;
			binding.preset = rule.preset;
			binding.nodeName = rule.nodeName;
			binding.hostKind = rule.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
			binding.targetHandle = rawHandle;
			binding.targetFormId = a_ref->GetFormID();
			binding.worldPos[0] = pos.x;
			binding.worldPos[1] = pos.y;
			binding.worldPos[2] = pos.z;
			binding.activateDistance = rule.activateDistance;
			binding.deactivateDistance = rule.deactivateDistance;
			binding.allowLargeQuota = rule.allowLargeQuota;
			binding.rotateDirection = rule.rotateDirection;
			binding.maxQuota = rule.maxQuota;
			binding.drainOnDeactivate = rule.drainOnDeactivate;
			binding.hasCollisionOverflowOverride = rule.hasCollisionOverflowOverride;
			binding.collisionOverflowOverride = rule.collisionOverflowOverride;
			a_scheduler.UpsertDormant(std::move(binding));
		}
	}

	class GPUParticlesObjectLoadedSink final : public RE::BSTEventSink<RE::TESObjectLoadedEvent>
	{
	public:
		static void Register()
		{
			static GPUParticlesObjectLoadedSink singleton;
			static bool registered = false;
			if (registered)
				return;
			if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
				holder->AddEventSink(&singleton);
				registered = true;
			}
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent* a_event, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
		{
			if (a_event && a_event->formID != 0u) {
				globals::features::gpuParticles.EnqueueBinderObjectLoaded(a_event->formID, a_event->loaded);
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	class GPUParticlesAnimEventSink final : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
	{
	public:
		static GPUParticlesAnimEventSink* GetSingleton()
		{
			static GPUParticlesAnimEventSink singleton;
			return &singleton;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent* a_event, RE::BSTEventSource<RE::BSAnimationGraphEvent>*) override
		{
			if (!a_event || !a_event->holder || !a_event->tag.c_str())
				return RE::BSEventNotifyControl::kContinue;
			auto* ref = const_cast<RE::TESObjectREFR*>(a_event->holder);
			const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(ref);
			if (rawHandle != 0u) {
				const bool isPlayer = (ref == RE::PlayerCharacter::GetSingleton());
				GPUParticlesNativeInputs::Inputs::Get().SubmitAnimEvent(rawHandle, a_event->tag.c_str(), isPlayer);
				globals::features::gpuParticles.OnBinderAnimEvent(rawHandle, a_event->tag.c_str(), isPlayer);
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
}

void GPUParticles::GameLoaded()
{
	binderAnimSinkAttached = false;
	attachedAnimActorHandles.clear();
	binderRehydrateRequested.store(true, std::memory_order_release);
}

void GPUParticles::OnBinderClear()
{
	{
		std::lock_guard eventLock(binderPendingEventsMutex);
		binderPendingObjectEvents.clear();
	}
	std::lock_guard lock(binderMutex);
	binderScheduler.ClearAll();
	binderTrackedEffects.clear();
	binderActiveEnvTags.clear();
	binderActiveQuestTags.clear();
	attachedAnimActorHandles.clear();
	binderPollAccumulator = 0.0f;
	binderRehydrateRequested.store(true, std::memory_order_release);
}

void GPUParticles::EnsureActorAnimEventSink(const RE::ObjectRefHandle& a_source)
{
	if (!a_source)
		return;
	const uint32_t rawHandle = a_source.native_handle();
	if (rawHandle == 0u || attachedAnimActorHandles.contains(rawHandle))
		return;
	auto ref = a_source.get();
	auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
	if (!actor)
		return;
	if (actor == RE::PlayerCharacter::GetSingleton() && binderAnimSinkAttached) {
		attachedAnimActorHandles.insert(rawHandle);
		return;
	}
	if (actor->AddAnimationGraphEventSink(GPUParticlesBinderRuntime::GPUParticlesAnimEventSink::GetSingleton())) {
		attachedAnimActorHandles.insert(rawHandle);
		if (actor == RE::PlayerCharacter::GetSingleton())
			binderAnimSinkAttached = true;
	}
}

void GPUParticles::EnqueueBinderObjectLoaded(RE::FormID a_formID, bool a_loaded)
{
	if (a_formID == 0u)
		return;
	std::lock_guard lock(binderPendingEventsMutex);
	binderPendingObjectEvents.push_back({ a_formID, a_loaded });
}

void GPUParticles::OnBinderAnimEvent(uint32_t a_rawHandle, std::string_view a_eventTag, bool a_isPlayer)
{
	if (a_rawHandle == 0u || a_eventTag.empty() || !IsControlPlaneReady())
		return;
	const std::string eventLower = GPUParticlesBinder::ToLowerAscii(a_eventTag);
	std::vector<GPUParticlesBinder::BindingRule> matchedRules;
	{
		std::lock_guard lock(binderMutex);
		for (const auto& rule : binderRules) {
			if (GPUParticlesBinder::MatchesAnimEvent(rule, eventLower, a_isPlayer))
				matchedRules.push_back(rule);
		}
	}
	for (const auto& rule : matchedRules) {
		GPUParticlesKernel::SpawnRequest req{};
		req.presetName = rule.preset;
		req.hostKind = rule.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
		req.targetHandle = a_rawHandle;
		if (auto ref = GPUParticlesControlPlane::RawHandleToRef(a_rawHandle)) {
			const auto p = ref->GetPosition();
			req.worldPos[0] = p.x;
			req.worldPos[1] = p.y;
			req.worldPos[2] = p.z;
			req.hasInitialWorldPos = true;
		}
		if (!rule.nodeName.empty()) {
			req.nodeName = rule.nodeName;
			req.nodeNameHash = GPUParticlesKernel::HashTag(rule.nodeName);
		}
		req.durationSeconds = (rule.durationSeconds > 0.0f) ? rule.durationSeconds : 0.35f;
		req.allowLargeQuota = rule.allowLargeQuota;
		req.rotateDirection = rule.rotateDirection;
		req.maxQuotaOverride = rule.maxQuota;
		req.priority = static_cast<uint8_t>(rule.priority);
		req.hasCollisionOverflowOverride = rule.hasCollisionOverflowOverride;
		req.collisionOverflowOverride = rule.collisionOverflowOverride;
		const auto token = runtimeKernel.SpawnInstanceSync(req);
		if (token != GPUParticlesKernel::kInvalidToken && rule.burstCount > 0u) {
			runtimeKernel.EnqueueBurst(token, rule.burstCount);
		}
	}
}

void GPUParticles::LoadBindings()
{
	GPUParticlesBinderRuntime::GPUParticlesObjectLoadedSink::Register();
	std::vector<GPUParticlesBinder::BindingRule> loadedRules;
	std::vector<std::filesystem::path> bindingDirs;
	const std::filesystem::path relative = std::filesystem::path(L"SKSE\\Plugins\\GPUParticles\\Bindings");
	bindingDirs.push_back(Util::PathHelpers::GetDataPath() / relative);
	bindingDirs.push_back(std::filesystem::path(L"Data") / relative);

	std::vector<std::filesystem::path> jsonPaths;
	for (const auto& dir : bindingDirs) {
		std::vector<std::filesystem::path> found;
		try {
			// Strict USVFS rule: throwing directory_iterator, NO error_code, NO is_regular_file().
			for (const auto& entry : std::filesystem::directory_iterator(dir)) {
				if (entry.is_directory() || entry.path().extension() != L".json")
					continue;
				found.push_back(entry.path());
			}
		} catch (const std::filesystem::filesystem_error&) {
			continue;
		}
		if (!found.empty()) {
			std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
				return a.filename().wstring() < b.filename().wstring();
			});
			jsonPaths = std::move(found);
			break;
		}
	}

	for (const auto& path : jsonPaths) {
		std::ifstream ifs(path, std::ios::binary);
		if (!ifs.is_open())
			continue;
		std::ostringstream oss;
		oss << ifs.rdbuf();
		std::vector<std::string> warnings;
		GPUParticlesBinder::ParseBindingsJson(oss.str(), path.filename().string(), loadedRules, warnings);
		for (const auto& w : warnings) {
			logger::warn("[GPU Particles][Binder] {}", w);
		}
	}

	{
		std::lock_guard eventLock(binderPendingEventsMutex);
		binderPendingObjectEvents.clear();
	}
	{
		std::lock_guard lock(binderMutex);
		binderScheduler.StopAllAndClear(runtimeKernel, false);
		for (const auto& effKey : binderTrackedEffects) {
			runtimeKernel.EnqueueStopByOwnerKey(effKey, false);
		}
		binderTrackedEffects.clear();
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			for (const auto& tag : binderActiveEnvTags) {
				PapyrusDetach(player, tag, false);
			}
			for (const auto& tag : binderActiveQuestTags) {
				PapyrusDetach(player, tag, false);
			}
		}
		binderActiveEnvTags.clear();
		binderActiveQuestTags.clear();
		binderRules = std::move(loadedRules);
		binderPollAccumulator = 0.0f;
		binderRehydrateRequested.store(true, std::memory_order_release);
	}
	logger::info("[GPU Particles][Binder] Loaded {} binding rule(s) from {} file(s)", binderRules.size(), jsonPaths.size());
	ValidateContactBindingFeasibility();
}

void GPUParticles::UpdateBinderForFrame(float a_simDt, bool a_paused)
{
	if (!IsControlPlaneReady())
		return;

	auto* player = RE::PlayerCharacter::GetSingleton();
	if (!player)
		return;

	if (!binderAnimSinkAttached) {
		if (player->AddAnimationGraphEventSink(GPUParticlesBinderRuntime::GPUParticlesAnimEventSink::GetSingleton())) {
			binderAnimSinkAttached = true;
		}
	}

	std::vector<PendingObjectLoadedEvent> pendingEvents;
	{
		std::lock_guard eventLock(binderPendingEventsMutex);
		pendingEvents.swap(binderPendingObjectEvents);
	}

	std::lock_guard lock(binderMutex);
	if (binderRules.empty())
		return;

	for (const auto& ev : pendingEvents) {
		if (ev.loaded) {
			if (auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(ev.formID)) {
				if (!ref->IsDeleted() && ref->Is3DLoaded()) {
					GPUParticlesBinderRuntime::TryRegisterModelFormRef(ref, binderRules, binderScheduler);
				}
			}
		} else {
			binderScheduler.RemoveByTargetFormId(ev.formID, runtimeKernel);
			if (auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(ev.formID)) {
				const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(ref);
				if (rawHandle != 0u)
					binderScheduler.RemoveByTargetHandle(rawHandle, runtimeKernel);
			}
		}
	}

	const bool rehydrate = binderRehydrateRequested.exchange(false, std::memory_order_acq_rel);
	if (rehydrate) {
		if (auto* tes = RE::TES::GetSingleton()) {
			uint32_t scanned = 0;
			tes->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				if (++scanned > 2048u)
					return RE::BSContainer::ForEachResult::kStop;
				GPUParticlesBinderRuntime::TryRegisterModelFormRef(a_ref, binderRules, binderScheduler);
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		binderPollAccumulator = 0.0f;
	}

	if (!a_paused)
		binderPollAccumulator -= a_simDt;

	if (rehydrate || binderPollAccumulator <= 0.0f) {
		binderPollAccumulator = 0.5f;
		const auto playerPosNow = player->GetPosition();

		// 1. MagicEffect re-hydration & ActiveEffectKey triple tracking.
		const uint32_t playerRaw = GPUParticlesControlPlane::RefToRawHandle(player);
		std::unordered_set<GPUParticlesKernel::ActiveEffectKey, GPUParticlesKernel::ActiveEffectKeyHash> currentEffects;
		if (auto* magicTarget = player->GetMagicTarget()) {
			if (auto* effectList = magicTarget->GetActiveEffectList()) {
				for (auto* ae : *effectList) {
					if (!ae || ae->flags.any(RE::ActiveEffect::Flag::kInactive) || !ae->effect || !ae->effect->baseEffect)
						continue;
					auto* mgef = ae->effect->baseEffect;
					const uint32_t effId = mgef->GetFormID();
					const char* eidPtr = mgef->GetFormEditorID();
					const std::string effEid = (eidPtr && eidPtr[0] != '\0') ? GPUParticlesBinder::ToLowerAscii(eidPtr) : std::string{};
					std::vector<std::string> effKws;
					GPUParticlesBinderRuntime::CollectFormKeywordsLower(mgef, effKws);

					for (const auto& rule : binderRules) {
						if (!GPUParticlesBinder::MatchesMagicEffect(rule, effId, effEid, effKws, true))
							continue;
						const GPUParticlesKernel::ActiveEffectKey key{ playerRaw, ae->usUniqueID, effId };
						currentEffects.insert(key);
						if (!binderTrackedEffects.contains(key)) {
							GPUParticlesKernel::SpawnRequest req{};
							req.presetName = rule.preset;
							req.hostKind = GPUParticlesKernel::HostKind::ActiveEffectTriple;
							req.targetHandle = playerRaw;
							if (!rule.nodeName.empty()) {
								req.nodeName = rule.nodeName;
								req.nodeNameHash = GPUParticlesKernel::HashTag(rule.nodeName);
							}
							req.effectKey = key;
							req.worldPos[0] = playerPosNow.x;
							req.worldPos[1] = playerPosNow.y;
							req.worldPos[2] = playerPosNow.z;
							req.hasInitialWorldPos = true;
							req.durationSeconds = -1.0f;
							req.allowLargeQuota = rule.allowLargeQuota;
							req.rotateDirection = rule.rotateDirection;
							req.maxQuotaOverride = rule.maxQuota;
							req.priority = static_cast<uint8_t>(rule.priority);
							req.hasCollisionOverflowOverride = rule.hasCollisionOverflowOverride;
							req.collisionOverflowOverride = rule.collisionOverflowOverride;
							runtimeKernel.SpawnInstanceSync(req);
						}
						break;
					}
				}
			}
		}
		for (const auto& oldKey : binderTrackedEffects) {
			if (!currentEffects.contains(oldKey)) {
				runtimeKernel.EnqueueStopByOwnerKey(oldKey, true);
			}
		}
		binderTrackedEffects = std::move(currentEffects);

		// 2. Environment conditions.
		std::string weatherEid;
		if (auto* sky = RE::Sky::GetSingleton(); sky && sky->currentWeather) {
			if (const char* w = sky->currentWeather->GetFormEditorID(); w && w[0] != '\0')
				weatherEid = GPUParticlesBinder::ToLowerAscii(w);
		}
		const auto* cell = player->GetParentCell();
		const bool isInterior = cell ? cell->IsInteriorCell() : false;
		const float gameHour = RE::Calendar::GetSingleton() ? RE::Calendar::GetSingleton()->GetHour() : 12.0f;

		for (const auto& rule : binderRules) {
			if (rule.kind != GPUParticlesBinder::BindingKind::Environment)
				continue;
			const std::string tag = "env_" + rule.id;
			const bool matched = GPUParticlesBinder::MatchesEnvironment(rule, weatherEid, isInterior, gameHour);
			if (matched && !binderActiveEnvTags.contains(tag)) {
				GPUParticlesKernel::SpawnRequest req{};
				req.presetName = rule.preset;
				req.hostKind = rule.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
				req.targetHandle = playerRaw;
				if (!rule.nodeName.empty()) {
					req.nodeName = rule.nodeName;
					req.nodeNameHash = GPUParticlesKernel::HashTag(rule.nodeName);
				}
				req.hasTag = true;
				req.tagKey = GPUParticlesKernel::TagKey{ playerRaw, GPUParticlesKernel::HashTag(tag) };
				req.worldPos[0] = playerPosNow.x;
				req.worldPos[1] = playerPosNow.y;
				req.worldPos[2] = playerPosNow.z;
				req.hasInitialWorldPos = true;
				req.durationSeconds = -1.0f;
				req.allowLargeQuota = rule.allowLargeQuota;
				req.rotateDirection = rule.rotateDirection;
				req.maxQuotaOverride = rule.maxQuota;
				req.priority = static_cast<uint8_t>(rule.priority);
				req.hasCollisionOverflowOverride = rule.hasCollisionOverflowOverride;
				req.collisionOverflowOverride = rule.collisionOverflowOverride;
				if (runtimeKernel.SpawnInstanceSync(req) != GPUParticlesKernel::kInvalidToken)
					binderActiveEnvTags.insert(tag);
			} else if (!matched && binderActiveEnvTags.contains(tag)) {
				PapyrusDetach(player, tag, true);
				binderActiveEnvTags.erase(tag);
			}
		}

		// 3. QuestState conditions.
		for (const auto& rule : binderRules) {
			if (rule.kind != GPUParticlesBinder::BindingKind::QuestState)
				continue;
			bool hasQuest = false;
			int32_t questStage = 0;
			if (!rule.questEditorId.empty()) {
				if (auto* q = RE::TESForm::LookupByEditorID<RE::TESQuest>(rule.questEditorId)) {
					hasQuest = true;
					questStage = static_cast<int32_t>(q->GetCurrentStageID());
				}
			}
			bool hasGlobal = false;
			float globalVal = 0.0f;
			if (!rule.globalEditorId.empty()) {
				if (auto* g = RE::TESForm::LookupByEditorID<RE::TESGlobal>(rule.globalEditorId)) {
					hasGlobal = true;
					globalVal = g->value;
				}
			}
			const std::string tag = "quest_" + rule.id;
			const bool matched = GPUParticlesBinder::MatchesQuestState(rule, hasQuest, questStage, hasGlobal, globalVal);
			if (matched && !binderActiveQuestTags.contains(tag)) {
				GPUParticlesKernel::SpawnRequest req{};
				req.presetName = rule.preset;
				req.targetHandle = playerRaw;
				req.hasTag = true;
				req.tagKey = GPUParticlesKernel::TagKey{ playerRaw, GPUParticlesKernel::HashTag(tag) };
				req.durationSeconds = -1.0f;
				req.allowLargeQuota = rule.allowLargeQuota;
				req.rotateDirection = rule.rotateDirection;
				req.maxQuotaOverride = rule.maxQuota;
				req.priority = static_cast<uint8_t>(rule.priority);
				req.hasCollisionOverflowOverride = rule.hasCollisionOverflowOverride;
				req.collisionOverflowOverride = rule.collisionOverflowOverride;
				if (rule.hasWorldPos) {
					req.hostKind = GPUParticlesKernel::HostKind::WorldPosition;
					req.worldPos[0] = rule.worldPos[0];
					req.worldPos[1] = rule.worldPos[1];
					req.worldPos[2] = rule.worldPos[2];
					req.hasInitialWorldPos = true;
				} else {
					req.hostKind = rule.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
					req.worldPos[0] = playerPosNow.x;
					req.worldPos[1] = playerPosNow.y;
					req.worldPos[2] = playerPosNow.z;
					req.hasInitialWorldPos = true;
					if (!rule.nodeName.empty()) {
						req.nodeName = rule.nodeName;
						req.nodeNameHash = GPUParticlesKernel::HashTag(rule.nodeName);
					}
				}
				if (runtimeKernel.SpawnInstanceSync(req) != GPUParticlesKernel::kInvalidToken)
					binderActiveQuestTags.insert(tag);
			} else if (!matched && binderActiveQuestTags.contains(tag)) {
				PapyrusDetach(player, tag, true);
				binderActiveQuestTags.erase(tag);
			}
		}
	}

	const auto pPos = player->GetPosition();
	const float playerPosArr[3] = { pPos.x, pPos.y, pPos.z };
	binderScheduler.TickSpatialAndAdmission(playerPosArr, kMaxDynamicInstances - 16u, runtimeKernel);
}

void GPUParticles::ValidateContactBindingFeasibility() const
{
	const auto registry = runtimeKernel.Archetypes().Snapshot();
	if (!registry)
		return;
	const uint32_t tier1Limit = GPUParticlesContact::NativeContactSupported()
		? std::clamp(settings.DynamicSurfaceBounceSlots, 0u, 1024u)
		: 0u;
	const auto defaultPolicy = static_cast<GPUParticlesKernel::CollisionOverflowPolicy>(
		std::clamp(settings.DynamicCollisionOverflowPolicy, 0, 3));
	std::vector<GPUParticlesBinder::BindingRule> rulesCopy;
	{
		std::lock_guard lock(binderMutex);
		rulesCopy = binderRules;
	}
	for (const auto& rule : rulesCopy) {
		const auto* arch = registry->Find(rule.preset);
		if (!arch || arch->desc.defaultSimBackend != GPUParticlesKernel::SimBackend::CpuNativePick)
			continue;
		const uint32_t effReq = (rule.maxQuota > 0u)
			? std::min(arch->requestedQuota, rule.maxQuota)
			: arch->requestedQuota;
		const uint32_t quant = GPUParticlesKernel::TwoLevelSlabAllocator::QuantizeQuota(effReq, rule.allowLargeQuota);
		const uint32_t contactNeed = std::min(std::max(1u, effReq), quant);
		if (contactNeed > tier1Limit) {
			const auto policy = rule.hasCollisionOverflowOverride ? rule.collisionOverflowOverride : defaultPolicy;
			const char* actionStr =
				(policy == GPUParticlesKernel::CollisionOverflowPolicy::DowngradeToGpu ||
				 policy == GPUParticlesKernel::CollisionOverflowPolicy::PreemptThenDowngrade)
				? "will downgrade to GpuBatched (no bounce)"
				: "will be REJECTED (not rendered)";
			logger::warn(
				"[GPU Particles][Binder] Rule '{}' -> preset '{}' requires {} Tier-1 bounce slot(s), exceeding limit {}; {} (set \"maxQuota\" <= {} in Bindings/*.json or raise DynamicSurfaceBounceSlots)",
				rule.id, rule.preset, contactNeed, tier1Limit, actionStr, tier1Limit);
		}
	}
}
