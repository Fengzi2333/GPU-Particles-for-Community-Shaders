#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
#include "GPUParticlesMeshNifMaterials.h"
#include <RE/B/BSResourceNiBinaryStream.h>
#include <SKSE/SKSE.h>
#endif
#include "GPUParticlesMeshLoader.h"
#include "GPUParticlesMeshResources.h"
#include "GPUParticlesMeshObj.h"
#include <mutex>
#include <thread>

namespace GPUParticlesMesh
{
	std::shared_ptr<Resources::Provider> Resources::CreateEngineProvider()
	{
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
		return std::make_shared<EngineProvider<RE::BSResourceNiBinaryStream>>();
#else
		return {}; // Offline callers must inject an explicit fixture provider.
#endif
	}

	using namespace Asset;
	namespace
	{
		Asset::Limits Core(const GPUParticlesMesh::Limits& input, size_t cpu)
		{
			return { static_cast<size_t>(std::min<uint64_t>(input.fileBytes, cpu / 8)), cpu,
				input.vertices, input.triangles, input.materials, input.submeshes, input.lineBytes };
		}
		Result<size_t> RequestBytes(const MeshLoadRequest& request, size_t limit)
		{
			size_t bytes = sizeof(MeshLoadRequest) + 4096;
			const auto text = [&](const std::string& value) {
				return value.size() <= 32760 && Detail::AddBytes(bytes, value.capacity() + 65, 1, limit);
			};
			const auto material = [&](const MaterialSource& value) {
				if (!Detail::AddBytes(bytes, 1, sizeof(MaterialSource) + 128, limit) || !text(value.name)) return false;
				for (auto* texture : { &value.baseColorTexture, &value.opacityTexture, &value.emissionTexture, &value.normalTexture,
					&value.metallicTexture, &value.roughnessTexture, &value.ambientOcclusionTexture }) if (!text(texture->path)) return false;
				return true;
			};
			if (bytes > limit || !text(request.mesh.asset)) return Fail(ErrorCode::Memory, "Loader request storage limit");
			for (auto& texture : request.mesh.surface.textures) if (!text(texture)) return Fail(ErrorCode::Memory, "Loader surface path storage limit");
			if (request.material && !material(*request.material)) return Fail(ErrorCode::Memory, "Loader fallback material storage limit");
			for (auto& [slot, value] : request.materials) if (!text(slot) || !material(value)) return Fail(ErrorCode::Memory, "Loader material map storage limit");
			return bytes;
		}
		void Text(std::string& key, std::string_view value) { key += std::to_string(value.size()); key += ':'; key += value; }
		template<class T> void Bits(std::string& key, const T& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); }
		void MaterialKey(std::string& key, const MaterialSource& material)
		{
			Text(key, material.name); Bits(key, material.baseColor); Bits(key, material.emission);
			Bits(key, material.metallic); Bits(key, material.roughness); Bits(key, material.ambientOcclusion); Bits(key, material.explicitMetallicRoughness);
			for (auto* texture : { &material.baseColorTexture, &material.opacityTexture, &material.emissionTexture, &material.normalTexture,
				&material.metallicTexture, &material.roughnessTexture, &material.ambientOcclusionTexture }) {
				Text(key, texture->path); Bits(key, texture->channel); Bits(key, texture->colorSpace);
			}
		}
		std::string Key(const MeshLoadRequest& request)
		{
			std::string key; Text(key, request.mesh.asset); Bits(key, request.mesh.format); Bits(key, request.mesh.flipV);
			const auto& surface = request.mesh.surface;
			Bits(key, surface.metallic); Bits(key, surface.roughness); Bits(key, surface.occlusion);
			for (auto& texture : surface.textures) Text(key, texture);
			Bits(key, surface.channels); Bits(key, request.material.has_value());
			if (request.material) MaterialKey(key, *request.material);
			for (auto& [slot, material] : request.materials) { Text(key, slot); MaterialKey(key, material); }
			return key;
		}
		const MaterialSource* Replacement(const MeshLoadRequest& request, std::string_view name)
		{
			auto found = request.materials.find(std::string(name));
			return found != request.materials.end() ? &found->second : request.material ? &*request.material : nullptr;
		}
		void SurfaceMaterial(MaterialSource& material, const Surface& surface)
		{
			material.metallic = surface.metallic; material.roughness = surface.roughness;
			material.ambientOcclusion = surface.occlusion; material.explicitMetallicRoughness = true;
			std::array<TextureSource*, 4> textures{ &material.normalTexture, &material.metallicTexture, &material.roughnessTexture, &material.ambientOcclusionTexture };
			for (size_t i = 0; i < textures.size(); ++i) if (!surface.textures[i].empty()) {
				textures[i]->path = surface.textures[i]; textures[i]->colorSpace = ColorSpace::Linear;
				textures[i]->channel = i ? surface.channels[i - 1] : 0;
			}
		}
	}

	struct MeshLoader::Impl
	{
		struct Entry
		{
			MeshLoadRequest request;
			uint64_t importOptions = 0;
			std::vector<uint64_t> emitters;
			std::shared_ptr<const Data> asset;
			std::optional<Error> error;
			bool started = false, published = false;
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
			std::optional<Nif::Runtime::Pending> pending;
			size_t pendingBytes = 0;
			std::vector<std::pair<Float2, Float2>> uv;
#endif
		};
		struct Lease { std::weak_ptr<const Data> asset; size_t bytes; };
		mutable std::mutex mutex;
		uint64_t generation = 0, imports = 0;
		GPUParticlesMesh::Limits limits;
		std::shared_ptr<Resources::Provider> resources;
		std::map<std::string, Entry> entries;
		std::vector<Lease> leases;
		std::vector<MeshLoadResult> results;
		std::thread::id gameThread, renderThread;
		bool scheduled = false;
		size_t metadata = 0;

		size_t LiveBytes()
		{
			size_t bytes = metadata + leases.capacity() * sizeof(Lease) + 64;
			std::erase_if(leases, [](const Lease& lease) { return lease.asset.expired(); });
			for (const auto& lease : leases) bytes += lease.bytes;
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
			for (const auto& [key, entry] : entries) bytes += entry.pendingBytes;
#endif
			return bytes;
		}
		size_t Retained() const
		{
			size_t total = 0;
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
			for (const auto& [key, entry] : entries) if (entry.pending) total += entry.pending->retainedBufferBytes;
#endif
			return total;
		}
		size_t StagingPeak() const
		{
			size_t bytes = 0;
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
			for (const auto& [key, entry] : entries) if (entry.pending) for (const auto& shape : entry.pending->shapes)
				for (auto* buffer : { shape.vertices.Get(), shape.indices.Get() }) { D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc); bytes = std::max<size_t>(bytes, desc.ByteWidth); }
#endif
			return bytes;
		}
		struct Transaction
		{
			Impl& loader;
			// Cache only admitted names/lengths, never a growing collection of engine stream buffers.
			std::map<std::string, uint64_t> sourceBytes;
			size_t metadata = 0, budget;
			Result<std::unique_ptr<Resources::Stream>> Open(std::string_view reference, uint64_t maximum)
			{
				if (!Paths::SafeRelative(reference)) return Fail(ErrorCode::Path, "Unsafe loader dependency path");
				const auto path = Paths::NormalizeRelative(reference);
				const auto existing = sourceBytes.find(path);
				const auto charge = path.size() * 4 + sizeof(uint64_t) + 1024;
				if (existing == sourceBytes.end() && (sourceBytes.size() >= 8192 || charge > budget - std::min(budget, metadata)))
					return Fail(ErrorCode::Memory, "Loader resource name metadata budget");
				const auto sourceLimit = std::min<uint64_t>({ loader.limits.fileBytes, budget, maximum });
				auto opened = loader.resources->OpenResource(path, sourceLimit);
				if (!opened) return std::unexpected(opened.error());
				if (!*opened) return Fail(ErrorCode::Path, "Loader resource provider returned an empty stream");
				const auto bytes = (*opened)->Size();
				if (bytes > sourceLimit) return Fail(ErrorCode::Limit, "Loader resource source byte limit");
				if (existing != sourceBytes.end() && existing->second != bytes) return Fail(ErrorCode::Path, "Loader resource length changed within import");
				if (existing == sourceBytes.end()) { sourceBytes.emplace(path, bytes); metadata += charge; }
				return opened;
			}
			Result<uint64_t> Pin(std::string_view reference)
			{
				if (!Paths::SafeRelative(reference)) return Fail(ErrorCode::Path, "Unsafe loader dependency path");
				const auto path = Paths::NormalizeRelative(reference);
				if (const auto existing = sourceBytes.find(path); existing != sourceBytes.end()) return existing->second;
				auto opened = Open(path, loader.limits.fileBytes);
				if (!opened) return std::unexpected(opened.error());
				return (*opened)->Size(); // Size-only validation releases this stream immediately.
			}
			Result<std::string> Read(std::string_view path, size_t maximum)
			{
				auto opened = Open(path, maximum);
				if (!opened) return std::unexpected(opened.error());
				return (*opened)->ReadAll(maximum); // The stream closes before the returned bytes are parsed.
			}
		};
		void Publish(Entry& entry)
		{
			if (entry.published || (!entry.asset && !entry.error)) return;
			for (auto emitter : entry.emitters) results.push_back({ generation, emitter, entry.asset, entry.error });
			entry.published = true;
		}
		Result<void> Finish(Entry& entry, Data data, Transaction& transaction, const Asset::Limits& core, bool uvChanged = false)
		{
			for (auto& material : data.materials) {
				if (auto* replacement = Replacement(entry.request, material.name)) {
					const auto name = material.name; material = *replacement; material.name = name;
				} else if (!material.explicitMetallicRoughness) SurfaceMaterial(material, entry.request.mesh.surface);
				// Explicit source PBR is authoritative here. The host owns authored-field masks
				// and applies partial global/slot configuration overrides after loading.
				for (auto* texture : { &material.baseColorTexture, &material.opacityTexture, &material.emissionTexture, &material.normalTexture,
					&material.metallicTexture, &material.roughnessTexture, &material.ambientOcclusionTexture }) if (!texture->path.empty()) {
					auto valid = transaction.Pin(texture->path); if (!valid) return std::unexpected(valid.error());
				}
			}
			if (entry.request.mesh.flipV) for (auto& vertex : data.vertices) vertex.uv[1] = 1 - vertex.uv[1];
			if (uvChanged || entry.request.mesh.flipV) for (auto& vertex : data.vertices) vertex.tangent = {};
			// Rebuild tangents after NIF UV baking and/or V flip; preserves mirrored handedness.
			auto normalized = Normalize(std::move(data), core); if (!normalized) return std::unexpected(normalized.error());
			auto bytes = StorageBytes(*normalized, core.cpuBytes); if (!bytes) return std::unexpected(bytes.error());
			const auto live = LiveBytes();
			const auto capacity = leases.size() == leases.capacity() ? std::max<size_t>(8, leases.capacity() * 2) : leases.capacity();
			const auto charge = *bytes + 128 + (capacity - leases.capacity()) * sizeof(Lease);
			if (charge > limits.cpuPeakBytes - std::min<uint64_t>(limits.cpuPeakBytes, live)) return Fail(ErrorCode::Memory, "Loader aggregate resident CPU budget");
			leases.reserve(capacity);
			auto asset = std::make_shared<const Data>(std::move(*normalized));
			leases.push_back({ asset, *bytes + 128 }); entry.asset = std::move(asset); return {};
		}
		Result<void> Game(uint64_t expected)
		{
			std::lock_guard lock(mutex);
			if (expected != generation) return Fail(ErrorCode::Unsupported, "Stale loader game task cancelled");
			scheduled = false;
			if (gameThread != std::thread::id{} && gameThread != std::this_thread::get_id()) return Fail(ErrorCode::Unsupported, "Loader game-thread ownership mismatch");
			gameThread = std::this_thread::get_id();
			for (auto& [key, entry] : entries) {
				if (entry.started) continue;
				entry.started = true; ++imports;
				try {
					const auto live = LiveBytes();
					if (live >= limits.cpuPeakBytes) { entry.error = Fail(ErrorCode::Memory, "Loader aggregate CPU exhausted").error(); Publish(entry); continue; }
					const auto available = static_cast<size_t>(limits.cpuPeakBytes - live);
					const auto core = Core(limits, available / 2);
					Transaction transaction{ *this, {}, 0, available / 8 };
					if (entry.request.mesh.format == AssetFormat::OBJ) {
						auto text = transaction.Read(entry.request.mesh.asset, core.fileBytes);
						if (!text) entry.error = text.error();
						else {
							auto data = ImportObj(*text, { entry.request.mesh.asset, "OBJ", 1, generation, entry.importOptions },
								[&](std::string_view path) { return transaction.Read(path, core.fileBytes); }, core,
								[&](std::string_view slot) { return Replacement(entry.request, slot); }, limits.polygonWork);
							if (!data) entry.error = data.error();
							else if (auto done = Finish(entry, std::move(*data), transaction, core); !done) entry.error = done.error();
						}
					} else {
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
						if (!entry.request.mesh.asset.starts_with("meshes/")) entry.error = Fail(ErrorCode::Path, "NIF Asset must be Data-relative meshes/...nif").error();
						else {
							const auto enginePath = entry.request.mesh.asset.substr(7);
							bool firstValidation = true;
							Nif::Runtime::Host host;
							host.validatePath = [&](std::string_view path) -> Result<uint64_t> {
								if (firstValidation) { firstValidation = false; if (path != enginePath) return Fail(ErrorCode::Path, "NIF initial source identity mismatch"); return transaction.Pin(entry.request.mesh.asset); }
								auto normalized = NifTextureReference(path); if (!normalized) return std::unexpected(normalized.error());
								return transaction.Pin(*normalized);
							};
							host.mapMaterial = [&](RE::BSGeometry& geometry, std::string_view slot) -> Result<MaterialSource> {
								if (auto* replacement = Replacement(entry.request, slot)) { auto uv = Nif::Materials::UV(geometry); if (!uv) return std::unexpected(uv.error()); auto material = *replacement; material.name = std::string(slot); entry.uv.push_back(*uv); return material; }
								auto mapped = Nif::Materials::Map(geometry, slot); if (!mapped) return std::unexpected(mapped.error());
								entry.uv.push_back({ mapped->scale, mapped->offset }); return std::move(mapped->material);
							};
							host.proveRange = Nif::Runtime::ProveDedicatedBuffers;
							const auto retained = Retained();
							auto pending = Nif::Runtime::Demand(enginePath, generation, host, core, limits.hierarchyDepth,
								static_cast<size_t>(limits.gpuPeakBytes - std::min<uint64_t>(retained, limits.gpuPeakBytes)));
							if (!pending) entry.error = pending.error();
							else {
								pending->source.path = entry.request.mesh.asset; pending->source.importOptions = entry.importOptions;
								entry.pending = std::move(*pending); entry.pendingBytes = available / 4;
								if (Retained() + StagingPeak() > limits.gpuPeakBytes) entry.error = Fail(ErrorCode::Memory, "Loader retained plus staging GPU peak budget").error();
							}
						}
#else
						entry.error = Fail(ErrorCode::Unsupported, "Offline probe cannot run BSModelDB Demand").error();
#endif
					}
				} catch (const std::bad_alloc&) { entry.error = Fail(ErrorCode::Memory, "Loader transaction allocation failed").error(); }
				catch (const std::exception& error) { entry.error = Fail(ErrorCode::Unsupported, std::string("Loader transaction failed: ") + error.what()).error(); }
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
				if (entry.error) { entry.pending.reset(); decltype(entry.uv){}.swap(entry.uv); entry.pendingBytes = 0; }
#endif
				Publish(entry);
			}
			return {};
		}
	};

	MeshLoader::MeshLoader() : impl_(std::make_shared<Impl>()) {}
	MeshLoader::~MeshLoader() = default;
	Result<void> MeshLoader::Reset(uint64_t generation, std::shared_ptr<Resources::Provider> resources, GPUParticlesMesh::Limits limits)
	{
		std::lock_guard lock(impl_->mutex);
		if (!resources || !generation || generation <= impl_->generation) return Fail(ErrorCode::Unsupported, "Loader Reset requires resource provider and strictly newer generation");
		if (limits.cpuPeakBytes < 65536 || limits.cpuPeakBytes > SIZE_MAX || !limits.fileBytes || !limits.vertices || !limits.triangles ||
			!limits.materials || limits.materials > 1024 || !limits.submeshes || limits.submeshes > 1024 || !limits.hierarchyDepth || limits.hierarchyDepth > 64 ||
			!limits.polygonWork || limits.polygonWork > Asset::MaximumPolygonWork)
			return Fail(ErrorCode::Limit, "Invalid loader limits");
		impl_->entries.clear(); impl_->results.clear(); impl_->metadata = 0; impl_->resources = std::move(resources);
		impl_->generation = generation; impl_->limits = limits; impl_->scheduled = false;
		return {};
	}
	Result<void> MeshLoader::Submit(MeshLoadRequest request)
	{
		std::lock_guard lock(impl_->mutex);
		if (!impl_->resources || request.generation != impl_->generation) return Fail(ErrorCode::Unsupported, "Stale/uninitialized loader submission");
		if (!request.mesh.valid || !Paths::SafeRelative(request.mesh.asset)) return Fail(ErrorCode::Path, "Invalid Mesh configuration");
		request.mesh.asset = Paths::NormalizeRelative(request.mesh.asset);
		// Skyrim resource identities are ASCII case-insensitive; do not locale-fold UTF-8 bytes.
		for (char& value : request.mesh.asset) if (value >= 'A' && value <= 'Z') value = static_cast<char>(value + ('a' - 'A'));
		if (!(request.mesh.format == AssetFormat::OBJ ? request.mesh.asset.ends_with(".obj") : request.mesh.asset.ends_with(".nif"))) return Fail(ErrorCode::Path, "Mesh format/extension mismatch");
		try {
			if (request.materials.size() > impl_->limits.materials) return Fail(ErrorCode::Limit, "Loader material mapping limit");
			auto requestBytes = RequestBytes(request, static_cast<size_t>(impl_->limits.cpuPeakBytes / 32));
			if (!requestBytes) return std::unexpected(requestBytes.error());
			const auto live = impl_->LiveBytes();
			const auto available = impl_->limits.cpuPeakBytes - std::min<uint64_t>(live, impl_->limits.cpuPeakBytes);
			if (*requestBytes > available / 4) return Fail(ErrorCode::Memory, "Loader aggregate request transaction budget");
			const auto key = Key(request);
			const size_t charge = key.size() * 3 + *requestBytes + sizeof(Impl::Entry) + 4096;
			if (impl_->entries.size() >= 1024 || impl_->results.size() >= 65536 || charge > impl_->limits.cpuPeakBytes / 16 - std::min<uint64_t>(impl_->metadata, impl_->limits.cpuPeakBytes / 16)) return Fail(ErrorCode::Memory, "Loader request metadata budget");
			auto found = impl_->entries.find(key);
			if (found != impl_->entries.end()) {
				auto& entry = found->second;
				if (std::find(entry.emitters.begin(), entry.emitters.end(), request.emitter) != entry.emitters.end()) return {};
				if (entry.emitters.size() >= 1024) return Fail(ErrorCode::Limit, "Loader shared emitter limit");
				if (available < 256) return Fail(ErrorCode::Memory, "Loader aggregate subscriber CPU budget");
				entry.emitters.push_back(request.emitter); impl_->metadata += 256;
				if (entry.published) impl_->results.push_back({ impl_->generation, request.emitter, entry.asset, entry.error });
			} else {
				if (charge > available) return Fail(ErrorCode::Memory, "Loader aggregate request CPU budget");
				Impl::Entry entry; entry.emitters.push_back(request.emitter); entry.request = std::move(request);
				// Identity fingerprint only. Cache equality always uses the complete key, not this hash.
				entry.importOptions = 14695981039346656037ull;
				for (unsigned char value : key) { entry.importOptions ^= value; entry.importOptions *= 1099511628211ull; }
				impl_->entries.emplace(key, std::move(entry)); impl_->metadata += charge;
			}
			return {};
		} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "Loader submission allocation failed"); }
	}
	Result<void> MeshLoader::PumpGameThread()
	{
		uint64_t generation; { std::lock_guard lock(impl_->mutex); generation = impl_->generation; }
		return impl_->Game(generation);
	}
	Result<void> MeshLoader::ScheduleGameThread()
	{
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
		std::lock_guard lock(impl_->mutex);
		if (!impl_->resources) return Fail(ErrorCode::Unsupported, "Loader not initialized");
		if (impl_->scheduled) return {};
		auto* task = SKSE::GetTaskInterface(); if (!task) return Fail(ErrorCode::Unsupported, "SKSE task interface unavailable");
		const std::weak_ptr<Impl> weak = impl_; const auto generation = impl_->generation;
		task->AddTask([weak, generation] { if (auto state = weak.lock()) { auto result = state->Game(generation); (void)result; } });
		impl_->scheduled = true; return {};
#else
		return Fail(ErrorCode::Unsupported, "Offline probe has no SKSE task interface");
#endif
	}
	Result<void> MeshLoader::PumpRenderThread(ID3D11Device* device, ID3D11DeviceContext* context)
	{
		std::lock_guard lock(impl_->mutex);
		if (impl_->renderThread != std::thread::id{} && impl_->renderThread != std::this_thread::get_id()) return Fail(ErrorCode::Unsupported, "Loader render-thread ownership mismatch");
		impl_->renderThread = std::this_thread::get_id();
#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
		if (!device || !context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return Fail(ErrorCode::Unsupported, "Loader requires immediate D3D context");
		for (auto& [key, entry] : impl_->entries) if (entry.pending) {
			try {
				const auto live = impl_->LiveBytes();
				const auto available = static_cast<size_t>(impl_->limits.cpuPeakBytes - std::min<uint64_t>(live, impl_->limits.cpuPeakBytes));
				const auto core = Core(impl_->limits, available / 2);
				Impl::Transaction transaction{ *impl_, {}, 0, available / 8 };
				auto pin = transaction.Pin(entry.request.mesh.asset);
				if (!pin) entry.error = pin.error();
				else {
					auto data = Nif::Runtime::Convert(*entry.pending, device, context, core);
					if (!data) entry.error = data.error();
					else {
						// Convert may split tangent seams; address vertices by stable submesh indices,
						// never by original engine vertex counts.
						bool uvChanged = false;
						std::vector<uint32_t> owners(data->vertices.size(), UINT32_MAX);
						for (size_t shape = 0; shape < data->submeshes.size(); ++shape) {
							const auto& submesh = data->submeshes[shape]; const auto& uv = entry.uv.at(shape);
							uvChanged |= uv.first != Float2{ 1, 1 } || uv.second != Float2{};
							for (size_t index = submesh.firstIndex; index < size_t(submesh.firstIndex) + submesh.indexCount; ++index) {
								const auto v = data->indices.at(index);
								if (owners.at(v) == shape) continue;
								if (owners.at(v) != UINT32_MAX) throw std::runtime_error("NIF vertex aliases material UV domains");
								owners[v] = static_cast<uint32_t>(shape);
								for (size_t axis = 0; axis < 2; ++axis) data->vertices.at(v).uv[axis] = data->vertices.at(v).uv[axis] * uv.first[axis] + uv.second[axis];
							}
						}
						if (auto done = impl_->Finish(entry, std::move(*data), transaction, core, uvChanged); !done) entry.error = done.error();
					}
				}
			} catch (const std::exception&) { entry.error = Fail(ErrorCode::Memory, "Loader NIF conversion transaction failed").error(); }
			entry.pending.reset(); decltype(entry.uv){}.swap(entry.uv); entry.pendingBytes = 0; impl_->Publish(entry);
		}
#else
		(void)device; (void)context;
#endif
		return {};
	}
	std::vector<MeshLoadResult> MeshLoader::Drain(uint64_t generation)
	{
		std::lock_guard lock(impl_->mutex);
		if (generation != impl_->generation) return {};
		std::vector<MeshLoadResult> results; results.swap(impl_->results); return results;
	}
	MeshLoaderUsage MeshLoader::Usage() const
	{
		std::lock_guard lock(impl_->mutex);
		return { impl_->generation, impl_->LiveBytes(), impl_->Retained(), impl_->imports, impl_->StagingPeak() };
	}
}
