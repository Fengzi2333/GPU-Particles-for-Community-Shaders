#pragma once
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>

namespace GPUParticlesCross
{
	struct Vector
	{
		float x = 0, y = 0, z = 0;
	};
	struct Quaternion
	{
		float x = 0, y = 0, z = 0, w = 1;
	};
	struct UInt4
	{
		uint32_t x = 0, y = 0, z = 0, w = 0;
	};
	struct Float4
	{
		float x = 0, y = 0, z = 0, w = 0;
	};
	struct State
	{
		Quaternion baseOrientation;
		float angleRadians = 0, angularVelocityRadians = 0;
		uint32_t valid = 0, reserved = 0;
	};
	struct EmitterData
	{
		UInt4 modeParams, stateParams;
		Float4 axisScale, layoutAngles;
		Quaternion baseOrientation;
		Float4 rotationRanges, velocityParams;
		UInt4 identityParams;
	};
	static_assert(sizeof(State) == 32 && offsetof(State, angleRadians) == 16 &&
				  offsetof(State, angularVelocityRadians) == 20 && offsetof(State, valid) == 24 &&
				  offsetof(State, reserved) == 28);
	static_assert(sizeof(EmitterData) == 128 && offsetof(EmitterData, modeParams) == 0 &&
				  offsetof(EmitterData, stateParams) == 16 && offsetof(EmitterData, axisScale) == 32 &&
				  offsetof(EmitterData, layoutAngles) == 48 && offsetof(EmitterData, baseOrientation) == 64 &&
				  offsetof(EmitterData, rotationRanges) == 80 && offsetof(EmitterData, velocityParams) == 96 &&
				  offsetof(EmitterData, identityParams) == 112);
	enum class Source : uint32_t
	{
		World,
		Emitter,
		Velocity
	};
	enum class UpdateMode : uint32_t
	{
		Live,
		AtSpawn
	};
	struct Config
	{
		uint32_t planeCount = 2, maxPlaneCount = 32, arrangement = 0;
		Source source = Source::World;
		UpdateMode updateMode = UpdateMode::Live;
		Vector axisScale{ 1, 1, 1 }, eulerDegrees;
		float start = 0, step = 1.57079632679f, angle = 0, randomMin = 0, randomMax = 0, velocityMin = 0,
			  velocityMax = 0, threshold = .0001f;
	};
	inline Vector Add(Vector a, Vector b)
	{
		return { a.x + b.x, a.y + b.y, a.z + b.z };
	}
	inline Vector Scale(Vector a, float s)
	{
		return { a.x * s, a.y * s, a.z * s };
	}
	inline float Dot(Vector a, Vector b)
	{
		return a.x * b.x + a.y * b.y + a.z * b.z;
	}
	inline Vector Cross(Vector a, Vector b)
	{
		return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
	}
	inline bool Finite(Vector a)
	{
		return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
	}
	inline Vector Normalize(Vector a)
	{
		const float m = std::max({ std::abs(a.x), std::abs(a.y), std::abs(a.z) });
		if (!(m > 0) || !Finite(a))
			return {};
		a = { a.x / m, a.y / m, a.z / m };
		return Scale(a, 1 / std::sqrt(Dot(a, a)));
	}
	inline Quaternion Normalize(Quaternion q)
	{
		const double n = std::sqrt(double(q.x) * q.x + double(q.y) * q.y + double(q.z) * q.z + double(q.w) * q.w);
		if (!(n > 0) || !std::isfinite(n))
			return {};
		return { float(q.x / n), float(q.y / n), float(q.z / n), float(q.w / n) };
	}
	inline Quaternion Multiply(Quaternion a, Quaternion b)
	{
		return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
			a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
	}
	inline Vector Rotate(Quaternion q, Vector v)
	{
		return Add(v, Scale(Cross({ q.x, q.y, q.z }, Add(Cross({ q.x, q.y, q.z }, v), Scale(v, q.w))), 2));
	}
	inline Quaternion Euler(Vector degrees)
	{
		constexpr double r = 3.14159265358979323846 / 360;
		auto axis = [&](float angle, int index) {
			const double a = std::remainder(double(angle), 360.0) * r;
			const float sine = float(std::sin(a));
			return Quaternion{ index == 0 ? sine : 0, index == 1 ? sine : 0, index == 2 ? sine : 0,
				float(std::cos(a)) };
		};
		return Normalize(Multiply(axis(degrees.z, 2), Multiply(axis(degrees.y, 1), axis(degrees.x, 0))));
	}
	/// Rebuilds a right-handed node basis, preserving Z and the projected X (including node roll).
	inline bool NodeOrientation(Vector x, Vector z, Quaternion& q)
	{
		if (!Finite(x) || !Finite(z))
			return false;
		z = Normalize(z);
		x = Normalize(Add(x, Scale(z, -Dot(x, z))));
		if (Dot(z, z) < .5f || Dot(x, x) < .5f)
			return false;
		const auto y = Cross(z, x);
		const float trace = x.x + y.y + z.z;
		if (trace > 0) {
			const float s = 2 * std::sqrt(trace + 1);
			q = { (y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, s * .25f };
		} else if (x.x > y.y && x.x > z.z) {
			const float s = 2 * std::sqrt(1 + x.x - y.y - z.z);
			q = { s * .25f, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s };
		} else if (y.y > z.z) {
			const float s = 2 * std::sqrt(1 + y.y - x.x - z.z);
			q = { (y.x + x.y) / s, s * .25f, (z.y + y.z) / s, (z.x - x.z) / s };
		} else {
			const float s = 2 * std::sqrt(1 + z.z - x.x - y.y);
			q = { (z.x + x.z) / s, (z.y + y.z) / s, s * .25f, (x.y - y.x) / s };
		}
		q = Normalize(q);
		return true;
	}
	/// Initializes velocity roll from the configured X or transports the previous full basis.
	inline Quaternion VelocityOrientation(Vector velocity, Quaternion reference, float threshold, bool history)
	{
		const double speed = std::sqrt(
			double(velocity.x) * velocity.x + double(velocity.y) * velocity.y + double(velocity.z) * velocity.z);
		if (!std::isfinite(speed) || speed < threshold)
			return reference;
		const auto z = Normalize(velocity);
		if (history) {
			const auto previous = Rotate(reference, { 0, 0, 1 });
			const float d = std::clamp(Dot(previous, z), -1.f, 1.f);
			Quaternion arc;
			if (d < -.999999f) {
				const auto x = Rotate(reference, { 1, 0, 0 });
				const Quaternion flip{ x.x, x.y, x.z, 0 };
				const Vector flippedZ = Scale(previous, -1);
				const Vector correctionAxis = Cross(flippedZ, z);
				const Quaternion correction =
					Normalize(Quaternion{ correctionAxis.x, correctionAxis.y, correctionAxis.z, 1 + Dot(flippedZ, z) });
				arc = Normalize(Multiply(correction, flip));
			} else {
				const auto c = Cross(previous, z);
				arc = Normalize({ c.x, c.y, c.z, 1 + d });
			}
			return Normalize(Multiply(arc, reference));
		}
		auto x = Rotate(reference, { 1, 0, 0 });
		x = Add(x, Scale(z, -Dot(x, z)));
		if (Dot(x, x) < 1e-10f) {
			const auto a = Vector{ std::abs(z.x), std::abs(z.y), std::abs(z.z) };
			x = a.x <= a.y && a.x <= a.z ? Vector{ 1, 0, 0 } : a.y <= a.z ? Vector{ 0, 1, 0 } : Vector{ 0, 0, 1 };
		}
		Quaternion q;
		NodeOrientation(x, z, q);
		return q;
	}
	/// Local nonuniform scale precedes self rotation; base orientation is applied by the caller.
	inline Vector Offset(Vector scale, float size, float theta, float phase, Vector corner)
	{
		const float x = corner.x * size * .5f * scale.x * std::cos(theta),
					y = corner.x * size * .5f * scale.y * std::sin(theta);
		return { x * std::cos(phase) - y * std::sin(phase), x * std::sin(phase) + y * std::cos(phase),
			corner.y * size * .5f * scale.z };
	}
	inline bool CheckedInstances(uint32_t entries, uint32_t planes, uint32_t& result)
	{
		const uint64_t n = uint64_t(entries) * planes;
		if (!planes || planes > (1u << 24) || n > UINT32_MAX)
			return false;
		result = uint32_t(n);
		return true;
	}
	inline bool StateIndex(uint32_t slot, uint32_t base, uint32_t quota, uint32_t auxiliary, uint32_t& result)
	{
		if (slot < base || slot - base >= quota || uint64_t(auxiliary) + slot - base > UINT32_MAX)
			return false;
		result = auxiliary + slot - base;
		return true;
	}
	inline std::string_view Trim(std::string_view s)
	{
		const auto a = s.find_first_not_of(" \t\r\n");
		if (a == s.npos)
			return {};
		return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
	}
	inline bool Number(std::string_view text, double& value)
	{
		text = Trim(text);
		if (text.empty())
			return false;
		std::string s(text);
		char* end = nullptr;
		value = std::strtod(s.c_str(), &end);
		return end == s.c_str() + s.size() && std::isfinite(value) &&
		       std::abs(value) <= std::numeric_limits<float>::max();
	}
	template <class Get, class Warn>
	Config Parse(Get get, Warn warn)
	{
		Config c;
		auto warning = [&](const char* s, const char* k, const std::string& effective) {
			warn(s, k, effective);
		};
		auto integer = [&](const char* k, uint32_t fallback) {
			const char* p = get("CrossBillboard", k);
			if (!p)
				return fallback;
			auto s = Trim(p);
			uint32_t v = 0;
			auto r = std::from_chars(s.data(), s.data() + s.size(), v);
			if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || !v) {
				warning("CrossBillboard", k, std::to_string(fallback));
				return fallback;
			}
			return v;
		};
		c.maxPlaneCount = integer("MaxPlaneCount", 32);
		c.planeCount = integer("PlaneCount", std::min(2u, c.maxPlaneCount));
		if (c.planeCount > c.maxPlaneCount || c.planeCount > (1u << 24)) {
			c.planeCount = std::min(2u, c.maxPlaneCount);
			warning("CrossBillboard", "PlaneCount", std::to_string(c.planeCount));
		}
		auto scalar = [&](const char* s, const char* k, double fallback) {
			const char* p = get(s, k);
			double v;
			if (!p)
				return fallback;
			if (!Number(p, v)) {
				warning(s, k, std::to_string(fallback));
				return fallback;
			}
			return v;
		};
		auto equal = [](std::string_view a, std::string_view b) {
			a = Trim(a);
			if (a.size() != b.size())
				return false;
			for (size_t i = 0; i < a.size(); ++i)
				if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
					return false;
			return true;
		};
		auto enumeration = [&](const char* s, const char* k, std::initializer_list<const char*> values) {
			const char* p = get(s, k);
			uint32_t i = 0;
			if (!p)
				return i;
			for (auto v : values) {
				if (equal(p, v))
					return i;
				++i;
			}
			warning(s, k, *values.begin());
			return 0u;
		};
		c.arrangement = enumeration("CrossBillboard", "Arrangement", { "Uniform", "Step" });
		c.source = Source(enumeration("Orientation", "Source", { "World", "Emitter", "Velocity" }));
		c.updateMode = UpdateMode(enumeration("Orientation", "UpdateMode", { "Live", "AtSpawn" }));
		auto vector = [&](const char* section, const char* key, Vector fallback, bool nonnegative) {
			const char* raw = get(section, key);
			if (!raw)
				return fallback;
			const std::string_view text(raw);
			const auto describe = [](Vector value) {
				return std::to_string(value.x) + "," + std::to_string(value.y) + "," + std::to_string(value.z);
			};
			float components[3]{ fallback.x, fallback.y, fallback.z };
			size_t start = 0;
			bool invalidComponent = false;
			for (unsigned index = 0; index < 3; ++index) {
				const auto end = text.find(',', start);
				if ((index < 2 && end == text.npos) || (index == 2 && end != text.npos)) {
					warning(section, key, describe(fallback));
					return fallback;
				}
				double number;
				const auto token = text.substr(start, end == text.npos ? text.size() - start : end - start);
				if (Number(token, number) && (!nonnegative || number >= 0))
					components[index] = float(number);
				else
					invalidComponent = true;
				if (end != text.npos)
					start = end + 1;
			}
			const Vector result{ components[0], components[1], components[2] };
			if (invalidComponent)
				warning(section, key, describe(result));
			return result;
		};
		c.axisScale = vector("CrossBillboard", "AxisScale", { 1, 1, 1 }, true);
		c.eulerDegrees = vector("Orientation", "EulerDegrees", {}, false);
		constexpr double radians = 3.14159265358979323846 / 180;
		c.start = float(std::remainder(scalar("CrossBillboard", "StartAngle", 0), 360.) * radians);
		c.step = float(std::remainder(scalar("CrossBillboard", "AngleStep", 90), 360.) * radians);
		c.angle = float(std::remainder(scalar("Rotation", "Angle", 0), 360.) * radians);
		auto range = [&](const char* lo, const char* hi, float& a, float& b, bool phase) {
			double x = scalar("Rotation", lo, 0), y = scalar("Rotation", hi, 0);
			if (x > y) {
				std::swap(x, y);
				warning("Rotation", lo, std::to_string(x) + "," + std::to_string(y));
			}
			if (phase) {
				const double reduced = std::remainder(x, 360.);
				y = (y - x) + reduced;
				x = reduced;
			}
			a = float(x * radians);
			b = float(y * radians);
		};
		range("RandomAngleMin", "RandomAngleMax", c.randomMin, c.randomMax, true);
		range("AngularVelocityMin", "AngularVelocityMax", c.velocityMin, c.velocityMax, false);
		c.threshold = float(scalar("Orientation", "VelocityThreshold", .0001));
		if (!(c.threshold > 0)) {
			c.threshold = .0001f;
			warning("Orientation", "VelocityThreshold", "0.0001");
		}
		return c;
	}
}
