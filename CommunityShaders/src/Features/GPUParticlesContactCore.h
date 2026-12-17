#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace GPUParticlesContact
{
	inline constexpr float kSurfaceOffset = 0.03125f;  // World units, not a fraction of the segment.

	enum class Mode : uint32_t { Off, Bounce, Kill };
	enum class Backend : uint32_t { NativePick = 0, Depth = 1 };
	struct Config
	{
		Mode mode = Mode::Off;
		float restitution = 0.5f;
		float tangentialDamping = 0.0f;
		Backend backend = Backend::NativePick;
		float thickness = 48.0f;

		[[nodiscard]] constexpr bool IsNativePick() const noexcept { return mode != Mode::Off && backend == Backend::NativePick; }
		[[nodiscard]] constexpr bool IsDepth() const noexcept { return mode != Mode::Off && backend == Backend::Depth; }
	};

	struct Vec3
	{
		float x{}, y{}, z{};
	};

	struct Forces
	{
		Vec3 gravity{};
		float drag = 0.0f;
		float axialAccel = 0.0f;
		float turbulenceStrength = 0.0f;
		float turbulenceFreq = 0.02f;
		Vec3 worldWind{};
		float windScale = 0.0f;
		float airDrag = 0.0f;
		Vec3 hostFollowDelta{};
		float hostFollowWeight = 0.0f;
		float hostFollowFalloff = 0.0f;
	};

	struct Particle
	{
		Vec3 position;
		float life{};
		Vec3 velocity;
		float maxLife{};
		float size{};
		Vec3 color;
		uint32_t emitterIndex{};
		Vec3 padding;
	};

	struct Row
	{
		Particle particle;
		Vec3 birthVelocity;
		uint32_t birthSeed{};
		float birthAgeOffset{};
		uint32_t birth{};
		uint32_t reserved[2]{};
	};

	static_assert(sizeof(Vec3) == 12 && offsetof(Vec3, x) == 0 && offsetof(Vec3, y) == 4 && offsetof(Vec3, z) == 8);
	static_assert(std::is_standard_layout_v<Particle> && std::is_trivially_copyable_v<Particle>);
	static_assert(sizeof(Particle) == 64 && offsetof(Particle, position) == 0 && offsetof(Particle, life) == 12 &&
		offsetof(Particle, velocity) == 16 && offsetof(Particle, maxLife) == 28 && offsetof(Particle, size) == 32 &&
		offsetof(Particle, color) == 36 && offsetof(Particle, emitterIndex) == 48 && offsetof(Particle, padding) == 52);
	static_assert(std::is_standard_layout_v<Row> && std::is_trivially_copyable_v<Row>);
	static_assert(sizeof(Row) == 96 && offsetof(Row, particle) == 0 && offsetof(Row, birthVelocity) == 64 &&
		offsetof(Row, birthSeed) == 76 && offsetof(Row, birthAgeOffset) == 80 && offsetof(Row, birth) == 84 &&
		offsetof(Row, reserved) == 88);

	enum class Shape : uint32_t { Sphere, Box, Cone, Cylinder, PointCloud };
	struct BirthInput
	{
		Vec3 previousOrigin, origin, direction, halfExtents;
		Shape shape = Shape::Sphere;
		uint32_t shapeMode = 1;
		float radius{}, height{};
		Vec3 scale{ 1, 1, 1 };
		float jitter{}, surfaceBias{}, spread{}, speedMin{}, speedMax{}, lifeMin = 1, lifeMax = 1;
		std::span<const Vec3> points;
		Vec3 inheritedVelocity{}; // Already scaled; world units per simulation second, birth only.
		bool sizeJitter = true;
		float sizeJitterRange = 0.25f;
		std::array<float, 4> shapeOrientation{ 0.0f, 0.0f, 0.0f, 0.0f };
		uint32_t velocityMode = 0u;
		float hostFollowWeight = 0.0f;
	};

	enum class QueryKind { Unknown, Miss, Hit };
	struct Query
	{
		QueryKind kind = QueryKind::Unknown;
		float fraction{};
		Vec3 normal{};  // Outward world-space normal; need not be unit length.
	};
	enum class StepResult { Dead, Miss, Unknown, Bounce, Kill, NoMotion };

	namespace detail
	{
		[[nodiscard]] inline bool Finite(Vec3 value) noexcept
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		[[nodiscard]] inline bool Finite(const Particle& value) noexcept
		{
			return Finite(value.position) && std::isfinite(value.life) && Finite(value.velocity) && std::isfinite(value.maxLife) &&
			       std::isfinite(value.size) && Finite(value.color) && Finite(value.padding);
		}

		[[nodiscard]] constexpr bool UnitInterval(double value) noexcept { return value >= 0.0 && value <= 1.0; }
		[[nodiscard]] constexpr bool IsSpace(char c) noexcept { return c == ' ' || (c >= '\t' && c <= '\r'); }

		[[nodiscard]] inline std::string_view Trim(std::string_view text) noexcept
		{
			while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
			while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
			return text;
		}

		[[nodiscard]] inline bool EqualAscii(std::string_view text, std::string_view lower) noexcept
		{
			if (text.size() != lower.size()) return false;
			for (size_t i = 0; i < text.size(); ++i) {
				const char c = text[i];
				if ((c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) != lower[i]) return false;
			}
			return true;
		}

		inline bool ReadFactor(const char* token, float& field) noexcept
		{
			if (!token) return true;
			auto text = Trim(token);
			if (!text.empty() && text.front() == '+') {
				text.remove_prefix(1);
				if (!text.empty() && text.front() == '-') return false;
			}
			if (text.empty()) return false;
			// Check before narrowing so a value just above 1 cannot round into the float range.
			double value = 0;
			const auto end = text.data() + text.size();
			const auto [ptr, error] = std::from_chars(text.data(), end, value);
			if (error != std::errc{} || ptr != end || !UnitInterval(value)) return false;
			field = static_cast<float>(value);
			return true;
		}

		[[nodiscard]] inline bool ReadPositiveBounded(const char* raw, float& field, float maxVal) noexcept
		{
			if (!raw) return true;
			auto text = Trim(raw);
			if (!text.empty() && text.front() == '+') {
				text.remove_prefix(1);
				if (!text.empty() && text.front() == '-') return false;
			}
			if (text.empty()) return false;
			double value = 0;
			const auto end = text.data() + text.size();
			const auto [ptr, error] = std::from_chars(text.data(), end, value);
			if (error != std::errc{} || ptr != end || !std::isfinite(value) || value <= 0.0 || value > static_cast<double>(maxVal)) return false;
			field = static_cast<float>(value);
			return true;
		}

		[[nodiscard]] constexpr Vec3 Add(Vec3 a, Vec3 b) noexcept { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
		[[nodiscard]] constexpr Vec3 Scale(Vec3 a, float factor) noexcept { return { a.x * factor, a.y * factor, a.z * factor }; }
		[[nodiscard]] constexpr Vec3 Multiply(Vec3 a, Vec3 b) noexcept { return { a.x * b.x, a.y * b.y, a.z * b.z }; }
		[[nodiscard]] constexpr Vec3 Cross(Vec3 a, Vec3 b) noexcept { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		[[nodiscard]] constexpr double Dot(Vec3 a, Vec3 b) noexcept
		{
			return static_cast<double>(a.x) * b.x + static_cast<double>(a.y) * b.y + static_cast<double>(a.z) * b.z;
		}

		[[nodiscard]] inline Vec3 Normalize(Vec3 value, double minLengthSquared = 0.0) noexcept
		{
			const double lengthSquared = Dot(value, value);
			if (lengthSquared <= minLengthSquared) return { 0, 0, 1 };
			const double inverse = 1.0 / std::sqrt(lengthSquared);
			return { static_cast<float>(value.x * inverse), static_cast<float>(value.y * inverse), static_cast<float>(value.z * inverse) };
		}

		[[nodiscard]] inline Vec3 Lerp(Vec3 from, Vec3 to, float fraction) noexcept
		{
			return { std::lerp(from.x, to.x, fraction), std::lerp(from.y, to.y, fraction), std::lerp(from.z, to.z, fraction) };
		}

		inline constexpr float kPi = std::numbers::pi_v<float>;
		inline constexpr float kTwoPi = 2.0f * kPi;

		// Random::pcg and GPUParticles_Rand: hash the old state; only the top 24 bits become a float.
		[[nodiscard]] inline float Rand(uint32_t& state) noexcept
		{
			const uint32_t previous = state;
			state = state * 747796405u + 2891336453u;
			const uint32_t word = ((previous >> ((previous >> 28u) + 4u)) ^ previous) * 277803737u;
			return static_cast<float>(((word >> 22u) ^ word) >> 8u) * (1.0f / 16777216.0f);
		}

		[[nodiscard]] inline Vec3 RandomPointInSphere(uint32_t& seed) noexcept
		{
			const float z = Rand(seed) * 2.0f - 1.0f;
			const float angle = Rand(seed) * kTwoPi;
			const float radius = std::sqrt((std::max)(1.0f - z * z, 0.0f));
			return Scale({ radius * std::cos(angle), radius * std::sin(angle), z }, std::pow(Rand(seed), 1.0f / 3.0f));
		}

		[[nodiscard]] inline Vec3 RandomConeDirection(uint32_t& seed, Vec3 direction, float spread) noexcept
		{
			const Vec3 axis = Normalize(direction);
			const Vec3 reference = std::abs(axis.z) < 0.999f ? Vec3{ 0, 0, 1 } : Vec3{ 1, 0, 0 };
			const Vec3 tangent = Normalize(Cross(reference, axis));
			const Vec3 bitangent = Cross(axis, tangent);
			const float cosTheta = 1.0f - Rand(seed) * std::clamp(spread, 0.0f, 1.0f);
			const float sinTheta = std::sqrt((std::max)(1.0f - cosTheta * cosTheta, 0.0f));
			const float angle = Rand(seed) * kTwoPi;
			return Normalize(Add(Scale(axis, cosTheta), Scale(Add(Scale(tangent, std::cos(angle)), Scale(bitangent, std::sin(angle))), sinTheta)));
		}

		[[nodiscard]] inline Vec3 ToWorldOffset(Vec3 local, Vec3 direction) noexcept
		{
			const Vec3 axis = Normalize(direction, 1e-12);
			const bool vertical = std::abs(axis.z) > 0.999f;
			const Vec3 tangent = vertical ? Vec3{ 1, 0, 0 } : Normalize(Cross({ 0, 0, 1 }, axis));
			const Vec3 bitangent = vertical ? Vec3{ 0, axis.z > 0.0f ? 1.0f : -1.0f, 0 } : Cross(axis, tangent);
			return Add(Add(Scale(tangent, local.x), Scale(bitangent, local.y)), Scale(axis, local.z));
		}

		[[nodiscard]] inline Vec3 QuatRotate(const std::array<float, 4>& q, Vec3 v) noexcept
		{
			const Vec3 qv{ q[0], q[1], q[2] };
			const Vec3 t = Scale(Cross(qv, v), 2.0f);
			return Add(v, Add(Scale(t, q[3]), Cross(qv, t)));
		}

		[[nodiscard]] inline Vec3 ToShapeWorld(Vec3 local, Vec3 direction, const std::array<float, 4>& q) noexcept
		{
			const float lenSq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
			if (lenSq > 0.5f)
				return QuatRotate(q, local);
			return ToWorldOffset(local, direction);
		}

		[[nodiscard]] inline Vec3 SampleBox(const BirthInput& input, uint32_t seed, bool surface) noexcept
		{
			Vec3 extents = input.halfExtents;
			if (surface)
				extents = { (std::max)(extents.x, 1e-5f), (std::max)(extents.y, 1e-5f), (std::max)(extents.z, 1e-5f) };
			Vec3 local = Multiply({ Rand(seed) * 2.0f - 1.0f, Rand(seed) * 2.0f - 1.0f, Rand(seed) * 2.0f - 1.0f }, extents);
			if (surface) {
				const double areaX = static_cast<double>(extents.y) * extents.z;
				const double areaY = static_cast<double>(extents.x) * extents.z;
				const double areaZ = static_cast<double>(extents.x) * extents.y;
				const double pick = Rand(seed) * (2.0 * (areaX + areaY + areaZ));
				if (pick < 2.0 * areaX) local.x = pick < areaX ? -extents.x : extents.x;
				else if (pick < 2.0 * (areaX + areaY)) local.y = pick < 2.0 * areaX + areaY ? -extents.y : extents.y;
				else local.z = pick < 2.0 * (areaX + areaY) + areaZ ? -extents.z : extents.z;
			}
			return local;
		}

		[[nodiscard]] inline Vec3 Polar(float radius, float angle, float height) noexcept
		{
			return { radius * std::cos(angle), radius * std::sin(angle), height };
		}

		[[nodiscard]] inline Vec3 SampleCone(const BirthInput& input, uint32_t seed, bool surface) noexcept
		{
			const float height = (std::max)(input.height, 1e-5f);
			const float sample = Rand(seed);
			const float level = height * (surface ? std::sqrt(sample) : std::pow(sample, 1.0f / 3.0f));
			// Mirror EmitCS: radius grows along +Z, and the surface sampler is lateral only.
			const float radiusAtLevel = input.radius * (level / height);
			const float radius = surface ? radiusAtLevel : radiusAtLevel * std::sqrt(Rand(seed));
			return Polar(radius, Rand(seed) * kTwoPi, level);
		}

		[[nodiscard]] inline Vec3 SampleCylinder(const BirthInput& input, uint32_t seed, bool surface) noexcept
		{
			if (!surface) {
				const float level = input.height * Rand(seed);
				const float radius = input.radius * std::sqrt(Rand(seed));
				return Polar(radius, Rand(seed) * kTwoPi, level);
			}
			const float radius = (std::max)(input.radius, 1e-5f);
			const float height = (std::max)(input.height, 1e-5f);
			const double lateralArea = static_cast<double>(kTwoPi) * radius * height;
			const double capArea = static_cast<double>(kPi) * radius * radius;
			const double pick = Rand(seed) * (lateralArea + 2.0 * capArea);
			if (pick < lateralArea) {
				const float level = height * Rand(seed);
				return Polar(radius, Rand(seed) * kTwoPi, level);
			}
			const float capRadius = radius * std::sqrt(Rand(seed));
			return Polar(capRadius, Rand(seed) * kTwoPi, pick < lateralArea + capArea ? 0.0f : height);
		}

		[[nodiscard]] inline Vec3 SampleShapeWithNormal(const BirthInput& input, uint32_t seed, uint32_t spawnIndex, Vec3& outNormalWS) noexcept
		{
			constexpr uint32_t volume = 1u, surface = 2u, sequential = 4u;
			uint32_t selector = seed ^ 0x9E3779B9u;
			const bool onSurface = (input.shapeMode & surface) != 0 &&
			                       ((input.shapeMode & volume) == 0 || Rand(selector) < input.surfaceBias);
			Vec3 local{};
			Vec3 localNormal{ 0.0f, 0.0f, 1.0f };
			switch (input.shape) {
			case Shape::Sphere: {
				const Vec3 point = RandomPointInSphere(seed);
				const Vec3 unitDir = Normalize(point, 1e-12);
				outNormalWS = ToShapeWorld(unitDir, input.direction, input.shapeOrientation);
				return Scale(onSurface ? unitDir : point, input.radius);
			}
			case Shape::Box: {
				Vec3 extents = input.halfExtents;
				if (onSurface)
					extents = { (std::max)(extents.x, 1e-5f), (std::max)(extents.y, 1e-5f), (std::max)(extents.z, 1e-5f) };
				local = Multiply({ Rand(seed) * 2.0f - 1.0f, Rand(seed) * 2.0f - 1.0f, Rand(seed) * 2.0f - 1.0f }, extents);
				if (onSurface) {
					const double areaX = static_cast<double>(extents.y) * extents.z;
					const double areaY = static_cast<double>(extents.x) * extents.z;
					const double areaZ = static_cast<double>(extents.x) * extents.y;
					const double pick = Rand(seed) * (2.0 * (areaX + areaY + areaZ));
					if (pick < 2.0 * areaX) {
						const bool neg = pick < areaX;
						local.x = neg ? -extents.x : extents.x;
						localNormal = { neg ? -1.0f : 1.0f, 0.0f, 0.0f };
					} else if (pick < 2.0 * (areaX + areaY)) {
						const bool neg = pick < 2.0 * areaX + areaY;
						local.y = neg ? -extents.y : extents.y;
						localNormal = { 0.0f, neg ? -1.0f : 1.0f, 0.0f };
					} else {
						const bool neg = pick < 2.0 * (areaX + areaY) + areaZ;
						local.z = neg ? -extents.z : extents.z;
						localNormal = { 0.0f, 0.0f, neg ? -1.0f : 1.0f };
					}
				} else {
					const float nx = extents.x > 1e-5f ? local.x / extents.x : 0.0f;
					const float ny = extents.y > 1e-5f ? local.y / extents.y : 0.0f;
					const float nz = extents.z > 1e-5f ? local.z / extents.z : 0.0f;
					const float ax = std::abs(nx), ay = std::abs(ny), az = std::abs(nz);
					if (ax >= ay && ax >= az) localNormal = { nx >= 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f };
					else if (ay >= az) localNormal = { 0.0f, ny >= 0.0f ? 1.0f : -1.0f, 0.0f };
					else localNormal = { 0.0f, 0.0f, nz >= 0.0f ? 1.0f : -1.0f };
				}
				break;
			}
			case Shape::Cone: {
				const float height = (std::max)(input.height, 1e-5f);
				const float sample = Rand(seed);
				const float level = height * (onSurface ? std::sqrt(sample) : std::pow(sample, 1.0f / 3.0f));
				const float radiusAtLevel = input.radius * (level / height);
				const float radius = onSurface ? radiusAtLevel : radiusAtLevel * std::sqrt(Rand(seed));
				const float angle = Rand(seed) * kTwoPi;
				const float c = std::cos(angle), s = std::sin(angle);
				local = { radius * c, radius * s, level };
				localNormal = Normalize({ height * c, height * s, -input.radius }, 1e-12);
				break;
			}
			case Shape::Cylinder: {
				if (!onSurface) {
					const float level = input.height * Rand(seed);
					const float radius = input.radius * std::sqrt(Rand(seed));
					const float angle = Rand(seed) * kTwoPi;
					const float c = std::cos(angle), s = std::sin(angle);
					local = { radius * c, radius * s, level };
					localNormal = { c, s, 0.0f };
				} else {
					const float radius = (std::max)(input.radius, 1e-5f);
					const float height = (std::max)(input.height, 1e-5f);
					const double lateralArea = static_cast<double>(kTwoPi) * radius * height;
					const double capArea = static_cast<double>(kPi) * radius * radius;
					const double pick = Rand(seed) * (lateralArea + 2.0 * capArea);
					if (pick < lateralArea) {
						const float level = height * Rand(seed);
						const float angle = Rand(seed) * kTwoPi;
						const float c = std::cos(angle), s = std::sin(angle);
						local = { radius * c, radius * s, level };
						localNormal = { c, s, 0.0f };
					} else {
						const float capRadius = radius * std::sqrt(Rand(seed));
						const float angle = Rand(seed) * kTwoPi;
						const bool topCap = pick >= lateralArea + capArea;
						local = { capRadius * std::cos(angle), capRadius * std::sin(angle), topCap ? height : 0.0f };
						localNormal = { 0.0f, 0.0f, topCap ? 1.0f : -1.0f };
					}
				}
				break;
			}
			case Shape::PointCloud: {
				if (input.points.empty()) {
					const Vec3 p = RandomPointInSphere(seed);
					outNormalWS = Normalize(p, 1e-12);
					return Scale(p, input.radius);
				}
				const auto count = static_cast<uint32_t>(input.points.size());
				const auto index = (input.shapeMode & sequential) != 0 ? spawnIndex % count :
				                   (std::min)(static_cast<uint32_t>(Rand(seed) * static_cast<float>(count)), count - 1u);
				local = Multiply(input.points[index], input.scale);
				if (!onSurface) local = Add(local, Scale(RandomPointInSphere(seed), input.jitter));
				outNormalWS = Normalize(input.direction, 1e-12);
				return ToWorldOffset(local, input.direction);
			}
			}
			outNormalWS = ToShapeWorld(localNormal, input.direction, input.shapeOrientation);
			return ToShapeWorld(local, input.direction, input.shapeOrientation);
		}

		[[nodiscard]] inline bool ValidBirthInput(const BirthInput& input) noexcept
		{
			return static_cast<uint32_t>(input.shape) <= static_cast<uint32_t>(Shape::PointCloud) &&
			       Finite(input.previousOrigin) && Finite(input.origin) && Finite(input.direction) && Finite(input.scale) &&
			       Finite(input.halfExtents) && input.halfExtents.x >= 0 && input.halfExtents.y >= 0 && input.halfExtents.z >= 0 &&
			       std::isfinite(input.radius) && input.radius >= 0 && std::isfinite(input.height) && input.height >= 0 &&
			       std::isfinite(input.jitter) && input.jitter >= 0 && std::isfinite(input.surfaceBias) && std::isfinite(input.spread) &&
			       std::isfinite(input.speedMin) && std::isfinite(input.speedMax) && std::isfinite(input.lifeMin) && std::isfinite(input.lifeMax) &&
			       std::isfinite(input.hostFollowWeight) && input.hostFollowWeight >= 0.0f && input.hostFollowWeight <= 1.0f &&
			       input.points.size() <= (std::numeric_limits<uint32_t>::max)();
		}

		[[nodiscard]] inline bool StoreFinite(double value, float& field) noexcept
		{
			constexpr double max = (std::numeric_limits<float>::max)();
			if (!(value >= -max && value <= max)) return false;
			field = static_cast<float>(value);
			return true;
		}

		[[nodiscard]] inline bool Reflect(Particle& next, Vec3 from, const Query& hit, const Config& config, double lengthSquared, double approach) noexcept
		{
			const double inverseLength = 1.0 / std::sqrt(lengthSquared);
			const double normalSpeed = approach * inverseLength;
			Vec3 position, velocity;
			double separation = 0.0;
			const auto axis = [&](float start, float end, float speed, float normal, float& newPosition, float& newSpeed) noexcept {
				const double unit = normal * inverseLength;
				const double contact = std::lerp(static_cast<double>(start), static_cast<double>(end), static_cast<double>(hit.fraction));
				const double normalPart = unit * normalSpeed;
				if (!StoreFinite(contact + unit * kSurfaceOffset, newPosition) ||
					!StoreFinite(-config.restitution * normalPart + (1.0 - config.tangentialDamping) * (speed - normalPart), newSpeed))
					return false;
				separation += (newPosition - contact) * unit;
				return true;
			};
			if (!axis(from.x, next.position.x, next.velocity.x, hit.normal.x, position.x, velocity.x) ||
				!axis(from.y, next.position.y, next.velocity.y, hit.normal.y, position.y, velocity.y) ||
				!axis(from.z, next.position.z, next.velocity.z, hit.normal.z, position.z, velocity.z) || separation <= 0.0)
				return false;
			// If the bias rounded back onto/inside the face, do not publish a stuck particle.
			next.position = position;
			next.velocity = velocity;
			return true;
		}

		[[nodiscard]] inline bool PushOutside(Particle& next, Vec3 from, const Query& hit, double lengthSquared) noexcept
		{
			const double inverseLength = 1.0 / std::sqrt(lengthSquared);
			Vec3 position;
			double separation = 0.0;
			const auto axis = [&](float start, float end, float normal, float& newPosition) noexcept {
				const double unit = normal * inverseLength;
				const double contact = std::lerp(static_cast<double>(start), static_cast<double>(end), static_cast<double>(hit.fraction));
				if (!StoreFinite(contact + unit * kSurfaceOffset, newPosition))
					return false;
				separation += (newPosition - contact) * unit;
				return true;
			};
			if (!axis(from.x, next.position.x, hit.normal.x, position.x) ||
				!axis(from.y, next.position.y, hit.normal.y, position.y) ||
				!axis(from.z, next.position.z, hit.normal.z, position.z) || separation <= 0.0)
				return false;
			next.position = position;
			return true;
		}
	}

	/** @brief Parses [Collision] fields. Null means absent; an invalid explicit field rejects the entire config. */
	[[nodiscard]] inline std::optional<Config> Parse(const char* mode, const char* restitution, const char* damping,
		const char* backend = nullptr, const char* thickness = nullptr) noexcept
	{
		Config result;
		if (mode) {
			const auto text = detail::Trim(mode);
			if (detail::EqualAscii(text, "bounce")) result.mode = Mode::Bounce;
			else if (detail::EqualAscii(text, "kill")) result.mode = Mode::Kill;
			else if (!detail::EqualAscii(text, "off")) return std::nullopt;
		}
		if (backend) {
			const auto text = detail::Trim(backend);
			if (detail::EqualAscii(text, "nativepick") || detail::EqualAscii(text, "native")) result.backend = Backend::NativePick;
			else if (detail::EqualAscii(text, "depth")) result.backend = Backend::Depth;
			else return std::nullopt;
		}
		if (!detail::ReadFactor(restitution, result.restitution) || !detail::ReadFactor(damping, result.tangentialDamping) ||
			!detail::ReadPositiveBounded(thickness, result.thickness, 10000.0f)) return std::nullopt;
		return result;
	}

	/** @brief Mirrors EmitCS for an available slot. requested is the full frame spawn count, not the number admitted.
	 * Invalid input or non-finite output returns a zero (dead) row. Sampled point data is read only during this call.
	 */
	[[nodiscard]] inline Row Birth(const BirthInput& input, uint32_t emitterIndex, uint32_t globalSlot, uint32_t seedFrame,
		uint32_t spawnIndex, uint32_t requested, float dt, uint32_t pointBurstCount = 0u, float burstTime = 1.0f) noexcept
	{
		if (spawnIndex >= requested || !std::isfinite(dt) || dt < 0.0f || !detail::ValidBirthInput(input)) return {};
		const uint32_t birthSeed = globalSlot * 1973u + seedFrame * 9277u + spawnIndex * 6151u + 26699u;
		float fraction = 0.0f;
		const uint32_t pointBursts = std::min(pointBurstCount, requested);
		if (spawnIndex < pointBursts) {
			fraction = std::clamp(burstTime, 0.0f, 1.0f);
		} else {
			const uint32_t rateIdx = spawnIndex - pointBursts;
			const uint32_t rateCount = std::max(requested - pointBursts, 1u);
			uint32_t jitterSeed = birthSeed ^ 0xA511E9B3u;
			fraction = (static_cast<float>(rateIdx) + detail::Rand(jitterSeed)) / static_cast<float>(rateCount);
		}
		uint32_t seed = birthSeed;
		Particle particle;
		// The shape sampler takes a copy of the seed, separate from the motion/appearance stream.
		const Vec3 emitEnd = (input.hostFollowWeight > 0.0f) ?
			detail::Lerp(input.previousOrigin, input.origin, 1.0f - input.hostFollowWeight) :
			input.origin;
		const Vec3 worldOrigin = detail::Lerp(input.previousOrigin, emitEnd, fraction);
		Vec3 shapeNormalWS{ 0.0f, 0.0f, 1.0f };
		const Vec3 worldOffset = detail::SampleShapeWithNormal(input, seed, spawnIndex, shapeNormalWS);
		particle.position = detail::Add(worldOrigin, worldOffset);
		Vec3 launchAxis = input.direction;
		if (input.velocityMode == 1u) {
			if (detail::Dot(worldOffset, worldOffset) > 1e-12)
				launchAxis = detail::Normalize(worldOffset, 1e-12);
		} else if (input.velocityMode == 2u) {
			if (detail::Dot(shapeNormalWS, shapeNormalWS) > 1e-12)
				launchAxis = detail::Normalize(shapeNormalWS, 1e-12);
		} else if (input.velocityMode == 3u) {
			Vec3 worldCenter{ 0.0f, 0.0f, 0.0f };
			if (input.shape == Shape::Cone || input.shape == Shape::Cylinder)
				worldCenter = detail::ToShapeWorld({ 0.0f, 0.0f, 0.5f * input.height }, input.direction, input.shapeOrientation);
			const Vec3 radial{ worldOffset.x - worldCenter.x, worldOffset.y - worldCenter.y, worldOffset.z - worldCenter.z };
			if (detail::Dot(radial, radial) > 1e-12)
				launchAxis = detail::Normalize(radial, 1e-12);
		}
		const Vec3 direction = detail::RandomConeDirection(seed, launchAxis, input.spread);
		particle.velocity = detail::Scale(direction, std::lerp(input.speedMin, input.speedMax, detail::Rand(seed)));
		const Vec3 inherited = input.inheritedVelocity;
		if (inherited.x != 0.0f || inherited.y != 0.0f || inherited.z != 0.0f) {
			// A bad optional source must not kill an otherwise valid authored birth.
			const auto combined = detail::Add(particle.velocity, inherited);
			if (detail::Finite(combined)) particle.velocity = combined;
		}
		particle.maxLife = std::lerp(input.lifeMin, input.lifeMax, detail::Rand(seed));
		const float ageOffset = -(1.0f - fraction) * dt;
		particle.life = particle.maxLife * detail::Rand(seed) * 0.05f + ageOffset;
		const float sizeRand = detail::Rand(seed);
		const float jitterRange = input.sizeJitter ? std::clamp(input.sizeJitterRange, 0.0f, 0.99f) : 0.0f;
		particle.size = std::lerp(1.0f - jitterRange, 1.0f + jitterRange, sizeRand);
		const float brightness = std::lerp(0.85f, 1.15f, detail::Rand(seed));
		particle.color = { brightness, brightness, brightness };
		particle.emitterIndex = emitterIndex;
		if (particle.maxLife <= 0.0f || !detail::Finite(particle)) return {};
		return { particle, particle.velocity, birthSeed, ageOffset, 1u, {} };
	}

	/** @brief Advances a row at most once, calling picker(from, to) at most once with a finite world segment.
	 * Unknown (including a malformed or throwing pick) commits normal integration, not a verified miss.
	 * NoMotion means no pick (paused, no representable segment, or Off). A valid backface/tangent is a miss.
	 * Emit before Step: a row cleared here has maxLife == 0 and is available to the next update, not this one.
	 * As in SimulateCS, natural expiry is checked at step entry; live rows retain their birth receipt for publication.
	 */
	namespace detail
	{
		inline float HashLattice3D(int32_t cx, int32_t cy, int32_t cz, uint32_t seed) noexcept
		{
			const uint32_t x = static_cast<uint32_t>(cx & 2047);
			const uint32_t y = static_cast<uint32_t>(cy & 2047);
			const uint32_t z = static_cast<uint32_t>(cz & 2047);
			uint32_t h = (x * 73856093u) ^ (y * 19349663u) ^ (z * 83492791u) ^ (seed * 2654435761u);
			h ^= h >> 16u;
			h *= 0x7feb352du;
			h ^= h >> 15u;
			h *= 0x846ca68bu;
			h ^= h >> 16u;
			return static_cast<float>(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
		}

		inline Vec3 ValueNoise3DGrad(Vec3 p, uint32_t seed) noexcept
		{
			const float fxFloor = std::floor(p.x);
			const float fyFloor = std::floor(p.y);
			const float fzFloor = std::floor(p.z);
			const int32_t ix = static_cast<int32_t>(fxFloor);
			const int32_t iy = static_cast<int32_t>(fyFloor);
			const int32_t iz = static_cast<int32_t>(fzFloor);
			const float fx = p.x - fxFloor;
			const float fy = p.y - fyFloor;
			const float fz = p.z - fzFloor;

			const auto quintic = [](float f) noexcept { return f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f); };
			const auto dQuintic = [](float f) noexcept {
				const float fm1 = f - 1.0f;
				return 30.0f * f * f * fm1 * fm1;
			};
			const float ux = quintic(fx), uy = quintic(fy), uz = quintic(fz);
			const float dux = dQuintic(fx), duy = dQuintic(fy), duz = dQuintic(fz);

			const float n000 = HashLattice3D(ix,     iy,     iz,     seed);
			const float n100 = HashLattice3D(ix + 1, iy,     iz,     seed);
			const float n010 = HashLattice3D(ix,     iy + 1, iz,     seed);
			const float n110 = HashLattice3D(ix + 1, iy + 1, iz,     seed);
			const float n001 = HashLattice3D(ix,     iy,     iz + 1, seed);
			const float n101 = HashLattice3D(ix + 1, iy,     iz + 1, seed);
			const float n011 = HashLattice3D(ix,     iy + 1, iz + 1, seed);
			const float n111 = HashLattice3D(ix + 1, iy + 1, iz + 1, seed);

			const float k1 = n100 - n000;
			const float k2 = n010 - n000;
			const float k3 = n001 - n000;
			const float k4 = n000 - n100 - n010 + n110;
			const float k5 = n000 - n010 - n001 + n011;
			const float k6 = n000 - n100 - n001 + n101;
			const float k7 = -n000 + n100 + n010 - n110 + n001 - n101 - n011 + n111;

			return {
				dux * (k1 + k4 * uy + k6 * uz + k7 * uy * uz) * 2.0f,
				duy * (k2 + k4 * ux + k5 * uz + k7 * ux * uz) * 2.0f,
				duz * (k3 + k5 * uy + k6 * ux + k7 * ux * uy) * 2.0f
			};
		}

		inline Vec3 CurlNoise3D(Vec3 q, float simTime) noexcept
		{
			const float s = simTime * 0.5f;
			const Vec3 gX = ValueNoise3DGrad({ q.x + s, q.y, q.z }, 0u);
			const Vec3 gY = ValueNoise3DGrad({ q.x, q.y + s, q.z }, 1u);
			const Vec3 gZ = ValueNoise3DGrad({ q.x, q.y, q.z - s }, 2u);
			return { gZ.y - gY.z, gX.z - gZ.x, gY.x - gX.y };
		}
	}

	template <class Picker>
	StepResult Step(Row& row, const Config& config, const Forces& forces, float dt, float totalTime, Picker&& picker) noexcept
	{
		const auto dead = [&](StepResult reason) noexcept {
			row = {};
			return reason;
		};
		const Particle& particle = row.particle;
		if (particle.maxLife <= 0.0f || particle.life >= particle.maxLife || !detail::Finite(particle) ||
			(row.birth != 0 && (!detail::Finite(row.birthVelocity) || !std::isfinite(row.birthAgeOffset))) ||
			!std::isfinite(dt) || dt < 0.0f || !std::isfinite(totalTime) || !detail::Finite(forces.gravity) ||
			!std::isfinite(forces.drag) || !std::isfinite(forces.axialAccel) ||
			!std::isfinite(forces.turbulenceStrength) || !std::isfinite(forces.turbulenceFreq) ||
			!detail::Finite(forces.worldWind) || !std::isfinite(forces.windScale) || !std::isfinite(forces.airDrag) ||
			!detail::Finite(forces.hostFollowDelta) || !std::isfinite(forces.hostFollowWeight) || !std::isfinite(forces.hostFollowFalloff) ||
			(config.mode != Mode::Off && config.mode != Mode::Bounce && config.mode != Mode::Kill) ||
			!detail::UnitInterval(config.restitution) || !detail::UnitInterval(config.tangentialDamping))
			return dead(StepResult::Dead);
		if (dt == 0.0f) return StepResult::NoMotion;

		Particle next = particle;
		next.velocity = detail::Add(particle.velocity, detail::Scale(forces.gravity, dt));
		if (forces.axialAccel != 0.0f) {
			const float speedSq = next.velocity.x * next.velocity.x + next.velocity.y * next.velocity.y + next.velocity.z * next.velocity.z;
			if (speedSq > 1e-8f) {
				const float speed = std::sqrt(speedSq);
				const float newSpeed = std::max(0.0f, speed + forces.axialAccel * dt);
				next.velocity = detail::Scale(next.velocity, newSpeed / speed);
			}
		}
		if (forces.turbulenceStrength > 0.0f && forces.turbulenceFreq > 0.0f) {
			const Vec3 q = detail::Scale(particle.position, forces.turbulenceFreq);
			const Vec3 curl = detail::CurlNoise3D(q, totalTime);
			next.velocity = detail::Add(next.velocity, detail::Scale(curl, forces.turbulenceStrength * dt));
		}
		const float airDrag = forces.airDrag > 0.0f ? forces.airDrag : forces.drag;
		if (airDrag > 0.0f) {
			const Vec3 targetWind = (forces.windScale > 0.0f) ? detail::Scale(forces.worldWind, forces.windScale) : Vec3{};
			const float decay = std::exp(-airDrag * dt);
			next.velocity = detail::Add(targetWind, detail::Scale(detail::Add(next.velocity, detail::Scale(targetWind, -1.0f)), decay));
		}
		Vec3 followDelta{};
		if (forces.hostFollowWeight > 0.0f) {
			const float u = std::clamp(std::max(particle.life, 0.0f) / std::max(particle.maxLife, 1e-5f), 0.0f, 1.0f);
			const float w = (forces.hostFollowFalloff > 0.0f) ?
				(forces.hostFollowWeight * std::pow(std::max(1.0f - u, 0.0f), forces.hostFollowFalloff)) :
				forces.hostFollowWeight;
			followDelta = detail::Scale(forces.hostFollowDelta, w);
		}
		next.position = detail::Add(particle.position, detail::Add(followDelta, detail::Scale(next.velocity, dt)));
		next.life = particle.life + dt;
		if (!detail::Finite(next.velocity) || !detail::Finite(next.position) || !std::isfinite(next.life)) return dead(StepResult::Dead);

		const auto commit = [&](StepResult result) noexcept {
			row.particle = next;
			return result;
		};
		const Vec3 from = particle.position;
		const Vec3 to = next.position;
		if (config.mode == Mode::Off || (from.x == to.x && from.y == to.y && from.z == to.z)) return commit(StepResult::NoMotion);

		Query hit;
		try {
			hit = std::forward<Picker>(picker)(Vec3{ from }, Vec3{ to });
		} catch (...) {
			return commit(StepResult::Unknown);
		}
		if (hit.kind == QueryKind::Miss) return commit(StepResult::Miss);
		if (hit.kind != QueryKind::Hit || !detail::UnitInterval(hit.fraction) || !detail::Finite(hit.normal)) return commit(StepResult::Unknown);
		const double lengthSquared = detail::Dot(hit.normal, hit.normal);
		if (lengthSquared == 0.0) return commit(StepResult::Unknown);

		// Use the outward normal without flipping it. Check both the actual float endpoints and
		// the post-force velocity (rounding can erase a component from the queried segment).
		const double segmentProjection = (static_cast<double>(to.x) - from.x) * hit.normal.x +
		                                 (static_cast<double>(to.y) - from.y) * hit.normal.y +
		                                 (static_cast<double>(to.z) - from.z) * hit.normal.z;
		const double approach = detail::Dot(next.velocity, hit.normal);
		if (segmentProjection >= 0.0) return commit(StepResult::Miss);
		if (config.mode == Mode::Kill) return dead(StepResult::Kill);
		if (approach < 0.0) {
			if (!detail::Reflect(next, from, hit, config, lengthSquared, approach)) return dead(StepResult::Dead);
		} else {
			if (!detail::PushOutside(next, from, hit, lengthSquared)) return dead(StepResult::Dead);
		}
		return commit(StepResult::Bounce);
	}
}
