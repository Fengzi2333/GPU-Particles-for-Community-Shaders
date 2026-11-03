#pragma once

#include <cstdint>

// CPU-only producer/consumer contract. Black SH is valid; only publication matters.
namespace IBLAvailability
{
	struct Producer
	{
		std::uint32_t envFrame = 0;
		std::uint32_t skyFrame = 0;
		bool envValid = false;
		bool skyValid = false;

		void PublishEnv(std::uint32_t frame) { envFrame = frame; envValid = true; }
		void PublishSky(std::uint32_t frame) { skyFrame = frame; skyValid = true; }
		void Invalidate() { envValid = skyValid = false; }
	};

	struct ConsumerInputs
	{
		bool featureLoaded = false;
		bool dynamicCubemapsLoaded = false;
		bool sceneEnabled = false;
		std::uint32_t dalcMode = 0;
		bool envTexturePresent = false;
		bool skyTexturePresent = false;
		std::uint32_t frame = 0;
	};

	/** @brief Requires current-frame publication of precisely the SH sources the mode reads. */
	inline bool ShouldUse(const ConsumerInputs& inputs, const Producer& producer)
	{
		return inputs.featureLoaded && inputs.dynamicCubemapsLoaded && inputs.sceneEnabled &&
			inputs.skyTexturePresent && producer.skyValid && producer.skyFrame == inputs.frame &&
			(inputs.dalcMode >= 2 || (inputs.envTexturePresent && producer.envValid && producer.envFrame == inputs.frame));
	}
}
