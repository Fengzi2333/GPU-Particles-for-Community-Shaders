#pragma once
#include <array>
#include <d3d11.h>
#include "ParticleLightState.h"

namespace ParticleShadowRuntime
{
	/** Fixed-capacity render-owner diagnostics; tokens describe existing gates, never admission. */
	struct Diagnostics
	{
		struct Phase
		{
			uint32_t frame{};
			uint64_t epoch{};
			const char* reason{ "not_called" };
		};
		struct Production : Phase
		{
			const char* beginReason{ "not_called" };
			const char* invalidation{ "none" };
			D3D11_TEXTURE2D_DESC texture{};
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			uint32_t candidates{}, draws{}, targetDraws{}, clears{}, targetClears{}, writes{}, unknownCommands{}, foreign{}, nesting{};
			uint32_t proofMissing{}, proofInvalid{}, frozen{};
			ParticleShadowDiagnostics::Phase makeShadow;
			const char* atlasReason{ "not_called" };
			HRESULT atlasResult{ S_OK };
		};
		struct Consumption : Phase
		{
			uint64_t publicationEpoch{};
			uint32_t candidates{}, accepted{};
		};
		uint32_t hookMask{}; // bits: DrawIndexed, Draw, IndexedInstanced, Instanced, Auto, indirect39/40, CopyRegion, Copy, Update, Clear, Resolve, Execute.
		Phase begin;
		Production production; // latest completed Freeze; survives the next Begin.
		Consumption consume;
	};
	/** @brief Read the latest completed phases on the render owner thread (same as existing epoch getters). */
	Diagnostics GetDiagnostics() noexcept;
	/** @brief Publish installation coverage only; does not enable or disable any hook. */
	void PublishHookMask(uint32_t mask) noexcept;
}
