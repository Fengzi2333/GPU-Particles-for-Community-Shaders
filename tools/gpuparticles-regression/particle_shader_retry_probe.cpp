#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <d3d11.h>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "legacy_regression_mesh_boundary.h"
#include "../../CommunityShaders/src/Features/GPUParticlesFrameLifecycle.h"

static unsigned compileCalls{}, volumeCompileCalls{}, plainRenderPSCalls{}, clipRenderPSCalls{}, logCalls{};
enum class Failure
{
	None,
	CorePixel,
	Throw,
	Optional,
	VolumePixel,
	VolumeThrow,
	CoreCompute,
	RenderThrow
};
static Failure failure = Failure::None;
namespace logger
{
	template <class... T>
	void info(const char*, T&&...)
	{
		++logCalls;
	}
	template <class... T>
	void warn(const char*, T&&...)
	{
		++logCalls;
	}
	template <class... T>
	void error(const char*, T&&...)
	{
		++logCalls;
	}
}
// External L4 adapter only: this retry probe creates no D3D context or L4 resources.
namespace globals::d3d
{
	inline ID3D11DeviceContext* context = nullptr;
}
namespace globals::game
{
	struct UIAdapter { bool GameIsPaused() const { throw std::runtime_error("NativeContact is out of scope"); } };
	inline UIAdapter* ui = nullptr;
}
namespace globals::features
{
	struct Feature
	{
		bool loaded = true;
	} ibl, screenSpaceGI, volumetricShadows;
	struct Sky
	{
		bool loaded = true;
		int texProbeArray = 1;
	} skylighting;
}
namespace Util
{
	ID3D11DeviceChild* CompileShader(const wchar_t* path, const std::vector<std::pair<const char*, const char*>>& defines, const char* stage)
	{
		++compileCalls;
		if (failure == Failure::CoreCompute && (std::wstring(path).find(L"EmitCS") != std::wstring::npos || std::wstring(path).find(L"SimulateCS") != std::wstring::npos))
			return nullptr;
		if (failure == Failure::RenderThrow && std::strcmp(stage, "ps_5_0") == 0)
			throw std::runtime_error("controlled render-only exception");
		if (std::wstring(path).find(L"Volume") != std::wstring::npos) {
			++volumeCompileCalls;
			if (failure == Failure::VolumeThrow)
				throw std::runtime_error("controlled volume compile failure");
			if (failure == Failure::VolumePixel && std::strcmp(stage, "ps_5_0") == 0)
				return nullptr;
		}
		if (failure == Failure::Throw)
			throw std::runtime_error("controlled compile failure");
		if (std::strcmp(stage, "ps_5_0") == 0 && std::wstring(path).find(L"RenderPS") != std::wstring::npos) {
			const bool clip = std::any_of(defines.begin(), defines.end(), [](const auto& define) {
				return std::strcmp(define.first, "GPUPARTICLES_CLIP_PROBE") == 0;
			});
			++(clip ? clipRenderPSCalls : plainRenderPSCalls);
			if ((failure == Failure::CorePixel && !clip) || (failure == Failure::Optional && clip))
				return nullptr;
			if (std::any_of(defines.begin(), defines.end(), [](const auto& define) {
					return std::strcmp(define.first, "GPUPARTICLES_PREMULTIPLIED") == 0;
				}))
				throw std::runtime_error("retired macro requested by production core compiler");
		}
		return reinterpret_cast<ID3D11DeviceChild*>(uintptr_t{ 0x1000 });
	}
}
template <class T>
struct Shader
{
	T* pointer{};
	void attach(T* value) { pointer = value; }
	void Attach(T* value) { pointer = value; }
	void Reset() { pointer = nullptr; }
	Shader& operator=(std::nullptr_t)
	{
		pointer = nullptr;
		return *this;
	}
	explicit operator bool() const { return pointer != nullptr; }
};
struct VolumeRenderer
{
	Shader<ID3D11VertexShader> vertexShader;
	Shader<ID3D11PixelShader> pixelShader;
	bool compilationAttempted{};
	void ClearShaders();
};
struct GPUParticles
{
	// Mesh is deliberately absent; touching any fake state operation fails.
	LegacyRegressionMesh::Runtime* meshRuntime = nullptr;
	struct NativeContactBoundary { bool attempted{}; struct {} publishShaders; } *nativeContact = nullptr;
	void InvalidateNativeContact(bool) { throw std::runtime_error("NativeContact is out of scope"); }
	void ObserveNativeContactPause(bool) { throw std::runtime_error("NativeContact is out of scope"); }
	bool particlePoolRebuildPending = false, crossSnapshotValid = false;
	uint64_t crossSnapshotGeneration = 0;
	bool CrossReady() const { return false; }
	void InvalidateRibbon(bool) {}
	bool crossAvailable = false, crossShaderCompilationAttempted = false;
	enum class RenderMode { Billboard, Volume, CrossBillboard, Ribbon, Mesh };
	struct Emitter { RenderMode renderMode = RenderMode::Billboard; uint32_t quota = 1; };
	std::vector<Emitter> emitters{{}};
	Shader<ID3D11ComputeShader> crossEmitCS, crossSimulateCS;
	Shader<ID3D11VertexShader> crossRenderVS, crossRenderVSSorted;
	VolumeRenderer volumeRenderer;
	struct {} physicalInputs;
	struct { void clear() {} } physicalMaterialScratch;
	void* physicalMaterialBuffer = nullptr;
	uint32_t physicalMaterialCapacity = 0;
	unsigned volumeDrawVisits{};
	void VolumeFrameStep();
	GPUParticlesFrame::Lifecycle frameLifecycle;
	bool updateShaderCompilationAttempted{};
	void CreateUpdateShaders();
	bool shaderCompilationAttempted{};
	Shader<ID3D11VertexShader> renderVS, renderVSCulled, renderVSSorted, anchorProbeVS;
	Shader<ID3D11PixelShader> renderPS, renderPSProbe, anchorProbePS;
	Shader<ID3D11ComputeShader> simulateCS, emitCS, cullCS, sortBuildCS, sortHistogramCS, sortScanCS, sortScatterCS;
	struct Point
	{
		Shader<ID3D11ComputeShader> shader;
		bool compilationAttempted{};
	} pointLighting;
	struct {} screenSpaceBounce;
	std::atomic<bool> shaderCacheClearRequested{};
	void ApplyShaderCacheClear();
	void ConsumeCacheClearRequestForProbe();
	bool additiveBlendState = true, linearClampSampler = true;
	unsigned drawVisits{};
	void CreateShaders();
	void ClearShaderCache();
	// L4 resource/shader execution is covered by the dedicated production WARP probe.
	// Count the external call made by the unmodified actual Reset body, not L4 behavior.
	struct TransmittanceConsumerAdapter
	{
		unsigned invalidationCalls{};
		void Invalidate(ID3D11DeviceContext* a_context)
		{
			if (a_context)
				throw std::runtime_error("shader-retry L4 adapter requires a null context");
			++invalidationCalls;
		}
	} transmittanceConsumer;
	void InvalidateTransmittance() {}
	void ClearTransmittanceShaders() {}
	void ResetTransmittance() {}
	void Reset();
	void SetupResources();
	void FrameStep();
};
#include "particle_shader_retry_under_test.h"
static unsigned checks{}, failures{};
static void Check(bool ok, const char* name)
{
	++checks;
	if (!ok) {
		++failures;
		std::printf("FAIL %s\n", name);
	}
}
int main()
{
	GPUParticles particles;
	failure = Failure::CorePixel;
	particles.FrameStep();
	const auto first = compileCalls, firstLogs = logCalls;
	Check(first > 1 && particles.drawVisits == 0, "failed core compilation blocks draw");
	for (unsigned i = 0; i < 120; ++i) {
		particles.Reset();
		particles.FrameStep();
	}
	Check(particles.transmittanceConsumer.invalidationCalls == 120, "actual Reset calls external consumer adapter every frame");
	Check(compileCalls == first, "failed generation never recompiles on later frames");
	Check(logCalls == firstLogs, "failed generation never repeats compile logs");
	particles.ClearShaderCache();
	particles.FrameStep();
	Check(compileCalls > first && particles.drawVisits == 0, "explicit cache invalidation permits one new failed attempt");
	const auto second = compileCalls;
	particles.FrameStep();
	Check(compileCalls == second, "retry failure latches again");
	failure = Failure::None;
	particles.ClearShaderCache();
	particles.FrameStep();
	Check(particles.drawVisits == 1, "explicit invalidation recovers successful draw eligibility");
	const auto success = compileCalls;
	particles.FrameStep();
	Check(compileCalls == success && particles.drawVisits == 2, "successful generation avoids recompilation");
	failure = Failure::Throw;
	particles.ClearShaderCache();
	particles.FrameStep();
	const auto thrown = compileCalls;
	particles.FrameStep();
	Check(compileCalls == thrown, "exception failure is latched");
	failure = Failure::None;
	particles.SetupResources();
	particles.FrameStep();
	Check(compileCalls > thrown && particles.drawVisits == 3, "device-resource setup invalidates a failed generation");
	failure = Failure::Optional;
	particles.ClearShaderCache();
	Check(particles.renderPS && particles.renderPSProbe && particles.shaderCacheClearRequested, "request is deferred to the particle owner phase");
	particles.ConsumeCacheClearRequestForProbe();
	Check(!particles.renderPS && !particles.renderPSProbe, "explicit invalidation clears both shared pixel stages");
	const auto plainBefore = plainRenderPSCalls, clipBefore = clipRenderPSCalls;
	particles.FrameStep();
	const auto optional = compileCalls;
	Check(plainRenderPSCalls == plainBefore + 1 && clipRenderPSCalls == clipBefore + 1, "one plain and one clip probe compile per generation");
	Check(particles.drawVisits == 4 && particles.renderPS && !particles.renderPSProbe, "optional clip failure preserves shared core draw eligibility");
	particles.FrameStep();
	Check(compileCalls == optional && particles.drawVisits == 5, "optional failure does not recompile the core batch");
	// Preserve every sprite assertion above; independently execute extracted volume
	// compile/clear methods with only the D3D shader factory replaced by a counter.
	GPUParticles volume;
	failure = Failure::VolumePixel;
	volume.FrameStep();
	volume.VolumeFrameStep();
	const auto failedVolume = volumeCompileCalls, failedVolumeLogs = logCalls;
	Check(failedVolume == 2 && volume.volumeDrawVisits == 0, "volume failure attempts VS/PS exactly once");
	Check(volume.drawVisits == 1 && volume.renderPS, "volume failure leaves sprite draw eligible");
	for (unsigned i = 0; i < 120; ++i) {
		volume.Reset();
		volume.FrameStep();
		volume.VolumeFrameStep();
	}
	Check(volumeCompileCalls == failedVolume, "failed volume generation never recompiles per frame");
	Check(logCalls == failedVolumeLogs, "failed volume generation does not repeat compile logs");
	Check(volume.drawVisits == 121, "sprites continue during failed volume generation");
	volume.ClearShaderCache();
	volume.ConsumeCacheClearRequestForProbe();
	Check(!volume.volumeRenderer.compilationAttempted && !volume.volumeRenderer.vertexShader && !volume.volumeRenderer.pixelShader, "production clear invalidates volume admission and both stages");
	volume.VolumeFrameStep();
	Check(volumeCompileCalls == failedVolume + 2 && volume.volumeDrawVisits == 0, "volume cache clear permits one failed retry");
	const auto failedRetry = volumeCompileCalls;
	volume.VolumeFrameStep();
	Check(volumeCompileCalls == failedRetry, "volume retry failure latches again");
	failure = Failure::None;
	volume.ClearShaderCache();
	volume.VolumeFrameStep();
	Check(volume.volumeDrawVisits == 1, "volume explicit clear recovers successful draw eligibility");
	const auto volumeSuccess = volumeCompileCalls;
	volume.VolumeFrameStep();
	Check(volumeCompileCalls == volumeSuccess && volume.volumeDrawVisits == 2, "successful volume generation avoids recompilation");
	failure = Failure::VolumeThrow;
	volume.ClearShaderCache();
	volume.VolumeFrameStep();
	const auto volumeThrown = volumeCompileCalls;
	volume.VolumeFrameStep();
	Check(volumeCompileCalls == volumeThrown && volume.volumeDrawVisits == 2, "volume exception failure is latched");
	failure = Failure::None;
	volume.SetupResources();
	volume.VolumeFrameStep();
	Check(volumeCompileCalls == volumeThrown + 2 && volume.volumeDrawVisits == 3, "device setup invalidates failed volume generation");
	// Independent production compute compiler/clear chain, not a manually toggled latch.
	GPUParticles compute;
	failure = Failure::CoreCompute;
	compute.CreateUpdateShaders();
	const auto failedCompute = compileCalls;
	Check(!compute.emitCS && !compute.simulateCS && compute.updateShaderCompilationAttempted, "real compute compilation failure latches both stages");
	for (unsigned i = 0; i < 120; ++i) {
		compute.Reset();
		compute.CreateUpdateShaders();
	}
	Check(compileCalls == failedCompute, "real failed compute generation never recompiles across frames");
	compute.ClearShaderCache();
	compute.ConsumeCacheClearRequestForProbe();
	Check(!compute.updateShaderCompilationAttempted && !compute.emitCS && !compute.simulateCS, "real ClearShaderCache revokes compute latch and shaders");
	compute.CreateUpdateShaders();
	Check(compileCalls == failedCompute + 2 && !compute.emitCS && !compute.simulateCS, "real clear permits exactly one failed compute retry");
	const auto failedComputeRetry = compileCalls;
	compute.CreateUpdateShaders();
	Check(compileCalls == failedComputeRetry, "real compute retry failure relatches");
	failure = Failure::None;
	compute.ClearShaderCache();
	compute.ConsumeCacheClearRequestForProbe();
	compute.CreateUpdateShaders();
	Check(compute.emitCS && compute.simulateCS && compileCalls == failedComputeRetry + 2, "real clear recovers both compute stages");
	failure = Failure::CorePixel;
	compute.ClearShaderCache();
	compute.FrameStep();
	Check(compute.emitCS && compute.simulateCS && !compute.renderPS, "pixel compilation failure preserves independent compute eligibility");
	failure = Failure::RenderThrow;
	compute.ClearShaderCache();
	compute.FrameStep();
	Check(compute.emitCS && compute.simulateCS && !compute.renderPS, "render exception preserves independently compiled compute stages");
	Check(!particles.meshRuntime && !volume.meshRuntime && !compute.meshRuntime && LegacyRegressionMesh::forbiddenOperations == 0, "legacy retry never creates or calls Mesh production state");
	std::printf("LEGACY_MESH_BOUNDARY=PASS (inert fake only; not Mesh coverage)\n");
	std::printf("SHADER_RETRY_CHECKS=%u SHADER_RETRY_FAILED=%u COMPILE_CALLS=%u VOLUME_COMPILE_CALLS=%u\n", checks, failures, compileCalls, volumeCompileCalls);
	return static_cast<int>(failures);
}
