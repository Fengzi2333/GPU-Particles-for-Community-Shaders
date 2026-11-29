#include "GPUParticlesVolumeDiagnostics.h"
#include <cassert>
#include <iostream>
#include <cstdlib>

namespace globals
{
	struct State { uint32_t frameCount = 0; } stateStorage;
	inline State* state = &stateStorage;
}
inline const char* TKEY(const char* key) { return key; }
inline const char* T(const char*, const char* fallback) { return fallback; }
namespace ImGui
{
	inline bool waiting = false;
	inline uint32_t shownFrame = 0, shownAge = 0;
	inline void TextUnformatted(const char*) { waiting = true; }
	inline void Text(const char*, uint32_t frame, uint32_t age)
	{
		waiting = false;
		shownFrame = frame;
		shownAge = age;
	}
}
static void Require(bool condition, const char* message)
{
	if (!condition) {
		std::cout << "FAIL: " << message << '\n';
		std::exit(1);
	}
}

struct ProductionFixture
{
	GPUParticlesVolume::VisibilityTests volumeVisibilityTests;
	GPUParticlesVolume::VisibilityAttempt volumeVisibilityAttempt;
	GPUParticlesVolume::SpriteDepthDecision spriteDepthDecision{ true, true, true };
	bool hasVolumeRequests = false;
	int depthToken = 1;
	int* mainDSV = &depthToken;
	int continued = 0;
	int inverseVisits = 0;
	struct Profiler { int ends = 0; void EndPass() { ++ends; } } profilerStorage;
	Profiler* profiler = &profilerStorage;
	struct Context { int draws = 0, submittedInstances = 0; void DrawInstanced(int vertices, int count, int startVertex, int startInstance) { Require(vertices == 4 && startVertex == 0 && startInstance == 0, "sprite draw topology/offsets unchanged"); ++draws; submittedInstances += count; } } contextStorage;
	Context* context = &contextStorage;
	int quota = 1;
	int instances = 7;
	struct Group { int totalEntries = 1; } group;
#include "volume_diagnostics_probe_under_test.h"
};

int main()
{
	using namespace GPUParticlesVolume;
	for (bool relax : { false, true }) {
		ProductionFixture lifecycle;
		lifecycle.volumeVisibilityTests.relaxCamera = relax;
		lifecycle.volumeVisibilityAttempt.valid = true;
		lifecycle.volumeVisibilityAttempt.frame = 40;
		lifecycle.volumeVisibilityAttempt.result = DrawResult::Submitted;
		lifecycle.volumeVisibilityAttempt.inverseFinite = 1;
		lifecycle.volumeVisibilityAttempt.cameraGate = 1;
		globals::stateStorage.frameCount = 41;
		lifecycle.DrawEntry();
		Require(lifecycle.volumeVisibilityAttempt.result == DrawResult::NotReached, "Draw entry must clear previous Submitted");
		Require(lifecycle.volumeVisibilityAttempt.valid && lifecycle.volumeVisibilityAttempt.frame == 41, "Draw entry must stamp new attempt frame");
		lifecycle.CameraEarlyExit(false, false, false);
		Require(lifecycle.inverseVisits == 0, "No current or previous camera must return before inverse even with relax");
		Require(lifecycle.volumeVisibilityAttempt.result == DrawResult::NotReached && lifecycle.volumeVisibilityAttempt.inverseFinite == -1 && lifecycle.volumeVisibilityAttempt.cameraGate == -1, "Early return must not retain prior submitted/gate/finite status");
		Require(lifecycle.volumeVisibilityAttempt.resolved == 0 && lifecycle.volumeVisibilityAttempt.mirror == 0 && !lifecycle.volumeVisibilityAttempt.previousCamera, "No camera provenance must report failure, not historical fallback");
		globals::stateStorage.frameCount = 46;
		lifecycle.PanelStep(false);
		Require(!ImGui::waiting && ImGui::shownFrame == 41 && ImGui::shownAge == 5, "GUI must show actual last-attempt frame and age");
		lifecycle.volumeVisibilityAttempt.result = DrawResult::Submitted;
		lifecycle.PanelStep(true);
		Require(ImGui::waiting && !lifecycle.volumeVisibilityAttempt.valid && lifecycle.volumeVisibilityAttempt.result == DrawResult::NotReached, "GUI change must clear Submitted and show waiting for a new attempt");
		lifecycle.PanelStep(false);
		Require(ImGui::waiting, "GUI must keep waiting without a new Draw");
		globals::stateStorage.frameCount = 47;
		lifecycle.DrawEntry();
		lifecycle.PanelStep(false);
		Require(!ImGui::waiting && ImGui::shownFrame == 47 && ImGui::shownAge == 0, "New Draw must replace waiting with fresh CPU attempt");
		ProductionFixture currentCamera, historicalCamera;
		currentCamera.CameraEarlyExit(true, false, false);
		historicalCamera.CameraEarlyExit(false, false, true);
		Require(currentCamera.inverseVisits == 1 && historicalCamera.inverseVisits == 1, "Camera early-exit fixture must admit current/history positive controls");
	}
	std::cout << "PASS: production Draw reset, no-camera early return, GUI changed/waiting and frame/age lifecycle\n";
	for (unsigned mask = 0; mask < 8; ++mask) {
		VisibilityTests tests{ (mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0 };
		for (bool mismatch : { false, true }) {
			for (bool requests : { false, true }) {
				const auto decision = DecideSpriteDepth(tests, mismatch, requests);
				assert(decision.continueDraw == (!mismatch || (tests.bypassSpriteDepth && requests)));
				assert(decision.drawSprites == !mismatch);
				assert(decision.bindDepth == !mismatch);
				ProductionFixture production;
				production.volumeVisibilityTests = tests;
				production.hasVolumeRequests = requests;
				if (mismatch) production.MismatchBlock();
				production.SubmitSprites();
				assert(production.contextStorage.draws == (mismatch ? 0 : 2));
				assert(production.contextStorage.submittedInstances == (mismatch ? 0 : 2 * production.instances));
				if (mismatch) {
					assert(production.continued == (tests.bypassSpriteDepth && requests ? 1 : 0));
					assert(production.profilerStorage.ends == (production.continued ? 0 : 1));
					if (production.continued) assert(production.mainDSV == nullptr);
				}
			}
		}
		for (bool resolved : { false, true })
			for (bool mirror : { false, true }) {
				assert(VolumeCameraGate(tests, resolved, mirror, true) == (tests.relaxCamera || (resolved && mirror)));
				assert(!VolumeCameraGate(tests, resolved, mirror, false));
			}
		assert(VolumeOcclusion(tests, true) == !tests.disableSceneDepth);
		assert(!VolumeOcclusion(tests, false));
	}
	std::cout << "PASS: all 8 combinations, independent gates and sprite safety\n";
}
