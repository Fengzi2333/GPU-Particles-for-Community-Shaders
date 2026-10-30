// The offline regression for the image based lighting's availability decision.
//
// WHAT IS UNDER TEST
//
// The IBL's spherical harmonics are produced by the IBL feature's own prepass and
// read by the particle's pixel shader later in the frame. The prepass does not
// run in every frame - the global shader cache can be off, the scene can suppress
// the feature, the resources the projection needs can be missing - and a consumer
// that reads the harmonics anyway reads the LAST frame's data.
//
// The producer therefore publishes the frame it produced the harmonics in, and
// the consumer checks the frame it draws in against it. Both halves live in
// CommunityShaders/src/Features/IBLAvailability.h, and THIS probe includes that
// header: it drives the shipping Producer and the shipping decision, so the
// regression is about the code the game runs and not about a copy of it.
//
// The probe is a pure CPU test: there is no GPU in it, because the decision is
// about bookkeeping and not about arithmetic.
//
// The exit code is the assertion result: 0 = every case agrees, non-zero = a case
// does not agree.
//
// Usage:
//   & 'D:\Documents\SSEMod\NewMod\tools\gpuparticles-regression\build\ibl_availability_probe.exe'

#include "../../CommunityShaders/src/Features/IBLAvailability.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	struct Case
	{
		const char* name;
		bool expected;
		IBLAvailability::Producer producer;
		IBLAvailability::ConsumerInputs inputs;
	};
}

int main()
{
	setvbuf(stdout, nullptr, _IONBF, 0);

	// The frame the run pretends to draw in, and the one before it.
	const uint32_t kFrame = 4242;
	const uint32_t kPreviousFrame = 4241;

	// The scene in which everything is there: the feature is loaded, the dynamic
	// cubemaps are loaded, the feature is switched on, both textures are there and
	// the DALC mode is the one that does not read the environment.
	IBLAvailability::ConsumerInputs good{};
	good.featureLoaded = true;
	good.dynamicCubemapsLoaded = true;
	good.sceneEnabled = true;
	good.dalcMode = 2;
	good.envTexturePresent = true;
	good.skyTexturePresent = true;
	good.frame = kFrame;

	std::printf("the IBL's availability decision\n");
	std::printf("%-62s %-9s %-9s %s\n", "case", "expected", "actual", "result");

	std::vector<Case> cases;

	// The producer published both groups in this frame: the IBL may be read.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		producer.PublishSky(kFrame);
		cases.push_back({ "the producer published both groups in this frame", true, producer, good });
	}

	// The producer never ran: the textures were never written, and reading them
	// would read whatever was in them.
	{
		IBLAvailability::Producer producer;
		cases.push_back({ "the producer never ran", false, producer, good });
	}

	// The prepass was skipped this frame - the global effect is off, or the scene
	// suppresses the feature. The harmonics are the last frame's.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kPreviousFrame);
		producer.PublishSky(kPreviousFrame);
		cases.push_back({ "the prepass was skipped: the harmonics are the last frame's", false, producer, good });
	}

	// The resources were rebuilt: what the textures held is gone.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		producer.PublishSky(kFrame);
		producer.Invalidate();
		cases.push_back({ "the resources were rebuilt", false, producer, good });
	}

	// The mode does not read the environment, so the environment does not have to
	// be there - but the sky is read in every mode.
	{
		IBLAvailability::Producer producer;
		producer.PublishSky(kFrame);
		cases.push_back({ "the mode does not read the environment", true, producer, good });
	}

	// The mode was switched to one that DOES read the environment after the
	// prepass ran: the environment was not produced, so it must not be read.
	{
		IBLAvailability::Producer producer;
		producer.PublishSky(kFrame);
		IBLAvailability::ConsumerInputs inputs = good;
		inputs.dalcMode = 0;
		cases.push_back({ "the mode was switched to one that reads the environment", false, producer, inputs });
	}

	// The sky is read in every mode: the environment alone is not enough.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		cases.push_back({ "the sky was not produced", false, producer, good });
	}

	// The feature is not loaded.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		producer.PublishSky(kFrame);
		IBLAvailability::ConsumerInputs inputs = good;
		inputs.featureLoaded = false;
		cases.push_back({ "the feature is not loaded", false, producer, inputs });
	}

	// The dynamic cubemaps are not loaded: every shader that reads the IBL drops
	// it again, so the opaque surfaces behind the particle have no IBL either.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		producer.PublishSky(kFrame);
		IBLAvailability::ConsumerInputs inputs = good;
		inputs.dynamicCubemapsLoaded = false;
		cases.push_back({ "the dynamic cubemaps are not loaded", false, producer, inputs });
	}

	// The scene suppresses the feature.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		producer.PublishSky(kFrame);
		IBLAvailability::ConsumerInputs inputs = good;
		inputs.sceneEnabled = false;
		cases.push_back({ "the scene suppresses the feature", false, producer, inputs });
	}

	// The sky's texture is missing.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		producer.PublishSky(kFrame);
		IBLAvailability::ConsumerInputs inputs = good;
		inputs.skyTexturePresent = false;
		cases.push_back({ "the sky's texture is missing", false, producer, inputs });
	}

	// The environment's texture is missing, in a mode that reads it.
	{
		IBLAvailability::Producer producer;
		producer.PublishEnv(kFrame);
		producer.PublishSky(kFrame);
		IBLAvailability::ConsumerInputs inputs = good;
		inputs.dalcMode = 1;
		inputs.envTexturePresent = false;
		cases.push_back({ "the environment's texture is missing in a mode that reads it", false, producer, inputs });
	}

	bool allOk = true;
	for (const Case& c : cases) {
		const bool actual = IBLAvailability::ShouldUse(c.inputs, c.producer);
		const bool ok = (actual == c.expected);
		allOk = allOk && ok;
		std::printf("%-62s %-9s %-9s %s\n", c.name, c.expected ? "read" : "fallback", actual ? "read" : "fallback",
			ok ? "ok" : "MISMATCH");
	}

	std::printf("\n");
	if (!allOk) {
		std::printf("PROBE: MISMATCH - see the rows above\n");
		return 1;
	}
	std::printf("PROBE: every case agrees\n");
	return 0;
}
