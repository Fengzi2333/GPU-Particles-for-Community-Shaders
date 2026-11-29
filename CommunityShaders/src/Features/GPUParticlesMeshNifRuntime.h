#pragma once
#include <RE/Skyrim.h>
#include "GPUParticlesMeshNifD3D.h"
#include "../Utils/D3D.h"
#include <functional>
#include <unordered_set>

namespace GPUParticlesMesh::Nif::Runtime
{
	// No inferred IA state: host must prove byte offsets and index format for this shape.
	struct BufferRange { std::uint32_t vertexByteOffset{}, indexByteOffset{}; bool index32 = false; };
	/// Zero offsets are proven only when the whole resources exactly match this shape.
	/// Shared/suballocated engine buffers require a different, independently proven host adapter.
	inline Result<BufferRange> ProveDedicatedBuffers(RE::BSTriShape& shape, const D3D11_BUFFER_DESC& vertices, const D3D11_BUFFER_DESC& indices)
	{
		std::uint64_t descriptor; std::memcpy(&descriptor, &shape.GetGeometryRuntimeData().vertexDesc, sizeof descriptor);
		auto layout = Describe(descriptor); if (!layout) return std::unexpected(layout.error());
		const auto& counts = shape.GetTrishapeRuntimeData();
		if (!counts.vertexCount || !counts.triangleCount || std::uint64_t(counts.vertexCount) * layout->stride != vertices.ByteWidth) return Fail(ErrorCode::Unsupported, "NIF VB is not proved dedicated");
		const auto indexCount = std::uint64_t(counts.triangleCount) * 3;
		if (indexCount * 2 == indices.ByteWidth) return BufferRange{};
		// Static BSTriShape engine contract uses R16 (also reflected by TriShape::rawIndexData).
		// Twice as many bytes alone cannot prove R32 rather than an R16 allocation with padding.
		return Fail(ErrorCode::Unsupported, "NIF IB is not proved dedicated R16; explicit format/range proof required");
	}
	struct Host
	{
		// Validate safe resource names and byte lengths through Skyrim's Data resource namespace.
		// Applies to the model and all consumed textures, whether loose, virtual or packed.
		// This is not a physical-root sandbox or a proof of BSModelDB cache provenance.
		std::function<Result<std::uint64_t>(std::string_view)> validatePath;
		// Explicit content mapping. Unknown shader/material must fail; never cast TruePBR as default.
		std::function<Result<MaterialSource>(RE::BSGeometry&, std::string_view)> mapMaterial;
		std::function<Result<BufferRange>(RE::BSTriShape&, const D3D11_BUFFER_DESC&, const D3D11_BUFFER_DESC&)> proveRange;
	};
	struct Shape
	{
		ComPtr<ID3D11Buffer> vertices, indices;
		std::uint64_t descriptor{};
		std::uint32_t vertexCount{}, triangleCount{};
		Transform transform;
		std::string name;
		MaterialSource material;
		BufferRange range;
	};
	struct Pending
	{
		Pending() = default;
		Pending(const Pending&) = delete;
		Pending& operator=(const Pending&) = delete;
		Pending(Pending&&) = default;
		Pending& operator=(Pending&&) = default;
		RE::NiPointer<RE::NiNode> root;
		std::vector<Shape> shapes;
		SourceIdentity source;
		std::size_t retainedBufferBytes = 0;
		bool consumed = false;
	};
	inline Transform Local(const RE::NiTransform& input)
	{
		Transform output; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) output.rotation[i][j] = input.rotate.entry[i][j];
		output.translation = { input.translate.x, input.translate.y, input.translate.z }; output.scale = input.scale; return output;
	}
	/// DataLoaded-or-later asset-change entry, on a thread where BSModelDB and tree access are legal.
	/// Host must serialize tree access against engine mutation. No D3D context calls here.
	inline Result<Pending> Demand(std::string_view path, std::uint64_t generation, const Host& host, const Limits& limits = {}, std::size_t maxDepth = 64, std::size_t retainedBudget = 256ull * 1024 * 1024)
	{
		if (!host.validatePath || !host.mapMaterial || !host.proveRange || !Paths::SafeRelative(path) || !HasNifExtension(path)) return Fail(ErrorCode::Path, "NIF requires validated relative .nif path and host contracts");
		auto modelBytes = host.validatePath(path); if (!modelBytes) return std::unexpected(modelBytes.error());
		if (!*modelBytes || *modelBytes > limits.fileBytes) return Fail(ErrorCode::Limit, "NIF source file byte limit");
		if (maxDepth > 64 || !limits.submeshes || limits.submeshes > 1024 || limits.materials > 1024) return Fail(ErrorCode::Limit, "NIF runtime depth/material hard limit");
		try {
			Pending pending; pending.source = { std::string(path), "NIF", 1, generation, 0 };
			RE::BSModelDB::DBTraits::ArgsType args{}; args.unk8 = false; args.unkA = false; args.postProcess = false;
			if (RE::BSModelDB::Demand(pending.source.path.c_str(), pending.root, args) != RE::BSResource::ErrorCode::kNone || !pending.root) return Fail(ErrorCode::Unsupported, "NIF BSModelDB Demand failed");
			std::unordered_set<RE::NiAVObject*> visited;
			std::unordered_set<ID3D11Buffer*> buffers;
			std::size_t vertices = 0, triangles = 0, metadataBytes = 0;
			std::function<Result<void>(RE::NiAVObject*, const Transform&, std::size_t)> visit;
			visit = [&](RE::NiAVObject* object, const Transform& parent, std::size_t depth) -> Result<void> {
				if (!object) return {};
				if (depth > maxDepth || !visited.insert(object).second || visited.size() > limits.submeshes * (maxDepth + 1)) return Fail(ErrorCode::Limit, "NIF tree depth/cycle/node limit");
				if (object->GetControllers()) return Fail(ErrorCode::Unsupported, "NIF animation controller rejected");
				const auto local = Local(object->local); if (!ValidTransform(local)) return Fail(ErrorCode::Unsupported, "NIF invalid local transform");
				const auto transform = Compose(parent, local);
				if (auto* geometry = object->AsGeometry()) {
					if (geometry->GetType() != RE::BSGeometry::Type::kTriShape || !geometry->GetRTTI() || std::string_view(geometry->GetRTTI()->GetName()) != "BSTriShape") return Fail(ErrorCode::Unsupported, "NIF geometry type is not static BSTriShape");
					auto* shape = geometry->AsTriShape(); if (!shape) return Fail(ErrorCode::Unsupported, "NIF static shape cast failed");
					auto& data = geometry->GetGeometryRuntimeData(); auto* renderer = data.rendererData;
					if (data.skinInstance || (data.shaderProperty && data.shaderProperty->GetControllers()) || (data.alphaProperty && data.alphaProperty->GetControllers())) return Fail(ErrorCode::Unsupported, "NIF skin/material controller rejected");
					if (!renderer || !renderer->vertexBuffer || !renderer->indexBuffer) return Fail(ErrorCode::Unsupported, "NIF missing renderer VB/IB");
					Shape entry; std::memcpy(&entry.descriptor, &data.vertexDesc, sizeof entry.descriptor);
					std::uint64_t rendererDescriptor; std::memcpy(&rendererDescriptor, &renderer->vertexDesc, sizeof rendererDescriptor);
					if (rendererDescriptor != entry.descriptor) return Fail(ErrorCode::Unsupported, "NIF geometry/renderer descriptor mismatch");
					auto layout = Describe(entry.descriptor); if (!layout) return std::unexpected(layout.error());
					entry.vertexCount = shape->GetTrishapeRuntimeData().vertexCount; entry.triangleCount = shape->GetTrishapeRuntimeData().triangleCount;
					vertices += entry.vertexCount; triangles += entry.triangleCount;
					if (!entry.vertexCount || !entry.triangleCount || vertices > limits.vertices || triangles > limits.triangles || pending.shapes.size() >= std::min(limits.submeshes, limits.materials)) return Fail(ErrorCode::Limit, "NIF cumulative shape limit");
					entry.vertices = reinterpret_cast<ID3D11Buffer*>(renderer->vertexBuffer); entry.indices = reinterpret_cast<ID3D11Buffer*>(renderer->indexBuffer);
					D3D11_BUFFER_DESC vb{}, ib{}; entry.vertices->GetDesc(&vb); entry.indices->GetDesc(&ib);
					if (!(vb.BindFlags & D3D11_BIND_VERTEX_BUFFER) || !(ib.BindFlags & D3D11_BIND_INDEX_BUFFER)) return Fail(ErrorCode::Unsupported, "NIF buffer binding mismatch");
					for (auto* buffer : { entry.vertices.Get(), entry.indices.Get() }) if (buffers.insert(buffer).second) { D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc); if (desc.ByteWidth > retainedBudget - std::min(retainedBudget, pending.retainedBufferBytes)) return Fail(ErrorCode::Limit, "NIF retained engine GPU buffer budget"); pending.retainedBufferBytes += desc.ByteWidth; }
					auto range = host.proveRange(*shape, vb, ib); if (!range) return std::unexpected(range.error()); entry.range = *range;
					if (std::uint64_t(range->vertexByteOffset) + std::uint64_t(entry.vertexCount) * layout->stride > vb.ByteWidth || std::uint64_t(range->indexByteOffset) + std::uint64_t(entry.triangleCount) * 3 * (range->index32 ? 4 : 2) > ib.ByteWidth) return Fail(ErrorCode::Index, "NIF proved buffer range outside resource");
					entry.name = "shape/" + std::to_string(pending.shapes.size());
					auto material = host.mapMaterial(*geometry, entry.name); if (!material) return std::unexpected(material.error());
					for (const auto* texture : { &material->baseColorTexture, &material->normalTexture, &material->opacityTexture, &material->emissionTexture, &material->metallicTexture, &material->roughnessTexture, &material->ambientOcclusionTexture }) if (!texture->path.empty()) { if (!Paths::SafeRelative(texture->path)) return Fail(ErrorCode::Path, "NIF unsafe mapped texture path"); auto valid = host.validatePath(texture->path); if (!valid) return std::unexpected(valid.error()); if (!*valid || *valid > limits.fileBytes) return Fail(ErrorCode::Limit, "NIF mapped texture file byte limit"); }
					if (!Detail::AddBytes(metadataBytes, 1, sizeof(Shape) * 2, limits.cpuBytes / 8)) return Fail(ErrorCode::Memory, "NIF pending metadata CPU limit");
					for (const auto* text : { &entry.name, &material->name, &material->baseColorTexture.path, &material->normalTexture.path, &material->opacityTexture.path, &material->emissionTexture.path, &material->metallicTexture.path, &material->roughnessTexture.path, &material->ambientOcclusionTexture.path }) if (text->size() > limits.lineBytes || !Detail::AddBytes(metadataBytes, text->capacity() + 65, 1, limits.cpuBytes / 8)) return Fail(ErrorCode::Memory, "NIF pending string byte limit");
					entry.material = std::move(*material); entry.transform = transform; pending.shapes.push_back(std::move(entry));
				} else if (auto* node = object->AsNode()) {
					if (!node->GetRTTI()) return Fail(ErrorCode::Unsupported, "NIF missing node RTTI");
					const std::string_view type = node->GetRTTI()->GetName();
					if (type != "NiNode" && type != "BSFadeNode") return Fail(ErrorCode::Unsupported, "NIF node outside static NiNode/BSFadeNode whitelist");
					for (auto& child : node->GetChildren()) if (child) { if (child->parent != node) return Fail(ErrorCode::Unsupported, "NIF inconsistent parent identity"); if (auto result = visit(child.get(), transform, depth + 1); !result) return result; }
				} else return Fail(ErrorCode::Unsupported, "NIF unsupported scene object");
				return {};
			};
			if (auto result = visit(pending.root.get(), Transform{}, 0); !result) return std::unexpected(result.error());
			if (pending.shapes.empty()) return Fail(ErrorCode::Empty, "NIF contains no static shapes");
			return pending;
		} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "NIF Demand allocation failed"); }
	}
	/// Consume once on the serialized immediate-context/render thread, before publication.
	/// Engine tree/buffers remain alive until this transaction leaves scope. Never call per Draw.
	inline Result<Data> Convert(Pending& pending, ID3D11Device* device, ID3D11DeviceContext* context, const Limits& limits = {})
	{
		if (pending.consumed) return Fail(ErrorCode::Unsupported, "NIF transaction already consumed"); pending.consumed = true;
		try {
		Data output; output.source = pending.source;
		Limits decodeLimits = limits; decodeLimits.cpuBytes /= 2;  // Reserve the other half for readback/staging and pending metadata.
		for (const auto& shape : pending.shapes) {
			auto vertices = ReadBuffer(device, context, shape.vertices.Get(), std::min(limits.fileBytes, limits.cpuBytes / 8), DefaultMap, [](ID3D11DeviceChild* resource, const char* name) { Util::SetResourceName(resource, "%s", name); }); if (!vertices) return std::unexpected(vertices.error());
			auto indices = ReadBuffer(device, context, shape.indices.Get(), std::min(limits.fileBytes, limits.cpuBytes / 8), DefaultMap, [](ID3D11DeviceChild* resource, const char* name) { Util::SetResourceName(resource, "%s", name); }); if (!indices) return std::unexpected(indices.error());
			PackedShape packed{ *vertices, *indices, shape.descriptor, shape.vertexCount, shape.triangleCount, shape.range.vertexByteOffset, shape.range.indexByteOffset, shape.range.index32, shape.transform, shape.name, shape.material };
			if (auto result = Append(output, packed, decodeLimits); !result) return std::unexpected(result.error());
		}
		return Normalize(std::move(output), decodeLimits);
		} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "NIF conversion allocation failed"); }
	}
}
