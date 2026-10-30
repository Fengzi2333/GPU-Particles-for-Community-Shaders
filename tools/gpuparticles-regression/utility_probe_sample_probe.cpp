// The regression of the Utility draw probe's sample ownership.
//
// WHAT IS UNDER TEST
//
// The Utility draw probe captures the shadow inputs of a Utility draw once a
// second and reads the numbers back asynchronously. The capture carries the
// world point it was taken at and the anchor revision it belongs to.
//
// A sample belongs to the anchor it was captured at. When the anchor is
// placed again, bound to a node, jumped back onto its node or cleared, the
// point is a DIFFERENT one, and a capture that is still in flight then
// describes the OLD point. It must not be shown as the new point's
// measurement.
//
// The rules are the production's own:
//
//   GPUParticlesUtilityProbe::DecideSample - the read back's accept rule.
//   GPUParticlesUtilityProbe::SampleState  - the state the production keeps,
//       with the accept rule and the DISPLAY rule in it.
//
// This test includes the production header and drives that state, so it does
// not test a copy of the rules: it tests the rules the production runs.
//
// THE TWO QUESTIONS
//
//   AcceptReadback(): may this read back become the completed sample? A read
//       back that arrives after the anchor was placed again describes the OLD
//       point and is dropped.
//
//   CanDisplay(): may the completed sample be shown right now? It is asked
//       every time the readout is drawn, because the anchor can be replaced
//       long AFTER the sample was completed. Without that question the panel
//       would keep showing the finished sample of the old anchor until a new
//       capture came back.

#include "Features/GPUParticlesUtilityProbe.h"

#include <cstdio>

namespace
{
int failures = 0;

void fail(const char* a_what)
{
	std::printf("  FAIL: %s\n", a_what);
	++failures;
}

bool sameWorld(const float* a_left, const float* a_right)
{
	return a_left[0] == a_right[0] && a_left[1] == a_right[1] && a_left[2] == a_right[2];
}
}

int main()
{
	// Two world points, and the revision the anchor is at.
	const float pointA[3] = { 11894.6f, -71871.5f, 6064.3f };
	const float pointB[3] = { 12000.0f, -71800.0f, 6100.0f };

	uint64_t revision = 1;

	// -------------------------------------------------------------------------
	// The read back's accept rule.
	// -------------------------------------------------------------------------
	std::printf("case 1: a read back that arrives after the anchor was replaced\n");
	{
		// A capture of A at revision 1 belongs to the anchor as it is.
		GPUParticlesUtilityProbe::SampleDecision decision =
			GPUParticlesUtilityProbe::DecideSample(revision, revision, pointA);
		if (!decision.accepted) {
			fail("a sample of the current anchor was rejected");
		}
		if (!sameWorld(decision.sampleWorld, pointA)) {
			fail("the decision does not carry the point the sample was taken at");
		}

		// The anchor is placed again: a new point, and therefore a new revision.
		++revision;

		// The capture of A that is still in flight now describes the OLD point.
		decision = GPUParticlesUtilityProbe::DecideSample(1, revision, pointA);
		if (decision.accepted) {
			fail("the old pending sample was accepted as the new anchor's measurement");
		}
		// It still says where it was taken, so the readout can name the point
		// instead of pretending it is the current one.
		if (!sameWorld(decision.sampleWorld, pointA)) {
			fail("the rejected sample lost the point it was taken at");
		}
		std::printf("  the pending sample of the old anchor was rejected\n");
	}

	// -------------------------------------------------------------------------
	// The completed sample and the anchor it belongs to.
	// -------------------------------------------------------------------------
	std::printf("case 2: a COMPLETED sample, and then the anchor is replaced\n");
	GPUParticlesUtilityProbe::SampleState state;
	{
		// A capture of A at revision 1 comes back while the anchor is still A.
		if (!state.AcceptReadback(1, 1, pointA)) {
			fail("a completed sample of the current anchor was rejected");
		}
		if (!state.CanDisplay(true, true, 1)) {
			fail("a completed sample of the current anchor may not be shown");
		}
		if (!sameWorld(state.sampleWorld, pointA)) {
			fail("the state does not carry the point the sample was taken at");
		}
		std::printf("  the sample of A is completed and may be shown\n");
	}
	{
		// The anchor is placed again: a new point, and therefore a new revision.
		// The completed sample of A is NOT the new anchor's measurement, and the
		// readout asks about that every time it is drawn.
		if (state.CanDisplay(true, true, revision)) {
			fail("the completed sample of the old anchor is still shown after the anchor was replaced");
		}
		std::printf("  after the anchor was replaced, the completed sample is not shown\n");
	}
	{
		// The anchor is switched off, or it has no point at all: there is
		// nothing for a sample to belong to.
		if (state.CanDisplay(false, true, 1)) {
			fail("the completed sample is shown although the anchor is switched off");
		}
		if (state.CanDisplay(true, false, 1)) {
			fail("the completed sample is shown although the anchor has no point");
		}
		std::printf("  a switched off or uncaptured anchor shows nothing\n");
	}
	{
		// The anchor follows its node: the point MOVES, but it is the same
		// anchor, so the revision does not change and the sample stays valid -
		// and it carries the point it was taken at, not the point the anchor is
		// at now.
		const float movedPoint[3] = { 11900.0f, -71860.0f, 6070.0f };
		if (!state.CanDisplay(true, true, 1)) {
			fail("the sample of a following anchor was dropped");
		}
		GPUParticlesUtilityProbe::SampleState moving;
		if (!moving.AcceptReadback(1, 1, movedPoint)) {
			fail("a sample of a following anchor was rejected");
		}
		if (!sameWorld(moving.sampleWorld, movedPoint)) {
			fail("the state carries the current point instead of the sampled one");
		}
		std::printf("  a following anchor keeps its sample, and it says where it was taken\n");
	}

	// -------------------------------------------------------------------------
	// The recovery: the new anchor gets its own measurement.
	// -------------------------------------------------------------------------
	std::printf("case 3: the new anchor is measured again\n");
	{
		if (!state.AcceptReadback(revision, revision, pointB)) {
			fail("the sample of the new anchor was rejected");
		}
		if (!state.CanDisplay(true, true, revision)) {
			fail("the sample of the new anchor may not be shown");
		}
		if (!sameWorld(state.sampleWorld, pointB)) {
			fail("the state does not carry the point the new sample was taken at");
		}
		std::printf("  the new anchor's sample is shown, and it names the new point\n");
	}

	if (failures == 0) {
		std::printf("PROBE OK: a sample belongs to the anchor it was captured at, it says where it was\n");
		std::printf("  taken, and a completed sample of a replaced anchor is not shown\n");
		return 0;
	}
	std::printf("PROBE FAILED: %d check(s) failed\n", failures);
	return 1;
}
