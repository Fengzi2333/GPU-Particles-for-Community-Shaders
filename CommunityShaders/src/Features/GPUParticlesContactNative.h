#pragma once

#include "GPUParticlesContactPipeline.h"

#include <RE/B/bhkPickData.h>
#include <RE/B/bhkWorld.h>
#include <RE/H/hkpCollidable.h>
#include <RE/P/PlayerCharacter.h>
#include <RE/T/TES.h>
#include <RE/T/TESHavokUtilities.h>
#include <RE/T/TESObjectCELL.h>
#include <RE/T/TESObjectSTAT.h>
#include <RE/T/TESWorldSpace.h>
#include <RE/U/UI.h>

#include <chrono>
#include <cmath>
#include <memory>

namespace GPUParticlesContact
{
	inline Vec3 ToContact(float3 value) noexcept { return { value.x, value.y, value.z }; }

	// Only copy form identities; physics objects are never retained between calls or threads.
	inline Scene CurrentScene() noexcept
	{
		const auto* player = RE::PlayerCharacter::GetSingleton();
		auto* cell = player ? player->GetParentCell() : nullptr;
		if (!cell || !cell->IsAttached()) return {};
		const auto* space = player->GetWorldspace();
		return { sceneEpoch.load(std::memory_order_acquire), cell->GetFormID(), space ? space->GetFormID() : 0u };
	}

	inline bool NativeContactSupported() noexcept { return !REL::Module::IsVR(); }

	// Synchronous engine query on the same SKSE game task path as the existing game asset loader.
	// No shape storage, broadphase traversal, external lock or off-world pointer is borrowed.
	inline Query PickStatic(RE::TES& tes, const Scene& scene, float scale, Vec3 from, Vec3 to, uint32_t& rays) noexcept
	{
		if (scene.worldspace != 0u) {
			// A nonloaded end is not evidence of empty space. Verify both ends on the game task.
			const auto* start = tes.GetCell(RE::NiPoint3(from.x, from.y, from.z));
			const auto* end = tes.GetCell(RE::NiPoint3(to.x, to.y, to.z));
			if (!start || !end || !start->IsAttached() || !end->IsAttached()) return {};
		}
		const auto convert = [scale](Vec3 v) { return RE::hkVector4(v.x * scale, v.y * scale, v.z * scale, 0.0f); };
		RE::bhkPickData pick{};
		pick.rayOutput.Reset();
		pick.rayInput.from = convert(from);
		pick.rayInput.to = convert(to);
		++rays;
		tes.Pick(pick);
		const auto* hit = pick.rayOutput.rootCollidable;
		if (!hit) return { pick.pickFailed ? QueryKind::Unknown : QueryKind::Miss, 0.0f, {} };
		switch (hit->GetCollisionLayer()) {
		case RE::COL_LAYER::kStatic: {
			auto* ref = RE::TESHavokUtilities::FindCollidableRef(*hit);
			auto* base = ref && !ref->IsDisabled() && !ref->IsDeleted() ? ref->GetObjectReference() : nullptr;
			const auto* stat = base ? base->As<RE::TESObjectSTAT>() : nullptr;
			if (!stat || (stat->GetFormFlags() & RE::TESObjectSTAT::RecordFlags::kIsMarker) != 0) return {};
			break;
		}
		case RE::COL_LAYER::kTerrain:
		case RE::COL_LAYER::kGround:
			break;
		default:
			// The first native hit obscures any surface behind it; not a proved miss.
			return {};
		}
		alignas(16) float normal[4];
		_mm_store_ps(normal, pick.rayOutput.normal.quad);
		return { QueryKind::Hit, pick.rayOutput.hitFraction, { normal[0], normal[1], normal[2] } };
	}

	inline void RunGameContact(const std::shared_ptr<Work>& work) noexcept
	{
		struct Receipt { Work& work; ~Receipt() { work.complete.store(true, std::memory_order_release); } } receipt{ *work };
		const auto scene = work->ticket.scene;
		if (!NativeContactSupported() || work->cancelled.load(std::memory_order_acquire) || !scene || !(scene == CurrentScene()) ||
			!RE::UI::GetSingleton() || RE::UI::GetSingleton()->GameIsPaused()) return;
		auto* tes = RE::TES::GetSingleton();
		const auto* player = RE::PlayerCharacter::GetSingleton();
		const auto* cell = player ? player->GetParentCell() : nullptr;
		if (!tes || !cell || !cell->GetbhkWorld()) return;
		const float scale = RE::bhkWorld::GetWorldScale();
		if (!std::isfinite(scale) || scale <= 0.0f || scale > 1.0f) return;
		// Full-query performance candidate: the clock measures the completed task,
		// never decides which live trajectories are allowed to reach the engine.
		const auto start = std::chrono::steady_clock::now();
		const bool finished = RunRows(*work, [&] {
			return !work->cancelled.load(std::memory_order_relaxed) && scene.epoch == sceneEpoch.load(std::memory_order_acquire);
		}, [&](Vec3 from, Vec3 to, uint32_t& rays) {
			return PickStatic(*tes, scene, scale, from, to, rays);
		});
		work->counts.cpuMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		work->usable = finished && scene == CurrentScene() && !work->cancelled.load(std::memory_order_acquire);
	}
}
