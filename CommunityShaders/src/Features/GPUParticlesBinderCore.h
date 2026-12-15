#pragma once

#include "GPUParticlesRuntimeKernel.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace GPUParticlesBinder
{
	enum class BindingKind : uint8_t
	{
		ModelForm = 0,
		MagicEffect = 1,
		AnimEvent = 2,
		Environment = 3,
		QuestState = 4,
		Projectile = 5,
		Hazard = 6,
		Explosion = 7
	};

	enum class ProjectilePhase : uint8_t
	{
		Launch = 0,
		Impact = 1
	};

	enum class Priority : uint8_t
	{
		DistantAmbient = 0,
		NearbyProp = 1,
		ActiveMagic = 2,
		CombatOneShotPlayer = 3
	};

	struct BindingRule
	{
		std::string id;
		std::string preset;
		std::string nodeName;
		std::string submeshFilter;
		BindingKind kind = BindingKind::ModelForm;
		ProjectilePhase projectilePhase = ProjectilePhase::Launch;
		Priority priority = Priority::NearbyProp;
		float activateDistance = 2400.0f;
		float deactivateDistance = 3000.0f;
		float durationSeconds = -1.0f;
		uint32_t burstCount = 0u;
		bool playerOnly = false;
		bool allowLargeQuota = false;
		bool rotateDirection = false;
		uint32_t maxQuota = 0u;
		bool drainOnDeactivate = false;
		bool hasCollisionOverflowOverride = false;
		GPUParticlesKernel::CollisionOverflowPolicy collisionOverflowOverride =
			GPUParticlesKernel::CollisionOverflowPolicy::PreemptThenReject;

		std::vector<std::string> modelPathSubstrings;
		std::vector<uint32_t> formIds;
		std::vector<std::string> editorIds;
		std::vector<std::string> keywords;
		std::vector<std::string> animEvents;
		std::vector<std::string> weatherEditorIds;
		std::vector<std::string> locationEditorIds;
		std::vector<std::string> locationKeywords;

		bool interiorOnly = false;
		bool exteriorOnly = false;
		float timeOfDayMin = 0.0f;
		float timeOfDayMax = 24.0f;

		std::string questEditorId;
		int32_t stageMin = 0;
		int32_t stageMax = 65535;
		std::string globalEditorId;
		float valueMin = -1e30f;
		float valueMax = 1e30f;
		std::string actorValueName;
		bool actorValuePercent = false;
		float actorValueMin = -1e30f;
		float actorValueMax = 1e30f;

		bool hasWorldPos = false;
		float worldPos[3] = { 0.0f, 0.0f, 0.0f };
	};

	inline std::string ToLowerAscii(std::string_view a_str)
	{
		std::string out(a_str);
		for (char& c : out) {
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		return out;
	}

	inline bool IsSafeRelativeSubstring(std::string_view a_str) noexcept
	{
		if (a_str.find("..") != std::string_view::npos)
			return false;
		if (a_str.find(':') != std::string_view::npos)
			return false;
		return true;
	}

	inline bool ParseBindingKind(std::string_view a_str, BindingKind& a_out)
	{
		const std::string lower = ToLowerAscii(a_str);
		if (lower == "modelfrom" || lower == "modelform" || lower == "model" || lower == "form") {
			a_out = BindingKind::ModelForm;
			return true;
		}
		if (lower == "magiceffect" || lower == "magic") {
			a_out = BindingKind::MagicEffect;
			return true;
		}
		if (lower == "animevent" || lower == "anim") {
			a_out = BindingKind::AnimEvent;
			return true;
		}
		if (lower == "environment" || lower == "weather") {
			a_out = BindingKind::Environment;
			return true;
		}
		if (lower == "queststate" || lower == "quest") {
			a_out = BindingKind::QuestState;
			return true;
		}
		if (lower == "projectile" || lower == "proj" || lower == "projectileimpact" || lower == "impact") {
			a_out = BindingKind::Projectile;
			return true;
		}
		if (lower == "hazard") {
			a_out = BindingKind::Hazard;
			return true;
		}
		if (lower == "explosion" || lower == "explode") {
			a_out = BindingKind::Explosion;
			return true;
		}
		return false;
	}

	inline Priority ParsePriority(std::string_view a_str, BindingKind a_kind)
	{
		const std::string lower = ToLowerAscii(a_str);
		if (lower == "distantambient" || lower == "ambient")
			return Priority::DistantAmbient;
		if (lower == "nearbyprop" || lower == "prop")
			return Priority::NearbyProp;
		if (lower == "activemagic" || lower == "magic")
			return Priority::ActiveMagic;
		if (lower == "combatoneshotplayer" || lower == "combat" || lower == "player")
			return Priority::CombatOneShotPlayer;
		return (a_kind == BindingKind::AnimEvent || a_kind == BindingKind::Projectile || a_kind == BindingKind::Explosion) ? Priority::CombatOneShotPlayer :
		       (a_kind == BindingKind::MagicEffect || a_kind == BindingKind::Hazard) ? Priority::ActiveMagic :
		       (a_kind == BindingKind::Environment) ? Priority::DistantAmbient :
		                                              Priority::NearbyProp;
	}

	inline void ParseBindingsJson(
		std::string_view a_jsonText,
		std::string_view a_sourceLabel,
		std::vector<BindingRule>& a_outRules,
		std::vector<std::string>& a_outWarnings)
	{
		const nlohmann::json root = nlohmann::json::parse(a_jsonText.begin(), a_jsonText.end(), nullptr, false, true);
		if (root.is_discarded() || !root.is_object()) {
			a_outWarnings.push_back(std::string(a_sourceLabel) + ": invalid JSON root");
			return;
		}
		if (!root.contains("rules") || !root["rules"].is_array()) {
			a_outWarnings.push_back(std::string(a_sourceLabel) + ": missing 'rules' array");
			return;
		}

		const auto& rulesArr = root["rules"];
		for (size_t idx = 0; idx < rulesArr.size(); ++idx) {
			const auto& item = rulesArr[idx];
			if (!item.is_object()) {
				a_outWarnings.push_back(std::string(a_sourceLabel) + ": rule[" + std::to_string(idx) + "] is not an object");
				continue;
			}
			if (!item.contains("preset") || !item["preset"].is_string() || item["preset"].get<std::string>().empty()) {
				a_outWarnings.push_back(std::string(a_sourceLabel) + ": rule[" + std::to_string(idx) + "] missing 'preset'");
				continue;
			}
			if (!item.contains("kind") || !item["kind"].is_string()) {
				a_outWarnings.push_back(std::string(a_sourceLabel) + ": rule[" + std::to_string(idx) + "] missing 'kind'");
				continue;
			}

			BindingRule rule{};
			const std::string kindStrLower = ToLowerAscii(item["kind"].get<std::string>());
			if (!ParseBindingKind(kindStrLower, rule.kind)) {
				a_outWarnings.push_back(std::string(a_sourceLabel) + ": rule[" + std::to_string(idx) + "] unknown 'kind'");
				continue;
			}
			if (kindStrLower == "projectileimpact" || kindStrLower == "impact") {
				rule.projectilePhase = ProjectilePhase::Impact;
			} else if (item.contains("phase") && item["phase"].is_string()) {
				const std::string phaseLower = ToLowerAscii(item["phase"].get<std::string>());
				if (phaseLower == "impact" || phaseLower == "hit")
					rule.projectilePhase = ProjectilePhase::Impact;
			}
			rule.preset = item["preset"].get<std::string>();
			rule.id = item.value("id", std::string(a_sourceLabel) + "#" + std::to_string(idx));
			rule.nodeName = item.value("nodeName", std::string{});
			rule.submeshFilter = item.value("submeshFilter", std::string{});
			if (!rule.submeshFilter.empty()) {
				a_outWarnings.push_back(
					std::string(a_sourceLabel) + ": rule '" + rule.id + "' specifies 'submeshFilter' ('" +
					rule.submeshFilter + "'), which is not yet supported for dynamic bindings and will be ignored");
			}
			rule.priority = ParsePriority(item.value("priority", std::string{}), rule.kind);
			rule.activateDistance = std::max(0.0f, item.value("activateDistance", 2400.0f));
			rule.deactivateDistance = std::max(rule.activateDistance + 100.0f, item.value("deactivateDistance", 3000.0f));
			rule.durationSeconds = item.value("durationSeconds", -1.0f);
			rule.burstCount = item.value("burstCount", 0u);
			rule.playerOnly = item.value("playerOnly", false);
			rule.allowLargeQuota = item.value("allowLargeQuota", false);
			rule.rotateDirection = item.value("rotateDirection", false);
			rule.maxQuota = item.value("maxQuota", 0u);
			rule.drainOnDeactivate = item.value("drainOnDeactivate", false);
			if (item.contains("collisionOverflow") && item["collisionOverflow"].is_string()) {
				const std::string ov = ToLowerAscii(item["collisionOverflow"].get<std::string>());
				if (ov == "reject" || ov == "rejectspawn") {
					rule.hasCollisionOverflowOverride = true;
					rule.collisionOverflowOverride = GPUParticlesKernel::CollisionOverflowPolicy::RejectSpawn;
				} else if (ov == "downgrade" || ov == "downgradetogpu" || ov == "downgradetogpunobounce" || ov == "gpu") {
					rule.hasCollisionOverflowOverride = true;
					rule.collisionOverflowOverride = GPUParticlesKernel::CollisionOverflowPolicy::DowngradeToGpu;
				} else if (ov == "preempt" || ov == "preemptthenreject" || ov == "preemptlowestpriority") {
					rule.hasCollisionOverflowOverride = true;
					rule.collisionOverflowOverride = GPUParticlesKernel::CollisionOverflowPolicy::PreemptThenReject;
				} else if (ov == "preemptthendowngrade") {
					rule.hasCollisionOverflowOverride = true;
					rule.collisionOverflowOverride = GPUParticlesKernel::CollisionOverflowPolicy::PreemptThenDowngrade;
				}
			}
			rule.interiorOnly = item.value("interiorOnly", false);
			rule.exteriorOnly = item.value("exteriorOnly", false);
			rule.timeOfDayMin = item.value("timeOfDayMin", 0.0f);
			rule.timeOfDayMax = item.value("timeOfDayMax", 24.0f);
			rule.questEditorId = item.value("questEditorId", std::string{});
			rule.stageMin = item.value("stageMin", 0);
			rule.stageMax = item.value("stageMax", 65535);
			rule.globalEditorId = item.value("globalEditorId", std::string{});
			rule.valueMin = item.value("valueMin", -1e30f);
			rule.valueMax = item.value("valueMax", 1e30f);
			rule.actorValueName = item.value("actorValue", std::string{});
			rule.actorValuePercent = item.value("actorValuePercent", false);
			rule.actorValueMin = item.value("actorValueMin", rule.valueMin);
			rule.actorValueMax = item.value("actorValueMax", rule.valueMax);

			bool unsafePath = false;
			if (item.contains("modelPaths") && item["modelPaths"].is_array()) {
				for (const auto& mp : item["modelPaths"]) {
					if (!mp.is_string())
						continue;
					const auto s = mp.get<std::string>();
					if (!IsSafeRelativeSubstring(s)) {
						unsafePath = true;
						break;
					}
					if (!s.empty())
						rule.modelPathSubstrings.push_back(ToLowerAscii(s));
				}
			}
			if (unsafePath) {
				a_outWarnings.push_back(std::string(a_sourceLabel) + ": rule '" + rule.id + "' rejected for unsafe modelPath");
				continue;
			}

			if (item.contains("formIds") && item["formIds"].is_array()) {
				for (const auto& fid : item["formIds"]) {
					if (fid.is_number_unsigned()) {
						rule.formIds.push_back(fid.get<uint32_t>());
					} else if (fid.is_string()) {
						try {
							rule.formIds.push_back(static_cast<uint32_t>(std::stoul(fid.get<std::string>(), nullptr, 0)));
						} catch (...) {}
					}
				}
			}
			if (item.contains("editorIds") && item["editorIds"].is_array()) {
				for (const auto& eid : item["editorIds"]) {
					if (eid.is_string() && !eid.get<std::string>().empty())
						rule.editorIds.push_back(ToLowerAscii(eid.get<std::string>()));
				}
			}
			if (item.contains("keywords") && item["keywords"].is_array()) {
				for (const auto& kw : item["keywords"]) {
					if (kw.is_string() && !kw.get<std::string>().empty())
						rule.keywords.push_back(ToLowerAscii(kw.get<std::string>()));
				}
			}
			if (item.contains("animEvents") && item["animEvents"].is_array()) {
				for (const auto& ev : item["animEvents"]) {
					if (ev.is_string() && !ev.get<std::string>().empty())
						rule.animEvents.push_back(ToLowerAscii(ev.get<std::string>()));
				}
			}
			if (item.contains("weatherEditorIds") && item["weatherEditorIds"].is_array()) {
				for (const auto& w : item["weatherEditorIds"]) {
					if (w.is_string() && !w.get<std::string>().empty())
						rule.weatherEditorIds.push_back(ToLowerAscii(w.get<std::string>()));
				}
			}
			if (item.contains("locationEditorIds") && item["locationEditorIds"].is_array()) {
				for (const auto& loc : item["locationEditorIds"]) {
					if (loc.is_string() && !loc.get<std::string>().empty())
						rule.locationEditorIds.push_back(ToLowerAscii(loc.get<std::string>()));
				}
			}
			if (item.contains("locationKeywords") && item["locationKeywords"].is_array()) {
				for (const auto& kw : item["locationKeywords"]) {
					if (kw.is_string() && !kw.get<std::string>().empty())
						rule.locationKeywords.push_back(ToLowerAscii(kw.get<std::string>()));
				}
			}
			if (item.contains("worldPos") && item["worldPos"].is_array() && item["worldPos"].size() == 3) {
				rule.hasWorldPos = true;
				for (size_t c = 0; c < 3; ++c) {
					rule.worldPos[c] = item["worldPos"][c].is_number() ? item["worldPos"][c].get<float>() : 0.0f;
				}
			}

			a_outRules.push_back(std::move(rule));
		}
	}

	inline bool ContainsAnyKeyword(const std::vector<std::string>& a_ruleKeywords, const std::vector<std::string>& a_targetKeywordsLower)
	{
		for (const auto& rk : a_ruleKeywords) {
			for (const auto& tk : a_targetKeywordsLower) {
				if (rk == tk)
					return true;
			}
		}
		return false;
	}

	inline bool MatchesModelForm(
		const BindingRule& a_rule,
		std::string_view a_modelPathLower,
		uint32_t a_formId,
		std::string_view a_editorIdLower,
		const std::vector<std::string>& a_keywordsLower)
	{
		if (a_rule.kind != BindingKind::ModelForm)
			return false;
		if (!a_rule.formIds.empty() && std::find(a_rule.formIds.begin(), a_rule.formIds.end(), a_formId) != a_rule.formIds.end())
			return true;
		if (!a_rule.editorIds.empty() && !a_editorIdLower.empty()) {
			for (const auto& eid : a_rule.editorIds) {
				if (eid == a_editorIdLower)
					return true;
			}
		}
		if (!a_rule.modelPathSubstrings.empty() && !a_modelPathLower.empty()) {
			for (const auto& sub : a_rule.modelPathSubstrings) {
				if (a_modelPathLower.find(sub) != std::string_view::npos)
					return true;
			}
		}
		if (!a_rule.keywords.empty() && ContainsAnyKeyword(a_rule.keywords, a_keywordsLower))
			return true;
		return false;
	}

	inline bool MatchesMagicEffect(
		const BindingRule& a_rule,
		uint32_t a_effectFormId,
		std::string_view a_effectEditorIdLower,
		const std::vector<std::string>& a_keywordsLower,
		bool a_isPlayer)
	{
		if (a_rule.kind != BindingKind::MagicEffect)
			return false;
		if (a_rule.playerOnly && !a_isPlayer)
			return false;
		if (!a_rule.formIds.empty() && std::find(a_rule.formIds.begin(), a_rule.formIds.end(), a_effectFormId) != a_rule.formIds.end())
			return true;
		if (!a_rule.editorIds.empty() && !a_effectEditorIdLower.empty()) {
			for (const auto& eid : a_rule.editorIds) {
				if (eid == a_effectEditorIdLower)
					return true;
			}
		}
		if (!a_rule.keywords.empty() && ContainsAnyKeyword(a_rule.keywords, a_keywordsLower))
			return true;
		return false;
	}

	inline bool MatchesAnimEvent(const BindingRule& a_rule, std::string_view a_eventNameLower, bool a_isPlayer)
	{
		if (a_rule.kind != BindingKind::AnimEvent)
			return false;
		if (a_rule.playerOnly && !a_isPlayer)
			return false;
		for (const auto& ev : a_rule.animEvents) {
			if (ev == a_eventNameLower)
				return true;
		}
		return false;
	}

	inline bool MatchesEnvironment(
		const BindingRule& a_rule,
		std::string_view a_weatherEditorIdLower,
		bool a_isInterior,
		float a_gameHour,
		const std::vector<std::string>& a_locationEditorIdsLower = {},
		const std::vector<std::string>& a_locationKeywordsLower = {})
	{
		if (a_rule.kind != BindingKind::Environment)
			return false;
		if (a_rule.interiorOnly && !a_isInterior)
			return false;
		if (a_rule.exteriorOnly && a_isInterior)
			return false;
		if (a_rule.timeOfDayMin <= a_rule.timeOfDayMax) {
			if (a_gameHour < a_rule.timeOfDayMin || a_gameHour > a_rule.timeOfDayMax)
				return false;
		} else {
			if (a_gameHour < a_rule.timeOfDayMin && a_gameHour > a_rule.timeOfDayMax)
				return false;
		}
		if (!a_rule.weatherEditorIds.empty()) {
			bool matched = false;
			for (const auto& w : a_rule.weatherEditorIds) {
				if (w == a_weatherEditorIdLower) {
					matched = true;
					break;
				}
			}
			if (!matched)
				return false;
		}
		if (!a_rule.locationEditorIds.empty() && !ContainsAnyKeyword(a_rule.locationEditorIds, a_locationEditorIdsLower))
			return false;
		if (!a_rule.locationKeywords.empty() && !ContainsAnyKeyword(a_rule.locationKeywords, a_locationKeywordsLower))
			return false;
		return true;
	}

	inline bool MatchesQuestState(
		const BindingRule& a_rule,
		bool a_hasQuest,
		int32_t a_questStage,
		bool a_hasGlobal,
		float a_globalValue,
		bool a_hasActorValue = false,
		float a_actorValue = 0.0f)
	{
		if (a_rule.kind != BindingKind::QuestState)
			return false;
		if (!a_rule.questEditorId.empty()) {
			if (!a_hasQuest || a_questStage < a_rule.stageMin || a_questStage > a_rule.stageMax)
				return false;
		}
		if (!a_rule.globalEditorId.empty()) {
			if (!a_hasGlobal || a_globalValue < a_rule.valueMin || a_globalValue > a_rule.valueMax)
				return false;
		}
		if (!a_rule.actorValueName.empty()) {
			if (!a_hasActorValue || a_actorValue < a_rule.actorValueMin || a_actorValue > a_rule.actorValueMax)
				return false;
		}
		return !a_rule.questEditorId.empty() || !a_rule.globalEditorId.empty() || !a_rule.actorValueName.empty();
	}

	inline bool MatchesFormCriteriaOrWildcard(
		const BindingRule& a_rule,
		std::string_view a_modelPathLower,
		uint32_t a_formId,
		std::string_view a_editorIdLower,
		const std::vector<std::string>& a_keywordsLower)
	{
		const bool hasFilters = !a_rule.formIds.empty() || !a_rule.editorIds.empty() ||
			!a_rule.modelPathSubstrings.empty() || !a_rule.keywords.empty();
		if (!hasFilters)
			return true;
		if (!a_rule.formIds.empty() && std::find(a_rule.formIds.begin(), a_rule.formIds.end(), a_formId) != a_rule.formIds.end())
			return true;
		if (!a_rule.editorIds.empty() && !a_editorIdLower.empty()) {
			for (const auto& eid : a_rule.editorIds) {
				if (eid == a_editorIdLower)
					return true;
			}
		}
		if (!a_rule.modelPathSubstrings.empty() && !a_modelPathLower.empty()) {
			for (const auto& sub : a_rule.modelPathSubstrings) {
				if (a_modelPathLower.find(sub) != std::string_view::npos)
					return true;
			}
		}
		if (!a_rule.keywords.empty() && ContainsAnyKeyword(a_rule.keywords, a_keywordsLower))
			return true;
		return false;
	}

	inline bool MatchesProjectile(
		const BindingRule& a_rule,
		ProjectilePhase a_phase,
		std::string_view a_modelPathLower,
		uint32_t a_formId,
		std::string_view a_editorIdLower,
		const std::vector<std::string>& a_keywordsLower,
		bool a_isPlayerOwned)
	{
		if (a_rule.kind != BindingKind::Projectile || a_rule.projectilePhase != a_phase)
			return false;
		if (a_rule.playerOnly && !a_isPlayerOwned)
			return false;
		return MatchesFormCriteriaOrWildcard(a_rule, a_modelPathLower, a_formId, a_editorIdLower, a_keywordsLower);
	}

	inline bool MatchesHazard(
		const BindingRule& a_rule,
		std::string_view a_modelPathLower,
		uint32_t a_formId,
		std::string_view a_editorIdLower,
		const std::vector<std::string>& a_keywordsLower,
		bool a_isPlayerOwned)
	{
		if (a_rule.kind != BindingKind::Hazard)
			return false;
		if (a_rule.playerOnly && !a_isPlayerOwned)
			return false;
		return MatchesFormCriteriaOrWildcard(a_rule, a_modelPathLower, a_formId, a_editorIdLower, a_keywordsLower);
	}

	inline bool MatchesExplosion(
		const BindingRule& a_rule,
		std::string_view a_modelPathLower,
		uint32_t a_formId,
		std::string_view a_editorIdLower,
		const std::vector<std::string>& a_keywordsLower,
		bool a_isPlayerOwned)
	{
		if (a_rule.kind != BindingKind::Explosion)
			return false;
		if (a_rule.playerOnly && !a_isPlayerOwned)
			return false;
		return MatchesFormCriteriaOrWildcard(a_rule, a_modelPathLower, a_formId, a_editorIdLower, a_keywordsLower);
	}

	struct DormantBinding
	{
		uint64_t bindingKey = 0;
		uint32_t ruleIndex = 0;
		Priority priority = Priority::NearbyProp;
		std::string preset;
		std::string nodeName;
		GPUParticlesKernel::HostKind hostKind = GPUParticlesKernel::HostKind::ObjectRefHandle;
		uint32_t targetHandle = 0;
		uint32_t targetFormId = 0;
		GPUParticlesKernel::ActiveEffectKey effectKey{};
		float worldPos[3] = { 0.0f, 0.0f, 0.0f };
		float activateDistance = 2400.0f;
		float deactivateDistance = 3000.0f;
		bool allowLargeQuota = false;
		bool rotateDirection = false;
		uint32_t maxQuota = 0u;
		bool drainOnDeactivate = false;
		bool hasCollisionOverflowOverride = false;
		GPUParticlesKernel::CollisionOverflowPolicy collisionOverflowOverride =
			GPUParticlesKernel::CollisionOverflowPolicy::PreemptThenReject;
		GPUParticlesKernel::InstanceToken activeToken = GPUParticlesKernel::kInvalidToken;
		float lastDistSq = 0.0f;
		uint64_t lastRejectedContactEpoch = 0ull;
		float lastRejectedDistSq = -1.0f;
		bool lastAttemptRejected = false;
	};

	class BindingScheduler
	{
	public:
		void UpsertDormant(DormantBinding&& a_binding)
		{
			if (const auto it = keyToIndex_.find(a_binding.bindingKey); it != keyToIndex_.end()) {
				auto& existing = bindings_[it->second];
				a_binding.activeToken = existing.activeToken;
				a_binding.lastRejectedContactEpoch = existing.lastRejectedContactEpoch;
				a_binding.lastRejectedDistSq = existing.lastRejectedDistSq;
				a_binding.lastAttemptRejected = existing.lastAttemptRejected;
				existing = std::move(a_binding);
				return;
			}
			keyToIndex_[a_binding.bindingKey] = bindings_.size();
			bindings_.push_back(std::move(a_binding));
		}

		void RemoveByTargetHandle(uint32_t a_targetHandle, GPUParticlesKernel::RuntimeKernel& a_kernel)
		{
			for (size_t i = 0; i < bindings_.size();) {
				if (bindings_[i].targetHandle == a_targetHandle) {
					if (bindings_[i].activeToken != GPUParticlesKernel::kInvalidToken) {
						a_kernel.EnqueueEvict(bindings_[i].activeToken);
					}
					EraseAt(i);
				} else {
					++i;
				}
			}
		}

		void RemoveByTargetFormId(uint32_t a_formId, GPUParticlesKernel::RuntimeKernel& a_kernel)
		{
			if (a_formId == 0u)
				return;
			for (size_t i = 0; i < bindings_.size();) {
				if (bindings_[i].targetFormId == a_formId) {
					if (bindings_[i].activeToken != GPUParticlesKernel::kInvalidToken) {
						a_kernel.EnqueueEvict(bindings_[i].activeToken);
					}
					EraseAt(i);
				} else {
					++i;
				}
			}
		}

		void RemoveByBindingKey(uint64_t a_bindingKey, GPUParticlesKernel::RuntimeKernel& a_kernel)
		{
			if (const auto it = keyToIndex_.find(a_bindingKey); it != keyToIndex_.end()) {
				const size_t idx = it->second;
				if (bindings_[idx].activeToken != GPUParticlesKernel::kInvalidToken) {
					if (bindings_[idx].drainOnDeactivate)
						a_kernel.EnqueueStop(bindings_[idx].activeToken, true);
					else
						a_kernel.EnqueueEvict(bindings_[idx].activeToken);
				}
				EraseAt(idx);
			}
		}

		void ReconcileEquipBindingsForActor(
			uint32_t a_actorHandle,
			const std::unordered_set<uint64_t>& a_desiredKeys,
			GPUParticlesKernel::RuntimeKernel& a_kernel)
		{
			for (size_t i = 0; i < bindings_.size();) {
				const uint8_t tagType = static_cast<uint8_t>((bindings_[i].bindingKey >> 16) & 0xFu);
				if (bindings_[i].targetHandle == a_actorHandle &&
					(tagType == 2u || tagType == 3u || tagType == 4u) &&
					!a_desiredKeys.contains(bindings_[i].bindingKey)) {
					if (bindings_[i].activeToken != GPUParticlesKernel::kInvalidToken) {
						if (bindings_[i].drainOnDeactivate)
							a_kernel.EnqueueStop(bindings_[i].activeToken, true);
						else
							a_kernel.EnqueueEvict(bindings_[i].activeToken);
					}
					EraseAt(i);
				} else {
					++i;
				}
			}
		}

		template <typename Fn>
		void UpdateEquipTargetPositions(Fn&& a_posResolver)
		{
			for (auto& b : bindings_) {
				const uint8_t tagType = static_cast<uint8_t>((b.bindingKey >> 16) & 0xFu);
				if ((tagType == 2u || tagType == 3u || tagType == 4u) && b.activateDistance > 0.0f) {
					a_posResolver(b.targetHandle, b.worldPos);
				}
			}
		}

		void ClearAll()
		{
			bindings_.clear();
			keyToIndex_.clear();
		}

		void StopAllAndClear(GPUParticlesKernel::RuntimeKernel& a_kernel, bool a_drain = false)
		{
			for (auto& b : bindings_) {
				if (b.activeToken != GPUParticlesKernel::kInvalidToken) {
					if (a_drain)
						a_kernel.EnqueueStop(b.activeToken, true);
					else
						a_kernel.EnqueueEvict(b.activeToken);
					b.activeToken = GPUParticlesKernel::kInvalidToken;
				}
			}
			bindings_.clear();
			keyToIndex_.clear();
		}

		void TickSpatialAndAdmission(const float a_playerPos[3], uint32_t a_maxActiveBudget, GPUParticlesKernel::RuntimeKernel& a_kernel)
		{
			uint32_t activeCount = 0;
			std::vector<size_t> dormantCandidates;
			const auto registry = a_kernel.Archetypes().Snapshot();
			const uint64_t contactEpoch = a_kernel.ContactStateEpoch();
			const uint32_t contactCapacity = a_kernel.ContactCapacity();
			const auto defaultPolicy = a_kernel.DefaultCollisionOverflowPolicy();

			for (size_t i = 0; i < bindings_.size(); ++i) {
				auto& b = bindings_[i];
				const float dx = b.worldPos[0] - a_playerPos[0];
				const float dy = b.worldPos[1] - a_playerPos[1];
				const float dz = b.worldPos[2] - a_playerPos[2];
				b.lastDistSq = (b.activateDistance <= 0.0f) ? 0.0f : (dx * dx + dy * dy + dz * dz);

				if (b.activeToken != GPUParticlesKernel::kInvalidToken) {
					if (a_kernel.GetRecord(b.activeToken) == nullptr) {
						if (a_kernel.ConsumeContactRejection(b.activeToken)) {
							b.lastAttemptRejected = true;
							b.lastRejectedContactEpoch = contactEpoch;
							b.lastRejectedDistSq = b.lastDistSq;
						}
						b.activeToken = GPUParticlesKernel::kInvalidToken;
					} else if (b.activateDistance > 0.0f && b.lastDistSq > b.deactivateDistance * b.deactivateDistance) {
						if (b.drainOnDeactivate)
							a_kernel.EnqueueStop(b.activeToken, true);
						else
							a_kernel.EnqueueEvict(b.activeToken);
						b.activeToken = GPUParticlesKernel::kInvalidToken;
					} else {
						++activeCount;
					}
				}

				if (b.activeToken == GPUParticlesKernel::kInvalidToken) {
					if (b.activateDistance <= 0.0f || b.lastDistSq < b.activateDistance * b.activateDistance) {
						bool skipCandidate = false;
						if (registry) {
							if (const auto* arch = registry->Find(b.preset); arch && arch->desc.defaultSimBackend == GPUParticlesKernel::SimBackend::CpuNativePick) {
								const auto policy = b.hasCollisionOverflowOverride ? b.collisionOverflowOverride : defaultPolicy;
								const bool allowDowngrade =
									(policy == GPUParticlesKernel::CollisionOverflowPolicy::DowngradeToGpu ||
									 policy == GPUParticlesKernel::CollisionOverflowPolicy::PreemptThenDowngrade);
								const uint32_t effReq = (b.maxQuota > 0u) ? std::min(arch->requestedQuota, b.maxQuota) : arch->requestedQuota;
								const uint32_t quant = GPUParticlesKernel::TwoLevelSlabAllocator::QuantizeQuota(effReq, b.allowLargeQuota);
								const uint32_t logicalNeed = std::min(std::max(1u, effReq), quant);
								if (!allowDowngrade && (logicalNeed == 0u || logicalNeed > contactCapacity)) {
									skipCandidate = true;
								}
							}
						}
						if (!skipCandidate && b.lastAttemptRejected) {
							const bool epochChanged = (contactEpoch != b.lastRejectedContactEpoch);
							bool closerEnough = false;
							if (b.lastRejectedDistSq >= 0.0f) {
								const float curDist = std::sqrt(std::max(0.0f, b.lastDistSq));
								const float prevDist = std::sqrt(b.lastRejectedDistSq);
								closerEnough = (curDist + 150.0f < prevDist);
							}
							if (!epochChanged && !closerEnough)
								skipCandidate = true;
							else
								b.lastAttemptRejected = false;
						}
						if (!skipCandidate) {
							dormantCandidates.push_back(i);
						}
					}
				}
			}

			std::sort(dormantCandidates.begin(), dormantCandidates.end(), [&](size_t a_lhs, size_t a_rhs) {
				const auto& L = bindings_[a_lhs];
				const auto& R = bindings_[a_rhs];
				if (L.priority != R.priority)
					return static_cast<uint8_t>(L.priority) > static_cast<uint8_t>(R.priority);
				return L.lastDistSq < R.lastDistSq;
			});

			for (size_t idx : dormantCandidates) {
				auto& cand = bindings_[idx];
				if (activeCount >= a_maxActiveBudget) {
					// Preempt the farthest active binding with strictly lower priority,
					// or same priority if significantly farther (+150 units hysteresis).
					size_t victimIdx = SIZE_MAX;
					Priority victimPrio = cand.priority;
					float victimDistSq = -1.0f;
					const float candDistPlusHyst = std::sqrt(cand.lastDistSq) + 150.0f;
					const float candHystDistSq = candDistPlusHyst * candDistPlusHyst;
					for (size_t j = 0; j < bindings_.size(); ++j) {
						const auto& act = bindings_[j];
						if (act.activeToken == GPUParticlesKernel::kInvalidToken)
							continue;
						const bool lowerPrio = static_cast<uint8_t>(act.priority) < static_cast<uint8_t>(cand.priority);
						const bool samePrioFarther = (act.priority == cand.priority) && (act.lastDistSq > candHystDistSq);
						if (lowerPrio || samePrioFarther) {
							if (victimIdx == SIZE_MAX ||
								static_cast<uint8_t>(act.priority) < static_cast<uint8_t>(victimPrio) ||
								(act.priority == victimPrio && act.lastDistSq > victimDistSq)) {
								victimIdx = j;
								victimPrio = act.priority;
								victimDistSq = act.lastDistSq;
							}
						}
					}
					if (victimIdx == SIZE_MAX)
						break;

					if (bindings_[victimIdx].drainOnDeactivate)
						a_kernel.EnqueueStop(bindings_[victimIdx].activeToken, true);
					else
						a_kernel.EnqueueEvict(bindings_[victimIdx].activeToken);
					bindings_[victimIdx].activeToken = GPUParticlesKernel::kInvalidToken;
					--activeCount;
				}

				GPUParticlesKernel::SpawnRequest req{};
				req.presetName = cand.preset;
				req.hostKind = cand.hostKind;
				req.targetHandle = cand.targetHandle;
				if (!cand.nodeName.empty()) {
					req.nodeName = cand.nodeName;
					req.nodeNameHash = GPUParticlesKernel::HashTag(cand.nodeName);
				}
				req.effectKey = cand.effectKey;
				req.worldPos[0] = cand.worldPos[0];
				req.worldPos[1] = cand.worldPos[1];
				req.worldPos[2] = cand.worldPos[2];
				req.hasInitialWorldPos = true;
				req.allowLargeQuota = cand.allowLargeQuota;
				req.rotateDirection = cand.rotateDirection;
				req.maxQuotaOverride = cand.maxQuota;
				req.priority = static_cast<uint8_t>(cand.priority);
				req.hasCollisionOverflowOverride = cand.hasCollisionOverflowOverride;
				req.collisionOverflowOverride = cand.collisionOverflowOverride;

				const auto tok = a_kernel.SpawnInstanceSync(req);
				if (tok != GPUParticlesKernel::kInvalidToken) {
					cand.activeToken = tok;
					++activeCount;
				}
			}
		}

		size_t TotalCount() const noexcept { return bindings_.size(); }
		size_t ActiveCount() const noexcept
		{
			size_t c = 0;
			for (const auto& b : bindings_)
				if (b.activeToken != GPUParticlesKernel::kInvalidToken)
					++c;
			return c;
		}
		size_t DormantCount() const noexcept { return TotalCount() - ActiveCount(); }

	private:
		void EraseAt(size_t a_idx)
		{
			const uint64_t removedKey = bindings_[a_idx].bindingKey;
			const size_t lastIdx = bindings_.size() - 1u;
			if (a_idx != lastIdx) {
				bindings_[a_idx] = std::move(bindings_[lastIdx]);
				keyToIndex_[bindings_[a_idx].bindingKey] = a_idx;
			}
			bindings_.pop_back();
			keyToIndex_.erase(removedKey);
		}

		std::vector<DormantBinding> bindings_;
		std::unordered_map<uint64_t, size_t> keyToIndex_;
	};
}
