// Offline behavior probe: instantiate the production engine adapter, never a second ReadAll.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../CommunityShaders/src/Features/GPUParticlesMeshResources.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h"

#ifndef GPUPARTICLES_MESH_LOADER_OFFLINE
#error This probe must link GPUParticlesMeshLoader.cpp with GPUPARTICLES_MESH_LOADER_OFFLINE.
#endif

namespace AllocationObservation
{
	thread_local bool enabled = false;
	thread_local bool reject = false;
	thread_local size_t minimum = 0, attempts = 0;
	void* Allocate(size_t bytes)
	{
		if (enabled && bytes >= minimum) {
			++attempts;
			if (reject) throw std::bad_alloc();
		}
		if (auto* memory = std::malloc(bytes ? bytes : 1)) return memory;
		throw std::bad_alloc();
	}
}
// std::string's ordinary allocations are observed even inside the linked production TU.
void* operator new(size_t bytes) { return AllocationObservation::Allocate(bytes); }
void* operator new[](size_t bytes) { return AllocationObservation::Allocate(bytes); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, size_t) noexcept { std::free(pointer); }

namespace
{
	namespace Mesh = GPUParticlesMesh;
	namespace Asset = GPUParticlesMesh::Asset;
	namespace Resources = GPUParticlesMesh::Resources;
	constexpr size_t ChunkBytes = 1024 * 1024;
	size_t assertions = 0, cases = 0;
	const char* currentCase = "startup";
	void Check(bool condition, const char* message)
	{
		++assertions;
		if (!condition) throw std::runtime_error(message);
	}
	template<class T> void ErrorIs(const Asset::Result<T>& result, Asset::ErrorCode code, const char* message)
	{
		Check(!result && result.error().code == code, message);
	}
	class LargeAllocationWatch
	{
	public:
		explicit LargeAllocationWatch(size_t minimum = 64 * 1024)
		{
			Check(!AllocationObservation::enabled, "allocation watches cannot nest");
			AllocationObservation::minimum = minimum;
			AllocationObservation::attempts = 0;
			AllocationObservation::reject = true;
			AllocationObservation::enabled = true;
		}
		~LargeAllocationWatch() { AllocationObservation::enabled = false; }
		size_t Attempts() const { return AllocationObservation::attempts; }
		LargeAllocationWatch(const LargeAllocationWatch&) = delete;
		LargeAllocationWatch& operator=(const LargeAllocationWatch&) = delete;
	};

	// This is only the primitive BinaryStream boundary. It does not validate names,
	// implement ReadAll, enforce resource budgets, import OBJ, or touch the filesystem.
	namespace Backend
	{
		struct Metadata { uint64_t totalSize = 0; };
		struct Entry
		{
			std::string payload;
			uint64_t advertisedBytes = 0;
			size_t privateBufferBytes = 4096; // Synthetic per-stream storage, not an engine capacity measurement.
			uint32_t initialPosition = 0;
			bool openGood = true, nullMetadata = false, failRewind = false;
			size_t shortReadOn = 0, wrongPositionOn = 0, changeLengthOn = 0, invalidateOn = 0;
			bool shortReportsSuccess = false;
			size_t opens = 0, closes = 0, reads = 0, tells = 0, seeks = 0;
			uint64_t bytesRead = 0;
			uint32_t largestRead = 0;
			std::array<uint32_t, 8> readRequests{};
			std::array<int32_t, 8> seekOffsets{};
			std::weak_ptr<Metadata> lastMetadata;
		};
		struct Registry
		{
			std::map<std::string, std::string> names;
			std::map<std::string, std::shared_ptr<Entry>> objects;
			std::string lastName, lastIdentifier;
			size_t opens = 0, closes = 0, live = 0, peakLive = 0;
			uint64_t privateBytes = 0, peakPrivateBytes = 0;
		};
		Registry registry;
		// Simulate only the backend's name lookup, independently of the path validator.
		std::string LookupKey(std::string_view name)
		{
			std::string key(name);
			for (auto& value : key) {
				if (value == '/') value = '\\';
				else if (value >= 'A' && value <= 'Z') value = static_cast<char>(value + ('a' - 'A'));
			}
			return key;
		}
		std::shared_ptr<Entry> Bind(std::string_view name, std::string identifier, std::string payload,
			std::optional<uint64_t> advertised = {})
		{
			auto entry = std::make_shared<Entry>();
			entry->payload = std::move(payload);
			entry->advertisedBytes = advertised.value_or(entry->payload.size());
			registry.names[LookupKey(name)] = identifier;
			registry.objects[std::move(identifier)] = entry;
			return entry;
		}
		void Balanced()
		{
			Check(registry.live == 0 && registry.opens == registry.closes, "all constructed BinaryStreams destroyed");
			Check(registry.privateBytes == 0, "all synthetic per-stream private buffers released");
			for (const auto& [identifier, entry] : registry.objects) {
				(void)identifier;
				Check(entry->opens == entry->closes && entry->lastMetadata.expired(), "backend entry and stream metadata released");
			}
		}
		class BinaryStream
		{
			std::shared_ptr<Entry> entry_;
			std::unique_ptr<char[]> privateBuffer_;
			uint32_t position_ = 0;
			size_t reads_ = 0;
			bool good_ = false;
		public:
			std::shared_ptr<Metadata> stream;
			explicit BinaryStream(const std::string& name)
			{
				++registry.opens; ++registry.live; registry.peakLive = std::max(registry.peakLive, registry.live);
				registry.lastName = name; registry.lastIdentifier.clear();
				const auto found = registry.names.find(LookupKey(name));
				if (found == registry.names.end()) return;
				registry.lastIdentifier = found->second;
				entry_ = registry.objects.at(found->second); ++entry_->opens;
				position_ = entry_->initialPosition; good_ = entry_->openGood;
				if (!entry_->nullMetadata) stream = std::make_shared<Metadata>(Metadata{ entry_->advertisedBytes });
				entry_->lastMetadata = stream;
				if (entry_->privateBufferBytes) {
					privateBuffer_ = std::make_unique<char[]>(entry_->privateBufferBytes);
					registry.privateBytes += entry_->privateBufferBytes;
					registry.peakPrivateBytes = std::max(registry.peakPrivateBytes, registry.privateBytes);
				}
			}
			~BinaryStream()
			{
				if (privateBuffer_) registry.privateBytes -= entry_->privateBufferBytes;
				if (entry_) ++entry_->closes;
				++registry.closes; --registry.live;
			}
			BinaryStream(const BinaryStream&) = delete;
			BinaryStream& operator=(const BinaryStream&) = delete;
			bool good() const { return good_; }
			uint32_t tell()
			{
				if (entry_) ++entry_->tells;
				return position_;
			}
			void seek(int32_t offset)
			{
				if (!entry_) return;
				if (entry_->seeks < entry_->seekOffsets.size()) entry_->seekOffsets[entry_->seeks] = offset;
				++entry_->seeks;
				if (entry_->failRewind) return;
				const auto destination = int64_t(position_) + offset;
				if (destination >= 0 && destination <= UINT32_MAX) position_ = static_cast<uint32_t>(destination);
			}
			bool read(void* destination, uint32_t count)
			{
				if (!entry_) return false;
				if (entry_->reads < entry_->readRequests.size()) entry_->readRequests[entry_->reads] = count;
				++entry_->reads; ++reads_; entry_->largestRead = std::max(entry_->largestRead, count);
				const size_t available = position_ < entry_->payload.size() ? entry_->payload.size() - position_ : 0;
				auto copied = std::min<size_t>(available, count);
				const bool shortRead = entry_->shortReadOn == reads_;
				if (shortRead && copied) --copied;
				if (copied) std::memcpy(destination, entry_->payload.data() + position_, copied);
				position_ += static_cast<uint32_t>(copied); entry_->bytesRead += copied;
				if (entry_->wrongPositionOn == reads_ && position_) --position_;
				if (entry_->changeLengthOn == reads_ && stream) ++stream->totalSize;
				if (entry_->invalidateOn == reads_) good_ = false;
				return shortRead && entry_->shortReportsSuccess ? true : copied == count;
			}
		};
	}
	using EngineProvider = Resources::EngineProvider<Backend::BinaryStream>;
	std::shared_ptr<Resources::Provider> Provider() { return std::make_shared<EngineProvider>(); }
	std::unique_ptr<Resources::Stream> Open(Resources::Provider& provider, std::string_view name, uint64_t maximum)
	{
		auto result = provider.OpenResource(name, maximum);
		Check(bool(result), "required virtual resource opened through production template");
		return std::move(*result);
	}
	template<class Function> void Run(const char* name, Function function)
	{
		currentCase = name;
		Backend::Balanced(); Backend::registry = {};
		function(); Backend::Balanced();
		++cases; std::cout << "CASE=" << name << " PASS=1\n";
	}

	void SafeNames()
	{
		EngineProvider provider;
		std::vector<std::string> rejected{ "", "../outside.obj", "mesh/../../outside.obj", "mesh\\..\\outside.obj",
			"/absolute.obj", "\\rooted.obj", "C:/absolute.obj", "C:relative.obj", "\\\\host\\share\\a.obj",
			"//host/share/a.obj", "\\\\?\\C:\\a.obj", "\\\\.\\NUL", "\\??\\C:\\a.obj",
			"CON", "NUL.obj", "mesh/COM1.obj", "mesh/LPT0.obj", "mesh/CON .obj", "CLOCK$", "CONIN$.obj",
			"mesh/COM\xC2\xB9.obj", "mesh/a.obj:stream", "mesh/a.obj.", "mesh/a.obj ", "mesh//a.obj",
			"mesh/./a.obj", "mesh/", "mesh/a?.obj", "mesh/a|b.obj", "mesh/a\n.obj",
			std::string("safe.obj\0extra", 14), std::string(32761, 'a'),
			"\x80.obj", "\xC0\xAF.obj", "\xED\xA0\x80.obj", "\xF4\x90\x80\x80.obj", "\xE2\x82" };
		for (const auto& name : rejected) {
			const auto opens = Backend::registry.opens;
			ErrorIs(provider.OpenResource(name, 4096), Asset::ErrorCode::Path, "unsafe resource reference is a structured path error");
			Check(Backend::registry.opens == opens, "unsafe/UTF-8/overlong input rejected before backend construction");
		}
		const std::string unicode = "meshes/\xE6\xB5\x8B\xE8\xAF\x95-\xC3\xA9.obj";
		const std::string identifier = "opaque-storage://different-owner/../object:71?slot=4";
		Backend::Bind(unicode, identifier, std::string("UTF-8 resource\0bytes", 20));
		{
			auto resource = Open(provider, unicode, 4096);
			Check(Backend::registry.lastName == "meshes\\\xE6\xB5\x8B\xE8\xAF\x95-\xC3\xA9.obj", "UTF-8 name preserved and engine separators normalized");
			Check(Backend::registry.lastIdentifier == identifier, "resource name resolves to unrelated opaque backend identifier");
			auto text = resource->ReadAll(4096);
			Check(text && *text == std::string("UTF-8 resource\0bytes", 20), "Unicode virtual resource returns exact bytes including NUL");
		}
		Backend::Bind("meshes/nested/model.obj", "memory-object:992", "same resource");
		for (const auto name : { "meshes/nested/model.obj", "meshes\\nested\\model.obj", "meshes\\nested/model.obj" }) {
			auto resource = Open(provider, name, 4096); auto text = resource->ReadAll(4096);
			Check(text && *text == "same resource" && Backend::registry.lastName == "meshes\\nested\\model.obj", "both and mixed separators reach one backend name");
		}
	}

	void ByteCeilings()
	{
		EngineProvider provider;
		auto oversized = Backend::Bind("limits/oversized.bin", "advertisement:large", "", 2 * ChunkBytes);
		{
			LargeAllocationWatch watch;
			ErrorIs(provider.OpenResource("limits/oversized.bin", 1024), Asset::ErrorCode::Limit, "open byte ceiling rejects advertised oversized source");
			Check(watch.Attempts() == 0, "open ceiling checked before any file-sized string allocation");
		}
		Check(!oversized->reads && !oversized->tells && !Backend::registry.live, "oversized open never reads/seeks and releases its stream");
		{
			auto resource = Open(provider, "limits/oversized.bin", 2 * ChunkBytes);
			Check(resource->Size() == 2 * ChunkBytes, "advertised length exposed without loading content");
			LargeAllocationWatch watch;
			ErrorIs(resource->ReadAll(1024), Asset::ErrorCode::Limit, "ReadAll independently enforces smaller consumer ceiling");
			Check(!watch.Attempts() && !oversized->reads && !oversized->tells, "ReadAll ceiling precedes allocation and stream positioning");
		}
		auto unrepresentable = Backend::Bind("limits/unrepresentable.bin", "advertisement:above-uint32", "", uint64_t(UINT32_MAX) + 1);
		{
			auto resource = Open(provider, "limits/unrepresentable.bin", UINT64_MAX);
			LargeAllocationWatch watch;
			ErrorIs(resource->ReadAll(UINT64_MAX), Asset::ErrorCode::Limit, "NiBinaryStream uint32 length representation ceiling retained");
			Check(!watch.Attempts() && !unrepresentable->reads, "unrepresentable length cannot cause allocation or read");
		}
		Backend::Bind("limits/exact.bin", "object:exact", "12345678");
		auto exact = Open(provider, "limits/exact.bin", 8); auto bytes = exact->ReadAll(8);
		Check(bytes && *bytes == "12345678", "exact advertised/open/read byte ceiling accepted");
	}

	void EmptyMissingAndBadHandles()
	{
		EngineProvider provider;
		auto empty = Backend::Bind("empty.bin", "object:empty", "");
		{
			auto resource = Open(provider, "empty.bin", 0);
			for (int repeat = 0; repeat < 2; ++repeat) {
				auto bytes = resource->ReadAll(0);
				Check(resource->Size() == 0 && bytes && bytes->empty(), "empty resource supports repeated zero-budget reads");
			}
		}
		Check(!empty->reads, "empty stream has no primitive read calls");
		ErrorIs(provider.OpenResource("missing.bin", 4096), Asset::ErrorCode::Path, "missing backend source fails closed");
		auto bad = Backend::Bind("not-good.bin", "object:bad", "x"); bad->openGood = false;
		ErrorIs(provider.OpenResource("not-good.bin", 4096), Asset::ErrorCode::Path, "failed stream good predicate rejected");
		auto null = Backend::Bind("null-stream.bin", "object:null", "x"); null->nullMetadata = true;
		ErrorIs(provider.OpenResource("null-stream.bin", 4096), Asset::ErrorCode::Path, "good predicate cannot authorize null stream metadata");
		Check(!bad->reads && !null->reads && !Backend::registry.live, "all failed opens release resources without reading");
	}

	void ReadFaults()
	{
		EngineProvider provider;
		for (const bool reportsSuccess : { false, true }) {
			auto entry = Backend::Bind("fault/short.bin", "fault:short", "12345678");
			entry->shortReadOn = 1; entry->shortReportsSuccess = reportsSuccess;
			{
				auto resource = Open(provider, "fault/short.bin", 8);
				ErrorIs(resource->ReadAll(8), Asset::ErrorCode::Syntax, "short read rejected even if backend incorrectly reports success");
			}
			Check(entry->reads == 1 && entry->bytesRead == 7 && entry->closes == 1, "short-read fixture genuinely consumed fewer bytes and released");
		}
		auto wrong = Backend::Bind("fault/position.bin", "fault:position", "12345678"); wrong->wrongPositionOn = 1;
		{
			auto resource = Open(provider, "fault/position.bin", 8);
			ErrorIs(resource->ReadAll(8), Asset::ErrorCode::Syntax, "full read with inconsistent tell rejected");
		}
		auto before = Backend::Bind("fault/before.bin", "fault:before", "", 2 * ChunkBytes);
		{
			auto resource = Open(provider, "fault/before.bin", UINT64_MAX);
			auto metadata = before->lastMetadata.lock(); Check(bool(metadata), "live metadata available for pre-read size mutation");
			++metadata->totalSize;
			LargeAllocationWatch watch;
			ErrorIs(resource->ReadAll(UINT64_MAX), Asset::ErrorCode::Path, "length change before read rejected");
			Check(!watch.Attempts() && !before->reads && !before->tells, "pre-read size mismatch detected before allocation and rewind");
		}
		auto during = Backend::Bind("fault/during.bin", "fault:during", "12345678"); during->changeLengthOn = 1;
		{
			auto resource = Open(provider, "fault/during.bin", 8);
			ErrorIs(resource->ReadAll(8), Asset::ErrorCode::Path, "length change during otherwise complete read rejected");
		}
		Check(during->bytesRead == 8, "during-read mutation reaches final stability check");
		auto invalidated = Backend::Bind("fault/invalidated.bin", "fault:invalidated", "12345678"); invalidated->invalidateOn = 1;
		{
			auto resource = Open(provider, "fault/invalidated.bin", 8);
			ErrorIs(resource->ReadAll(8), Asset::ErrorCode::Path, "stream invalidation after full read rejected");
		}
		auto rewind = Backend::Bind("fault/rewind.bin", "fault:rewind", "12345678"); rewind->initialPosition = 3; rewind->failRewind = true;
		{
			auto resource = Open(provider, "fault/rewind.bin", 8);
			ErrorIs(resource->ReadAll(8), Asset::ErrorCode::Path, "failed relative rewind rejected");
		}
		Check(rewind->seeks == 1 && rewind->seekOffsets[0] == -3 && !rewind->reads, "rewind failure precedes primitive read");
	}

	void ChunkingAndRepeat()
	{
		EngineProvider provider;
		std::string payload(2 * ChunkBytes + 37, '\0');
		for (size_t index = 0; index < payload.size(); ++index) payload[index] = static_cast<char>(index % 251);
		auto entry = Backend::Bind("chunks/payload.bin", "unrelated-container:47/entry:9", payload);
		{
			auto resource = Open(provider, "chunks/payload.bin", payload.size());
			for (int repeat = 0; repeat < 2; ++repeat) {
				auto bytes = resource->ReadAll(payload.size()); Check(bytes && *bytes == payload, "repeated multi-chunk ReadAll returns exact bytes");
			}
			Check(entry->opens == 1 && entry->reads == 6 && entry->bytesRead == 2 * payload.size(), "repeated reads use same stream, not reopen");
			Check(entry->largestRead == ChunkBytes, "primitive read chunks never exceed 1 MiB");
			Check(entry->readRequests == std::array<uint32_t, 8>{ ChunkBytes, ChunkBytes, 37, ChunkBytes, ChunkBytes, 37, 0, 0 }, "chunk boundaries and tail are exact on both reads");
			Check(entry->seeks == 1 && entry->seekOffsets[0] == -static_cast<int32_t>(payload.size()), "second ReadAll really rewinds relative stream");
		}
		auto far = Backend::Bind("chunks/far-position.bin", "cursor:synthetic-above-int32", "abcd"); far->initialPosition = UINT32_MAX - 7;
		{
			auto resource = Open(provider, "chunks/far-position.bin", 4); auto bytes = resource->ReadAll(4);
			Check(bytes && *bytes == "abcd" && far->seeks == 2, "large uint32 cursor rewinds in signed-int32-safe relative steps");
			Check(far->seekOffsets[0] == -INT32_MAX && far->seekOffsets[1] == -INT32_MAX + 6, "large cursor rewind has no narrowing overflow");
		}
	}

	void OwnershipAndAllocationFailure()
	{
		EngineProvider provider;
		auto entry = Backend::Bind("ownership/bytes.bin", "owner:resource", std::string(128 * 1024, 'x'));
		{
			auto opened = provider.OpenResource("ownership/bytes.bin", entry->advertisedBytes);
			Check(bool(opened), "owned stream opens before allocation-failure injection");
			auto resource = std::move(*opened);
			Check(!opened->get() && Backend::registry.live == 1 && !entry->lastMetadata.expired(), "unique_ptr transfers one live stream owner");
			{
				LargeAllocationWatch watch;
				ErrorIs(resource->ReadAll(entry->advertisedBytes), Asset::ErrorCode::Memory, "real production string allocation failure translated to Memory");
				Check(watch.Attempts() == 1 && !entry->reads, "allocation failure reached actual file-sized allocation before read");
			}
			auto recovered = resource->ReadAll(entry->advertisedBytes);
			Check(recovered && *recovered == entry->payload, "same stream remains reusable after allocation failure");
			resource.reset();
			Check(Backend::registry.live == 0 && entry->closes == 1 && entry->lastMetadata.expired(), "explicit release after failure/success destroys backend and metadata once");
		}
		ErrorIs(provider.OpenResource("ownership/bytes.bin", 1), Asset::ErrorCode::Limit, "failed open also owns cleanup");
		Check(entry->opens == 2 && entry->closes == 2 && !Backend::registry.live, "success and failed-open resource lifetimes balanced");
	}

	const std::string Triangle = "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl painted\nf 1/1 2/2 3/3\n";
	std::string WithLibrary(std::string_view library) { return "mtllib " + std::string(library) + "\n" + Triangle; }
	Mesh::MeshLoadRequest Request(uint64_t generation, uint64_t emitter, std::string path)
	{
		Mesh::MeshLoadRequest request;
		request.generation = generation; request.emitter = emitter; request.mesh.asset = std::move(path);
		request.mesh.format = Mesh::AssetFormat::OBJ; request.mesh.valid = true;
		return request;
	}
	const Asset::MaterialSource& Painted(const Mesh::MeshLoadResult& result)
	{
		Check(result.asset && !result.error && result.asset->indices.size() == 3 && result.asset->triangleMaterials.size() == 1, "production Loader publishes complete triangle");
		return result.asset->materials.at(result.asset->triangleMaterials.at(0));
	}
	const Mesh::MeshLoadResult& Emitter(const std::vector<Mesh::MeshLoadResult>& results, uint64_t emitter)
	{
		const auto found = std::find_if(results.begin(), results.end(), [&](const auto& result) { return result.emitter == emitter; });
		Check(found != results.end(), "expected emitter result present"); return *found;
	}
	Mesh::MeshLoadResult LoadOne(const std::shared_ptr<Resources::Provider>& provider, std::string path, const Mesh::Limits& limits = {})
	{
		Mesh::MeshLoader loader; Check(bool(loader.Reset(1, provider, limits)), "single-resource Loader Reset");
		Check(bool(loader.Submit(Request(1, 1, std::move(path)))) && bool(loader.PumpGameThread()), "single-resource production OBJ Submit/Pump");
		auto results = loader.Drain(1); Check(results.size() == 1 && !Backend::registry.live, "single-resource transaction emits one result and releases streams");
		return std::move(results.front());
	}

	void LoaderImportDedupAndReload()
	{
		auto obj = Backend::Bind("meshes/probe/model.obj", "obj-storage://owner-A/object:23", WithLibrary("materials/model.mtl"));
		auto mtl = Backend::Bind("meshes/probe/materials/model.mtl", "material-storage://owner-B/object:8",
			"newmtl painted\nKd .2 .4 .6\nd .75\nPm .8\nPr .25\nmap_Kd textures/base.dds\nmap_AO textures/base.dds\n");
		auto dds = Backend::Bind("meshes/probe/materials/textures/base.dds", "opaque-dds-container:91/entry:3", "DDS dependency marker; not GPU decoding");
		auto provider = Provider(); Mesh::MeshLoader loader;
		Check(!loader.Submit(Request(1, 1, "meshes/probe/model.obj")), "uninitialized Loader rejects submission");
		Check(!loader.Reset(1, std::shared_ptr<Resources::Provider>{}), "null resource provider cannot authorize Loader");
		Check(bool(loader.Reset(1, provider)) && !loader.Reset(1, provider), "Loader requires strictly newer generation");
		const auto unopened = Backend::registry.opens;
		Check(!loader.Submit(Request(0, 1, "meshes/probe/model.obj")) && !loader.Submit(Request(1, 1, "../escape.obj")), "stale and dangerous Loader submissions rejected");
		Check(Backend::registry.opens == unopened, "Loader admission failures do not construct backend streams");
		Check(bool(loader.Submit(Request(1, 1, "meshes/probe/model.obj"))), "first provider-backed OBJ submitted");
		Check(bool(loader.Submit(Request(1, 2, "MESHES\\PROBE\\MODEL.OBJ"))), "case/separator alias submitted");
		Check(bool(loader.Submit(Request(1, 1, "meshes/probe/model.obj"))), "repeat emitter idempotent");
		Check(bool(loader.PumpGameThread()), "actual production OBJ Loader Pump");
		Check(loader.Drain(0).empty(), "stale drain cannot take current results");
		auto results = loader.Drain(1); Check(results.size() == 2, "one ready result per unique emitter");
		const auto& first = Emitter(results, 1); const auto& second = Emitter(results, 2);
		const auto& material = Painted(first);
		Check(first.asset == second.asset && bool(Asset::Validate(*first.asset)), "aliases share same actual immutable normalized asset");
		Check(first.asset->source.path == "meshes/probe/model.obj" && first.asset->source.contentGeneration == 1, "source identity is virtual and generation scoped");
		Check(material.name == "painted" && std::abs(material.baseColor[0] - .2f) < .0001f && material.baseColor[3] == .75f && material.metallic == .8f && material.roughness == .25f, "production MTL constants reach actual material");
		Check(material.baseColorTexture.path == "meshes/probe/materials/textures/base.dds" && material.ambientOcclusionTexture.path == material.baseColorTexture.path, "MTL-relative DDS identities resolved without physical roots");
		Check(obj->opens == 1 && obj->reads == 1 && mtl->opens == 1 && mtl->reads == 1 && dds->opens == 1, "OBJ/MTL read through provider and duplicate DDS dependency opens once");
		Check(loader.Usage().imports == 1 && loader.Usage().cpuBytes > 0 && !loader.Usage().retainedBufferBytes && !loader.Usage().stagingPeakBytes, "OBJ ledger records one CPU import, no retained engine GPU data");
		const auto opens = Backend::registry.opens;
		Check(bool(loader.PumpGameThread()) && loader.Drain(1).empty() && Backend::registry.opens == opens, "per-frame Pump does not reopen cached resources");
		Check(bool(loader.Submit(Request(1, 3, "meshes/probe/model.obj"))), "late same-asset subscriber admitted");
		auto late = loader.Drain(1); Check(late.size() == 1 && late[0].asset == first.asset && Backend::registry.opens == opens, "late subscriber reuses cached immutable asset");
		Check(bool(loader.Submit(Request(1, 4, "meshes/probe/model.obj"))), "old-generation result queued before Reset");
		auto oldAsset = first.asset;
		Check(bool(loader.Reset(2, provider)) && loader.Drain(1).empty() && loader.Drain(2).empty(), "Reset cancels old queued results");
		auto replacement = Backend::Bind("meshes/probe/materials/model.mtl", "new-owner://replacement-object:200",
			"newmtl painted\nKd .9 .1 .3\nmap_Kd textures/base.dds\n");
		Check(bool(loader.Submit(Request(2, 5, "meshes/probe/model.obj"))) && bool(loader.PumpGameThread()), "new generation reimports provider's replacement mapping");
		auto reloaded = loader.Drain(2); Check(reloaded.size() == 1, "one reloaded result");
		Check(reloaded[0].asset != oldAsset && reloaded[0].asset && reloaded[0].asset->source.contentGeneration == 2 && Painted(reloaded[0]).baseColor[0] == .9f, "reload changes material bytes and asset identity");
		Check(oldAsset->materials.at(oldAsset->triangleMaterials.at(0)).baseColor[0] == .2f, "old caller-owned immutable asset remains unchanged");
		Check(obj->opens == 2 && replacement->opens == 1 && dds->opens == 2 && !Backend::registry.live, "reloaded transaction reopens virtual dependencies and releases all streams");
		Check(!loader.ScheduleGameThread(), "offline Loader cannot claim executing SKSE task");
	}

	void LoaderErrorIsolation()
	{
		Backend::Bind("meshes/isolation/good.obj", "isolation:good-obj", WithLibrary("good.mtl"));
		Backend::Bind("meshes/isolation/good.mtl", "isolation:good-mtl", "newmtl painted\nKd .2 .4 .6\n");
		Backend::Bind("meshes/isolation/malformed.obj", "isolation:malformed", "v 0 0 0\nf 1 2 3\n");
		Backend::Bind("meshes/isolation/missing-mtl.obj", "isolation:missing-mtl", WithLibrary("absent.mtl"));
		Backend::Bind("meshes/isolation/missing-dds.obj", "isolation:missing-dds", WithLibrary("missing-dds.mtl"));
		Backend::Bind("meshes/isolation/missing-dds.mtl", "isolation:missing-dds-mtl", "newmtl painted\nmap_Kd textures/absent.dds\n");
		Backend::Bind("meshes/isolation/unsafe-mtl.obj", "isolation:unsafe-mtl", WithLibrary("../escape.mtl"));
		Backend::Bind("meshes/isolation/unsafe-dds.obj", "isolation:unsafe-dds", WithLibrary("unsafe-dds.mtl"));
		Backend::Bind("meshes/isolation/unsafe-dds.mtl", "isolation:unsafe-dds-mtl", "newmtl painted\nmap_Kd ../escape.dds\n");
		auto shortObj = Backend::Bind("meshes/isolation/short.obj", "isolation:short", WithLibrary("good.mtl")); shortObj->shortReadOn = 1;
		// Unsafe literal and parent-collapsed names deliberately resolve in the backend.
		// Lexical admission must reject them before either canary can be opened.
		auto escapeMtl = Backend::Bind("meshes/isolation/../escape.mtl", "isolation:escape-mtl", "newmtl painted\nKd .1 .2 .3\n");
		auto escapeDds = Backend::Bind("meshes/isolation/../escape.dds", "isolation:escape-dds", "DDS escape canary");
		Backend::registry.names[Backend::LookupKey("meshes/escape.mtl")] = "isolation:escape-mtl";
		Backend::registry.names[Backend::LookupKey("meshes/escape.dds")] = "isolation:escape-dds";
		auto provider = Provider(); Mesh::MeshLoader loader; Check(bool(loader.Reset(1, provider)), "isolation Loader Reset");
		const std::array names{ "good", "missing", "malformed", "missing-mtl", "missing-dds", "unsafe-mtl", "unsafe-dds", "short" };
		for (size_t index = 0; index < names.size(); ++index)
			Check(bool(loader.Submit(Request(1, index + 1, "meshes/isolation/" + std::string(names[index]) + ".obj"))), "isolation request admitted");
		Check(bool(loader.PumpGameThread()), "content failures do not abort production Pump");
		auto results = loader.Drain(1); Check(results.size() == names.size(), "all good and failing emitters receive one result");
		Painted(Emitter(results, 1));
		for (uint64_t emitter = 2; emitter <= names.size(); ++emitter) {
			const auto& result = Emitter(results, emitter); Check(!result.asset && result.error.has_value(), "failure localized to its emitter, no partial asset");
			if (emitter != 3 && emitter != 8) Check(result.error->code == Asset::ErrorCode::Path, "missing or unsafe dependency keeps Path classification");
			if (emitter == 8) Check(result.error->code == Asset::ErrorCode::Syntax, "short read classification survives production Loader");
		}
		Check(!escapeMtl->opens && !escapeDds->opens && !Backend::registry.live, "unsafe MTL/DDS dependencies cannot open resolvable backend canaries");
		const auto opens = Backend::registry.opens;
		Check(bool(loader.Submit(Request(1, 20, "meshes/isolation/missing-dds.obj"))), "late failed-asset subscriber admitted");
		auto cached = loader.Drain(1); Check(cached.size() == 1 && cached[0].error && !cached[0].asset && Backend::registry.opens == opens, "failed requests are deduplicated without repeated backend work");
		Backend::Bind("meshes/isolation/textures/absent.dds", "recovered-dds://new-source", "DDS dependency marker");
		Check(bool(loader.Reset(2, provider)) && bool(loader.Submit(Request(2, 21, "meshes/isolation/missing-dds.obj"))) && bool(loader.PumpGameThread()), "new generation retries previously missing virtual dependency");
		auto recovered = loader.Drain(2); Check(recovered.size() == 1 && recovered[0].asset && !recovered[0].error, "previous isolated DDS error recovers on reload");
	}

	void LoaderFileBudgets()
	{
		auto provider = Provider(); Mesh::Limits limits; limits.fileBytes = 1024;
		auto largeObj = Backend::Bind("meshes/limits/large.obj", "limits:large-obj", "", 2 * ChunkBytes);
		Mesh::MeshLoader loader; Check(bool(loader.Reset(1, provider, limits)), "file-budget Loader Reset");
		Check(bool(loader.Submit(Request(1, 1, "meshes/limits/large.obj"))), "oversized OBJ request queues without opening");
		{
			LargeAllocationWatch watch;
			Check(bool(loader.PumpGameThread()), "oversized OBJ is isolated failure, not Pump failure");
			Check(!watch.Attempts(), "Loader's oversized OBJ is rejected before a file-sized allocation");
		}
		auto objResult = loader.Drain(1); Check(objResult.size() == 1 && objResult[0].error && objResult[0].error->code == Asset::ErrorCode::Limit && !objResult[0].asset, "Loader propagates OBJ source ceiling");
		Check(largeObj->opens == 1 && !largeObj->reads && !Backend::registry.live, "oversized OBJ never read and stream released");
		Backend::Bind("meshes/limits/mtl.obj", "limits:mtl-owner", WithLibrary("large.mtl"));
		auto largeMtl = Backend::Bind("meshes/limits/large.mtl", "limits:large-mtl", "", 2 * ChunkBytes);
		auto mtlResult = LoadOne(provider, "meshes/limits/mtl.obj", limits);
		Check(mtlResult.error && mtlResult.error->code == Asset::ErrorCode::Limit && !mtlResult.asset && largeMtl->opens == 1 && !largeMtl->reads, "same file ceiling applies before MTL read");
		Backend::Bind("meshes/limits/dds.obj", "limits:dds-owner", WithLibrary("dds.mtl"));
		Backend::Bind("meshes/limits/dds.mtl", "limits:dds-mtl", "newmtl painted\nmap_Kd large.dds\n");
		auto largeDds = Backend::Bind("meshes/limits/large.dds", "limits:large-dds", "", 2 * ChunkBytes);
		auto ddsResult = LoadOne(provider, "meshes/limits/dds.obj", limits);
		Check(ddsResult.error && ddsResult.error->code == Asset::ErrorCode::Limit && !ddsResult.asset && largeDds->opens == 1 && !largeDds->reads, "DDS dependency cannot bypass per-source budget by only being pinned");
	}

	void LoaderSingleActiveStream()
	{
		std::string obj = "mtllib all.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\n", mtl;
		constexpr std::array keys{ "map_Kd", "map_d", "map_Ke", "norm", "map_Pm", "map_Pr", "map_AO" };
		std::vector<std::shared_ptr<Backend::Entry>> dependencies;
		for (size_t material = 0; material < 3; ++material) {
			const auto name = "m" + std::to_string(material);
			obj += "usemtl " + name + "\nf 1 2 3\n"; mtl += "newmtl " + name + "\n";
			for (size_t kind = 0; kind < keys.size(); ++kind) {
				const auto file = "dep" + std::to_string(material * keys.size() + kind) + ".dds";
				mtl += std::string(keys[kind]) + " " + file + "\n";
				auto entry = Backend::Bind("meshes/streams/" + file, "private-buffer-fixture:" + file, "DDS dependency admission marker");
				entry->privateBufferBytes = 600 * 1024; dependencies.push_back(std::move(entry));
			}
		}
		auto source = Backend::Bind("meshes/streams/all.obj", "private-buffer-fixture:obj", std::move(obj));
		auto library = Backend::Bind("meshes/streams/all.mtl", "private-buffer-fixture:mtl", std::move(mtl));
		auto result = LoadOne(Provider(), "meshes/streams/all.obj");
		Check(result.asset && !result.error && result.asset->indices.size() == 9, "real Loader imports three materials with 21 DDS dependencies");
		Check(source->reads == 1 && library->reads == 1, "OBJ and MTL read once before their streams close");
		Check(dependencies.size() == 21, "21 distinct texture identities authored without shrinking the scenario");
		for (const auto& dependency : dependencies)
			Check(dependency->opens == 1 && dependency->closes == 1 && !dependency->reads, "size-only DDS admission closes each stream without reading");
		Check(Backend::registry.peakLive == 1, "Loader never retains a resource stream while opening its next dependency");
		Check(Backend::registry.peakPrivateBytes == 600 * 1024 && !Backend::registry.privateBytes, "only one synthetic private buffer is live at peak and all are released");
		std::cout << "LOADER_21_DDS_PEAK_ACTIVE_STREAMS=" << Backend::registry.peakLive
			<< "\nSIMULATED_PRIVATE_BUFFER_PEAK=" << Backend::registry.peakPrivateBytes << '\n';
	}

	void LoaderAggregateBudget()
	{
		std::string heavy = "v 0 0 0\nv 1 0 0\nv 0 1 0\n";
		for (int triangle = 0; triangle < 1000; ++triangle) heavy += "f 1 2 3\n";
		Backend::Bind("meshes/aggregate/heavy.obj", "aggregate://one-source-many-import-options", std::move(heavy));
		auto provider = Provider(); Mesh::Limits limits; limits.cpuPeakBytes = 16ull * 1024 * 1024;
		Mesh::MeshLoader loader; Check(bool(loader.Reset(1, provider, limits)), "aggregate CPU budget Reset");
		for (uint64_t index = 0; index < 80; ++index) {
			auto request = Request(1, index + 1, "meshes/aggregate/heavy.obj"); request.mesh.surface.roughness = .05f + static_cast<float>(index) / 100;
			Check(bool(loader.Submit(std::move(request))), "bounded unique import options fit request metadata budget");
		}
		Check(bool(loader.PumpGameThread()), "aggregate budget errors remain per-request");
		auto results = loader.Drain(1); Check(results.size() == 80, "all aggregate requests receive results");
		size_t ready = 0, denied = 0;
		for (const auto& result : results) {
			if (result.asset && !result.error) ++ready;
			else if (!result.asset && result.error && result.error->code == Asset::ErrorCode::Memory) ++denied;
			else Check(false, "aggregate failure must be a structured Memory rejection");
		}
		Check(ready > 0 && denied > 0 && ready + denied == results.size(), "production shared CPU budget admits some and rejects aggregate excess");
		Check(loader.Usage().cpuBytes <= limits.cpuPeakBytes && !Backend::registry.live, "shared resident ledger stays bounded and releases all input streams");
		std::cout << "AGGREGATE_READY=" << ready << "\nAGGREGATE_MEMORY_REJECTED=" << denied << '\n';
	}
}

int main()
{
	try {
		std::cout << "SCOPE=offline production EngineProvider<controlled BinaryStream> and production MeshLoader OBJ chain\n";
#ifdef _MSC_FULL_VER
		std::cout << "MSC_FULL_VER=" << _MSC_FULL_VER << '\n';
#endif
		Run("safe_names_before_backend_and_virtual_resolution", SafeNames);
		Run("byte_ceilings_before_read_and_allocation", ByteCeilings);
		Run("empty_missing_and_invalid_handles", EmptyMissingAndBadHandles);
		Run("short_read_length_change_invalidation_and_rewind_failure", ReadFaults);
		Run("chunked_repeat_and_signed_relative_rewind", ChunkingAndRepeat);
		Run("raii_and_real_string_allocation_failure", OwnershipAndAllocationFailure);
		Run("production_obj_mtl_dds_dedup_and_reload", LoaderImportDedupAndReload);
		Run("production_loader_dependency_errors_are_isolated", LoaderErrorIsolation);
		Run("production_loader_obj_mtl_dds_file_budgets", LoaderFileBudgets);
		Run("production_loader_21_dds_single_active_stream", LoaderSingleActiveStream);
		Run("production_loader_aggregate_cpu_budget", LoaderAggregateBudget);
		std::cout << "CASES=" << cases << "\nASSERTIONS=" << assertions << "\nMESH_ENGINE_RESOURCES_PROBE=PASS\n"
			"PRODUCTION_ENGINE_PROVIDER_TEMPLATE=1\nPRODUCTION_OBJ_LOADER=1\n"
			"SYNTHETIC_PRIVATE_BUFFER_ONLY=1\nENGINE_INTERNAL_BUFFER_CAPACITY_VALIDATED=0\nENGINE_GLOBAL_CACHE_BUDGET_VALIDATED=0\n"
			"REAL_ENGINE_STREAM_EXECUTED=0\nREAL_BSMODELDB_DEMAND=0\nMO2_VALIDATED=0\nBSA_VALIDATED=0\nDDS_GPU_DECODED=0\nGAME_RUNTIME_VALIDATED=0\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "FAIL CASE=" << currentCase << " ASSERTIONS=" << assertions << " ERROR=" << error.what() << '\n';
		return 1;
	}
}
