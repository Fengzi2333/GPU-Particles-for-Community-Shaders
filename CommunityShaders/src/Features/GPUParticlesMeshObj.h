#pragma once
#include "GPUParticlesMeshAsset.h"

#include <charconv>
#include <functional>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <unordered_map>

namespace GPUParticlesMesh::Asset
{
	// ParseObj exposes unresolved dependencies explicitly; ImportObj is the complete
	// transaction and refuses missing libraries, missing used materials or conflicts.
	struct ObjDocument
	{
		Data data;
		std::vector<std::string> materialLibraries;
		std::vector<std::uint32_t> requiredMaterialSlots;  // Includes explicit usemtl default.
	};
	using LoadText = std::function<Result<std::string>(std::string_view rootRelativePath)>;
	// Complete owned replacements are resolved before source material semantics are consumed.
	using MaterialReplacement = std::function<const MaterialSource*(std::string_view stableMaterialName)>;
	inline constexpr std::uint64_t MaximumPolygonWork = 1'000'000'000'000ull;

	namespace ObjDetail
	{
		struct Rejected { Error error; };
		[[noreturn]] inline void Reject(ErrorCode code, std::string message, std::size_t line = 0) { throw Rejected{ { code, line, std::move(message) } }; }
		struct Budget : std::pmr::memory_resource
		{
			std::size_t used = 0, limit;
			explicit Budget(std::size_t maximum, std::size_t input) : limit(maximum) { Charge(input); }
			// Monotonic charging is a conservative upper bound on peak live memory,
			// including vector growth overlap and all parser hash node allocations.
			void Charge(std::size_t bytes) { if (used > limit || bytes > limit - used) Reject(ErrorCode::Memory, "Parser CPU allocation budget"); used += bytes; }
			void Count(std::size_t count, std::size_t stride) { if (count > SIZE_MAX / stride) Reject(ErrorCode::Limit, "Allocation multiplication overflow"); Charge(count * stride); }
			void* do_allocate(std::size_t bytes, std::size_t alignment) override { Charge(bytes); Charge(64); return std::pmr::new_delete_resource()->allocate(bytes, alignment); }
			void do_deallocate(void* p, std::size_t n, std::size_t alignment) override { std::pmr::new_delete_resource()->deallocate(p, n, alignment); }
			bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
			template <class T> void Grow(std::vector<T>& values, std::size_t needed, std::size_t maximum)
			{
				if (needed > maximum) Reject(ErrorCode::Limit, "Output count limit");
				if (needed <= values.capacity()) return;
				const auto capacity = std::max(needed, std::min(maximum, values.capacity() <= maximum / 2 ? std::max<std::size_t>(8, values.capacity() * 2) : maximum));
				if (capacity > SIZE_MAX / sizeof(T)) Reject(ErrorCode::Limit, "Allocation multiplication overflow");
				Charge(capacity * sizeof(T)); Charge(64); values.reserve(capacity);
			}
			std::string Copy(std::string_view value) { Charge(value.size()); Charge(65); return std::string(value); }
		};
		inline std::string_view Trim(std::string_view value)
		{
			while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r')) value.remove_prefix(1);
			while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) value.remove_suffix(1);
			return value;
		}
		inline std::string_view Token(std::string_view& value)
		{
			value = Trim(value); const auto end = value.find_first_of(" \t\r");
			const auto token = value.substr(0, end); value = end == value.npos ? std::string_view{} : value.substr(end); return token;
		}
		inline float Number(std::string_view value, std::size_t line)
		{
			if (!value.empty() && value.front() == '+') value.remove_prefix(1);
			float number{}; auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
			if (value.empty() || error != std::errc{} || end != value.data() + value.size()) Reject(ErrorCode::Syntax, "Invalid/overflowed number", line);
			if (!std::isfinite(number)) Reject(ErrorCode::NonFinite, "Nonfinite number", line);
			return number;
		}
		inline std::int64_t Integer(std::string_view value, std::size_t line)
		{
			if (!value.empty() && value.front() == '+') value.remove_prefix(1);
			std::int64_t number{}; auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
			if (value.empty() || error != std::errc{} || end != value.data() + value.size()) Reject(ErrorCode::Index, "Invalid/overflowed index", line);
			return number;
		}
		template <class Function> void Lines(std::string_view text, const Limits& limits, Function function)
		{
			if (text.size() > limits.fileBytes) Reject(ErrorCode::Limit, "File byte limit");
			std::size_t line = 0;
			while (!text.empty()) {
				++line; const auto end = text.find('\n'); auto record = text.substr(0, end);
				if (record.size() > limits.lineBytes) Reject(ErrorCode::Limit, "Line byte limit", line);
				if (record.find('\0') != record.npos) Reject(ErrorCode::Syntax, "Embedded NUL", line);
				record = Trim(record.substr(0, record.find('#')));
				if (!record.empty()) { auto command = Token(record); function(command, Trim(record), line); }
				text = end == text.npos ? std::string_view{} : text.substr(end + 1);
			}
		}
		inline Float3 Triple(std::string_view& rest, std::size_t line)
		{
			Float3 value; for (auto& v : value) v = Number(Token(rest), line); return value;
		}
		inline void End(std::string_view rest, std::size_t line) { if (!Trim(rest).empty()) Reject(ErrorCode::Syntax, "Unexpected extra field", line); }
		struct Corner { std::uint32_t position{}, uv = UINT32_MAX, normal = UINT32_MAX; };
		inline std::uint32_t Index(std::string_view token, std::size_t count, std::size_t line)
		{
			const auto index = Integer(token, line);
			if (!index || index == INT64_MIN || (index > 0 && static_cast<std::uint64_t>(index) > count) || (index < 0 && static_cast<std::uint64_t>(-index) > count)) Reject(ErrorCode::Index, "OBJ index outside declared attributes", line);
			return static_cast<std::uint32_t>(index > 0 ? index - 1 : static_cast<std::int64_t>(count) + index);
		}
		inline Corner ParseCorner(std::string_view token, std::size_t positions, std::size_t uvs, std::size_t normals, std::size_t line)
		{
			Corner result; const auto first = token.find('/'); result.position = Index(token.substr(0, first), positions, line);
			if (first == token.npos) return result;
			token.remove_prefix(first + 1); const auto second = token.find('/'); const auto uv = token.substr(0, second);
			if (!uv.empty()) result.uv = Index(uv, uvs, line);
			if (second != token.npos) { token.remove_prefix(second + 1); if (token.empty() || token.find('/') != token.npos) Reject(ErrorCode::Syntax, "Malformed face corner", line); result.normal = Index(token, normals, line); }
			else if (uv.empty()) Reject(ErrorCode::Syntax, "Missing texture index", line);
			return result;
		}
		struct Point { double x, y; };
		inline double Orient(Point a, Point b, Point c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }
		inline bool Intersects(Point a, Point b, Point c, Point d, double epsilon)
		{
			const double p = Orient(a, b, c), q = Orient(a, b, d), r = Orient(c, d, a), s = Orient(c, d, b);
			auto on = [epsilon](Point a, Point b, Point c, double orientation) { return std::abs(orientation) <= epsilon && c.x >= std::min(a.x, b.x) - epsilon && c.x <= std::max(a.x, b.x) + epsilon && c.y >= std::min(a.y, b.y) - epsilon && c.y <= std::max(a.y, b.y) + epsilon; };
			return ((p > epsilon && q < -epsilon) || (p < -epsilon && q > epsilon)) && ((r > epsilon && s < -epsilon) || (r < -epsilon && s > epsilon)) || on(a, b, c, p) || on(a, b, d, q) || on(c, d, a, r) || on(c, d, b, s);
		}
		// Planar simple polygons only. Work is bounded before each quadratic/cubic
		// operation, independently of byte limits (hostile giant face protection).
		inline std::pmr::vector<std::array<std::uint32_t, 3>> Triangulate(std::span<const Corner> corners, std::span<const Float3> positions, Budget& budget, std::uint64_t& work, std::uint64_t workLimit, std::size_t line)
		{
			auto tick = [&]() { if (++work > workLimit) Reject(ErrorCode::Limit, "Polygon operation limit", line); };
			const auto count = corners.size();
			std::pmr::vector<Point> projected(&budget); projected.reserve(count);
			std::pmr::vector<std::uint32_t> remaining(&budget); remaining.reserve(count);
			std::pmr::vector<std::array<std::uint32_t, 3>> triangles(&budget); triangles.reserve(count - 2);
			std::array<double, 3> n{}; double scale = 0;
			const auto origin = positions[corners[0].position];
			for (std::size_t i = 0; i < count; ++i) {
				const auto a = positions[corners[i].position], b = positions[corners[(i + 1) % count].position];
				for (int k = 0; k < 3; ++k) { n[k] += (double(a[(k + 1) % 3]) - b[(k + 1) % 3]) * (double(a[(k + 2) % 3]) + b[(k + 2) % 3]); scale = std::max(scale, std::abs(double(a[k]) - origin[k])); }
			}
			const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
			if (!(length > scale * scale * 1e-12)) Reject(ErrorCode::Degenerate, "Polygon has zero/unstable area", line);
			const int axis = static_cast<int>(std::max_element(n.begin(), n.end(), [](double a, double b) { return std::abs(a) < std::abs(b); }) - n.begin());
			for (std::size_t i = 0; i < count; ++i) {
				auto p = positions[corners[i].position]; double distance = 0; for (int k = 0; k < 3; ++k) distance += (double(p[k]) - origin[k]) * n[k] / length;
				if (std::abs(distance) > scale * 1e-5) Reject(ErrorCode::NonPlanar, "Nonplanar polygon", line);
				projected.push_back({ double(p[(axis + 1) % 3]) - origin[(axis + 1) % 3], double(p[(axis + 2) % 3]) - origin[(axis + 2) % 3] }); remaining.push_back(static_cast<std::uint32_t>(i));
			}
			const double epsilon = scale * scale * 1e-12;
			double area = 0;
			for (std::size_t i = 0; i < count; ++i) {
				auto a = projected[i], b = projected[(i + 1) % count]; area += a.x * b.y - a.y * b.x;
				if (std::hypot(a.x - b.x, a.y - b.y) <= scale * 1e-12) Reject(ErrorCode::Degenerate, "Repeated/zero polygon edge", line);
				for (std::size_t j = i + 1; j < count; ++j) {
					tick(); if (j == i + 1 || (i == 0 && j == count - 1)) continue;
					if (Intersects(a, b, projected[j], projected[(j + 1) % count], epsilon)) Reject(ErrorCode::SelfIntersection, "Self-intersecting polygon", line);
				}
			}
			const double direction = area > 0 ? 1 : -1;
			while (remaining.size() > 3) {
				bool found = false;
				for (std::size_t i = 0; i < remaining.size(); ++i) {
					const auto a = remaining[(i + remaining.size() - 1) % remaining.size()], b = remaining[i], c = remaining[(i + 1) % remaining.size()]; tick();
					if (direction * Orient(projected[a], projected[b], projected[c]) <= epsilon) continue;
					bool contains = false;
					for (auto p : remaining) { tick(); if (p == a || p == b || p == c) continue; if (direction * Orient(projected[a], projected[b], projected[p]) >= -epsilon && direction * Orient(projected[b], projected[c], projected[p]) >= -epsilon && direction * Orient(projected[c], projected[a], projected[p]) >= -epsilon) { contains = true; break; } }
					if (contains) continue;
					triangles.push_back({ a, b, c }); remaining.erase(remaining.begin() + i); found = true; break;
				}
				if (!found) Reject(ErrorCode::Triangulation, "Cannot reliably triangulate polygon", line);
			}
			if (direction * Orient(projected[remaining[0]], projected[remaining[1]], projected[remaining[2]]) <= epsilon) Reject(ErrorCode::Degenerate, "Degenerate final ear", line);
			triangles.push_back({ remaining[0], remaining[1], remaining[2] }); return triangles;
		}
		struct Key
		{
			std::uint32_t position, uv, normal; std::uint64_t smoothing;
			bool operator==(const Key&) const = default;
		};
		struct KeyHash { std::size_t operator()(const Key& key) const { auto h = std::size_t(key.smoothing); for (auto x : { key.position, key.uv, key.normal }) h ^= x + 0x9e3779b9 + (h << 6) + (h >> 2); return h; } };
	}

	/// Parse OBJ text, retaining every contiguous group/material segment. Generated
	/// normals are area weighted by position+smoothing group, independent of UV seams;
	/// s off uses one normal domain per original polygon. Explicit vn wins.
	/// Slot zero is a reserved implicit white material (counts against the material cap);
	/// authored usemtl slots start at one, even when their authored name is "default".
	inline Result<ObjDocument> ParseObj(std::string_view text, SourceIdentity source, const Limits& limits = {}, std::uint64_t polygonWorkLimit = 64'000'000)
	{
		using namespace ObjDetail;
		try {
			if (text.size() > limits.fileBytes) return Fail(ErrorCode::Limit, "OBJ file byte limit");
			Budget budget(limits.cpuBytes, text.size()); budget.Charge(4096); budget.Count(source.path.capacity() + 1, 2); budget.Charge(source.format.capacity() + 65);
			if (!Paths::SafeRelative(source.path)) return Fail(ErrorCode::Path, "Unsafe OBJ source path");
			ObjDocument result; result.data.source = std::move(source); result.data.source.format = "OBJ";
			std::pmr::vector<Float3> positions(&budget), normals(&budget);
			std::pmr::vector<Float2> uvs(&budget);
			std::pmr::vector<Float4> colors(&budget);
			std::pmr::vector<Corner> corners(&budget);
			std::pmr::unordered_map<Key, std::uint32_t, KeyHash> vertices(&budget);
			std::pmr::unordered_map<Key, Float3, KeyHash> generatedNormals(&budget);
			std::pmr::vector<Key> vertexKeys(&budget);
			std::uint64_t smoothing = 0, face = 0, work = 0;
			std::string_view group = "default", object;
			std::uint32_t material = 0;
			budget.Grow(result.data.materials, 1, limits.materials); result.data.materials.push_back(MaterialSource{}); result.data.materials.back().name = "default";
			auto attributeRoom = [&](std::size_t count) { if (count >= limits.vertices || count >= UINT32_MAX) Reject(ErrorCode::Limit, "OBJ attribute count limit"); };
			Lines(text, limits, [&](std::string_view command, std::string_view rest, std::size_t line) {
				if (command == "v") {
					attributeRoom(positions.size()); const auto position = Triple(rest, line); Float4 color{ 1, 1, 1, 1 };
					// Common RGB/RGBA extension; homogeneous coordinates remain explicit.
					std::array<float, 4> extra{}; std::size_t n = 0;
					while (!Trim(rest).empty()) { if (n == 4) Reject(ErrorCode::Syntax, "Too many vertex fields", line); extra[n++] = Number(Token(rest), line); }
					Float3 p = position;
					if (n == 1) { if (extra[0] == 0) Reject(ErrorCode::Degenerate, "Zero homogeneous vertex coordinate", line); for (auto& v : p) v /= extra[0]; if (!Detail::Finite(p)) Reject(ErrorCode::NonFinite, "Homogeneous position overflow", line); }
					else if (n == 3 || n == 4) { for (std::size_t i = 0; i < n; ++i) { if (extra[i] < 0 || extra[i] > 1) Reject(ErrorCode::Syntax, "Vertex color outside [0,1]", line); color[i] = extra[i]; } result.data.hasVertexColors = true; }
					else if (n != 0) Reject(ErrorCode::Syntax, "Ambiguous vertex fields", line);
					positions.push_back(p); colors.push_back(color);
				} else if (command == "vt") {
					attributeRoom(uvs.size()); Float2 uv{ Number(Token(rest), line), 0 }; if (!Trim(rest).empty()) uv[1] = Number(Token(rest), line); if (!Trim(rest).empty()) { if (Number(Token(rest), line) != 0) Reject(ErrorCode::Unsupported, "Nonzero third texture coordinate", line); } End(rest, line); uvs.push_back(uv);
				} else if (command == "vn") {
					attributeRoom(normals.size()); auto normal = Triple(rest, line); End(rest, line); if (!Detail::Unit(normal)) Reject(ErrorCode::Degenerate, "Zero normal", line); normals.push_back(normal);
				} else if (command == "s") {
					auto token = Token(rest); End(rest, line); if (token == "off" || token == "0") smoothing = 0; else if (token == "on") smoothing = 1; else { auto n = Integer(token, line); if (n <= 0) Reject(ErrorCode::Syntax, "Invalid smoothing group", line); smoothing = static_cast<std::uint64_t>(n); }
				} else if (command == "g" || command == "o") {
					if (rest.empty()) rest = "default"; if (command == "g") group = rest; else object = rest;
				} else if (command == "usemtl") {
					if (rest.empty()) Reject(ErrorCode::Material, "Empty usemtl", line);
					auto it = std::find_if(result.data.materials.begin() + 1, result.data.materials.end(), [&](const auto& m) { return m.name == rest; });
					if (it == result.data.materials.end()) { budget.Grow(result.data.materials, result.data.materials.size() + 1, limits.materials); MaterialSource m; m.name = budget.Copy(rest); result.data.materials.push_back(std::move(m)); material = static_cast<std::uint32_t>(result.data.materials.size() - 1); }
					else material = static_cast<std::uint32_t>(it - result.data.materials.begin());
					if (std::find(result.requiredMaterialSlots.begin(), result.requiredMaterialSlots.end(), material) == result.requiredMaterialSlots.end()) { budget.Grow(result.requiredMaterialSlots, result.requiredMaterialSlots.size() + 1, limits.materials); result.requiredMaterialSlots.push_back(material); }
				} else if (command == "mtllib") {
					if (rest.empty()) Reject(ErrorCode::Material, "Empty mtllib", line);
					while (!Trim(rest).empty()) { auto reference = Token(rest); budget.Count(result.data.source.path.size() + reference.size() + 65, 4); auto path = ResolvePath(result.data.source.path, reference); if (!path) throw Rejected{ path.error() }; budget.Grow(result.materialLibraries, result.materialLibraries.size() + 1, limits.materials); result.materialLibraries.push_back(std::move(*path)); }
				} else if (command == "f") {
					corners.clear(); ++face;
					while (!Trim(rest).empty()) { if ((corners.size() >= 2 && corners.size() - 2 >= limits.triangles) || corners.size() >= UINT32_MAX) Reject(ErrorCode::Limit, "Face corner limit", line); corners.push_back(ParseCorner(Token(rest), positions.size(), uvs.size(), normals.size(), line)); }
					if (corners.size() < 3) Reject(ErrorCode::Degenerate, "Face needs three corners", line);
					if (corners.size() - 2 > limits.triangles - result.data.indices.size() / 3) Reject(ErrorCode::Limit, "OBJ triangle limit", line);
					auto triangles = Triangulate(corners, positions, budget, work, polygonWorkLimit, line);
					budget.Count(object.size() + group.size() + 65, 4);
					std::string name = object.empty() ? std::string(group) : std::string(object) + "/" + std::string(group);
					if (result.data.submeshes.empty() || result.data.submeshes.back().name != name || result.data.submeshes.back().materialSlot != material) {
						budget.Grow(result.data.submeshes, result.data.submeshes.size() + 1, limits.submeshes); result.data.submeshes.push_back({ std::move(name), static_cast<std::uint32_t>(result.data.indices.size()), 0, material });
					}
					for (const auto& triangle : triangles) {
						Float3 n = Detail::Cross(Detail::Sub(positions[corners[triangle[1]].position], positions[corners[triangle[0]].position]), Detail::Sub(positions[corners[triangle[2]].position], positions[corners[triangle[0]].position]));
						for (auto cornerIndex : triangle) {
							const auto c = corners[cornerIndex]; const auto domain = c.normal != UINT32_MAX ? 0 : (smoothing ? smoothing : (face | (1ull << 63)));
							Key key{ c.position, c.uv, c.normal, domain };
							auto found = vertices.find(key);
							if (found == vertices.end()) {
								budget.Grow(result.data.vertices, result.data.vertices.size() + 1, limits.vertices); const auto index = static_cast<std::uint32_t>(result.data.vertices.size()); Vertex vertex; vertex.position = positions[c.position]; vertex.color = colors[c.position]; if (c.uv != UINT32_MAX) vertex.uv = uvs[c.uv]; if (c.normal != UINT32_MAX) vertex.normal = normals[c.normal]; result.data.vertices.push_back(vertex); vertexKeys.push_back(key); found = vertices.emplace(key, index).first;
							}
							if (c.normal == UINT32_MAX) { Key normalKey{ c.position, 0, 0, domain }; auto& sum = generatedNormals[normalKey]; for (int k = 0; k < 3; ++k) sum[k] += n[k]; }
							budget.Grow(result.data.indices, result.data.indices.size() + 1, std::min<std::size_t>(UINT32_MAX, limits.triangles > UINT32_MAX / 3 ? UINT32_MAX : limits.triangles * 3)); result.data.indices.push_back(found->second); ++result.data.submeshes.back().indexCount;
						}
						budget.Grow(result.data.triangleMaterials, result.data.triangleMaterials.size() + 1, limits.triangles); result.data.triangleMaterials.push_back(material);
					}
				} else if (command == "l" || command == "p" || command == "curv" || command == "surf" || command == "cstype" || command == "call") Reject(ErrorCode::Unsupported, "Non-static-triangle OBJ statement", line);
				else Reject(ErrorCode::Unsupported, "Unknown OBJ statement: " + std::string(command.substr(0, 64)), line);
			});
			for (std::size_t i = 0; i < vertexKeys.size(); ++i) if (vertexKeys[i].normal == UINT32_MAX) { auto key = vertexKeys[i]; key.uv = key.normal = 0; auto n = generatedNormals.at(key); if (!Detail::Unit(n)) Reject(ErrorCode::Degenerate, "Cannot generate smoothing normal"); result.data.vertices[i].normal = n; }
			// Parser allocations stay live during normalization; subtract their complete
			// conservative charge rather than pretending the output is the only memory.
			Limits normalizationLimits = limits; normalizationLimits.cpuBytes = limits.cpuBytes - budget.used;
			auto normalized = Normalize(std::move(result.data), normalizationLimits); if (!normalized) return std::unexpected(normalized.error()); result.data = std::move(*normalized); return result;
		} catch (const Rejected& failure) { return std::unexpected(failure.error); } catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "OBJ allocation failed"); } catch (const std::length_error&) { return Fail(ErrorCode::Limit, "OBJ container length overflow"); }
	}

	/// MTL whitelist: Kd/d/Tr/Ke, map_Kd/map_d/map_Ke, norm (tangent normal),
	/// and explicit Pm/Pr/map_Pm/map_Pr/map_AO. Ns/Ks/illum/Ni are not PBR.
	/// Texture option syntax is rejected, not silently stripped or misinterpreted.
	inline Result<std::vector<MaterialSource>> ParseMtl(std::string_view text, std::string_view sourcePath, const Limits& limits = {}, const MaterialReplacement& replacement = {})
	{
		using namespace ObjDetail;
		try {
			if (text.size() > limits.fileBytes) return Fail(ErrorCode::Limit, "MTL file byte limit");
			Budget budget(limits.cpuBytes, text.size()); budget.Charge(4096); budget.Count(sourcePath.size() + 65, 2);
			if (!Paths::SafeRelative(sourcePath)) return Fail(ErrorCode::Path, "Unsafe MTL source");
			std::vector<MaterialSource> materials;
			Lines(text, limits, [&](std::string_view command, std::string_view rest, std::size_t line) {
				if (command == "newmtl") {
					if (rest.empty()) Reject(ErrorCode::Material, "Empty material name", line);
					if (std::any_of(materials.begin(), materials.end(), [&](const auto& m) { return m.name == rest; })) Reject(ErrorCode::Material, "Duplicate material name", line);
					budget.Grow(materials, materials.size() + 1, limits.materials); MaterialSource m; m.name = budget.Copy(rest); materials.push_back(std::move(m)); return;
				}
				if (materials.empty()) Reject(ErrorCode::Material, "MTL field before newmtl", line);
				auto& m = materials.back();
				// Lines/newmtl still enforce NUL, byte, line, count and duplicate protection.
				// Only the replaced material's unconsumed field semantics/dependencies are ignored.
				if (replacement && replacement(m.name)) return;
				if (command == "Kd" || command == "Ke") {
					auto value = Triple(rest, line); End(rest, line); for (auto x : value) if (x < 0 || (command == "Kd" && x > 1)) Reject(ErrorCode::Material, "Color outside whitelist range", line);
					if (command == "Ke") m.emission = value; else for (int k = 0; k < 3; ++k) m.baseColor[k] = value[k];
				} else if (command == "d" || command == "Tr" || command == "Pm" || command == "Pr") {
					auto value = Number(Token(rest), line); End(rest, line); if (value < 0 || value > 1) Reject(ErrorCode::Material, "Scalar outside [0,1]", line);
					if (command == "d") m.baseColor[3] = value; else if (command == "Tr") m.baseColor[3] = 1 - value; else { m.explicitMetallicRoughness = true; if (command == "Pm") m.metallic = value; else m.roughness = value; }
				} else if (command == "map_Kd" || command == "map_d" || command == "map_Ke" || command == "norm" || command == "map_Pm" || command == "map_Pr" || command == "map_AO") {
					if (rest.empty() || rest.front() == '-') Reject(ErrorCode::Unsupported, "Missing texture or unsupported MTL texture options", line);
					budget.Count(sourcePath.size() + rest.size() + 65, 4);
					auto path = ResolvePath(sourcePath, rest); if (!path) throw Rejected{ path.error() };
					TextureSource* texture = command == "map_Kd" ? &m.baseColorTexture : command == "map_d" ? &m.opacityTexture : command == "map_Ke" ? &m.emissionTexture : command == "map_Pm" ? &m.metallicTexture : command == "map_Pr" ? &m.roughnessTexture : command == "map_AO" ? &m.ambientOcclusionTexture : &m.normalTexture;
					texture->path = std::move(*path); if (command == "map_Pm" || command == "map_Pr") m.explicitMetallicRoughness = true;
				} else if (command == "Ns" || command == "Ni" || command == "illum") { Number(Token(rest), line); End(rest, line); }
				else if (command == "Ks" || command == "Ka" || command == "Tf") { Triple(rest, line); End(rest, line); }
				else Reject(ErrorCode::Unsupported, "MTL statement outside whitelist: " + std::string(command.substr(0, 64)), line);
			});
			if (materials.empty()) return Fail(ErrorCode::Empty, "Empty material library"); return materials;
		} catch (const Rejected& failure) { return std::unexpected(failure.error); } catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "MTL allocation failed"); } catch (const std::length_error&) { return Fail(ErrorCode::Limit, "MTL container length overflow"); }
	}

	/// Complete OBJ+MTL import; callback owns safe physical opening and file-byte
	/// prechecks BEFORE allocating its returned text. No disk or game API is used here.
	/// polygonWorkLimit is cumulative for this transaction, in [1, MaximumPolygonWork].
	inline Result<Data> ImportObj(std::string_view text, SourceIdentity source, const LoadText& load, const Limits& limits = {}, const MaterialReplacement& replacement = {}, std::uint64_t polygonWorkLimit = 64'000'000)
	{
		using namespace ObjDetail;
		try {
			if (!polygonWorkLimit || polygonWorkLimit > MaximumPolygonWork) return Fail(ErrorCode::Limit, "Invalid OBJ polygon work limit");
			auto parsed = ParseObj(text, std::move(source), limits, polygonWorkLimit); if (!parsed) return std::unexpected(parsed.error());
			Budget budget(limits.cpuBytes, text.size()); budget.Charge(4096);
			auto storage = StorageBytes(parsed->data, limits.cpuBytes); if (!storage) return std::unexpected(storage.error()); budget.Charge(*storage);
			budget.Count(parsed->materialLibraries.capacity(), sizeof(std::string)); budget.Count(parsed->requiredMaterialSlots.capacity(), 4);
			for (const auto& path : parsed->materialLibraries) budget.Charge(path.capacity() + 65);
			std::vector<MaterialSource> loaded;
			const bool allReplaced = replacement && (parsed->requiredMaterialSlots.empty() ?
				replacement(parsed->data.materials[0].name) != nullptr :
				std::all_of(parsed->requiredMaterialSlots.begin(), parsed->requiredMaterialSlots.end(),
					[&](std::uint32_t slot) { return replacement(parsed->data.materials[slot].name) != nullptr; }));
			// With complete coverage the libraries are not consumed at all (including missing
			// libraries). ParseObj has already validated every authored mtllib path/count.
			for (const auto& path : parsed->materialLibraries) {
				if (allReplaced) break;
				if (!load) return Fail(ErrorCode::Material, "MTL loader required");
				auto content = load(path); if (!content) return std::unexpected(content.error());
				if (content->size() > limits.fileBytes) return Fail(ErrorCode::Limit, "Loaded MTL file byte limit");
				budget.Charge(content->capacity() + 65);
				Limits remaining = limits; remaining.cpuBytes = limits.cpuBytes - budget.used;
				auto materials = ParseMtl(*content, path, remaining, replacement); if (!materials) return std::unexpected(materials.error());
				budget.Count(materials->capacity(), sizeof(MaterialSource));
				for (const auto& m : *materials) {
					budget.Charge(m.name.capacity() + 65);
					for (const auto* texture : { &m.baseColorTexture, &m.opacityTexture, &m.emissionTexture, &m.normalTexture, &m.metallicTexture, &m.roughnessTexture, &m.ambientOcclusionTexture }) budget.Charge(texture->path.capacity() + 65);
				}
				for (auto& m : *materials) {
					if (std::any_of(loaded.begin(), loaded.end(), [&](const auto& old) { return old.name == m.name; })) return Fail(ErrorCode::Material, "Duplicate material across libraries");
					budget.Grow(loaded, loaded.size() + 1, limits.materials); loaded.push_back(std::move(m));
				}
			}
			for (std::size_t slot = 0; slot < parsed->data.materials.size(); ++slot) {
				auto& destinationSlot = parsed->data.materials[slot];
				if (replacement) if (const auto* mapped = replacement(destinationSlot.name)) {
					if (mapped->name.size() > limits.lineBytes) return Fail(ErrorCode::Limit, "Replacement material name length limit");
					budget.Count(mapped->name.size() + destinationSlot.name.size() + 130, 2);
					for (const auto* texture : { &mapped->baseColorTexture, &mapped->opacityTexture, &mapped->emissionTexture, &mapped->normalTexture, &mapped->metallicTexture, &mapped->roughnessTexture, &mapped->ambientOcclusionTexture }) {
						if (texture->path.size() > limits.lineBytes) return Fail(ErrorCode::Limit, "Replacement texture path length limit");
						budget.Count(texture->path.size() + 65, 2);
					}
					const auto name = destinationSlot.name; destinationSlot = *mapped; destinationSlot.name = name; continue;
				}
				// Slot zero is the implicit white material, never an authored usemtl.
				if (slot == 0) continue;
				auto& destination = parsed->data.materials[slot]; auto material = std::find_if(loaded.begin(), loaded.end(), [&](const auto& m) { return m.name == destination.name; });
				if (material != loaded.end()) destination = std::move(*material);
				else if (std::find(parsed->requiredMaterialSlots.begin(), parsed->requiredMaterialSlots.end(), static_cast<std::uint32_t>(slot)) != parsed->requiredMaterialSlots.end()) return Fail(ErrorCode::Material, "Unresolved used material: " + destination.name.substr(0, 128));
			}
			if (auto valid = Validate(parsed->data, limits); !valid) return std::unexpected(valid.error());
			return std::move(parsed->data);
		} catch (const Rejected& failure) { return std::unexpected(failure.error); } catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "OBJ material transaction allocation failed"); } catch (const std::length_error&) { return Fail(ErrorCode::Limit, "OBJ material transaction length overflow"); } catch (const std::exception&) { return Fail(ErrorCode::Path, "OBJ dependency loader threw an exception"); }
	}
}
