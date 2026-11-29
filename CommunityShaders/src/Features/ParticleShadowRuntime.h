#pragma once
#include <cstdint>
#include "ParticleShadowRuntimeDiagnostics.h"

struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11Resource;
namespace RE { class BSShadowLight; }

/** @brief Production shadow ownership callbacks; no GPU readback is permitted here. */
namespace ParticleShadowRuntime
{
	void Begin() noexcept;
	void End() noexcept;
	void Freeze() noexcept;
	struct ProductionScope
	{
		ProductionScope() noexcept { Begin(); }
		~ProductionScope() { End(); }
		ProductionScope(const ProductionScope&) = delete;
		ProductionScope& operator=(const ProductionScope&) = delete;
	};
	void EnterLight(RE::BSShadowLight* light) noexcept;
	void ExitLight(RE::BSShadowLight* light) noexcept;
	void BeforeDraw(ID3D11DeviceContext* context) noexcept;
	void BeforeClear(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, unsigned flags) noexcept;
	void BeforeWrite(ID3D11DeviceContext* context, ID3D11Resource* destination) noexcept;
	void UnknownCommands(ID3D11DeviceContext* context) noexcept;
	uint64_t Epoch() noexcept;
	uint64_t SnapshotBytes() noexcept;
	/** @brief Published render-thread residency, including Mesh-only EVENT-retired snapshots; atomic CPU read. */
	uint64_t MeshSnapshotBytes() noexcept;
	uint64_t SnapshotResidentBytes() noexcept;
	/** @brief Immediate-context owner only; never blocks or flushes. */
	void PollSnapshotRetirement() noexcept;
	uint32_t FrozenCount() noexcept;
}
