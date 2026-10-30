// The regression of the fixed world anchor probe's input decision.
//
// WHAT IS UNDER TEST
//
// The fixed world anchor probe measures the shadow map the PARTICLES read. That
// input can be missing: the volumetric shadow feature may not be loaded, it may
// have published no map this frame, or the directional shadow data may be gone.
//
// The rule is GPUParticlesShadowAnchor::DecideShadowAnchor, in
// CommunityShaders/src/Features/GPUParticlesShadowAnchorDecision.h. This test
// includes that file, so it calls the PRODUCTION's decision - not a copy of it.
//
// The production uses the decision in the two places that need it:
//
//   GPUParticles.cpp, RunShadowAnchorProbe  - the submission gate: may the
//       probe run this frame?
//   GPUParticles.cpp, ReadBackShadowAnchor  - the read back: may a completed
//       measurement be shown?
//
// The last part of this test checks that wiring: it reads the production file
// and fails when the production stopped calling the shared decision, so the
// test cannot quietly keep testing a rule the production no longer uses.
//
// THE FOUR BEHAVIOURS
//
//   1. A missing input means the probe is NOT submitted. A shadow map that is
//      not bound reads as zero moments, and zero moments read as FULLY
//      OCCLUDED: publishing that would publish the map's absence as a shadow.
//   2. A completed measurement is not shown when the input is missing NOW, even
//      when the numbers are valid and the input was there when they were
//      measured. A read back that arrives after the input went away must not
//      put an old valid reading back on the panel as if it were current.
//   3. When the input comes back, the probe runs again: the input's absence is
//      not a failure that switches the probe off for good.
//   4. A missing input is NOT a GPU failure. The read back failing is a
//      failure; the input being gone is not.

#include "Features/GPUParticlesShadowAnchorDecision.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace
{
int failures = 0;

void fail(const char* a_what)
{
	std::printf("  FAIL: %s\n", a_what);
	++failures;
}

bool contains(const std::string& a_haystack, const std::string& a_needle)
{
	return a_haystack.find(a_needle) != std::string::npos;
}

std::size_t countOf(const std::string& a_haystack, const std::string& a_needle)
{
	std::size_t count = 0;
	std::size_t at = a_haystack.find(a_needle);
	while (at != std::string::npos) {
		++count;
		at = a_haystack.find(a_needle, at + a_needle.size());
	}
	return count;
}

// The production's own decision, called the way the production calls it.
GPUParticlesShadowAnchor::ShadowAnchorDecision Decide(bool a_inputNow, bool a_inputLastFrame, bool a_dataValid)
{
	return GPUParticlesShadowAnchor::DecideShadowAnchor(
		a_inputNow ? GPUParticlesShadowAnchor::ShadowAnchorInput::Available : GPUParticlesShadowAnchor::ShadowAnchorInput::Unavailable,
		a_inputLastFrame ? GPUParticlesShadowAnchor::ShadowAnchorInput::Available : GPUParticlesShadowAnchor::ShadowAnchorInput::Unavailable,
		a_dataValid);
}
}

int main(int argc, char** argv)
{
	std::printf("the rule under test: GPUParticlesShadowAnchor::DecideShadowAnchor\n");
	std::printf("  (CommunityShaders/src/Features/GPUParticlesShadowAnchorDecision.h)\n\n");

	// -------------------------------------------------------------------------
	// 1. A missing input means the probe is not submitted.
	// -------------------------------------------------------------------------
	std::printf("case 1: the input is missing\n");
	{
		const auto decision = Decide(false, false, true);
		if (decision.maySubmit) {
			fail("the probe was submitted although the shadow input is missing");
		}
		std::printf("  maySubmit=%d mayDisplay=%d gpuFailure=%d\n",
			decision.maySubmit ? 1 : 0, decision.mayDisplay ? 1 : 0, decision.gpuFailure ? 1 : 0);
	}
	{
		// The input was there on the last frame and is gone now. The probe
		// must not run either: there is nothing to measure.
		const auto decision = Decide(false, true, true);
		if (decision.maySubmit) {
			fail("the probe was submitted although the shadow input went away");
		}
	}
	{
		const auto decision = Decide(true, false, true);
		if (!decision.maySubmit) {
			fail("the probe was not submitted although the shadow input is there");
		}
		std::printf("  the input is there again: maySubmit=%d\n", decision.maySubmit ? 1 : 0);
	}

	// -------------------------------------------------------------------------
	// 2. A completed measurement is not shown when the input is missing now.
	// -------------------------------------------------------------------------
	std::printf("case 2: a completed measurement meets a missing input\n");
	{
		// The numbers are valid and the input was there when they were
		// measured, but it is gone now: the old valid reading must not be put
		// back on the panel as if it were current.
		const auto decision = Decide(false, true, true);
		if (decision.mayDisplay) {
			fail("a completed measurement was shown although the shadow input is missing now");
		}
		std::printf("  maySubmit=%d mayDisplay=%d gpuFailure=%d\n",
			decision.maySubmit ? 1 : 0, decision.mayDisplay ? 1 : 0, decision.gpuFailure ? 1 : 0);
	}
	{
		// Both the input now and the input on the frame the probe ran are
		// there, and the numbers are valid: the measurement may be shown.
		const auto decision = Decide(true, true, true);
		if (!decision.mayDisplay) {
			fail("a valid measurement was not shown although the shadow input was there all along");
		}
		std::printf("  the input was there all along: mayDisplay=%d\n", decision.mayDisplay ? 1 : 0);
	}

	// -------------------------------------------------------------------------
	// 3. The input coming back means the probe runs again.
	// -------------------------------------------------------------------------
	std::printf("case 3: the input comes back\n");
	{
		const auto missing = Decide(false, true, false);
		const auto back = Decide(true, true, true);
		if (missing.maySubmit) {
			fail("the missing input did not stop the probe");
		}
		if (!back.maySubmit) {
			fail("the probe did not run again after the input came back");
		}
		if (!back.mayDisplay) {
			fail("the measurement could not be shown after the input came back");
		}
		if (missing.gpuFailure) {
			fail("the missing input was treated as a failure that stops the probe for good");
		}
		std::printf("  before: maySubmit=%d gpuFailure=%d\n", missing.maySubmit ? 1 : 0, missing.gpuFailure ? 1 : 0);
		std::printf("  after : maySubmit=%d mayDisplay=%d gpuFailure=%d\n",
			back.maySubmit ? 1 : 0, back.mayDisplay ? 1 : 0, back.gpuFailure ? 1 : 0);
	}

	// -------------------------------------------------------------------------
	// 4. A missing input is not a GPU failure.
	// -------------------------------------------------------------------------
	std::printf("case 4: what counts as a failure\n");
	{
		const auto missingNow = Decide(false, true, false);
		const auto missingBoth = Decide(false, false, false);
		const auto brokenReadback = Decide(true, true, false);
		if (missingNow.gpuFailure) {
			fail("the missing input was reported as a GPU failure");
		}
		if (missingBoth.gpuFailure) {
			fail("the missing input was reported as a GPU failure");
		}
		if (!brokenReadback.gpuFailure) {
			fail("a read back that produced unusable numbers was not reported as a failure");
		}
		std::printf("  the input is gone      : gpuFailure=%d\n", missingNow.gpuFailure ? 1 : 0);
		std::printf("  the input was never there: gpuFailure=%d\n", missingBoth.gpuFailure ? 1 : 0);
		std::printf("  the read back is broken : gpuFailure=%d\n", brokenReadback.gpuFailure ? 1 : 0);
	}

	// -------------------------------------------------------------------------
	// The wiring: the production has to USE this decision.
	// -------------------------------------------------------------------------
	std::printf("case 5: the production calls the shared decision\n");
	if (argc < 2) {
		fail("the production source file was not given on the command line");
	} else {
		const std::string path = argv[1];
		std::ifstream file(path);
		if (!file) {
			fail("the production source file could not be read");
		} else {
			std::stringstream buffer;
			buffer << file.rdbuf();
			const std::string source = buffer.str();
			const std::size_t calls = countOf(source, "DecideShadowAnchor(");
			std::printf("  %s: %zu call(s) of DecideShadowAnchor\n", path.c_str(), calls);
			if (calls < 2) {
				fail("the production does not call the shared decision at both sites");
			}
			if (!contains(source, "decision.maySubmit")) {
				fail("the production does not use the shared decision's submission answer");
			}
			if (!contains(source, "decision.mayDisplay")) {
				fail("the production does not use the shared decision's display answer");
			}
			if (!contains(source, "decision.gpuFailure")) {
				fail("the production does not use the shared decision's failure answer");
			}
		}
	}

	if (failures == 0) {
		std::printf("PROBE OK: a missing shadow input stops the probe, hides the old measurement and\n");
		std::printf("  is not a GPU failure, and the measurement comes back when the input does\n");
		return 0;
	}
	std::printf("PROBE FAILED: %d check(s) failed\n", failures);
	return 1;
}
