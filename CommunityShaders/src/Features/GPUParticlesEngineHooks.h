#pragma once

// Batch 2 Engine Event & VTable Hook Adapter Layer (GPUParticlesEngineHooks.h)
//
// Isolates all cross-version engine event sinks and virtual-function hooks from
// BinderCore and RuntimeKernel:
//   - Standard event sink (zero RelocationID): RE::TESMagicEffectApplyEvent
//   - Per-hook isolated vtable hooks (independent try/catch degradation):
//       * RE::Explosion::Initialize       (SE/AE 0xA2, VR 0xA3)
//       * RE::Hazard::Initialize          (SE/AE 0xA2, VR 0xA3)
//       * RE::*Projectile::Handle3DLoaded (SE/AE 0xC0, VR 0xC1)
//       * RE::*Projectile::AddImpact      (SE/AE 0xBD, VR 0xBE)
//     across Arrow, Missile, Flame, Cone, Beam, and Grenade projectile vtables.
//
// Hooks never cache NiPointer / RE::TESObjectREFR* across frames and never touch
// D3D/RuntimeKernel directly: they immediately extract raw ObjectRefHandle / FormID
// / NiPoint3 POD values and enqueue into GPUParticles pending event queues.

namespace GPUParticlesEngineHooks
{
	class GPUParticlesMagicEffectApplySink final : public RE::BSTEventSink<RE::TESMagicEffectApplyEvent>
	{
	public:
		static void Register()
		{
			static GPUParticlesMagicEffectApplySink singleton;
			static bool registered = false;
			if (registered)
				return;
			if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
				holder->AddEventSink(&singleton);
				registered = true;
				logger::info("[GPU Particles][Hooks] Registered TESMagicEffectApplyEvent sink");
			} else {
				logger::warn("[GPU Particles][Hooks] ScriptEventSourceHolder unavailable; TESMagicEffectApplyEvent sink degraded");
			}
		}

		RE::BSEventNotifyControl ProcessEvent(
			const RE::TESMagicEffectApplyEvent* a_event,
			RE::BSTEventSource<RE::TESMagicEffectApplyEvent>*) override
		{
			if (a_event && a_event->target && a_event->magicEffect != 0u) {
				const uint32_t targetHandle = GPUParticlesControlPlane::RefToRawHandle(a_event->target.get());
				if (targetHandle != 0u) {
					globals::features::gpuParticles.EnqueueBinderMagicEffectApply(targetHandle, a_event->magicEffect);
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	namespace detail
	{
		inline bool IsPlayerActorRef(const RE::TESObjectREFR* a_ref) noexcept
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			return player && a_ref == static_cast<const RE::TESObjectREFR*>(player);
		}

		template <typename HookT>
		bool TryInstallVFuncHook(REL::VariantID a_vtableId, std::size_t a_slot, const char* a_label)
		{
			try {
				REL::Relocation<std::uintptr_t> vtbl{ a_vtableId };
				if (vtbl.address() == 0u) {
					logger::warn("[GPU Particles][Hooks] '{}' vtable address is null; feature degraded", a_label);
					return false;
				}
				HookT::func = vtbl.write_vfunc(a_slot, &HookT::thunk);
				return true;
			} catch (const std::exception& e) {
				logger::warn("[GPU Particles][Hooks] Failed to install '{}' (slot 0x{:X}): {}; degraded", a_label, a_slot, e.what());
				return false;
			} catch (...) {
				logger::warn("[GPU Particles][Hooks] Failed to install '{}' (slot 0x{:X}): unknown error; degraded", a_label, a_slot);
				return false;
			}
		}

		struct ExplosionInitHook
		{
			static void thunk(RE::Explosion* a_this)
			{
				func(a_this);
				if (!a_this)
					return;
				auto* base = a_this->GetBaseObject();
				const RE::FormID baseId = base ? base->GetFormID() : 0u;
				if (baseId == 0u)
					return;
				const auto owner = a_this->GetExplosionRuntimeData().actorOwner.get();
				const bool isPlayer = IsPlayerActorRef(owner.get());
				globals::features::gpuParticles.EnqueueBinderExplosion(baseId, a_this->GetPosition(), isPlayer);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct HazardInitHook
		{
			static void thunk(RE::Hazard* a_this)
			{
				func(a_this);
				if (!a_this)
					return;
				const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(a_this);
				if (rawHandle == 0u)
					return;
				const auto& rt = a_this->GetHazardRuntimeData();
				const RE::TESForm* baseForm = rt.hazard ? static_cast<const RE::TESForm*>(rt.hazard) : a_this->GetBaseObject();
				const RE::FormID baseId = baseForm ? baseForm->GetFormID() : 0u;
				if (baseId == 0u)
					return;
				const auto owner = rt.ownerActor.get();
				const bool isPlayer = IsPlayerActorRef(owner.get());
				globals::features::gpuParticles.EnqueueBinderHazard(rawHandle, baseId, a_this->GetPosition(), isPlayer);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		template <int Tag>
		struct ProjectileHandle3DLoadedHook
		{
			static void thunk(RE::Projectile* a_this)
			{
				func(a_this);
				if (!a_this)
					return;
				const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(a_this);
				if (rawHandle == 0u)
					return;
				auto* base = a_this->GetProjectileBase();
				const RE::FormID baseId = base ? base->GetFormID() : 0u;
				const auto shooter = a_this->GetProjectileRuntimeData().shooter.get();
				const bool isPlayer = IsPlayerActorRef(shooter.get());
				globals::features::gpuParticles.EnqueueBinderProjectileLaunch(rawHandle, baseId, a_this->GetPosition(), isPlayer);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		template <int Tag>
		struct ProjectileAddImpactHook
		{
			static void thunk(
				RE::Projectile* a_this,
				RE::TESObjectREFR* a_ref,
				const RE::NiPoint3& a_targetLoc,
				const RE::NiPoint3& a_velocity,
				RE::hkpCollidable* a_collidable,
				std::int32_t a_arg6,
				std::uint32_t a_arg7)
			{
				func(a_this, a_ref, a_targetLoc, a_velocity, a_collidable, a_arg6, a_arg7);
				if (!a_this)
					return;
				const uint32_t rawHandle = GPUParticlesControlPlane::RefToRawHandle(a_this);
				auto* base = a_this->GetProjectileBase();
				const RE::FormID baseId = base ? base->GetFormID() : 0u;
				const auto shooter = a_this->GetProjectileRuntimeData().shooter.get();
				const bool isPlayer = IsPlayerActorRef(shooter.get());
				globals::features::gpuParticles.EnqueueBinderProjectileImpact(rawHandle, baseId, a_targetLoc, isPlayer);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	inline void RegisterEventSinks()
	{
		GPUParticlesMagicEffectApplySink::Register();
	}

	inline void InstallHooks()
	{
		static bool installed = false;
		if (installed)
			return;
		installed = true;

		const bool isVR = REL::Module::IsVR();
		const std::size_t explosionInitSlot = isVR ? 0xA3u : 0xA2u;
		const std::size_t hazardInitSlot = isVR ? 0xA3u : 0xA2u;
		const std::size_t projLoadedSlot = isVR ? 0xC1u : 0xC0u;
		const std::size_t projImpactSlot = isVR ? 0xBEu : 0xBDu;

		uint32_t okCount = 0u;
		okCount += detail::TryInstallVFuncHook<detail::ExplosionInitHook>(RE::VTABLE_Explosion[0], explosionInitSlot, "Explosion::Initialize") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::HazardInitHook>(RE::VTABLE_Hazard[0], hazardInitSlot, "Hazard::Initialize") ? 1u : 0u;

		okCount += detail::TryInstallVFuncHook<detail::ProjectileHandle3DLoadedHook<0>>(RE::VTABLE_ArrowProjectile[0], projLoadedSlot, "ArrowProjectile::Handle3DLoaded") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileHandle3DLoadedHook<1>>(RE::VTABLE_MissileProjectile[0], projLoadedSlot, "MissileProjectile::Handle3DLoaded") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileHandle3DLoadedHook<2>>(RE::VTABLE_FlameProjectile[0], projLoadedSlot, "FlameProjectile::Handle3DLoaded") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileHandle3DLoadedHook<3>>(RE::VTABLE_ConeProjectile[0], projLoadedSlot, "ConeProjectile::Handle3DLoaded") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileHandle3DLoadedHook<4>>(RE::VTABLE_BeamProjectile[0], projLoadedSlot, "BeamProjectile::Handle3DLoaded") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileHandle3DLoadedHook<5>>(RE::VTABLE_GrenadeProjectile[0], projLoadedSlot, "GrenadeProjectile::Handle3DLoaded") ? 1u : 0u;

		okCount += detail::TryInstallVFuncHook<detail::ProjectileAddImpactHook<0>>(RE::VTABLE_ArrowProjectile[0], projImpactSlot, "ArrowProjectile::AddImpact") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileAddImpactHook<1>>(RE::VTABLE_MissileProjectile[0], projImpactSlot, "MissileProjectile::AddImpact") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileAddImpactHook<2>>(RE::VTABLE_FlameProjectile[0], projImpactSlot, "FlameProjectile::AddImpact") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileAddImpactHook<3>>(RE::VTABLE_ConeProjectile[0], projImpactSlot, "ConeProjectile::AddImpact") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileAddImpactHook<4>>(RE::VTABLE_BeamProjectile[0], projImpactSlot, "BeamProjectile::AddImpact") ? 1u : 0u;
		okCount += detail::TryInstallVFuncHook<detail::ProjectileAddImpactHook<5>>(RE::VTABLE_GrenadeProjectile[0], projImpactSlot, "GrenadeProjectile::AddImpact") ? 1u : 0u;

		logger::info("[GPU Particles][Hooks] Installed {}/14 Batch 2 engine vtable hooks", okCount);
	}
}
