// Actual C++ allocation high-water probe around the existing whole-production transaction boundary.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>

namespace AllocationBudget
{
	struct alignas(std::max_align_t) Header { void* raw; size_t bytes; uint64_t epoch; };
	inline std::atomic<bool> enabled = false;
	inline std::atomic<uint64_t> epoch = 0, current = 0, peak = 0, largeCurrent = 0, largePeak = 0, largeAttempts = 0;
	constexpr size_t LargeThreshold = 600000; // Same large-allocation class as the independent 8,602,370B reproduction.
	void Raise(std::atomic<uint64_t>& value, uint64_t candidate)
	{
		auto previous = value.load();
		while (previous < candidate && !value.compare_exchange_weak(previous, candidate)) {}
	}
	void* Allocate(size_t bytes, size_t alignment = alignof(std::max_align_t))
	{
		alignment = std::max(alignment, alignof(Header));
		if (alignment > SIZE_MAX - sizeof(Header) || bytes > SIZE_MAX - sizeof(Header) - alignment) throw std::bad_alloc();
		const auto chargedEpoch = enabled.load() ? epoch.load() : 0;
		if (chargedEpoch && bytes >= LargeThreshold) ++largeAttempts;
		auto* raw = std::malloc(std::max<size_t>(bytes, 1) + sizeof(Header) + alignment);
		if (!raw) throw std::bad_alloc();
		const auto address = (reinterpret_cast<uintptr_t>(raw) + sizeof(Header) + alignment - 1) & ~(uintptr_t(alignment) - 1);
		auto* header = reinterpret_cast<Header*>(address) - 1;
		*header = { raw, bytes, chargedEpoch };
		if (chargedEpoch) {
			Raise(peak, current.fetch_add(bytes) + bytes);
			if (bytes >= LargeThreshold) Raise(largePeak, largeCurrent.fetch_add(bytes) + bytes);
		}
		return reinterpret_cast<void*>(address);
	}
	void Free(void* pointer) noexcept
	{
		if (!pointer) return;
		auto* header = static_cast<Header*>(pointer) - 1;
		if (header->epoch && header->epoch == epoch.load()) {
			current.fetch_sub(header->bytes);
			if (header->bytes >= LargeThreshold) largeCurrent.fetch_sub(header->bytes);
		}
		std::free(header->raw);
	}
	struct Measurement { uint64_t peak, largePeak, largeAttempts; };
	class Window
	{
		bool active_ = true;
	public:
		Window()
		{
			if (enabled.load()) throw std::runtime_error("allocation measurement cannot nest");
			++epoch; current = 0; peak = 0; largeCurrent = 0; largePeak = 0; largeAttempts = 0; enabled = true;
		}
		Measurement Stop()
		{
			enabled = false; active_ = false;
			return { peak.load(), largePeak.load(), largeAttempts.load() };
		}
		~Window() { if (active_) enabled = false; }
		Window(const Window&) = delete;
		Window& operator=(const Window&) = delete;
	};
}
void* operator new(size_t bytes) { return AllocationBudget::Allocate(bytes); }
void* operator new[](size_t bytes) { return AllocationBudget::Allocate(bytes); }
void* operator new(size_t bytes, std::align_val_t alignment) { return AllocationBudget::Allocate(bytes, static_cast<size_t>(alignment)); }
void* operator new[](size_t bytes, std::align_val_t alignment) { return AllocationBudget::Allocate(bytes, static_cast<size_t>(alignment)); }
void operator delete(void* pointer) noexcept { AllocationBudget::Free(pointer); }
void operator delete[](void* pointer) noexcept { AllocationBudget::Free(pointer); }
void operator delete(void* pointer, size_t) noexcept { AllocationBudget::Free(pointer); }
void operator delete[](void* pointer, size_t) noexcept { AllocationBudget::Free(pointer); }
void operator delete(void* pointer, std::align_val_t) noexcept { AllocationBudget::Free(pointer); }
void operator delete[](void* pointer, std::align_val_t) noexcept { AllocationBudget::Free(pointer); }
void operator delete(void* pointer, size_t, std::align_val_t) noexcept { AllocationBudget::Free(pointer); }
void operator delete[](void* pointer, size_t, std::align_val_t) noexcept { AllocationBudget::Free(pointer); }
void* operator new(size_t bytes, const std::nothrow_t&) noexcept { try { return ::operator new(bytes); } catch (...) { return nullptr; } }
void* operator new[](size_t bytes, const std::nothrow_t&) noexcept { try { return ::operator new[](bytes); } catch (...) { return nullptr; } }
void* operator new(size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept { try { return ::operator new(bytes, alignment); } catch (...) { return nullptr; } }
void* operator new[](size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept { try { return ::operator new[](bytes, alignment); } catch (...) { return nullptr; } }
void operator delete(void* pointer, const std::nothrow_t&) noexcept { AllocationBudget::Free(pointer); }
void operator delete[](void* pointer, const std::nothrow_t&) noexcept { AllocationBudget::Free(pointer); }
void operator delete(void* pointer, std::align_val_t, const std::nothrow_t&) noexcept { AllocationBudget::Free(pointer); }
void operator delete[](void* pointer, std::align_val_t, const std::nothrow_t&) noexcept { AllocationBudget::Free(pointer); }

#include "../../CommunityShaders/src/Features/GPUParticlesMeshResources.h"
static std::shared_ptr<GPUParticlesMesh::Resources::Provider> BudgetResourceProvider();
// Reuse the existing host/INI/shader/device boundaries and extracted COMPLETE production
// LoadEmitters/QueueMeshAssets/PrepareMeshResources. Its old main is compiled, never run.
#define main UnexecutedMeshTransactionContractMain
#include "mesh_transaction_contract_probe.cpp"
#undef main

namespace BudgetFixture
{
	namespace Resources = GPUParticlesMesh::Resources;
	namespace Asset = GPUParticlesMesh::Asset;
	namespace Atlas = GPUParticlesMesh::Atlas;
	constexpr uint64_t WholeLimit = 8ull * 1024 * 1024;
	constexpr size_t SourceBytes = 600 * 1024;
	constexpr uint64_t AtlasLimit = 64 * 1024;
	constexpr size_t OversizedBytes = 2 * 1024 * 1024;
	struct Entry { std::string payload; uint64_t opens = 0, reads = 0; };
	std::map<std::string, std::shared_ptr<Entry>> entries;
	uint64_t liveStreams = 0, peakStreams = 0;
	std::string Key(std::string_view name)
	{
		std::string key(name);
		for (auto& value : key) {
			if (value == '\\') value = '/';
			else if (value >= 'A' && value <= 'Z') value = static_cast<char>(value + ('a' - 'A'));
		}
		return key;
	}
	std::shared_ptr<Entry> Bind(std::string_view name, std::string payload)
	{
		auto entry = std::make_shared<Entry>(); entry->payload = std::move(payload); entries[Key(name)] = entry; return entry;
	}
	// Primitive in-memory backend only. There is NO second path validator, ceiling check,
	// rewind loop or complete-read implementation here; those run in EngineProvider.
	class BinaryStream
	{
		std::shared_ptr<Entry> entry_;
		uint32_t position_ = 0;
	public:
		struct Metadata { uint32_t totalSize; };
		std::unique_ptr<Metadata> stream;
		explicit BinaryStream(const std::string& name)
		{
			++liveStreams; peakStreams = std::max(peakStreams, liveStreams);
			const auto found = entries.find(Key(name)); if (found == entries.end()) return;
			entry_ = found->second; ++entry_->opens;
			if (entry_->payload.size() <= UINT32_MAX) stream = std::make_unique<Metadata>(Metadata{ static_cast<uint32_t>(entry_->payload.size()) });
		}
		~BinaryStream() { --liveStreams; }
		BinaryStream(const BinaryStream&) = delete;
		BinaryStream& operator=(const BinaryStream&) = delete;
		bool good() const { return bool(stream); }
		uint32_t tell() const { return position_; }
		void seek(int32_t offset)
		{
			const auto destination = int64_t(position_) + offset;
			if (destination >= 0 && destination <= UINT32_MAX) position_ = static_cast<uint32_t>(destination);
		}
		bool read(char* destination, uint32_t count)
		{
			if (!entry_) return false;
			++entry_->reads;
			const size_t available = position_ < entry_->payload.size() ? entry_->payload.size() - position_ : 0;
			const auto copied = std::min<size_t>(count, available);
			if (copied) std::memcpy(destination, entry_->payload.data() + position_, copied);
			position_ += static_cast<uint32_t>(copied); return copied == count;
		}
	};
#ifdef MESH_RESOURCE_BUDGET_NEGATIVE_READ_CEILING
	// Explicit FAULT at the provider test boundary. The real EngineProvider still
	// performs each read, but both caller-provided limits are intentionally dropped.
	// The same unmodified peak assertions must catch this even when Atlas rejects later.
	class UnboundedConsumerStream final : public Resources::Stream
	{
		std::unique_ptr<Resources::Stream> source_;
	public:
		explicit UnboundedConsumerStream(std::unique_ptr<Resources::Stream> source) : source_(std::move(source)) {}
		uint64_t Size() const override { return source_->Size(); }
		Asset::Result<std::string> ReadAll(uint64_t) override { return source_->ReadAll(UINT64_MAX); }
	};
	class IgnoredCeilingProvider final : public Resources::Provider
	{
		Resources::EngineProvider<BinaryStream> source_;
	public:
		Asset::Result<std::unique_ptr<Resources::Stream>> OpenResource(std::string_view name, uint64_t) const override
		{
			auto opened = source_.OpenResource(name, UINT64_MAX);
			if (!opened) return std::unexpected(opened.error());
			return std::unique_ptr<Resources::Stream>(std::make_unique<UnboundedConsumerStream>(std::move(*opened)));
		}
	};
#endif
	struct PeakViolation : std::runtime_error { using std::runtime_error::runtime_error; };
	void PeakWithin(std::string_view scenario, uint64_t limit, AllocationBudget::Measurement measured)
	{
		std::cout << "CASE=" << scenario << " CPU_LIMIT=" << limit << " ACTUAL_CPP_PEAK=" << measured.peak
			<< " PEAK_LARGE_CPP_ALLOCATIONS=" << measured.largePeak << " LARGE_ALLOCATION_ATTEMPTS=" << measured.largeAttempts << '\n';
		if (measured.peak > limit)
			throw PeakViolation("ACTUAL_CPP_PEAK_EXCEEDED CASE=" + std::string(scenario) + " LIMIT=" + std::to_string(limit) + " PEAK=" + std::to_string(measured.peak));
	}
	std::string DDS(size_t encodedBytes)
	{
		DirectX::ScratchImage image; hr(image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, 2, 2, 1, 1));
		for (size_t pixel = 0; pixel < image.GetPixelsSize(); pixel += 4) {
			auto* value = image.GetPixels() + pixel; value[0] = 64; value[1] = 128; value[2] = 192; value[3] = 255;
		}
		DirectX::Blob blob;
		hr(DirectX::SaveToDDSMemory(image.GetImages(), image.GetImageCount(), image.GetMetadata(), DirectX::DDS_FLAGS_FORCE_DX10_EXT, blob));
		std::string bytes(reinterpret_cast<const char*>(blob.GetBufferPointer()), blob.GetBufferSize());
		if (bytes.size() > encodedBytes) throw std::runtime_error("DDS fixture cap too small");
		bytes.resize(encodedBytes, '\0');
		// Padding preserves the original valid DDS fixture and exact historical source size.
		DirectX::TexMetadata metadata{}; DirectX::ScratchImage decoded;
		hr(DirectX::LoadFromDDSMemory(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), DirectX::DDS_FLAGS_NONE, &metadata, decoded));
		check(metadata.width == 2 && metadata.height == 2 && metadata.arraySize == 1 && decoded.GetPixelsSize() == 16 && bytes.size() == encodedBytes,
			"valid 2x2 DDS retains exact padded source length");
		return bytes;
	}
	void WholeTransaction()
	{
		const auto dds = DDS(SourceBytes);
		std::string obj = "mtllib a.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\n", mtl;
		constexpr std::array keys{ "map_Kd", "map_d", "map_Ke", "norm", "map_Pm", "map_Pr", "map_AO" };
		for (size_t material = 0; material < 3; ++material) {
			const auto name = "m" + std::to_string(material);
			obj += "usemtl " + name + "\nf 1 2 3\n"; mtl += "newmtl " + name + "\n";
			for (size_t kind = 0; kind < keys.size(); ++kind) {
				const auto file = "dep" + std::to_string(material * keys.size() + kind) + ".dds";
				Bind("meshes/" + file, dds); mtl += std::string(keys[kind]) + " " + file + "\n";
			}
		}
		Bind("meshes/a.obj", std::move(obj)); Bind("meshes/a.mtl", std::move(mtl));
		check(entries.size() == 23, "unchanged 21 distinct 600KiB DDS plus OBJ and MTL fixture");
		write(contentRoot / "emitters" / "a-native.ini", "[Emitter]\nRenderMode=Billboard\nMaxParticles=2\n"); configure();
		GPUParticles particles; particles.settings.MeshCpuPeakBytes = WholeLimit;
		AllocationBudget::Window allocations;
		particles.LoadEmitters(false); particles.BuildPool();
		if (!particles.meshRuntime || particles.meshRuntime->failed || particles.meshRuntime->pending != 1) throw std::runtime_error("whole transaction did not reach one real Loader request");
		if (particles.emitters.size() != 2) throw std::runtime_error("whole transaction changed fixture emitter cardinality");
		const auto nativeMode = particles.emitters[0].renderMode;
		const auto nativeBase = particles.emitters[0].slotBase, nativeQuota = particles.emitters[0].quota;
		pump(particles);
		const auto measured = allocations.Stop();
		check(!particles.meshRuntime->committed && !particles.meshRuntime->admitted.at(1), "over-budget Mesh rejected without partial admission");
		check(particles.emitters[0].renderMode == nativeMode && nativeMode == GPUParticles::RenderMode::Billboard &&
			particles.emitters[0].slotBase == nativeBase && nativeBase == 0 && particles.emitters[0].quota == nativeQuota && nativeQuota == 2 &&
			particles.emitters[1].renderMode == GPUParticles::RenderMode::Mesh && particles.emitters[1].slotBase == 2 && particles.emitters[1].quota == 1,
			"whole transaction budget refusal leaves native plan and authored Mesh shape unchanged");
		check(particles.meshRuntime->loaded.at(1) && particles.meshRuntime->loader.Usage().imports == 1 && !liveStreams,
			"actual production Loader completes OBJ/MTL before Atlas budget refusal and releases streams");
		std::cout << "WHOLE_TRANSACTION_CPU_LIMIT=" << WholeLimit << " DDS_COUNT=21 DDS_SOURCE_BYTES=" << SourceBytes
			<< " COMMITTED=" << particles.meshRuntime->committed << " LOADER_CPU=" << particles.meshRuntime->loader.Usage().cpuBytes << '\n';
		PeakWithin("whole", WholeLimit, measured);
		check(measured.largeAttempts > 0 && measured.largePeak >= SourceBytes, "peak oracle observed real large source allocations, not only a rejection flag");
	}
	void TinyAtlas()
	{
		auto source = Bind("textures/large.dds", DDS(OversizedBytes));
		auto provider = BudgetResourceProvider();
		std::vector<Atlas::SurfaceInput> inputs(1); inputs[0].textures[0].path = "textures/large.dds";
		uint64_t callbacks = 0, requestedMaximum = UINT64_MAX;
		Atlas::ReadSource reader = [&](std::string_view path, uint64_t maximumBytes) -> Asset::Result<std::string> {
			++callbacks; requestedMaximum = maximumBytes;
			auto opened = provider->OpenResource(path, maximumBytes);
			if (!opened) return std::unexpected(opened.error());
			return (*opened)->ReadAll(maximumBytes);
		};
		AllocationBudget::Window allocations;
		auto atlas = Atlas::Build(globals::d3d::device, globals::d3d::context, inputs, reader, 64ull * 1024 * 1024, AtlasLimit, 128ull * 1024 * 1024);
		const auto measured = allocations.Stop();
		check(!atlas && (atlas.error().code == Asset::ErrorCode::Limit || atlas.error().code == Asset::ErrorCode::Memory), "64KiB Atlas refuses unchanged 2MiB DDS source");
		PeakWithin("atlas", AtlasLimit, measured);
		check(callbacks == 1 && requestedMaximum > 0 && requestedMaximum < AtlasLimit, "Atlas supplies remaining CPU-derived ceiling before callback");
		check(source->opens == 1 && !source->reads && !measured.largeAttempts && !liveStreams,
			"2MiB source rejected before primitive read or large allocation and stream immediately closed");
		std::cout << "ATLAS_REQUESTED_MAXIMUM=" << requestedMaximum << " ATLAS_SOURCE_BYTES=" << OversizedBytes << " SOURCE_READS=" << source->reads << '\n';
	}
}
static std::shared_ptr<GPUParticlesMesh::Resources::Provider> BudgetResourceProvider()
{
#ifdef MESH_RESOURCE_BUDGET_NEGATIVE_READ_CEILING
	return std::make_shared<BudgetFixture::IgnoredCeilingProvider>();
#else
	return std::make_shared<GPUParticlesMesh::Resources::EngineProvider<BudgetFixture::BinaryStream>>();
#endif
}

int main(int argc, char** argv)
{
	try {
		std::cout << std::unitbuf;
		if (argc != 3) throw std::runtime_error("Usage: mesh_engine_resource_budget_probe.exe fresh-case-directory whole|atlas");
		const std::string_view scenario(argv[2]);
		if (scenario != "whole" && scenario != "atlas") throw std::runtime_error("unknown budget scenario");
		std::array<wchar_t, 32768> module{};
		const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
		if (!length || length >= module.size()) throw std::runtime_error("cannot verify executable evidence location");
		const auto evidence = std::filesystem::path(argv[1]);
		if (!std::filesystem::is_directory(evidence) || !std::filesystem::equivalent(evidence.parent_path(), std::filesystem::path(module.data()).parent_path()))
			throw std::runtime_error("case evidence must be an existing direct child of executable directory");
		contentRoot = evidence / "data";
		if (std::filesystem::exists(contentRoot)) throw std::runtime_error("refusing reused budget fixture directory");
		std::filesystem::create_directories(contentRoot / "emitters");
		ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
		hr(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
		globals::d3d::device = device.Get(); globals::d3d::context = context.Get();
		std::cout << "MEASUREMENT=ordinary and aligned C++ new/new[] requested-byte high-water; fixture store and WARP warmup excluded\n"
			"ENGINE_INTERNAL_BUFFER_CAPACITY_VALIDATED=0\nENGINE_GLOBAL_CACHE_BUDGET_VALIDATED=0\nREAL_ENGINE_STREAM_EXECUTED=0\nREAL_BSMODELDB_DEMAND=0\n";
#ifdef MESH_RESOURCE_BUDGET_NEGATIVE_READ_CEILING
		std::cout << "FAULT=caller read ceiling intentionally ignored only at provider test boundary\n";
#endif
		if (scenario == "whole") BudgetFixture::WholeTransaction(); else BudgetFixture::TinyAtlas();
		std::cout << "MESH_ENGINE_RESOURCE_BUDGET_CASE=PASS CASE=" << scenario << '\n'; return 0;
	} catch (const BudgetFixture::PeakViolation& error) {
		std::cerr << error.what() << '\n'; return 2;
	} catch (const std::exception& error) {
		std::cerr << "RESOURCE_BUDGET_PROBE_ERROR " << error.what() << '\n'; return 1;
	}
}
