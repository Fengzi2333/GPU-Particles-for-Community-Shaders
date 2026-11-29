#pragma once

#include "GPUParticlesMeshAsset.h"
#include <bit>
#include <cstring>
#include <span>

namespace GPUParticlesMesh::Nif
{
	using namespace Asset;
	/// ASCII case-insensitive extension check, independent of configuration parsing.
	inline constexpr bool HasNifExtension(std::string_view path)
	{
		if (path.size() < 4) return false;
		const auto extension = path.substr(path.size() - 4);
		return extension[0] == '.' && (extension[1] == 'n' || extension[1] == 'N') &&
			(extension[2] == 'i' || extension[2] == 'I') && (extension[3] == 'f' || extension[3] == 'F');
	}
	// Whitelist: position, UV0, normal, tangent, optional color, full precision.
	struct Layout
	{
		std::uint32_t stride{}, uv{}, normal{}, bitangent{}, color{};
		bool fullPrecision{}, colors{};
	};
	/// Decode the actual descriptor stride; reject extra streams and overlapping attributes.
	inline Result<Layout> Describe(std::uint64_t descriptor)
	{
		const auto flags = descriptor >> 44;
		constexpr std::uint64_t required = 1 | 2 | 8 | 16, allowed = required | 32 | 1024;
		if ((flags & required) != required || (flags & ~allowed) || (descriptor & ((0xFull << 40) | 0xF0ull))) return Fail(ErrorCode::Unsupported, "NIF descriptor flags/stream unsupported");
		Layout l;
		l.stride = static_cast<std::uint32_t>(descriptor & 15) * 4;
		l.fullPrecision = (flags & 1024) != 0; l.colors = (flags & 32) != 0;
		auto offset = [descriptor](unsigned attribute) { return static_cast<std::uint32_t>((descriptor >> (4 * attribute + 2)) & 0x3C); };
		l.uv = offset(1); l.normal = offset(3); l.bitangent = offset(4); l.color = offset(5);
		std::array<bool, 60> used{};
		auto occupy = [&](unsigned begin, unsigned length) {
			if (!l.stride || begin > l.stride || length > l.stride - begin) return false;
			for (unsigned i = begin; i < begin + length; ++i) { if (used[i]) return false; used[i] = true; }
			return true;
		};
		if (!occupy(0, l.fullPrecision ? 16 : 8) || !occupy(l.uv, 4) || !occupy(l.normal, 4) || !occupy(l.bitangent, 4) || (l.colors && !occupy(l.color, 4))) return Fail(ErrorCode::Unsupported, "NIF descriptor attribute overlap/range");
		return l;
	}
	inline float Half(std::uint16_t h)
	{
		const auto sign = std::uint32_t(h & 0x8000) << 16;
		const auto exponent = (h >> 10) & 31; const auto mantissa = h & 1023;
		if (!exponent) return std::copysign(std::ldexp(static_cast<float>(mantissa), -24), sign ? -1.0f : 1.0f);
		return std::bit_cast<float>(sign | (exponent == 31 ? 0x7F800000u : (std::uint32_t(exponent) + 112) << 23) | (std::uint32_t(mantissa) << 13));
	}
	template<class T> inline T Read(std::span<const std::byte> bytes, std::size_t offset) { T value; std::memcpy(&value, bytes.data() + offset, sizeof value); return value; }
	struct Transform
	{
		std::array<Float3, 3> rotation{ Float3{1,0,0}, Float3{0,1,0}, Float3{0,0,1} };
		Float3 translation{};
		float scale = 1;
	};
	inline Float3 Direction(const Transform& t, Float3 v)
	{
		Float3 out{}; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) out[i] += t.rotation[i][j] * v[j]; return out;
	}
	/// Parent * local, including root; neither world nor previousWorld is consumed.
	inline Transform Compose(const Transform& parent, const Transform& local)
	{
		Transform out; out.scale = parent.scale * local.scale;
		for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) { out.rotation[i][j] = 0; for (int k = 0; k < 3; ++k) out.rotation[i][j] += parent.rotation[i][k] * local.rotation[k][j]; }
		out.translation = Direction(parent, local.translation);
		for (int i = 0; i < 3; ++i) out.translation[i] = out.translation[i] * parent.scale + parent.translation[i];
		return out;
	}
	inline bool ValidTransform(const Transform& t)
	{
		if (!std::isfinite(t.scale) || t.scale == 0 || !Detail::Finite(t.translation)) return false;
		for (int i = 0; i < 3; ++i) { if (!Detail::Finite(t.rotation[i])) return false; for (int j = 0; j < 3; ++j) if (std::abs(Detail::Dot(t.rotation[i], t.rotation[j]) - (i == j ? 1 : 0)) > 0.001) return false; }
		return Detail::Dot(Detail::Cross(t.rotation[0], t.rotation[1]), t.rotation[2]) > 0.999;
	}
	struct PackedShape
	{
		std::span<const std::byte> vertices, indices;
		std::uint64_t descriptor{};
		std::uint32_t vertexCount{}, triangleCount{}, vertexByteOffset{}, indexByteOffset{};
		bool index32 = false;
		Transform transform;
		std::string name;
		MaterialSource material;
	};
	/// Append one complete shape to an unpublished transaction. Failure invalidates that transaction.
	inline Result<void> Append(Data& output, const PackedShape& shape, const Limits& limits = {})
	{
		auto layout = Describe(shape.descriptor); if (!layout) return std::unexpected(layout.error());
		const auto& l = *layout;
		const std::uint64_t indexCount = std::uint64_t(shape.triangleCount) * 3;
		if (!shape.vertexCount || !indexCount || output.vertices.size() + std::uint64_t(shape.vertexCount) > limits.vertices || output.indices.size() / 3 + std::uint64_t(shape.triangleCount) > limits.triangles || output.submeshes.size() >= limits.submeshes || output.materials.size() >= limits.materials) return Fail(ErrorCode::Limit, "NIF cumulative count limit");
		const auto vertexEnd = std::uint64_t(shape.vertexByteOffset) + std::uint64_t(shape.vertexCount) * l.stride;
		const auto indexEnd = std::uint64_t(shape.indexByteOffset) + indexCount * (shape.index32 ? 4 : 2);
		if (vertexEnd > shape.vertices.size() || indexEnd > shape.indices.size() || shape.vertexByteOffset % 4 || shape.indexByteOffset % (shape.index32 ? 4 : 2)) return Fail(ErrorCode::Index, "NIF packed byte range truncated/misaligned");
		if (output.vertices.size() + std::uint64_t(shape.vertexCount) > UINT32_MAX || output.indices.size() + indexCount > UINT32_MAX) return Fail(ErrorCode::Limit, "NIF owned index representation limit");
		if (!ValidTransform(shape.transform)) return Fail(ErrorCode::NonFinite, "NIF invalid uniform node transform");
		auto storage = StorageBytes(output, limits.cpuBytes); if (!storage) return std::unexpected(storage.error());
		std::size_t bytes = *storage;
		// Include old capacities and complete new allocations simultaneously (reserve may move).
		if (!Detail::AddBytes(bytes, output.vertices.size() + shape.vertexCount, sizeof(Vertex), limits.cpuBytes) || !Detail::AddBytes(bytes, output.indices.size() + static_cast<std::size_t>(indexCount), 4, limits.cpuBytes) || !Detail::AddBytes(bytes, output.triangleMaterials.size() + shape.triangleCount, 4, limits.cpuBytes) || !Detail::AddBytes(bytes, output.materials.size() + 1, sizeof(MaterialSource), limits.cpuBytes) || !Detail::AddBytes(bytes, output.submeshes.size() + 1, sizeof(Submesh), limits.cpuBytes)) return Fail(ErrorCode::Memory, "NIF decoded CPU peak limit");
		for (const auto* text : { &shape.name, &shape.material.name, &shape.material.baseColorTexture.path, &shape.material.opacityTexture.path, &shape.material.emissionTexture.path, &shape.material.normalTexture.path, &shape.material.metallicTexture.path, &shape.material.roughnessTexture.path, &shape.material.ambientOcclusionTexture.path }) if (text->size() > limits.lineBytes || !Detail::AddBytes(bytes, text->size() + 65, 1, limits.cpuBytes)) return Fail(ErrorCode::Memory, "NIF metadata byte limit");
		try {
			output.vertices.reserve(output.vertices.size() + shape.vertexCount); output.indices.reserve(output.indices.size() + static_cast<std::size_t>(indexCount)); output.triangleMaterials.reserve(output.triangleMaterials.size() + shape.triangleCount); output.materials.reserve(output.materials.size() + 1); output.submeshes.reserve(output.submeshes.size() + 1);
			const auto base = static_cast<std::uint32_t>(output.vertices.size());
			for (std::uint32_t i = 0; i < shape.vertexCount; ++i) {
				const auto begin = shape.vertexByteOffset + std::size_t(i) * l.stride;
				auto scalar = [&](unsigned component) { return l.fullPrecision ? Read<float>(shape.vertices, begin + component * 4) : Half(Read<std::uint16_t>(shape.vertices, begin + component * 2)); };
				auto packed = [&](unsigned offset) { return static_cast<float>(Read<std::uint8_t>(shape.vertices, begin + offset)) / 255.0f; };
				Vertex v; v.position = { scalar(0), scalar(1), scalar(2) };
				v.uv = { Half(Read<std::uint16_t>(shape.vertices, begin + l.uv)), Half(Read<std::uint16_t>(shape.vertices, begin + l.uv + 2)) };
				Float3 n{}, b{}, t{ scalar(3), packed(l.normal + 3) * 2 - 1, packed(l.bitangent + 3) * 2 - 1 };
				for (unsigned k = 0; k < 3; ++k) { n[k] = packed(l.normal + k) * 2 - 1; b[k] = packed(l.bitangent + k) * 2 - 1; }
				if (!Detail::Finite(v.position) || !Detail::Finite(v.uv) || !Detail::Finite(t) || !Detail::Unit(n) || !Detail::Unit(b) || !Detail::Unit(t)) return Fail(ErrorCode::NonFinite, "NIF nonfinite/zero packed frame");
				const auto sign = Detail::Dot(Detail::Cross(n, t), b);
				if (std::abs(sign) < 0.5 || std::abs(Detail::Dot(n, t)) > 0.05) return Fail(ErrorCode::Degenerate, "NIF inconsistent packed tangent frame");
				// Remove UNORM8 quantization error without replacing the authored direction.
				const auto projection = Detail::Dot(n, t);
				for (int k = 0; k < 3; ++k) t[k] -= static_cast<float>(projection * n[k]);
				if (!Detail::Unit(t)) return Fail(ErrorCode::Degenerate, "NIF tangent orthogonalization failed");
				v.position = Direction(shape.transform, v.position); v.normal = Direction(shape.transform, n); t = Direction(shape.transform, t);
				for (int k = 0; k < 3; ++k) { v.position[k] = v.position[k] * shape.transform.scale + shape.transform.translation[k]; if (shape.transform.scale < 0) { v.normal[k] = -v.normal[k]; t[k] = -t[k]; } }
				v.tangent = { t[0], t[1], t[2], (sign < 0 ? -1.0f : 1.0f) * (shape.transform.scale < 0 ? -1.0f : 1.0f) };
				if (l.colors) for (unsigned k = 0; k < 4; ++k) v.color[k] = packed(l.color + k);
				output.vertices.push_back(v);
			}
			const auto slot = static_cast<std::uint32_t>(output.materials.size()), first = static_cast<std::uint32_t>(output.indices.size());
			for (std::uint64_t i = 0; i < indexCount; i += 3) {
				std::array<std::uint32_t, 3> triangle{};
				for (unsigned j = 0; j < 3; ++j) { const auto offset = shape.indexByteOffset + static_cast<std::size_t>(i + j) * (shape.index32 ? 4 : 2); triangle[j] = shape.index32 ? Read<std::uint32_t>(shape.indices, offset) : Read<std::uint16_t>(shape.indices, offset); if (triangle[j] >= shape.vertexCount) return Fail(ErrorCode::Index, "NIF index outside shape vertices"); }
				if (shape.transform.scale < 0) std::swap(triangle[1], triangle[2]);
				for (auto index : triangle) output.indices.push_back(base + index);
				output.triangleMaterials.push_back(slot);
			}
			output.submeshes.push_back({ shape.name, first, static_cast<std::uint32_t>(indexCount), slot }); output.materials.push_back(shape.material); output.hasVertexColors |= l.colors;
			return {};
		} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "NIF decode allocation failed"); }
	}
}
