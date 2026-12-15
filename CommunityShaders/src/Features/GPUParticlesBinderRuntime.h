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

	class GPUParticlesEquipSink final : public RE::BSTEventSink<RE::TESEquipEvent>
	{
	public:
		static void Register()
		{
			static GPUParticlesEquipSink singleton;
			static bool registered = false;
			if (registered)
				return;
			if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
				holder->AddEventSink(&singleton);
				registered = true;
			}
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESEquipEvent* a_event, RE::BSTEventSource<RE::TESEquipEvent>*) override
		{
			if (a_event && a_event->actor) {
				const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(a_event->actor.get());
				if (rawHandle != 0u) {
					globals::features::gpuParticles.EnqueueBinderEquipActor(rawHandle);
				}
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
		binderPendingEquipHandles.clear();
		binderPendingMagicApplyEvents.clear();
		binderPendingProjectileLaunches.clear();
		binderPendingProjectileImpacts.clear();
		binderPendingHazards.clear();
		binderPendingExplosions.clear();
	}
	std::lock_guard lock(binderMutex);
	binderScheduler.ClearAll();
	binderTrackedEffects.clear();
	binderActiveProjectileTokens.clear();
	binderActiveHazardTokens.clear();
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

void GPUParticles::EnqueueBinderEquipActor(uint32_t a_rawHandle)
{
	if (a_rawHandle == 0u)
		return;
	std::lock_guard lock(binderPendingEventsMutex);
	binderPendingEquipHandles.push_back(a_rawHandle);
}

void GPUParticles::EnqueueBinderMagicEffectApply(uint32_t a_targetHandle, RE::FormID a_magicEffectId)
{
	if (a_targetHandle == 0u || a_magicEffectId == 0u)
		return;
	std::lock_guard lock(binderPendingEventsMutex);
	binderPendingMagicApplyEvents.push_back({ a_targetHandle, a_magicEffectId });
}

void GPUParticles::EnqueueBinderProjectileLaunch(uint32_t a_projHandle, RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned)
{
	if (a_projHandle == 0u)
		return;
	std::lock_guard lock(binderPendingEventsMutex);
	binderPendingProjectileLaunches.push_back({ a_projHandle, a_baseFormId, { a_pos.x, a_pos.y, a_pos.z }, a_isPlayerOwned });
}

void GPUParticles::EnqueueBinderProjectileImpact(uint32_t a_projHandle, RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned)
{
	std::lock_guard lock(binderPendingEventsMutex);
	binderPendingProjectileImpacts.push_back({ a_projHandle, a_baseFormId, { a_pos.x, a_pos.y, a_pos.z }, a_isPlayerOwned });
}

void GPUParticles::EnqueueBinderHazard(uint32_t a_hazardHandle, RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned)
{
	if (a_hazardHandle == 0u || a_baseFormId == 0u)
		return;
	std::lock_guard lock(binderPendingEventsMutex);
	binderPendingHazards.push_back({ a_hazardHandle, a_baseFormId, { a_pos.x, a_pos.y, a_pos.z }, a_isPlayerOwned });
}

void GPUParticles::EnqueueBinderExplosion(RE::FormID a_baseFormId, const RE::NiPoint3& a_pos, bool a_isPlayerOwned)
{
	if (a_baseFormId == 0u)
		return;
	std::lock_guard lock(binderPendingEventsMutex);
	binderPendingExplosions.push_back({ 0u, a_baseFormId, { a_pos.x, a_pos.y, a_pos.z }, a_isPlayerOwned });
}

bool GPUParticles::ScanActorMagicEffects(RE::Actor* a_actor, const RE::NiPoint3& a_playerPos, RE::FormID a_filterEffectId)
{
	if (!a_actor || a_actor->IsDeleted() || a_actor->IsDead() || !a_actor->Is3DLoaded() || binderRules.empty())
		return false;
	const uint32_t actorRaw = GPUParticlesControlPlane::RefToRawHandle(a_actor);
	if (actorRaw == 0u)
		return false;
	auto* magicTarget = a_actor->GetMagicTarget();
	auto* effectList = magicTarget ? magicTarget->GetActiveEffectList() : nullptr;
	if (!effectList)
		return false;

	const bool isPlayer = (a_actor == RE::PlayerCharacter::GetSingleton());
	const auto actorPos = a_actor->GetPosition();
	const float distSq = (actorPos - a_playerPos).SqrLength();
	bool foundMatchingActive = false;

	for (auto* ae : *effectList) {
		if (!ae || ae->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled) ||
			!ae->effect || !ae->effect->baseEffect)
			continue;
		auto* mgef = ae->effect->baseEffect;
		const uint32_t effId = mgef->GetFormID();
		if (a_filterEffectId != 0u && effId != a_filterEffectId)
			continue;

		const char* eidPtr = mgef->GetFormEditorID();
		const std::string effEid = (eidPtr && eidPtr[0] != '\0') ? GPUParticlesBinder::ToLowerAscii(eidPtr) : std::string{};
		std::vector<std::string> effKws;
		GPUParticlesBinderRuntime::CollectFormKeywordsLower(mgef, effKws);

		for (uint32_t ruleIdx = 0; ruleIdx < static_cast<uint32_t>(binderRules.size()); ++ruleIdx) {
			const auto& rule = binderRules[ruleIdx];
			if (!GPUParticlesBinder::MatchesMagicEffect(rule, effId, effEid, effKws, isPlayer))
				continue;
			if (!isPlayer && rule.activateDistance > 0.0f && distSq > rule.activateDistance * rule.activateDistance)
				continue;

			foundMatchingActive = true;
			const GPUParticlesKernel::ActiveEffectKey key{ actorRaw, ae->usUniqueID, effId };
			const TrackedEffectRuleKey trackedKey{ key, ruleIdx };
			if (const auto it = binderTrackedEffects.find(trackedKey);
				it != binderTrackedEffects.end() && runtimeKernel.GetRecord(it->second) != nullptr) {
				continue;
			}

			GPUParticlesKernel::SpawnRequest req{};
			req.presetName = rule.preset;
			req.hostKind = GPUParticlesKernel::HostKind::ActiveEffectTriple;
			req.targetHandle = actorRaw;
			if (!rule.nodeName.empty()) {
				req.nodeName = rule.nodeName;
				req.nodeNameHash = GPUParticlesKernel::HashTag(rule.nodeName);
			}
			req.effectKey = key;
			req.worldPos[0] = actorPos.x;
			req.worldPos[1] = actorPos.y;
			req.worldPos[2] = actorPos.z;
			req.hasInitialWorldPos = true;
			req.durationSeconds = rule.durationSeconds;
			req.allowLargeQuota = rule.allowLargeQuota;
			req.rotateDirection = rule.rotateDirection;
			req.maxQuotaOverride = rule.maxQuota;
			req.priority = static_cast<uint8_t>(rule.priority);
			req.hasCollisionOverflowOverride = rule.hasCollisionOverflowOverride;
			req.collisionOverflowOverride = rule.collisionOverflowOverride;
			const auto tok = runtimeKernel.SpawnInstanceSync(req);
			if (tok != GPUParticlesKernel::kInvalidToken) {
				binderTrackedEffects[trackedKey] = tok;
				if (rule.burstCount > 0u) {
					runtimeKernel.EnqueueBurst(tok, rule.burstCount);
				}
			}
		}
	}
	return foundMatchingActive;
}

void GPUParticles::ReconcileActorEquipment(RE::Actor* a_actor)
{
	if (!a_actor || a_actor->IsDeleted() || !a_actor->Is3DLoaded() || binderRules.empty())
		return;
	const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(a_actor);
	if (rawHandle == 0u)
		return;

	const bool isPlayer = (a_actor == RE::PlayerCharacter::GetSingleton());
	const auto pos = a_actor->GetPosition();
	const uint32_t actorFormId = a_actor->GetFormID();
	std::unordered_set<uint64_t> desiredKeys;

	auto registerEquippedForm = [&](RE::TESForm* a_form, uint8_t a_tagType, const char* a_defaultNode) {
		if (!a_form)
			return;
		std::string modelPathLower;
		if (const auto* model = a_form->As<RE::TESModel>(); model && model->model.c_str()) {
			modelPathLower = GPUParticlesBinder::ToLowerAscii(model->model.c_str());
		} else if (const auto* armor = a_form->As<RE::TESObjectARMO>()) {
			const char* malePath = armor->worldModels[RE::TESBipedModelForm::Sexes::kMale].model.c_str();
			const char* femalePath = armor->worldModels[RE::TESBipedModelForm::Sexes::kFemale].model.c_str();
			if (malePath && malePath[0] != '\0')
				modelPathLower = GPUParticlesBinder::ToLowerAscii(malePath);
			else if (femalePath && femalePath[0] != '\0')
				modelPathLower = GPUParticlesBinder::ToLowerAscii(femalePath);
		}
		const uint32_t formId = a_form->GetFormID();
		const char* eidPtr = a_form->GetFormEditorID();
		const std::string editorIdLower = (eidPtr && eidPtr[0] != '\0') ? GPUParticlesBinder::ToLowerAscii(eidPtr) : std::string{};
		std::vector<std::string> keywordsLower;
		GPUParticlesBinderRuntime::CollectFormKeywordsLower(a_form, keywordsLower);

		for (uint32_t idx = 0; idx < static_cast<uint32_t>(binderRules.size()); ++idx) {
			const auto& rule = binderRules[idx];
			if (rule.playerOnly && !isPlayer)
				continue;
			if (!GPUParticlesBinder::MatchesModelForm(rule, modelPathLower, formId, editorIdLower, keywordsLower))
				continue;

			const uint64_t key = GPUParticlesBinderRuntime::MakeBindingKey(rawHandle, idx, a_tagType);
			if (!desiredKeys.insert(key).second)
				continue;

			GPUParticlesBinder::DormantBinding binding{};
			binding.bindingKey = key;
			binding.ruleIndex = idx;
			binding.priority = rule.priority;
			binding.preset = rule.preset;
			binding.nodeName = rule.nodeName.empty() ? std::string(a_defaultNode) : rule.nodeName;
			binding.hostKind = binding.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
			binding.targetHandle = rawHandle;
			binding.targetFormId = actorFormId;
			binding.worldPos[0] = pos.x;
			binding.worldPos[1] = pos.y;
			binding.worldPos[2] = pos.z;
			binding.activateDistance = isPlayer ? 0.0f : rule.activateDistance;
			binding.deactivateDistance = isPlayer ? 0.0f : rule.deactivateDistance;
			binding.allowLargeQuota = rule.allowLargeQuota;
			binding.rotateDirection = rule.rotateDirection;
			binding.maxQuota = rule.maxQuota;
			binding.drainOnDeactivate = rule.drainOnDeactivate;
			binding.hasCollisionOverflowOverride = rule.hasCollisionOverflowOverride;
			binding.collisionOverflowOverride = rule.collisionOverflowOverride;
			binderScheduler.UpsertDormant(std::move(binding));
		}
	};

	auto* rightObj = a_actor->GetEquippedObject(false);
	if (rightObj) {
		registerEquippedForm(rightObj, 2u, "Weapon");
	}
	auto* leftObj = a_actor->GetEquippedObject(true);
	if (leftObj) {
		const bool isShield = leftObj->IsArmor();
		registerEquippedForm(leftObj, 3u, isShield ? "SHIELD" : "NPC L Hand [LHnd]");
	}
	if (auto* invChanges = a_actor->GetInventoryChanges(true); invChanges && invChanges->entryList) {
		for (auto* entry : *invChanges->entryList) {
			if (!entry || !entry->object || !entry->IsWorn())
				continue;
			auto* armor = entry->object->As<RE::TESObjectARMO>();
			if (!armor || armor == leftObj)
				continue;
			registerEquippedForm(armor, 4u, "");
		}
	}

	binderScheduler.ReconcileEquipBindingsForActor(rawHandle, desiredKeys, runtimeKernel);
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
	GPUParticlesBinderRuntime::GPUParticlesEquipSink::Register();
	GPUParticlesEngineHooks::RegisterEventSinks();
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
		binderPendingEquipHandles.clear();
		binderPendingMagicApplyEvents.clear();
		binderPendingProjectileLaunches.clear();
		binderPendingProjectileImpacts.clear();
		binderPendingHazards.clear();
		binderPendingExplosions.clear();
	}
	{
		std::lock_guard lock(binderMutex);
		binderScheduler.StopAllAndClear(runtimeKernel, false);
		for (const auto& [effRuleKey, token] : binderTrackedEffects) {
			runtimeKernel.EnqueueStop(token, false);
		}
		binderTrackedEffects.clear();
		for (const auto& [projHandle, toks] : binderActiveProjectileTokens) {
			for (const auto tok : toks)
				runtimeKernel.EnqueueStop(tok, false);
		}
		binderActiveProjectileTokens.clear();
		for (const auto& [hazHandle, toks] : binderActiveHazardTokens) {
			for (const auto tok : toks)
				runtimeKernel.EnqueueStop(tok, false);
		}
		binderActiveHazardTokens.clear();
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
	std::vector<uint32_t> pendingEquipHandles;
	std::vector<PendingMagicEffectApplyEvent> pendingMagicApply;
	std::vector<PendingWorldFormEvent> pendingProjLaunches;
	std::vector<PendingWorldFormEvent> pendingProjImpacts;
	std::vector<PendingWorldFormEvent> pendingHazards;
	std::vector<PendingWorldFormEvent> pendingExplosions;
	{
		std::lock_guard eventLock(binderPendingEventsMutex);
		pendingEvents.swap(binderPendingObjectEvents);
		pendingEquipHandles.swap(binderPendingEquipHandles);
		pendingMagicApply.swap(binderPendingMagicApplyEvents);
		pendingProjLaunches.swap(binderPendingProjectileLaunches);
		pendingProjImpacts.swap(binderPendingProjectileImpacts);
		pendingHazards.swap(binderPendingHazards);
		pendingExplosions.swap(binderPendingExplosions);
	}

	std::lock_guard lock(binderMutex);
	if (binderRules.empty())
		return;

	const auto playerPosNow = player->GetPosition();

	auto extractFormMetadata = [](RE::FormID a_formId, std::string& a_outModelLower, std::string& a_outEidLower, std::vector<std::string>& a_outKwsLower) {
		if (a_formId == 0u)
			return;
		if (auto* form = RE::TESForm::LookupByID(a_formId)) {
			if (const auto* model = form->As<RE::TESModel>(); model && model->model.c_str()) {
				a_outModelLower = GPUParticlesBinder::ToLowerAscii(model->model.c_str());
			}
			if (const char* eidPtr = form->GetFormEditorID(); eidPtr && eidPtr[0] != '\0') {
				a_outEidLower = GPUParticlesBinder::ToLowerAscii(eidPtr);
			}
			GPUParticlesBinderRuntime::CollectFormKeywordsLower(form, a_outKwsLower);
		}
	};

	auto isWithinRuleDistance = [&](const GPUParticlesBinder::BindingRule& a_rule, const float a_pos[3]) noexcept -> bool {
		if (a_rule.activateDistance <= 0.0f)
			return true;
		const float dx = a_pos[0] - playerPosNow.x;
		const float dy = a_pos[1] - playerPosNow.y;
		const float dz = a_pos[2] - playerPosNow.z;
		return (dx * dx + dy * dy + dz * dz) <= (a_rule.activateDistance * a_rule.activateDistance);
	};

	auto spawnRuleTransientOrPersistent = [&](const GPUParticlesBinder::BindingRule& a_rule, GPUParticlesKernel::HostKind a_hostKind, uint32_t a_targetHandle, const float a_pos[3], float a_defaultDuration) -> GPUParticlesKernel::InstanceToken {
		GPUParticlesKernel::SpawnRequest req{};
		req.presetName = a_rule.preset;
		req.hostKind = a_hostKind;
		req.targetHandle = a_targetHandle;
		if (!a_rule.nodeName.empty() && a_hostKind != GPUParticlesKernel::HostKind::WorldPosition) {
			req.nodeName = a_rule.nodeName;
			req.nodeNameHash = GPUParticlesKernel::HashTag(a_rule.nodeName);
		}
		req.worldPos[0] = a_pos[0];
		req.worldPos[1] = a_pos[1];
		req.worldPos[2] = a_pos[2];
		req.hasInitialWorldPos = true;
		req.durationSeconds = (a_rule.durationSeconds > 0.0f) ? a_rule.durationSeconds : a_defaultDuration;
		req.allowLargeQuota = a_rule.allowLargeQuota;
		req.rotateDirection = a_rule.rotateDirection;
		req.maxQuotaOverride = a_rule.maxQuota;
		req.priority = static_cast<uint8_t>(a_rule.priority);
		req.hasCollisionOverflowOverride = a_rule.hasCollisionOverflowOverride;
		req.collisionOverflowOverride = a_rule.collisionOverflowOverride;
		const auto tok = runtimeKernel.SpawnInstanceSync(req);
		if (tok != GPUParticlesKernel::kInvalidToken && a_rule.burstCount > 0u) {
			runtimeKernel.EnqueueBurst(tok, a_rule.burstCount);
		}
		return tok;
	};

	for (const auto& ev : pendingEvents) {
		if (ev.loaded) {
			if (auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(ev.formID)) {
				if (!ref->IsDeleted() && ref->Is3DLoaded()) {
					GPUParticlesBinderRuntime::TryRegisterModelFormRef(ref, binderRules, binderScheduler);
					if (auto* actor = ref->As<RE::Actor>()) {
						ReconcileActorEquipment(actor);
						ScanActorMagicEffects(actor, playerPosNow);
					}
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

	if (!pendingEquipHandles.empty()) {
		std::sort(pendingEquipHandles.begin(), pendingEquipHandles.end());
		pendingEquipHandles.erase(std::unique(pendingEquipHandles.begin(), pendingEquipHandles.end()), pendingEquipHandles.end());
		for (uint32_t rawHandle : pendingEquipHandles) {
			if (auto ref = GPUParticlesControlPlane::RawHandleToRef(rawHandle)) {
				if (auto* actor = ref->As<RE::Actor>()) {
					ReconcileActorEquipment(actor);
				}
			}
		}
	}

	for (const auto& ev : pendingMagicApply) {
		auto ref = GPUParticlesControlPlane::RawHandleToRef(ev.targetHandle);
		auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
		if (!actor || actor->IsDeleted() || actor->IsDead() || !actor->Is3DLoaded())
			continue;
		const bool trackedPersistent = ScanActorMagicEffects(actor, playerPosNow, ev.magicEffectId);
		if (!trackedPersistent) {
			if (auto* mgef = RE::TESForm::LookupByID<RE::EffectSetting>(ev.magicEffectId)) {
				const bool isPlayer = (actor == player);
				const auto actorPos = actor->GetPosition();
				const float posArr[3] = { actorPos.x, actorPos.y, actorPos.z };
				const char* eidPtr = mgef->GetFormEditorID();
				const std::string effEid = (eidPtr && eidPtr[0] != '\0') ? GPUParticlesBinder::ToLowerAscii(eidPtr) : std::string{};
				std::vector<std::string> effKws;
				GPUParticlesBinderRuntime::CollectFormKeywordsLower(mgef, effKws);
				for (const auto& rule : binderRules) {
					if (rule.durationSeconds <= 0.0f && rule.burstCount == 0u)
						continue;
					if (!GPUParticlesBinder::MatchesMagicEffect(rule, ev.magicEffectId, effEid, effKws, isPlayer))
						continue;
					if (!isPlayer && !isWithinRuleDistance(rule, posArr))
						continue;
					const auto hostKind = rule.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
					spawnRuleTransientOrPersistent(rule, hostKind, ev.targetHandle, posArr, 0.4f);
				}
			}
		}
	}

	for (const auto& ev : pendingProjLaunches) {
		std::string modelLower, eidLower;
		std::vector<std::string> kwsLower;
		extractFormMetadata(ev.baseFormId, modelLower, eidLower, kwsLower);
		for (const auto& rule : binderRules) {
			if (!GPUParticlesBinder::MatchesProjectile(rule, GPUParticlesBinder::ProjectilePhase::Launch, modelLower, ev.baseFormId, eidLower, kwsLower, ev.isPlayerOwned))
				continue;
			if (!isWithinRuleDistance(rule, ev.worldPos))
				continue;
			const auto hostKind = rule.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
			const auto tok = spawnRuleTransientOrPersistent(rule, hostKind, ev.targetHandle, ev.worldPos, -1.0f);
			if (tok != GPUParticlesKernel::kInvalidToken) {
				binderActiveProjectileTokens[ev.targetHandle].push_back(tok);
			}
		}
	}

	for (const auto& ev : pendingProjImpacts) {
		if (ev.targetHandle != 0u) {
			if (const auto it = binderActiveProjectileTokens.find(ev.targetHandle); it != binderActiveProjectileTokens.end()) {
				for (const auto tok : it->second) {
					runtimeKernel.EnqueueStop(tok, true);
				}
				binderActiveProjectileTokens.erase(it);
			}
		}
		std::string modelLower, eidLower;
		std::vector<std::string> kwsLower;
		extractFormMetadata(ev.baseFormId, modelLower, eidLower, kwsLower);
		for (const auto& rule : binderRules) {
			if (!GPUParticlesBinder::MatchesProjectile(rule, GPUParticlesBinder::ProjectilePhase::Impact, modelLower, ev.baseFormId, eidLower, kwsLower, ev.isPlayerOwned))
				continue;
			if (!isWithinRuleDistance(rule, ev.worldPos))
				continue;
			spawnRuleTransientOrPersistent(rule, GPUParticlesKernel::HostKind::WorldPosition, 0u, ev.worldPos, 0.4f);
		}
	}

	for (const auto& ev : pendingHazards) {
		std::string modelLower, eidLower;
		std::vector<std::string> kwsLower;
		extractFormMetadata(ev.baseFormId, modelLower, eidLower, kwsLower);
		for (const auto& rule : binderRules) {
			if (!GPUParticlesBinder::MatchesHazard(rule, modelLower, ev.baseFormId, eidLower, kwsLower, ev.isPlayerOwned))
				continue;
			if (!isWithinRuleDistance(rule, ev.worldPos))
				continue;
			const auto hostKind = rule.nodeName.empty() ? GPUParticlesKernel::HostKind::ObjectRefHandle : GPUParticlesKernel::HostKind::ObjectRefNode;
			const auto tok = spawnRuleTransientOrPersistent(rule, hostKind, ev.targetHandle, ev.worldPos, -1.0f);
			if (tok != GPUParticlesKernel::kInvalidToken) {
				binderActiveHazardTokens[ev.targetHandle].push_back(tok);
			}
		}
	}

	for (const auto& ev : pendingExplosions) {
		std::string modelLower, eidLower;
		std::vector<std::string> kwsLower;
		extractFormMetadata(ev.baseFormId, modelLower, eidLower, kwsLower);
		for (const auto& rule : binderRules) {
			if (!GPUParticlesBinder::MatchesExplosion(rule, modelLower, ev.baseFormId, eidLower, kwsLower, ev.isPlayerOwned))
				continue;
			if (!isWithinRuleDistance(rule, ev.worldPos))
				continue;
			spawnRuleTransientOrPersistent(rule, GPUParticlesKernel::HostKind::WorldPosition, 0u, ev.worldPos, 0.5f);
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
				if (auto* actor = a_ref->As<RE::Actor>()) {
					ReconcileActorEquipment(actor);
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		ReconcileActorEquipment(player);
		ScanActorMagicEffects(player, playerPosNow);
		if (auto* processLists = RE::ProcessLists::GetSingleton()) {
			for (const auto& actorHandle : processLists->highActorHandles) {
				if (auto actorPtr = actorHandle.get()) {
					ScanActorMagicEffects(actorPtr.get(), playerPosNow);
				}
			}
		}
		binderPollAccumulator = 0.0f;
	}

	if (!a_paused)
		binderPollAccumulator -= a_simDt;

	if (rehydrate || binderPollAccumulator <= 0.0f) {
		binderPollAccumulator = 0.5f;

		// 1. MagicEffect player fallback + lightweight liveness sweep on tracked NPC/player effects.
		const uint32_t playerRaw = GPUParticlesControlPlane::RefToRawHandle(player);
		ScanActorMagicEffects(player, playerPosNow);
		for (auto it = binderTrackedEffects.begin(); it != binderTrackedEffects.end();) {
			const auto& trackedKey = it->first;
			const auto tok = it->second;
			bool alive = (runtimeKernel.GetRecord(tok) != nullptr);
			if (alive) {
				auto ref = GPUParticlesControlPlane::RawHandleToRef(trackedKey.effectKey.actorHandle);
				auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
				if (!actor || actor->IsDeleted() || actor->IsDead() || !actor->Is3DLoaded()) {
					alive = false;
				} else {
					const bool isPlayer = (actor == player);
					if (!isPlayer && trackedKey.ruleIndex < binderRules.size()) {
						const float deactDist = binderRules[trackedKey.ruleIndex].deactivateDistance;
						if (binderRules[trackedKey.ruleIndex].activateDistance > 0.0f &&
							(actor->GetPosition() - playerPosNow).SqrLength() > deactDist * deactDist) {
							alive = false;
						}
					}
					if (alive) {
						bool effectLive = false;
						if (auto* magicTarget = actor->GetMagicTarget()) {
							if (auto* effectList = magicTarget->GetActiveEffectList()) {
								for (auto* ae : *effectList) {
									if (!ae || ae->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled) ||
										!ae->effect || !ae->effect->baseEffect)
										continue;
									if (ae->usUniqueID == trackedKey.effectKey.uniqueId &&
										ae->effect->baseEffect->GetFormID() == trackedKey.effectKey.effectFormId) {
										effectLive = true;
										break;
									}
								}
							}
						}
						alive = effectLive;
					}
				}
			}
			if (!alive) {
				runtimeKernel.EnqueueStop(tok, true);
				it = binderTrackedEffects.erase(it);
			} else {
				++it;
			}
		}

		auto pruneDeadTokens = [&](std::unordered_map<uint32_t, std::vector<GPUParticlesKernel::InstanceToken>>& a_map) {
			for (auto it = a_map.begin(); it != a_map.end();) {
				auto& vec = it->second;
				vec.erase(
					std::remove_if(vec.begin(), vec.end(), [&](GPUParticlesKernel::InstanceToken a_tok) {
						return runtimeKernel.GetRecord(a_tok) == nullptr;
					}),
					vec.end());
				if (vec.empty())
					it = a_map.erase(it);
				else
					++it;
			}
		};
		pruneDeadTokens(binderActiveProjectileTokens);
		pruneDeadTokens(binderActiveHazardTokens);

		// 2. Environment conditions.
		std::string weatherEid;
		if (auto* sky = RE::Sky::GetSingleton(); sky && sky->currentWeather) {
			if (const char* w = sky->currentWeather->GetFormEditorID(); w && w[0] != '\0')
				weatherEid = GPUParticlesBinder::ToLowerAscii(w);
		}
		const auto* cell = player->GetParentCell();
		const bool isInterior = cell ? cell->IsInteriorCell() : false;
		const float gameHour = RE::Calendar::GetSingleton() ? RE::Calendar::GetSingleton()->GetHour() : 12.0f;
		std::vector<std::string> locationEditorIds;
		std::vector<std::string> locationKeywords;
		{
			std::unordered_set<const RE::BGSLocation*> visitedLocs;
			auto* loc = player->GetCurrentLocation();
			for (uint32_t depth = 0; loc && depth < 8u; ++depth) {
				if (!visitedLocs.insert(loc).second)
					break;
				if (const char* locEid = loc->GetFormEditorID(); locEid && locEid[0] != '\0') {
					locationEditorIds.push_back(GPUParticlesBinder::ToLowerAscii(locEid));
				}
				GPUParticlesBinderRuntime::CollectFormKeywordsLower(loc, locationKeywords);
				loc = loc->parentLoc;
			}
		}

		for (const auto& rule : binderRules) {
			if (rule.kind != GPUParticlesBinder::BindingKind::Environment)
				continue;
			const std::string tag = "env_" + rule.id;
			const bool matched = GPUParticlesBinder::MatchesEnvironment(rule, weatherEid, isInterior, gameHour, locationEditorIds, locationKeywords);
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
			bool hasActorValue = false;
			float actorValue = 0.0f;
			if (!rule.actorValueName.empty()) {
				const RE::ActorValue av = RE::ActorValueList::LookupActorValueByName(rule.actorValueName.c_str());
				if (av != RE::ActorValue::kNone) {
					if (auto* avOwner = player->AsActorValueOwner()) {
						const float rawVal = avOwner->GetActorValue(av);
						if (rule.actorValuePercent) {
							const float permVal = avOwner->GetPermanentActorValue(av);
							if (permVal > 0.0f) {
								actorValue = rawVal / permVal;
								hasActorValue = true;
							}
						} else {
							actorValue = rawVal;
							hasActorValue = true;
						}
					}
				}
			}
			const std::string tag = "quest_" + rule.id;
			const bool matched = GPUParticlesBinder::MatchesQuestState(rule, hasQuest, questStage, hasGlobal, globalVal, hasActorValue, actorValue);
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

	binderScheduler.UpdateEquipTargetPositions([](uint32_t a_handle, float a_outPos[3]) {
		if (auto ref = GPUParticlesControlPlane::RawHandleToRef(a_handle)) {
			const auto p = ref->GetPosition();
			a_outPos[0] = p.x;
			a_outPos[1] = p.y;
			a_outPos[2] = p.z;
		}
	});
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
