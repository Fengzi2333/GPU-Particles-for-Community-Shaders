#include "GPUParticlesBinderCore.h"

#include <cassert>
#include <cstdio>
#include <memory>
#include <vector>

using namespace GPUParticlesBinder;
using namespace GPUParticlesKernel;

namespace
{
	void TestJsonParsingAndPerRuleIsolation()
	{
		const char* json = R"({
			"rules": [
				{ "id": "bad_missing_preset", "kind": "ModelForm" },
				{ "id": "bad_unsafe_path", "kind": "ModelForm", "preset": "fire_pillar", "modelPaths": ["..\\..\\evil.nif"] },
				{ "id": "good_brazier", "kind": "ModelForm", "preset": "fire_pillar", "modelPaths": ["Clutter\\Brazier"] },
				{ "id": "good_quest", "kind": "QuestState", "preset": "fire_pillar", "questEditorId": "MQ101", "stageMin": 10, "stageMax": 50 }
			]
		})";

		std::vector<BindingRule> rules;
		std::vector<std::string> warnings;
		ParseBindingsJson(json, "test.json", rules, warnings);

		assert(warnings.size() == 2); // 2 bad rules isolated with warnings
		assert(rules.size() == 2);    // 2 valid rules parsed cleanly
		assert(rules[0].id == "good_brazier");
		assert(rules[0].modelPathSubstrings[0] == "clutter\\brazier");
		assert(rules[1].id == "good_quest");
		assert(rules[1].kind == BindingKind::QuestState);
	}

	void TestAllFiveRuleMatchers()
	{
		BindingRule m{};
		m.kind = BindingKind::ModelForm;
		m.modelPathSubstrings = { "brazier" };
		m.formIds = { 0x1234u };
		m.keywords = { "actvfiresource" };
		assert(MatchesModelForm(m, "meshes\\clutter\\brazier01.nif", 0u, "", {}));
		assert(MatchesModelForm(m, "", 0x1234u, "", {}));
		assert(MatchesModelForm(m, "", 0u, "", { "actvfiresource" }));
		assert(!MatchesModelForm(m, "meshes\\rock.nif", 0x9999u, "", {}));

		BindingRule mag{};
		mag.kind = BindingKind::MagicEffect;
		mag.keywords = { "magiccloakfire" };
		mag.playerOnly = true;
		assert(MatchesMagicEffect(mag, 0u, "", { "magiccloakfire" }, true));
		assert(!MatchesMagicEffect(mag, 0u, "", { "magiccloakfire" }, false));

		BindingRule anim{};
		anim.kind = BindingKind::AnimEvent;
		anim.animEvents = { "weaponswing" };
		assert(MatchesAnimEvent(anim, "weaponswing", true));
		assert(!MatchesAnimEvent(anim, "footleft", true));

		BindingRule env{};
		env.kind = BindingKind::Environment;
		env.interiorOnly = true;
		env.timeOfDayMin = 18.0f;
		env.timeOfDayMax = 6.0f; // wraps midnight
		assert(MatchesEnvironment(env, "", true, 23.0f));
		assert(MatchesEnvironment(env, "", true, 2.0f));
		assert(!MatchesEnvironment(env, "", false, 23.0f));
		assert(!MatchesEnvironment(env, "", true, 12.0f));

		BindingRule q{};
		q.kind = BindingKind::QuestState;
		q.questEditorId = "MQ101";
		q.stageMin = 10;
		q.stageMax = 50;
		assert(MatchesQuestState(q, true, 25, false, 0.0f));
		assert(!MatchesQuestState(q, true, 60, false, 0.0f));
		assert(!MatchesQuestState(q, false, 25, false, 0.0f));
	}

	void TestSpatialHysteresisAndPriorityPreemption()
	{
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 4u, 0u);
		std::vector<ArchetypeSummary> items{
			ArchetypeSummary{ .name = "fire_pillar", .requestedQuota = 64u, .quantizedQuota = 64u, .lifeMax = 1.0f }
		};
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		BindingScheduler sched;
		// Two NearbyProp bindings at dist 500 and dist 2000; budget = 2.
		DormantBinding propNear{ .bindingKey = 1, .priority = Priority::NearbyProp, .preset = "fire_pillar",
			.hostKind = HostKind::WorldPosition, .targetHandle = 1, .worldPos = { 500.0f, 0.0f, 0.0f },
			.activateDistance = 2400.0f, .deactivateDistance = 3000.0f };
		DormantBinding propFar{ .bindingKey = 2, .priority = Priority::NearbyProp, .preset = "fire_pillar",
			.hostKind = HostKind::WorldPosition, .targetHandle = 2, .worldPos = { 2000.0f, 0.0f, 0.0f },
			.activateDistance = 2400.0f, .deactivateDistance = 3000.0f };
		sched.UpsertDormant(std::move(propNear));
		sched.UpsertDormant(std::move(propFar));

		const float playerOrigin[3] = { 0.0f, 0.0f, 0.0f };
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;

		sched.TickSpatialAndAdmission(playerOrigin, 2u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 2u && sched.DormantCount() == 0u);

		// Move player to x = -700 -> propFar is at dist 2700 (between 2400 and 3000) -> MUST stay active (hysteresis)!
		const float playerMid[3] = { -700.0f, 0.0f, 0.0f };
		sched.TickSpatialAndAdmission(playerMid, 2u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 2u);

		// Add CombatOneShotPlayer at playerMid (dist 0) with budget still 2 -> MUST preempt propFar (farthest lower-priority)!
		DormantBinding combat{ .bindingKey = 3, .priority = Priority::CombatOneShotPlayer, .preset = "fire_pillar",
			.hostKind = HostKind::WorldPosition, .targetHandle = 3, .worldPos = { -700.0f, 0.0f, 0.0f },
			.activateDistance = 2400.0f, .deactivateDistance = 3000.0f };
		sched.UpsertDormant(std::move(combat));
		sched.TickSpatialAndAdmission(playerMid, 2u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 2u && sched.DormantCount() == 1u);

		// Move player to x = -4000 -> both propNear (dist 4500) and combat (dist 3300) exceed 3000 -> all Dormant!
		const float playerFar[3] = { -4000.0f, 0.0f, 0.0f };
		sched.TickSpatialAndAdmission(playerFar, 2u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 0u);
	}

	void TestHotReloadStopAllAndClearLeavesNoOrphans()
	{
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 4u, 0u);
		std::vector<ArchetypeSummary> items{
			ArchetypeSummary{ .name = "fire_pillar", .requestedQuota = 64u, .quantizedQuota = 64u, .lifeMax = 1.0f }
		};
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		BindingScheduler sched;
		sched.UpsertDormant(DormantBinding{
			.bindingKey = 101,
			.priority = Priority::NearbyProp,
			.preset = "fire_pillar",
			.hostKind = HostKind::WorldPosition,
			.targetHandle = 101,
			.worldPos = { 500.0f, 0.0f, 0.0f },
			.activateDistance = 2400.0f,
			.deactivateDistance = 3000.0f });
		sched.UpsertDormant(DormantBinding{
			.bindingKey = 102,
			.priority = Priority::NearbyProp,
			.preset = "fire_pillar",
			.hostKind = HostKind::WorldPosition,
			.targetHandle = 102,
			.worldPos = { 1000.0f, 0.0f, 0.0f },
			.activateDistance = 2400.0f,
			.deactivateDistance = 3000.0f });

		const float playerOrigin[3] = { 0.0f, 0.0f, 0.0f };
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;

		sched.TickSpatialAndAdmission(playerOrigin, 4u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 2u);
		assert(kernel.ActiveOrDrainingCount() == 2u);

		sched.StopAllAndClear(kernel, true);
		assert(sched.ActiveCount() == 0u && sched.DormantCount() == 0u);

		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		kernel.ConsumeAndAdvance(10.0f, false, clears, fullWipe);
		assert(kernel.ActiveOrDrainingCount() == 0u);
	}

	void TestPerRuleAllowLargeQuota()
	{
		const char* jsonText = R"({
			"rules": [
				{ "id": "clamped_rule", "kind": "ModelForm", "preset": "huge_fx", "modelPathSubstrings": ["a.nif"] },
				{ "id": "large_rule", "kind": "ModelForm", "preset": "huge_fx", "modelPathSubstrings": ["b.nif"], "allowLargeQuota": true }
			]
		})";
		std::vector<BindingRule> rules;
		std::vector<std::string> warnings;
		ParseBindingsJson(jsonText, "quota.json", rules, warnings);
		assert(rules.size() == 2u);
		assert(!rules[0].allowLargeQuota);
		assert(rules[1].allowLargeQuota);

		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 8u, 0u);
		std::vector<ArchetypeSummary> items{
			ArchetypeSummary{ .name = "huge_fx", .requestedQuota = 10000u, .quantizedQuota = 4096u, .lifeMax = 1.0f }
		};
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		BindingScheduler sched;
		sched.UpsertDormant(DormantBinding{
			.bindingKey = 201,
			.priority = Priority::NearbyProp,
			.preset = "huge_fx",
			.hostKind = HostKind::WorldPosition,
			.targetHandle = 201,
			.worldPos = { 100.0f, 0.0f, 0.0f },
			.activateDistance = 2400.0f,
			.deactivateDistance = 3000.0f,
			.allowLargeQuota = rules[0].allowLargeQuota });
		sched.UpsertDormant(DormantBinding{
			.bindingKey = 202,
			.priority = Priority::NearbyProp,
			.preset = "huge_fx",
			.hostKind = HostKind::WorldPosition,
			.targetHandle = 202,
			.worldPos = { 200.0f, 0.0f, 0.0f },
			.activateDistance = 2400.0f,
			.deactivateDistance = 3000.0f,
			.allowLargeQuota = rules[1].allowLargeQuota });

		const float playerOrigin[3] = { 0.0f, 0.0f, 0.0f };
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		sched.TickSpatialAndAdmission(playerOrigin, 8u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 2u);
		// Clamped rule consumes 1 Superblock (4096); allowLargeQuota rule consumes 3 Superblocks (12288) -> 8 - 4 = 4 free.
		assert(kernel.Slabs().FreeSuperblockCount() == 4u);
	}

	void TestEvictOnDeactivateAndReloadForLongLifePreset()
	{
		RuntimeKernel kernel(8);
		kernel.ConfigurePool(0u, 4u, 0u);
		kernel.OnReloadEmitters(std::make_shared<const ArchetypeRegistry>(std::vector<ArchetypeSummary>{
			ArchetypeSummary{ "statue_long_life", 1, 64, 3600.0f, 0.0f, false }
		}));

		BindingScheduler sched;
		sched.UpsertDormant(DormantBinding{
			.bindingKey = 301,
			.priority = Priority::NearbyProp,
			.preset = "statue_long_life",
			.hostKind = HostKind::WorldPosition,
			.targetHandle = 301,
			.worldPos = { 100.0f, 0.0f, 0.0f },
			.activateDistance = 400.0f,
			.deactivateDistance = 800.0f,
			.drainOnDeactivate = false });

		const float playerNear[3] = { 0.0f, 0.0f, 0.0f };
		const float playerFar[3] = { 1200.0f, 0.0f, 0.0f };
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;

		sched.TickSpatialAndAdmission(playerNear, 8u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 1u);
		assert(kernel.ActiveOrDrainingCount() == 1u);

		// Moving past deactivateDistance must immediately evict (not stall 3600s in Draining).
		sched.TickSpatialAndAdmission(playerFar, 8u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 0u);
		assert(kernel.ActiveOrDrainingCount() == 0u);
		assert(!clears.empty());

		// Reload (StopAllAndClear with default a_drain=false) must immediately evict long-life instances.
		sched.TickSpatialAndAdmission(playerNear, 8u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(kernel.ActiveOrDrainingCount() == 1u);
		sched.StopAllAndClear(kernel, false);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(kernel.ActiveOrDrainingCount() == 0u);
		assert(!clears.empty());

		// Opt-in drainOnDeactivate=true should still transition to Draining when leaving range.
		sched.UpsertDormant(DormantBinding{
			.bindingKey = 302,
			.priority = Priority::NearbyProp,
			.preset = "statue_long_life",
			.hostKind = HostKind::WorldPosition,
			.targetHandle = 302,
			.worldPos = { 100.0f, 0.0f, 0.0f },
			.activateDistance = 400.0f,
			.deactivateDistance = 800.0f,
			.drainOnDeactivate = true });
		sched.TickSpatialAndAdmission(playerNear, 8u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(kernel.ActiveOrDrainingCount() == 1u);
		sched.TickSpatialAndAdmission(playerFar, 8u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 0u);
		assert(kernel.ActiveOrDrainingCount() == 1u);
	}

	void TestSubmeshFilterWarningAndLocationActorValue()
	{
		const char* json = R"({
			"rules": [
				{ "id": "submesh_warn", "kind": "ModelForm", "preset": "fire_pillar", "submeshFilter": "Blade:0" },
				{ "id": "loc_rule", "kind": "Environment", "preset": "fire_pillar", "locationEditorIds": ["WhiterunLocation"], "locationKeywords": ["LocTypeCity"] },
				{ "id": "av_rule", "kind": "QuestState", "preset": "fire_pillar", "actorValue": "Health", "actorValuePercent": true, "actorValueMin": 0.0, "actorValueMax": 0.35 }
			]
		})";
		std::vector<BindingRule> rules;
		std::vector<std::string> warnings;
		ParseBindingsJson(json, "batch1.json", rules, warnings);
		assert(warnings.size() == 1u);
		assert(warnings[0].find("submeshFilter") != std::string::npos);
		assert(rules.size() == 3u);

		assert(MatchesEnvironment(rules[1], "", false, 12.0f, { "whiterunlocation" }, { "loctypecity" }));
		assert(!MatchesEnvironment(rules[1], "", false, 12.0f, { "riverwoodlocation" }, { "loctypecity" }));
		assert(!MatchesEnvironment(rules[1], "", false, 12.0f, { "whiterunlocation" }, { "loctypedungeon" }));

		assert(rules[2].actorValueName == "Health");
		assert(rules[2].actorValuePercent);
		assert(MatchesQuestState(rules[2], false, 0, false, 0.0f, true, 0.25f));
		assert(!MatchesQuestState(rules[2], false, 0, false, 0.0f, true, 0.75f));
		assert(!MatchesQuestState(rules[2], false, 0, false, 0.0f, false, 0.25f));
	}

	void TestRemoveByKeyDrainAndEquipReconcile()
	{
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 4u, 0u);
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::vector<ArchetypeSummary>{
			ArchetypeSummary{ .name = "fire_pillar", .requestedQuota = 64u, .quantizedQuota = 64u, .lifeMax = 5.0f }
		}));

		BindingScheduler sched;
		const uint64_t kModel = (uint64_t(0x10u) << 20) | (uint64_t(1u) << 16) | 0u;
		const uint64_t kRight = (uint64_t(0x10u) << 20) | (uint64_t(2u) << 16) | 1u;
		const uint64_t kLeft = (uint64_t(0x10u) << 20) | (uint64_t(3u) << 16) | 2u;
		const uint64_t kArmor = (uint64_t(0x10u) << 20) | (uint64_t(4u) << 16) | 3u;

		for (auto [key, drain] : std::vector<std::pair<uint64_t, bool>>{
				{ kModel, false }, { kRight, true }, { kLeft, false }, { kArmor, true } }) {
			sched.UpsertDormant(DormantBinding{
				.bindingKey = key,
				.priority = Priority::NearbyProp,
				.preset = "fire_pillar",
				.hostKind = HostKind::WorldPosition,
				.targetHandle = 0x10u,
				.worldPos = { 10.0f, 0.0f, 0.0f },
				.activateDistance = 0.0f,
				.deactivateDistance = 0.0f,
				.drainOnDeactivate = drain });
		}

		const float origin[3] = { 0.0f, 0.0f, 0.0f };
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		sched.TickSpatialAndAdmission(origin, 8u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 4u);
		assert(kernel.ActiveOrDrainingCount() == 4u);

		// Reconcile keeping kRight only: kLeft (drain=false) evicted, kArmor (drain=true) draining, kModel (tagType=1) untouched.
		const std::unordered_set<uint64_t> desired{ kRight };
		sched.ReconcileEquipBindingsForActor(0x10u, desired, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 2u);
		assert(kernel.ActiveOrDrainingCount() == 3u); // kModel + kRight (Active) + kArmor (Draining)

		// RemoveByBindingKey on kRight (drain=true) transitions to Draining.
		sched.RemoveByBindingKey(kRight, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(sched.ActiveCount() == 1u);
		assert(kernel.ActiveOrDrainingCount() == 3u); // kModel (Active) + kArmor (Draining) + kRight (Draining)
	}

	void TestProjectileHazardExplosionParsingAndMatching()
	{
		const char* json = R"({
			"rules": [
				{ "id": "proj_launch", "kind": "Projectile", "phase": "launch", "preset": "trail_fx", "playerOnly": true, "modelPaths": ["fireball"] },
				{ "id": "proj_impact", "kind": "ProjectileImpact", "preset": "impact_fx", "burstCount": 16, "durationSeconds": 0.4 },
				{ "id": "hazard_wild", "kind": "Hazard", "preset": "hazard_fx" },
				{ "id": "exp_fire", "kind": "Explosion", "preset": "impact_fx", "editorIds": ["ExplosionFireball01"], "burstCount": 24 }
			]
		})";
		std::vector<BindingRule> rules;
		std::vector<std::string> warnings;
		ParseBindingsJson(json, "batch2.json", rules, warnings);
		assert(warnings.empty());
		assert(rules.size() == 4u);

		assert(rules[0].kind == BindingKind::Projectile && rules[0].projectilePhase == ProjectilePhase::Launch);
		assert(rules[0].priority == Priority::CombatOneShotPlayer);
		assert(MatchesProjectile(rules[0], ProjectilePhase::Launch, "meshes\\magic\\fireball01.nif", 0u, "", {}, true));
		assert(!MatchesProjectile(rules[0], ProjectilePhase::Launch, "meshes\\magic\\fireball01.nif", 0u, "", {}, false)); // playerOnly
		assert(!MatchesProjectile(rules[0], ProjectilePhase::Impact, "meshes\\magic\\fireball01.nif", 0u, "", {}, true));

		// Wildcard ProjectileImpact matches any projectile on Impact phase.
		assert(rules[1].kind == BindingKind::Projectile && rules[1].projectilePhase == ProjectilePhase::Impact);
		assert(MatchesProjectile(rules[1], ProjectilePhase::Impact, "meshes\\weapons\\ironarrow.nif", 0x1397Du, "arrowiron", {}, false));
		assert(!MatchesProjectile(rules[1], ProjectilePhase::Launch, "meshes\\weapons\\ironarrow.nif", 0x1397Du, "arrowiron", {}, false));

		// Wildcard Hazard defaults to ActiveMagic priority.
		assert(rules[2].kind == BindingKind::Hazard && rules[2].priority == Priority::ActiveMagic);
		assert(MatchesHazard(rules[2], "", 0x5555u, "firehazard", {}, false));

		// Filtered Explosion.
		assert(rules[3].kind == BindingKind::Explosion && rules[3].priority == Priority::CombatOneShotPlayer);
		assert(MatchesExplosion(rules[3], "", 0u, "explosionfireball01", {}, false));
		assert(!MatchesExplosion(rules[3], "", 0u, "explosionfrost01", {}, false));
	}
}

int main()
{
	TestJsonParsingAndPerRuleIsolation();
	TestAllFiveRuleMatchers();
	TestSpatialHysteresisAndPriorityPreemption();
	TestHotReloadStopAllAndClearLeavesNoOrphans();
	TestPerRuleAllowLargeQuota();
	TestEvictOnDeactivateAndReloadForLongLifePreset();
	TestSubmeshFilterWarningAndLocationActorValue();
	TestRemoveByKeyDrainAndEquipReconcile();
	TestProjectileHazardExplosionParsingAndMatching();
	std::printf("PHASE_C_BINDER_TESTS=PASS\n");
	return 0;
}
