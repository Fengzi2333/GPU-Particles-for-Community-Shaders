#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace GPUParticlesNativeInputs
{
	enum class TriggerEvent : uint8_t { None, SpellCast, HitDealt, HitReceived };

	/** @brief Missing text is None; invalid explicit text is distinguishable from None. */
	[[nodiscard]] inline std::optional<TriggerEvent> ParseTriggerEvent(const char* text) noexcept
	{
		if (!text) return TriggerEvent::None;
		std::string_view value(text);
		constexpr std::string_view whitespace = " \t\r\n\f\v";
		const auto first = value.find_first_not_of(whitespace);
		if (first == std::string_view::npos) return std::nullopt;
		value = value.substr(first, value.find_last_not_of(whitespace) - first + 1);
		const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
		const auto equal = [&](std::string_view expected) {
			return std::equal(value.begin(), value.end(), expected.begin(), expected.end(),
				[&](char actual, char wanted) { return lower(actual) == wanted; });
		};
		if (equal("none")) return TriggerEvent::None;
		if (equal("spellcast")) return TriggerEvent::SpellCast;
		if (equal("hitdealt")) return TriggerEvent::HitDealt;
		if (equal("hitreceived")) return TriggerEvent::HitReceived;
		return std::nullopt;
	}

	/** @brief Per-birth additive velocity in absolute world units per simulation second. */
	struct Velocity
	{
		float x{}, y{}, z{};
		bool operator==(const Velocity&) const = default;
	};

	/** @brief Matches the update owner's definition generation and the existing scene identity. */
	struct Identity
	{
		uint64_t configuration{}, scene{};
		uint32_t cell{}, worldspace{};
		explicit operator bool() const noexcept { return scene != 0 && cell != 0; }
		bool operator==(const Identity&) const = default;
	};

	/** @brief Value-only provenance that can travel with a pending contact batch. */
	struct SourceTicket
	{
		uint64_t scene{}, mailboxSerial{};
		uint32_t handle{};
		explicit operator bool() const noexcept { return handle != 0; }
		bool operator==(const SourceTicket&) const = default;
	};

	namespace detail
	{
		using SourceKey = uint32_t; // canonical native ObjectRefHandle, never a FormID

		struct Stamp
		{
			Identity identity;
			uint64_t serial{};
			bool operator==(const Stamp&) const = default;
		};

		struct Notice
		{
			enum class Kind : uint8_t { SpellCast, Hit };
			Kind kind{};
			SourceKey cause{}, target{};

			[[nodiscard]] SourceKey Key(TriggerEvent trigger) const noexcept
			{
				switch (trigger) {
				case TriggerEvent::SpellCast: return kind == Kind::SpellCast ? cause : 0;
				case TriggerEvent::HitDealt: return kind == Kind::Hit ? cause : 0;
				case TriggerEvent::HitReceived: return kind == Kind::Hit ? target : 0;
				default: return 0;
				}
			}
		};

		/** @brief Bounded transport for native notices, not an event source or a reference registry. */
		class Mailbox
		{
		public:
			static constexpr size_t Capacity = 128;
			struct Batch
			{
				Stamp stamp{};
				std::array<Notice, Capacity> notices{};
				size_t size{};

				[[nodiscard]] uint32_t Count(TriggerEvent trigger, SourceKey source) const noexcept
				{
					if (trigger == TriggerEvent::None || source == 0) return 0;
					uint32_t count = 0;
					for (size_t index = 0; index < size; ++index) count += notices[index].Key(trigger) == source;
					return count;
				}
			};

			[[nodiscard]] Stamp Capture() const noexcept
			{
				std::lock_guard lock(mutex);
				return listening ? stamp : Stamp{};
			}

			[[nodiscard]] bool Submit(Stamp captured, Notice notice) noexcept
			{
				if (!captured.identity || (notice.cause == 0 && notice.target == 0)) return false;
				std::lock_guard lock(mutex);
				if (!listening || captured != stamp || size == Capacity) return false;
				notices[size++] = notice; // bounded, drop newest; never block on the consumer doing engine work
				return true;
			}

			[[nodiscard]] Batch BeginUpdate(Identity identity, bool listen) noexcept
			{
				std::lock_guard lock(mutex);
				if (!identity) identity = {};
				listen = listen && bool(identity);
				if (identity != stamp.identity || listening != listen) ResetLocked(identity, listen);
				Batch result;
				result.stamp = stamp;
				result.size = std::exchange(size, 0);
				std::copy_n(notices.begin(), result.size, result.notices.begin());
				return result;
			}

			void Invalidate() noexcept
			{
				std::lock_guard lock(mutex);
				if (stamp.identity) ResetLocked({}, false);
			}

			[[nodiscard]] bool IsCurrent(Stamp candidate) const noexcept
			{
				return candidate.identity && MatchesSerial(candidate.serial);
			}
			[[nodiscard]] bool MatchesSerial(uint64_t candidate) const noexcept
			{
				return candidate == serial.load(std::memory_order_acquire);
			}

		private:
			void ResetLocked(Identity identity, bool listen) noexcept
			{
				stamp = { identity, serial.fetch_add(1, std::memory_order_acq_rel) + 1 };
				listening = listen;
				size = 0;
			}

			mutable std::mutex mutex;
			std::atomic<uint64_t> serial{ 0 };
			Stamp stamp{};
			std::array<Notice, Capacity> notices{};
			size_t size{};
			bool listening{};
		};

		[[nodiscard]] inline bool Finite(Velocity value) noexcept
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		/** @brief Convert a native Havok world-space vector from physics length/second to game length/second. */
		[[nodiscard]] inline std::optional<Velocity> HavokWorldVelocity(float x, float y, float z,
			float worldToHavok, float havokToWorld) noexcept
		{
			// Same world axes and simulation time: only the length unit changes. Refuse a
			// missing or inconsistent scale pair rather than assuming a hard-coded ratio.
			if (!std::isfinite(worldToHavok) || !std::isfinite(havokToWorld) || worldToHavok <= 0.0f ||
				worldToHavok > 1.0f || havokToWorld <= 0.0f ||
				std::abs(double(worldToHavok) * double(havokToWorld) - 1.0) > 1e-3) return std::nullopt;
			const Velocity converted{ x * havokToWorld, y * havokToWorld, z * havokToWorld };
			return Finite(converted) ? std::optional<Velocity>{ converted } : std::nullopt;
		}

		/** @brief Once per known source per update; an absent/invalid observation is cached as zero. */
		class VelocityCache
		{
		public:
			template <class ReadWorldVelocity>
			[[nodiscard]] Velocity Inherited(SourceKey source, float scale, ReadWorldVelocity&& read) noexcept
			{
				if (source == 0 || scale == 0.0f || !std::isfinite(scale)) return {};
				try {
					const auto [found, added] = values.try_emplace(source);
					if (added) {
						const std::optional<Velocity> sample = read();
						if (sample && Finite(*sample)) found->second = *sample;
					}
					const auto value = found->second;
					const Velocity result{ value.x * scale, value.y * scale, value.z * scale };
					return Finite(result) ? result : Velocity{};
				} catch (...) { return {}; }
			}

		private:
			std::unordered_map<SourceKey, Velocity> values;
		};
	}

	/** @brief Bounded per-contact-emitter requests, committed only by their own publication receipt. */
	class ContactBursts
	{
	public:
		void Observe(SourceTicket source, uint32_t bursts) noexcept
		{
			if (source != owner) {
				owner = source;
				pending = 0;
			}
			if (owner) pending += std::min(static_cast<uint32_t>(detail::Mailbox::Capacity) - pending, bursts);
		}

		[[nodiscard]] uint32_t Count() const noexcept { return pending; }

		void Published(SourceTicket source, uint32_t bursts) noexcept
		{
			if (source == owner) pending -= std::min(pending, bursts);
		}

	private:
		SourceTicket owner;
		uint32_t pending{};
	};
}
