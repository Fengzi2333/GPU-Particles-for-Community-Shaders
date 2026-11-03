#include <d3d11.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

static unsigned compileCalls{}, logCalls{};
enum class Failure { None, CorePixel, Throw, Optional };
static Failure failure = Failure::None;
namespace logger {
 template<class... T> void info(const char*, T&&...) { ++logCalls; }
 template<class... T> void warn(const char*, T&&...) { ++logCalls; }
 template<class... T> void error(const char*, T&&...) { ++logCalls; }
}
namespace globals::features {
 struct Feature { bool loaded = true; } ibl, screenSpaceGI, volumetricShadows;
 struct Sky { bool loaded = true; int texProbeArray = 1; } skylighting;
}
namespace Util {
 ID3D11DeviceChild* CompileShader(const wchar_t* path, const std::vector<std::pair<const char*, const char*>>& defines, const char* stage) {
  ++compileCalls;
  if (failure == Failure::Throw) throw std::runtime_error("controlled compile failure");
  if (std::strcmp(stage, "ps_5_0") == 0 && std::wstring(path).find(L"RenderPS") != std::wstring::npos) {
   if (failure == Failure::CorePixel) return nullptr;
   if (failure == Failure::Optional && !defines.empty()) {
    for (const auto& item : defines) if (std::strcmp(item.first, "GPUPARTICLES_PREMULTIPLIED") == 0 || std::strcmp(item.first, "GPUPARTICLES_CLIP_PROBE") == 0) return nullptr;
   }
  }
  return reinterpret_cast<ID3D11DeviceChild*>(uintptr_t{0x1000});
 }
}
template<class T> struct Shader {
 T* pointer{};
 void attach(T* value) { pointer = value; }
 Shader& operator=(std::nullptr_t) { pointer = nullptr; return *this; }
 explicit operator bool() const { return pointer != nullptr; }
};
struct GPUParticles {
 bool shaderCompilationAttempted{};
 Shader<ID3D11VertexShader> renderVS, renderVSCulled, renderVSSorted, anchorProbeVS;
 Shader<ID3D11PixelShader> renderPS, renderPSPremultiplied, renderPSProbe, renderPSPremultipliedProbe, anchorProbePS;
 Shader<ID3D11ComputeShader> simulateCS, emitCS, cullCS, sortBuildCS, sortHistogramCS, sortScanCS, sortScatterCS;
 struct Point { Shader<ID3D11ComputeShader> shader; bool compilationAttempted{}; } pointLighting;
 bool additiveBlendState = true, linearClampSampler = true;
 unsigned drawVisits{};
 void CreateShaders(); void ClearShaderCache(); void Reset(); void SetupResources(); void FrameStep();
};
#include "particle_shader_retry_under_test.h"
static unsigned checks{}, failures{};
static void Check(bool ok, const char* name) { ++checks; if (!ok) { ++failures; std::printf("FAIL %s\n", name); } }
int main() {
 GPUParticles particles;
 failure = Failure::CorePixel;
 particles.FrameStep();
 const auto first = compileCalls, firstLogs = logCalls;
 Check(first > 1 && particles.drawVisits == 0, "failed core compilation blocks draw");
 for (unsigned i = 0; i < 120; ++i) { particles.Reset(); particles.FrameStep(); }
 Check(compileCalls == first, "failed generation never recompiles on later frames");
 Check(logCalls == firstLogs, "failed generation never repeats compile logs");
 particles.ClearShaderCache(); particles.FrameStep();
 Check(compileCalls > first && particles.drawVisits == 0, "explicit cache invalidation permits one new failed attempt");
 const auto second = compileCalls; particles.FrameStep(); Check(compileCalls == second, "retry failure latches again");
 failure = Failure::None; particles.ClearShaderCache(); particles.FrameStep();
 Check(particles.drawVisits == 1, "explicit invalidation recovers successful draw eligibility");
 const auto success = compileCalls; particles.FrameStep(); Check(compileCalls == success && particles.drawVisits == 2, "successful generation avoids recompilation");
 failure = Failure::Throw; particles.ClearShaderCache(); particles.FrameStep();
 const auto thrown = compileCalls; particles.FrameStep(); Check(compileCalls == thrown, "exception failure is latched");
 failure = Failure::None; particles.SetupResources(); particles.FrameStep();
 Check(compileCalls > thrown && particles.drawVisits == 3, "device-resource setup invalidates a failed generation");
 failure = Failure::Optional; particles.ClearShaderCache(); particles.FrameStep();
 const auto optional = compileCalls; Check(particles.drawVisits == 4 && !particles.renderPSPremultiplied, "optional failure preserves core draw eligibility");
 particles.FrameStep(); Check(compileCalls == optional && particles.drawVisits == 5, "optional failure does not recompile the core batch");
 std::printf("SHADER_RETRY_CHECKS=%u SHADER_RETRY_FAILED=%u COMPILE_CALLS=%u\n", checks, failures, compileCalls);
 return static_cast<int>(failures);
}
