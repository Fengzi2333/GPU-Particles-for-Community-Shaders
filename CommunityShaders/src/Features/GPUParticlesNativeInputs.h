#pragma once

#include "GPUParticlesContactPipeline.h" // existing SKSE scene revocation epoch
#include "GPUParticlesNativeInputsCore.h"

#include <RE/A/Actor.h>
#include <RE/M/Main.h>
#include <RE/B/bhkCharProxyController.h>
#include <RE/B/bhkCharRigidBodyController.h>
#include <RE/B/bhkWorld.h>
#include <RE/H/hkpCharacterProxy.h>
#include <RE/H/hkpRigidBody.h>
#include <RE/H/hkpShapePhantom.h>
#include <RE/RTTI.h>
#include <RE/S/ScriptEventSourceHolder.h>
#include <RE/T/TESHitEvent.h>
#include <RE/T/TESObjectCELL.h>
#include <RE/T/TESObjectREFR.h>
#include <RE/T/TESSpellCastEvent.h>
#include <RE/U/UI.h>
#include <REL/Module.h>
#include <REX/W32/KERNEL32.h>

#include <limits>
#include <string>
#include <vector>

namespace GPUParticlesNativeInputs
{
	struct ObservedEvent
	{
		std::string triggerText;
		uint32_t count = 1u;
		bool fromPlayer = false;
	};
	/** @brief A raw diagnostic reading. CommonLib does not attest the units of this virtual. */
	struct RawNativeVelocity { float x{}, y{}, z{}; };

	/** @brief Optional reader certified by the caller for its runtime and reference type.
	 * The reference is the update's already-resolved source, guarded by a local NiPointer.
	 * Only return absolute world units per simulation second; nullopt means unavailable.
	 */
	using WorldVelocityReader = std::optional<Velocity> (*)(RE::TESObjectREFR&) noexcept;

	class Inputs final :
		private RE::BSTEventSink<RE::TESHitEvent>,
		private RE::BSTEventSink<RE::TESSpellCastEvent>,
		private RE::BSTEventSink<SKSE::ModCallbackEvent>
	{
	public:
		/** @brief Process-lifetime adapter; never registered on a feature/emitter instance. */
		[[nodiscard]] static Inputs& Get() noexcept
		{
			static Inputs inputs;
			return inputs;
		}

		/** @brief Anchor the live game thread ID (safe to call from PostPostLoad or SKSE::AddTask). */
		void AnchorGameThread(uint32_t a_threadId) noexcept
		{
			if (a_threadId != 0u)
				gameThread.store(a_threadId, std::memory_order_release);
		}

		/** @brief Register event sinks once at SKSE DataLoaded and anchor to the live Main::Update game thread. */
		[[nodiscard]] bool Install()
		{
			if (installed.load(std::memory_order_acquire))
				return true;
			if (REL::Module::IsVR())
				return false;
			auto* holder = RE::ScriptEventSourceHolder::GetSingleton();
			if (!holder)
				return false;
			holder->AddEventSink<RE::TESHitEvent>(this);
			holder->AddEventSink<RE::TESSpellCastEvent>(this);
			if (auto* modSrc = SKSE::GetModCallbackEventSource()) {
				modSrc->AddEventSink(this);
			}
			installed.store(true, std::memory_order_release);
			if (auto* tasks = SKSE::GetTaskInterface()) {
				tasks->AddTask([]() {
					GPUParticlesNativeInputs::Inputs::Get().AnchorGameThread(REX::W32::GetCurrentThreadId());
				});
			}
			return true;
		}

		/** @brief Forward an observed BSAnimationGraphEvent tag for a reference handle into the bounded mailbox. */
		void SubmitAnimEvent(uint32_t a_rawHandle, std::string_view a_tag, bool a_isPlayer = false) noexcept
		{
			if (a_rawHandle == 0u || a_tag.empty())
				return;
			RecordObservedEvent("Anim:", a_tag, a_isPlayer);
			if (!installed.load(std::memory_order_acquire))
				return;
			const auto stamp = Capture();
			if (stamp.identity) {
				const detail::Notice notice{ detail::Notice::Kind::AnimEvent, a_rawHandle, 0u, HashTagLower(a_tag) };
				if (stamp.identity.scene == SceneEpoch())
					(void)mailbox.Submit(stamp, notice);
			}
		}

		void SetEventMonitorEnabled(bool a_enabled) noexcept { eventMonitorEnabled.store(a_enabled, std::memory_order_relaxed); }
		[[nodiscard]] bool EventMonitorEnabled() const noexcept { return eventMonitorEnabled.load(std::memory_order_relaxed); }
		void SetEventMonitorLogToFile(bool a_enabled) noexcept { eventMonitorLogToFile.store(a_enabled, std::memory_order_relaxed); }
		[[nodiscard]] bool EventMonitorLogToFile() const noexcept { return eventMonitorLogToFile.load(std::memory_order_relaxed); }
		void ClearObservedEvents()
		{
			std::lock_guard lock(eventMonitorMutex);
			observedEvents.clear();
		}
		[[nodiscard]] std::vector<ObservedEvent> SnapshotObservedEvents() const
		{
			std::lock_guard lock(eventMonitorMutex);
			return observedEvents;
		}

		[[nodiscard]] uint32_t GameThreadID() const noexcept { return gameThread.load(std::memory_order_acquire); }

		[[nodiscard]] bool IsCurrent(SourceTicket source) const noexcept
		{
			return source && source.scene == SceneEpoch() && mailbox.MatchesSerial(source.mailboxSerial);
		}

		/** @brief Revoke notices on reload, binding edits, pause, suspension or failed update. */
		void Invalidate() noexcept { mailbox.Invalidate(); }

		class Update final
		{
		public:
			Update(const Update&) = delete;
			Update& operator=(const Update&) = delete;

			/** @brief Match deferred collision receipts to the same source and update epoch. */
			[[nodiscard]] SourceTicket TicketFor(const RE::ObjectRefHandle& source) const noexcept
			{
				return source && Current() ? SourceTicket{ batch.stamp.identity.scene, batch.stamp.serial, source.native_handle() } : SourceTicket{};
			}

			/** @brief Add only to existing manual births. Pass the effective source's same engine handle (optional for global ModEvent). */
			[[nodiscard]] uint32_t ManualBursts(TriggerSpec trigger, const RE::ObjectRefHandle& source) const noexcept
			{
				if (!trigger || !Current()) return 0;
				if (trigger.kind != TriggerEvent::ModEvent && !source) return 0;
				const auto count = batch.Count(trigger, source ? source.native_handle() : 0u);
				// Never resolve a handle from a notification. Only verify the resolver's own handle when provided.
				return count != 0 && (!source || source.get()) && Current() ? count : 0;
			}

			[[nodiscard]] uint32_t ManualBursts(TriggerEvent trigger, const RE::ObjectRefHandle& source) const noexcept
			{
				return ManualBursts(TriggerSpec{ trigger, 0u }, source);
			}

			/** @brief Return the scaled, additive birth velocity. No provider, no motion contribution. */
			[[nodiscard]] Velocity InheritedVelocity(const RE::ObjectRefHandle& source, float scale) const noexcept
			{
				if (!reader || !source || !Current() || !owner.OnGameThread()) return {};
				const auto result = velocities.Inherited(source.native_handle(), scale, [&]() -> std::optional<Velocity> {
					if (auto ref = owner.LoadedSource(source)) return reader(*ref);
					return std::nullopt;
				});
				return Current() ? result : Velocity{};
			}

		private:
			friend class Inputs;
			Update(const Inputs& inputs, detail::Mailbox::Batch observations, WorldVelocityReader worldReader) noexcept :
				owner(inputs), batch(std::move(observations)), reader(worldReader) {}

			[[nodiscard]] bool Current() const noexcept
			{
				return owner.mailbox.IsCurrent(batch.stamp) && batch.stamp.identity.scene == Inputs::SceneEpoch();
			}

			const Inputs& owner;
			detail::Mailbox::Batch batch;
			WorldVelocityReader reader;
			mutable detail::VelocityCache velocities; // update-owner only, never accessed by the sinks
		};

		/** @brief Call once in the existing update; pass active=false if paused, suspended or nonadvancing.
		 * The first active update arms collection. By default velocity comes from the loaded Actor's
		 * native Havok controller, on the engine's game thread only. Explicit nullptr disables sampling.
		 */
		[[nodiscard]] Update BeginUpdate(Identity identity, bool active, bool collectEvents = true,
			WorldVelocityReader certifiedReader = &ReadActorWorldVelocityForLoadedSource) noexcept
		{
			if (active && !OnGameThread()) {
				static bool s_loggedMismatch = false;
				if (!s_loggedMismatch) {
					s_loggedMismatch = true;
					logger::error(
						"[GPU Particles] Native emitter inputs blocked: OnGameThread() is false (owner_tid={} current_tid={}); TriggerEvent and SourceVelocityScale will be disabled",
						GameThreadID(), REX::W32::GetCurrentThreadId());
				}
			}
			if (!active || identity.scene != SceneEpoch()) identity = {};
			return Update(*this, mailbox.BeginUpdate(identity, collectEvents && installed.load(std::memory_order_acquire)), certifiedReader);
		}

		/** @brief One direct, unscaled observation from a known Actor handle on the game thread.
		 * Use Update::InheritedVelocity for emission so all emitters share the source's one read.
		 */
		[[nodiscard]] std::optional<Velocity> ReadActorWorldVelocity(const RE::ObjectRefHandle& source) const noexcept
		{
			const auto scene = SceneEpoch();
			const auto ref = LoadedSource(source);
			if (!ref) return std::nullopt;
			const auto velocity = ReadActorWorldVelocityForLoadedSource(*ref);
			return scene == SceneEpoch() ? velocity : std::nullopt;
		}

		/** @brief Observe the real vanilla result for a known, loaded source on the DataLoaded thread.
		 * This is a diagnostic, not a world-velocity provider; no-write and nonfinite readings are absent.
		 */
		[[nodiscard]] std::optional<RawNativeVelocity> ReadRawNativeVelocity(const RE::ObjectRefHandle& source) const noexcept
		{
			const auto ref = LoadedSource(source);
			if (!ref) return std::nullopt;
			const auto invalid = (std::numeric_limits<float>::quiet_NaN)();
			RE::NiPoint3 velocity(invalid, invalid, invalid);
			ref->GetLinearVelocity(velocity);
			if (!detail::Finite({ velocity.x, velocity.y, velocity.z })) return std::nullopt;
			return RawNativeVelocity{ velocity.x, velocity.y, velocity.z };
		}

	private:
		Inputs() = default;

		[[nodiscard]] static uint64_t SceneEpoch() noexcept { return GPUParticlesContact::sceneEpoch.load(std::memory_order_acquire); }

		[[nodiscard]] bool OnGameThread() const noexcept
		{
			const auto owner = gameThread.load(std::memory_order_acquire);
			return owner != 0 && owner == REX::W32::GetCurrentThreadId();
		}

		[[nodiscard]] static bool Unpaused() noexcept
		{
			auto* ui = RE::UI::GetSingleton();
			return ui && !ui->GameIsPaused();
		}

		[[nodiscard]] RE::NiPointer<RE::TESObjectREFR> LoadedSource(const RE::ObjectRefHandle& source) const noexcept
		{
			if (!source || !OnGameThread() || !Unpaused()) return {};
			auto ref = source.get();
			const auto* cell = ref ? ref->GetParentCell() : nullptr;
			if (!cell || !cell->IsAttached() || ref->IsDeleted() || ref->IsDisabled() || !ref->Is3DLoaded()) return {};
			return ref;
		}

		[[nodiscard]] static std::optional<Velocity> ReadActorWorldVelocityForLoadedSource(RE::TESObjectREFR& ref) noexcept
		{
			const auto* actor = ref.As<RE::Actor>();
			const auto* controller = actor ? actor->GetCharController() : nullptr;
			const auto* cell = controller ? ref.GetParentCell() : nullptr;
			auto* world = cell ? cell->GetbhkWorld() : nullptr;
			if (!world || controller->GetHavokWorld() != world) return std::nullopt;
			const auto* havokWorld = world->GetWorld1();
			if (!havokWorld) return std::nullopt;

			// Use the original controller's Havok world motion. CommonLib exposes no body
			// for the Bethesda proxy GetLinearVelocityImpl override, so do not assume that
			// wrapper (or TESObjectREFR's NiPoint3 virtual) returns unconverted units.
			const RE::hkVector4* nativeVelocity = nullptr;
			if (const auto* proxyController = skyrim_cast<const RE::bhkCharProxyController*>(controller)) {
				const auto* proxy = proxyController->GetCharacterProxy();
				if (proxy && proxy->shapePhantom && proxy->shapePhantom->world == havokWorld)
					nativeVelocity = &proxy->velocity;
			} else if (skyrim_cast<const RE::bhkCharRigidBodyController*>(controller)) {
				const auto* body = controller->GetRigidBody();
				if (body && body->world == havokWorld) nativeVelocity = &body->motion.linearVelocity;
			}
			if (!nativeVelocity) return std::nullopt;

			float xyz[4];
			_mm_storeu_ps(xyz, nativeVelocity->quad);
			// Inverse of NativeContact's world -> Havok ray transform, also used for
			// Havok world-space centers of mass in ActorUtils. The W lane is not motion.
			return detail::HavokWorldVelocity(xyz[0], xyz[1], xyz[2], RE::bhkWorld::GetWorldScale(), RE::bhkWorld::GetWorldScaleInverse());
		}

		[[nodiscard]] static detail::SourceKey EventKey(RE::TESObjectREFR* ref) noexcept
		{
			// The event's NiPointer owns the endpoint during this call. Never retain it or
			// manufacture handles for unrelated references without an existing engine handle.
			return ref && ref->IsHandleValid() ? ref->GetHandle().native_handle() : 0;
		}

		[[nodiscard]] detail::Stamp Capture() const noexcept
		{
			const auto stamp = mailbox.Capture();
			return stamp.identity && stamp.identity.scene == SceneEpoch() && Unpaused() ? stamp : detail::Stamp{};
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* event, RE::BSTEventSource<RE::TESHitEvent>*) noexcept override
		{
			if (event) {
				const auto stamp = Capture();
				if (stamp.identity) {
					const detail::Notice notice{ detail::Notice::Kind::Hit, EventKey(event->cause.get()), EventKey(event->target.get()) };
					if (stamp.identity.scene == SceneEpoch()) (void)mailbox.Submit(stamp, notice);
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESSpellCastEvent* event, RE::BSTEventSource<RE::TESSpellCastEvent>*) noexcept override
		{
			if (event) {
				const auto stamp = Capture();
				if (stamp.identity) {
					const detail::Notice notice{ detail::Notice::Kind::SpellCast, EventKey(event->object.get()), 0 };
					if (stamp.identity.scene == SceneEpoch()) (void)mailbox.Submit(stamp, notice);
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* event, RE::BSTEventSource<SKSE::ModCallbackEvent>*) noexcept override
		{
			if (event && event->eventName.c_str() && event->eventName.c_str()[0] != '\0') {
				// Third-party SKSE plugins can dispatch ModCallbackEvent with a non-form/uninitialized sender pointer; never dereference event->sender.
				RecordObservedEvent("Mod:", event->eventName.c_str(), false);
				const auto stamp = Capture();
				if (stamp.identity) {
					const detail::Notice notice{ detail::Notice::Kind::ModEvent, 0u, 0u, HashTagLower(event->eventName.c_str()) };
					if (stamp.identity.scene == SceneEpoch()) (void)mailbox.Submit(stamp, notice);
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		void RecordObservedEvent(std::string_view a_prefix, std::string_view a_tag, bool a_fromPlayer) noexcept
		{
			if (!eventMonitorEnabled.load(std::memory_order_relaxed) || a_tag.empty())
				return;
			try {
				std::string text;
				text.reserve(a_prefix.size() + a_tag.size());
				text.append(a_prefix);
				text.append(a_tag);
				const uint64_t newHash = HashTagLower(text);
				{
					std::lock_guard lock(eventMonitorMutex);
					for (size_t i = 0; i < observedEvents.size(); ++i) {
						if (HashTagLower(observedEvents[i].triggerText) == newHash) {
							ObservedEvent item = std::move(observedEvents[i]);
							++item.count;
							item.fromPlayer = item.fromPlayer || a_fromPlayer;
							observedEvents.erase(observedEvents.begin() + static_cast<ptrdiff_t>(i));
							observedEvents.insert(observedEvents.begin(), std::move(item));
							goto maybe_log;
						}
					}
					if (observedEvents.size() >= 64u)
						observedEvents.pop_back();
					observedEvents.insert(observedEvents.begin(), ObservedEvent{ text, 1u, a_fromPlayer });
				}
			maybe_log:
				if (eventMonitorLogToFile.load(std::memory_order_relaxed))
					logger::info("[GPU Particles][EventMonitor] {} (player={})", text, a_fromPlayer);
			} catch (...) {
			}
		}

		std::atomic<bool> installed{ false };
		std::atomic<uint32_t> gameThread{ 0 };
		detail::Mailbox mailbox;
		std::atomic<bool> eventMonitorEnabled{ false };
		std::atomic<bool> eventMonitorLogToFile{ false };
		mutable std::mutex eventMonitorMutex;
		std::vector<ObservedEvent> observedEvents;
	};
}
