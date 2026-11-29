#pragma once

namespace GPUParticlesShadows
{
	enum class Route { None, NativeSunDepth, Transmittance };

	/** @brief CastShadows selects exactly one producer; neither route controls receiving. */
	constexpr Route Classify(bool castShadows, bool volume, bool mesh, bool opaque) noexcept
	{
		if (!castShadows) return Route::None;
		return !volume && mesh && opaque ? Route::NativeSunDepth : Route::Transmittance;
	}
}
