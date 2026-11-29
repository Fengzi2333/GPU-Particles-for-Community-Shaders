#pragma once
#include "GPUParticlesMeshConfig.h"
#include "GPUParticlesMeshAsset.h"
namespace GPUParticlesMesh::Resources { class Provider; }
#include <map>
#include <memory>
#include <optional>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace GPUParticlesMesh
{
	/** @brief NIF texture name admission; callers must also open it through the bounded resource provider. */
	inline Asset::Result<std::string> NifTextureReference(std::string_view reference)
	{
		auto normalized = Paths::NormalizeRelative(reference);
		if (normalized.empty() || !Equal(std::string_view(normalized).substr(0, 9), "textures/"))
			return Asset::Fail(Asset::ErrorCode::Path, "NIF texture requires safe Data-relative textures/ prefix");
		return normalized;
	}
	/** @brief Owned, explicit replacement by stable OBJ material name or NIF shape/N ordinal. */
	using MeshMaterialMap = std::map<std::string, Asset::MaterialSource>;
	struct MeshLoadRequest
	{
		uint64_t generation{}, emitter{};
		Config mesh;
		MeshMaterialMap materials;
		// Explicit complete fallback; absence does not authorize unsupported NIF materials.
		std::optional<Asset::MaterialSource> material;
	};
	struct MeshLoadResult
	{
		uint64_t generation{}, emitter{};
		std::shared_ptr<const Asset::Data> asset;
		std::optional<Asset::Error> error;
	};
	struct MeshLoaderUsage
	{
		uint64_t generation{}, cpuBytes{}, retainedBufferBytes{}, imports{}, stagingPeakBytes{};
	};

	/** @brief Generation-scoped engine-resource loader. No emitter pointers or OS/game directory discovery.
	 * Reset is a synchronous cancellation barrier; release drained results before Reset to avoid
	 * caller-owned old/new overlap. All methods serialize; engine/context Pumps must be called
	 * on their documented threads, never concurrently with engine tree mutation.
	 */
	class MeshLoader
	{
	public:
		MeshLoader();
		~MeshLoader();
		MeshLoader(const MeshLoader&) = delete;
		MeshLoader& operator=(const MeshLoader&) = delete;
		/** @brief Begin a strictly newer generation in the injected Data resource namespace.
		 * Runtime uses Skyrim's resource resolver for loose/MO2/BSA backend selection, not a physical-root sandbox.
		 * A resource stream admits names and byte lengths; it does not prove BSModelDB cache provenance.
		 * Offline fixtures may inject a provider without discovering a game installation.
		 */
		Asset::Result<void> Reset(uint64_t generation, std::shared_ptr<Resources::Provider> resources, Limits limits = {});
		/** @brief Queue copied configuration; duplicates share the same immutable normalized asset. */
		Asset::Result<void> Submit(MeshLoadRequest request);
		/** @brief DataLoaded-or-later game-thread entry; imports OBJ and Demands NIF once per unique request. */
		Asset::Result<void> PumpGameThread();
		/** @brief Queue the actual production game-thread Pump via SKSE AddTask. DataLoaded must already have occurred. */
		Asset::Result<void> ScheduleGameThread();
		/** @brief Immediate-context owner only: consume each pending NIF once, then release all engine objects. */
		Asset::Result<void> PumpRenderThread(ID3D11Device* device, ID3D11DeviceContext* context);
		/** @brief Drain only this generation; stale generations cannot take or publish current results. */
		std::vector<MeshLoadResult> Drain(uint64_t generation);
		/** @brief Add retainedBufferBytes AND stagingPeakBytes to the caller's total Mesh GPU peak. */
		MeshLoaderUsage Usage() const;
	private:
		struct Impl;
		std::shared_ptr<Impl> impl_;
	};
}
