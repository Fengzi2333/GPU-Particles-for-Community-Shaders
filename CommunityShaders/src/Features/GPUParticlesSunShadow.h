#pragma once

#include <cstdint>
#include <d3d11.h>

namespace RE { class BSShadowDirectionalLight; }

namespace GPUParticlesSunShadow
{
	struct Runtime;

	/** @brief Only the real main shadow producer may publish a native Mesh cast window. */
	struct MainScope
	{
		MainScope() noexcept;
		~MainScope();
		MainScope(const MainScope&) = delete;
		MainScope& operator=(const MainScope&) = delete;
	};

	/** @brief Bridge the already installed native directional cascade call, not the frame marker hook. */
	struct CascadeScope
	{
		explicit CascadeScope(RE::BSShadowDirectionalLight* light) noexcept;
		/** @brief Called after the original cascade returned, while its native attachment may still be bound. */
		void Finish() noexcept;
		~CascadeScope();
		CascadeScope(const CascadeScope&) = delete;
		CascadeScope& operator=(const CascadeScope&) = delete;

	private:
		bool entered{};
	};

	/** @brief Install receipt for the existing immediate-context hooks. */
	void SetHooksInstalled(bool installed) noexcept;
	/** @brief Observe a completed native depth clear, before any following draw. */
	void ObserveClear(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, UINT flags, float depth) noexcept;
	/** @brief Revoke proof across an unobserved write or command list. */
	void ObserveWrite(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT subresource = UINT(-1)) noexcept;
	void ObserveViewWrite(ID3D11DeviceContext* context, ID3D11View* view) noexcept;
	/** @brief Submit while the actual writable cascade is bound, before native copies and consumers. */
	void BeforeDraw(ID3D11DeviceContext* context) noexcept;
	/** @brief Handle an empty native batch when the bound attachment is about to be copied. */
	void BeforeCopy(ID3D11DeviceContext* context, ID3D11Resource* source, UINT subresource = UINT(-1)) noexcept;
}
