#pragma once

#include "GPUParticlesMeshConfig.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace GPUParticlesMesh
{
	using Float4 = GPUParticlesCross::Float4;
	using UInt4 = GPUParticlesCross::UInt4;

	/** @brief Mesh-only per-emitter GPU metadata; no field aliases the established 304/272-byte blocks. */
	struct EmitterGpu
	{
		UInt4 mode; // orientation source/update, rotation space, admission flag
		UInt4 states; // auxiliary base, quota, main slot base, emitter index
		Float4 axisScale;
		Quaternion orientationOffset;
		Quaternion frameOrientation;
		Float4 initialAngles;
		Float4 randomAnglesMin;
		Float4 randomAnglesMax;
		Float4 angularVelocityMin;
		Float4 angularVelocityMax;
		Float4 velocity;
		UInt4 publication; // full resource generation low/high, frame, main generation token
		UInt4 instanceIdentity; // x = instanceGeneration (low 10 bits mixed into birthToken), yzw = 0
	};
	static_assert(sizeof(EmitterGpu) == 208);
	static_assert(offsetof(EmitterGpu, mode) == 0 && offsetof(EmitterGpu, states) == 16);
	static_assert(offsetof(EmitterGpu, axisScale) == 32 && offsetof(EmitterGpu, orientationOffset) == 48);
	static_assert(offsetof(EmitterGpu, frameOrientation) == 64 && offsetof(EmitterGpu, initialAngles) == 80);
	static_assert(offsetof(EmitterGpu, randomAnglesMin) == 96 && offsetof(EmitterGpu, randomAnglesMax) == 112);
	static_assert(offsetof(EmitterGpu, angularVelocityMin) == 128 && offsetof(EmitterGpu, angularVelocityMax) == 144);
	static_assert(offsetof(EmitterGpu, velocity) == 160 && offsetof(EmitterGpu, publication) == 176);
	static_assert(offsetof(EmitterGpu, instanceIdentity) == 192);

	/** @brief Surface descriptor shared across all Mesh assets and sorted draw entries. */
	struct SurfaceGpu
	{
		Float4 baseOpacity{ 1, 1, 1, 1 };
		Float4 emission;
		Float4 parameters{ 0, .5f, 1, .04f }; // metallic, perceptual roughness, material AO, dielectric F0
		Float4 normalParameters{ 1, 0, 1, 1 }; // strength, XYZ/BC5 encoding, explicit UV scale x/y
		UInt4 textures0{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX }; // base/opacity/emission/normal
		UInt4 textures1{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX }; // metal/rough/AO/reserved
		UInt4 channelsAndFlags; // metal/rough/AO channels; flags bit0 Unlit / bit1 double-sided / bit2 vertex color / bits3..4 opacity channel
	};
	static_assert(sizeof(SurfaceGpu) == 112 && offsetof(SurfaceGpu, baseOpacity) == 0);
	static_assert(offsetof(SurfaceGpu, emission) == 16 && offsetof(SurfaceGpu, parameters) == 32);
	static_assert(offsetof(SurfaceGpu, normalParameters) == 48 && offsetof(SurfaceGpu, textures0) == 64);
	static_assert(offsetof(SurfaceGpu, textures1) == 80 && offsetof(SurfaceGpu, channelsAndFlags) == 96);

	/** @brief Converts validated CPU angular fields to the GPU block, keeping birth range statistics intact. */
	inline EmitterGpu BuildEmitterGpu(const Config& config, Quaternion frameOrientation, uint32_t auxiliaryBase,
		uint32_t quota, uint32_t slotBase, uint32_t emitterIndex, uint64_t resourceGeneration,
		uint32_t frame, uint32_t mainGenerationToken, uint32_t instanceGeneration = 1u)
	{
		constexpr double radians = 3.14159265358979323846 / 180.0;
		const auto angle = [](Vector input) {
			return Float4{ static_cast<float>(std::remainder(static_cast<double>(input.x), 360.0) * radians),
				static_cast<float>(std::remainder(static_cast<double>(input.y), 360.0) * radians),
				static_cast<float>(std::remainder(static_cast<double>(input.z), 360.0) * radians), 0 };
		};
		const auto angular = [](Vector input) {
			return Float4{ static_cast<float>(static_cast<double>(input.x) * radians),
				static_cast<float>(static_cast<double>(input.y) * radians),
				static_cast<float>(static_cast<double>(input.z) * radians), 0 };
		};
		// Reduce the range start, not both endpoints independently: [0,720] remains two full revolutions.
		const auto range = [](Vector minimum, Vector maximum) {
			std::array<Float4, 2> result{};
			const std::array<double, 3> low{ minimum.x, minimum.y, minimum.z };
			const std::array<double, 3> high{ maximum.x, maximum.y, maximum.z };
			std::array<float*, 3> a{ &result[0].x, &result[0].y, &result[0].z };
			std::array<float*, 3> b{ &result[1].x, &result[1].y, &result[1].z };
			for (size_t index = 0; index < low.size(); ++index) {
				const double start = std::remainder(low[index], 360.0);
				*a[index] = static_cast<float>(start * radians);
				*b[index] = static_cast<float>((high[index] - low[index] + start) * radians);
			}
			return result;
		};
		EmitterGpu output{};
		output.mode = { static_cast<uint32_t>(config.orientationSource), static_cast<uint32_t>(config.orientationUpdate),
			static_cast<uint32_t>(config.rotationSpace), config.valid ? 1u : 0u };
		output.states = { auxiliaryBase, quota, slotBase, emitterIndex };
		// Loader owns FlipV and regenerates the baked asset tangent frame. The draw
		// packet must not apply that authoring transform for a second time.
		output.axisScale = { config.axisScale.x, config.axisScale.y, config.axisScale.z, 0.0f };
		output.orientationOffset = GPUParticlesCross::Euler(config.eulerDegrees);
		output.frameOrientation = frameOrientation;
		output.initialAngles = angle(config.initialDegrees);
		const auto random = range(config.randomDegreesMin, config.randomDegreesMax);
		output.randomAnglesMin = random[0];
		output.randomAnglesMax = random[1];
		output.angularVelocityMin = angular(config.angularDegreesMin);
		output.angularVelocityMax = angular(config.angularDegreesMax);
		output.velocity = { config.velocityThreshold, 0, 0, 0 };
		output.publication = { static_cast<uint32_t>(resourceGeneration), static_cast<uint32_t>(resourceGeneration >> 32), frame, mainGenerationToken };
		output.instanceIdentity = { instanceGeneration, 0u, 0u, 0u };
		return output;
	}
}
