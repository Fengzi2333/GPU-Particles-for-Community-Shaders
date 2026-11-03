#pragma once
#include <cstdint>

namespace ParticleLighting
{
	/** @brief CPU verdict only; epoch 0 means the producer exports no generation. */
	struct TermState
	{
		bool available{};
		uint32_t frame{};
		uint64_t epoch{};
		const char* reason = "not_evaluated";
	};

	/** @brief A fresh consumption record; never carries resources or last-frame readiness. */
	struct Frame
	{
		uint32_t frame{};
		TermState core, ambient, ibl, skyVisibility, directional, directionalShadow, point, localShadow;
		explicit Frame(uint32_t current = 0) : frame(current)
		{
			core.frame = ambient.frame = ibl.frame = skyVisibility.frame = directional.frame =
				directionalShadow.frame = point.frame = localShadow.frame = current;
		}
		/** @brief Missing shared context selects the existing neutral material response. */
		float EffectiveLit(float configured) const { return core.available && core.frame == frame ? configured : 0.0f; }
	};

	/** @brief Point execution admission consumes the existing producer's Ready verdict. */
	inline bool BeginPointEvaluation(Frame& frame, bool wanted, bool loaded, bool publicationReady,
		bool dimensionsValid, bool resourcesPresent, bool sharedPresent)
	{
		const char* reason = !wanted ? "not_wanted" : !loaded ? "no_feature" : !publicationReady ? "publication_not_ready" :
			!dimensionsValid ? "invalid_dimensions" : !resourcesPresent ? "missing_point_resources" :
			!sharedPresent ? "missing_core_constants" : "pending_execution";
		frame.point = { false, frame.frame, 0, reason };
		frame.localShadow = { false, frame.frame, 0, "not_evaluated" };
		return wanted && loaded && publicationReady && dimensionsValid && resourcesPresent && sharedPresent;
	}

	/** @brief Directional publication precedence, independent of directional colour. */
	inline TermState DirectionalShadowState(uint32_t frame, bool loaded, bool map, bool lights, uint64_t epoch = 0)
	{
		return { loaded && map && lights, frame, epoch,
			!loaded ? "no_feature" : !map ? "no_map" : !lights ? "no_light_data" : "available" };
	}

	/** @brief Adapt already-authoritative producer readiness; no RGB/readiness inference. */
	inline void SetPixelStates(Frame& frame, bool core, bool ibl, bool sky, bool shadowFeature, bool map, bool lights, uint64_t shadowEpoch = 0)
	{
		frame.core = { core, frame.frame, 0, core ? "available" : "missing_core_constants" };
		frame.ambient = frame.directional = frame.core;
		frame.ibl = { core && ibl, frame.frame, 0, !core ? "missing_core_constants" : ibl ? "available" : "producer_unavailable" };
		frame.skyVisibility = { core && sky, frame.frame, 0, !core ? "missing_core_constants" : sky ? "available" : "no_probe" };
		frame.directionalShadow = DirectionalShadowState(frame.frame, shadowFeature, map, lights, shadowEpoch);
		if (!core) frame.directionalShadow = frame.core;
	}
}
