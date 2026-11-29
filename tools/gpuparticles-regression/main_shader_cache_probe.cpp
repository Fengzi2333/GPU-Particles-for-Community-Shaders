// Exact-production extraction host. The runner supplies immutable production
// bodies; only engine objects, enqueueing, logging, and resource lifetime are fixtures.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <bcrypt.h>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <detours/detours.h>
#include <winrt/base.h>
#include <nlohmann/json.hpp>
#include <ClibUtil/detail/SimpleIni.h>
#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "main_shader_cache_shared.h"

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Bytes = std::vector<std::uint8_t>;
using std::chrono::system_clock;

static void require(bool pass, const std::string& message)
{
    if (!pass) throw std::runtime_error(message);
}
static void checked(HRESULT value, const char* message)
{
    require(SUCCEEDED(value), std::string(message) + " HRESULT=" + std::to_string(static_cast<unsigned>(value)));
}
static Bytes readBytes(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    require(file.good(), "Cannot read " + path.string());
    return Bytes(std::istreambuf_iterator<char>(file), {});
}
static void saveBytes(const fs::path& path, const Bytes& bytes)
{
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(file.good(), "Cannot write " + path.string());
}
static void saveText(const fs::path& path, const std::string& text)
{
    saveBytes(path, Bytes(text.begin(), text.end()));
}
static Bytes blobBytes(ID3DBlob* blob)
{
    if (!blob) return {};
    const auto* data = static_cast<const std::uint8_t*>(blob->GetBufferPointer());
    return Bytes(data, data + blob->GetBufferSize());
}
static std::string sha256(const Bytes& bytes)
{
    BCRYPT_ALG_HANDLE provider{};
    require(BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0, "SHA256 provider failed");
    std::array<UCHAR, 32> digest{};
    const auto status = BCryptHash(provider, nullptr, 0, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(provider, 0);
    require(status >= 0, "SHA256 failed");
    std::ostringstream stream;
    for (const auto value : digest) stream << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(value);
    return stream.str();
}
static std::string hexBytes(const std::string& text)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (const unsigned char value : text) { result.push_back(digits[value >> 4]); result.push_back(digits[value & 15]); }
    return result;
}
static std::vector<fs::path> files(const fs::path& root)
{
    std::vector<fs::path> result;
    if (fs::is_directory(root)) {
        for (const auto& file : fs::recursive_directory_iterator(root)) if (file.is_regular_file()) result.push_back(file.path());
    }
    std::sort(result.begin(), result.end());
    return result;
}
static Json fingerprint(const fs::path& root)
{
    Json result = Json::array();
    for (const auto& path : files(root)) {
        const auto bytes = readBytes(path);
        result.push_back({ {"path", fs::relative(path, root).generic_string()}, {"bytes", bytes.size()}, {"sha256", sha256(bytes)} });
    }
    return result;
}
static fs::path compilerModule()
{
    const HMODULE module = GetModuleHandleW(L"d3dcompiler_47.dll");
    require(module != nullptr, "Real d3dcompiler_47.dll not loaded");
    std::wstring path(32768, L'\0');
    const DWORD count = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    require(count > 0 && count < path.size(), "Compiler module path failed");
    path.resize(count);
    return path;
}
static auto nativeCompileFile = reinterpret_cast<decltype(&D3DCompileFromFile)>(GetProcAddress(GetModuleHandleW(L"d3dcompiler_47.dll"), "D3DCompileFromFile"));
static auto nativeCompileMemory = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(GetModuleHandleW(L"d3dcompiler_47.dll"), "D3DCompile"));
static auto nativeCreateFile = reinterpret_cast<decltype(&CreateFileW)>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateFileW"));
static std::atomic_uint64_t compilerCalls{}, fileApiCalls{}, memoryApiCalls{};
static thread_local unsigned compilerDepth{};
static thread_local std::uint64_t threadCompilerCalls{};
static thread_local Bytes lastCompilerBytecode;
static thread_local Json lastCompilerRequest;
static std::mutex boundaryMutex;
static Json boundaryRequests = Json::array();
static std::mutex watchMutex;
static std::wstring watchPrefix;
static std::uint64_t watchedOpens{};
static std::atomic_bool blockAtCompiler{};
static std::atomic_bool compilerEntered{};
static std::atomic_bool releaseCompiler{};

struct CompilerDepth
{
    bool outermost = compilerDepth++ == 0;
    ~CompilerDepth() { --compilerDepth; }
};
static void observe(const char* api, const std::string& source, const D3D_SHADER_MACRO* macros, const char* entry, const char* profile, UINT flags, UINT flags2)
{
    ++compilerCalls;
    ++threadCompilerCalls;
    lastCompilerBytecode.clear();
    Json definitions = Json::array();
    if (macros) for (size_t index = 0; macros[index].Name; ++index) definitions.push_back({ {"name", macros[index].Name}, {"value", macros[index].Definition ? Json(macros[index].Definition) : Json(nullptr)} });
    lastCompilerRequest = { {"api", api}, {"source", source}, {"entry", entry ? entry : ""}, {"profile", profile ? profile : ""}, {"flags", flags}, {"flags2", flags2}, {"macros", definitions} };
    {
        std::lock_guard lock(boundaryMutex);
        boundaryRequests.push_back(lastCompilerRequest);
    }
    if (blockAtCompiler.exchange(false)) {
        compilerEntered = true;
        while (!releaseCompiler.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
static HRESULT WINAPI countedCompileFile(LPCWSTR path, const D3D_SHADER_MACRO* macros, ID3DInclude* include, LPCSTR entry, LPCSTR profile, UINT flags, UINT flags2, ID3DBlob** bytecode, ID3DBlob** errors)
{
    ++fileApiCalls;
    CompilerDepth depth;
    if (depth.outermost) observe("D3DCompileFromFile", winrt::to_string(path), macros, entry, profile, flags, flags2);
    const auto result = nativeCompileFile(path, macros, include, entry, profile, flags, flags2, bytecode, errors);
    if (depth.outermost && bytecode && *bytecode) lastCompilerBytecode = blobBytes(*bytecode);
    return result;
}
static HRESULT WINAPI countedCompileMemory(LPCVOID text, SIZE_T size, LPCSTR name, const D3D_SHADER_MACRO* macros, ID3DInclude* include, LPCSTR entry, LPCSTR profile, UINT flags, UINT flags2, ID3DBlob** bytecode, ID3DBlob** errors)
{
    ++memoryApiCalls;
    CompilerDepth depth;
    if (depth.outermost) observe("D3DCompile", name ? name : "", macros, entry, profile, flags, flags2);
    const auto result = nativeCompileMemory(text, size, name, macros, include, entry, profile, flags, flags2, bytecode, errors);
    if (depth.outermost && bytecode && *bytecode) lastCompilerBytecode = blobBytes(*bytecode);
    return result;
}
static HANDLE WINAPI countedCreateFile(LPCWSTR path, DWORD access, DWORD sharing, LPSECURITY_ATTRIBUTES security, DWORD creation, DWORD attributes, HANDLE templateFile)
{
    {
        std::lock_guard lock(watchMutex);
        if (path && !watchPrefix.empty()) {
            std::wstring normalized(path);
            std::replace(normalized.begin(), normalized.end(), L'/', L'\\');
            auto prefix=watchPrefix;
            std::replace(prefix.begin(), prefix.end(), L'/', L'\\');
            if (_wcsnicmp(normalized.c_str(), prefix.c_str(), prefix.size()) == 0) {
                const auto next = normalized[prefix.size()];
                if (next == L'\0' || next == L'\\') ++watchedOpens;
            }
        }
    }
    return nativeCreateFile(path, access, sharing, security, creation, attributes, templateFile);
}
struct BoundaryObserver
{
    BoundaryObserver()
    {
        require(nativeCompileFile && nativeCompileMemory && nativeCreateFile, "Required native DLL exports absent");
        require(DetourTransactionBegin() == NO_ERROR && DetourUpdateThread(GetCurrentThread()) == NO_ERROR, "Detours initialization failed");
        require(DetourAttach(reinterpret_cast<PVOID*>(&nativeCompileFile), reinterpret_cast<PVOID>(countedCompileFile)) == NO_ERROR, "File compiler Detour failed");
        require(DetourAttach(reinterpret_cast<PVOID*>(&nativeCompileMemory), reinterpret_cast<PVOID>(countedCompileMemory)) == NO_ERROR, "Memory compiler Detour failed");
        require(DetourAttach(reinterpret_cast<PVOID*>(&nativeCreateFile), reinterpret_cast<PVOID>(countedCreateFile)) == NO_ERROR, "File-open Detour failed");
        require(DetourTransactionCommit() == NO_ERROR, "Detours commit failed");
    }
    ~BoundaryObserver()
    {
        if (DetourTransactionBegin() == NO_ERROR) {
            DetourUpdateThread(GetCurrentThread());
            DetourDetach(reinterpret_cast<PVOID*>(&nativeCompileFile), reinterpret_cast<PVOID>(countedCompileFile));
            DetourDetach(reinterpret_cast<PVOID*>(&nativeCompileMemory), reinterpret_cast<PVOID>(countedCompileMemory));
            DetourDetach(reinterpret_cast<PVOID*>(&nativeCreateFile), reinterpret_cast<PVOID>(countedCreateFile));
            DetourTransactionCommit();
        }
    }
};

// Engine fixtures are intentionally explicit. No fixture implements cache keys,
// fingerprint validation, main compilation, include resolution, or cache policy.
namespace Fixture
{
    inline std::mutex logMutex;
    inline std::vector<std::string> logs;
    inline bool realLighting{};
    template<class... Arguments> void log(std::format_string<Arguments...> format, Arguments&&... arguments)
    {
        std::lock_guard lock(logMutex);
        logs.push_back(std::format(format, std::forward<Arguments>(arguments)...));
    }
}
namespace logger
{
    template<class... A> void debug(std::format_string<A...> format, A&&... values) { Fixture::log(format, std::forward<A>(values)...); }
    template<class... A> void info(std::format_string<A...> format, A&&... values) { Fixture::log(format, std::forward<A>(values)...); }
    template<class... A> void warn(std::format_string<A...> format, A&&... values) { Fixture::log(format, std::forward<A>(values)...); }
    template<class... A> void error(std::format_string<A...> format, A&&... values) { Fixture::log(format, std::forward<A>(values)...); }
}
class Feature
{
public:
    bool loaded = true;
    std::string version = "1-21-1";
    std::string GetName() const { return "GPU Particles"; }
    std::string GetShortName() const { return "GPUParticles"; }
    bool ValidateCache(CSimpleIniA&);
    void WriteDiskCacheInfo(CSimpleIniA&);
    static const std::vector<Feature*>& GetFeatureList();
};
class State
{
public:
    bool developer{};
    std::atomic_bool enablePartialPrecision{}, enableAvoidFlowControl{};
    std::vector<std::pair<std::string, std::string>> defines;
    std::string shaderDefinesString;
    bool IsDeveloperMode() const { return developer; }
    const auto* GetDefines() const { return &defines; }
    bool ValidateCache(CSimpleIniA&);
    void WriteDiskCacheInfo(CSimpleIniA&);
};
namespace Fixture { inline Feature feature; inline State state; }
const std::vector<Feature*>& Feature::GetFeatureList() { static const std::vector<Feature*> all{ &Fixture::feature }; return all; }
namespace globals { inline auto* state = &Fixture::state; }
namespace Plugin
{
    struct Version { std::string value = "1.9.0-fixture"; std::string string() const { return value; } };
    inline Version VERSION;
}
namespace RE
{
    struct BSShader
    {
        enum class Type { Lighting, ImageSpace };
        struct TypeField
        {
            Type value = Type::Lighting;
            Type get() const { return value; }
            bool operator==(Type other) const { return value == other; }
        } shaderType;
        std::string fxpFilename;
    };
    struct BSImagespaceShader : BSShader { std::string originalShaderName; };
}
namespace Util
{
#include "main_shader_cache_util.inc"
}
namespace SIE
{
#include "main_shader_cache_tracker.inc"
#include "main_shader_cache_shader_class.inc"
    namespace SShaderCache
    {
        static std::string GetShaderString(ShaderClass, const RE::BSShader&, uint32_t, bool = false);
    }
    class ShaderCompilationTask
    {
    public:
        enum Status { Pending, Failed, Completed };
        std::string key;
        std::uint64_t sequence{};
        int priority = 10;
        std::string GetString() const { return key; }
        int GetPriority() const { return priority; }
        bool operator<(const ShaderCompilationTask& other) const { return sequence < other.sequence; }
    };
#include "main_shader_cache_result.inc"
    class CompilationSet
    {
    public:
        std::mutex compilationMutex;
        std::condition_variable conditionVariable;
        std::atomic_uint64_t cacheHitTasks{}, completedTasks{}, failedTasks{}, totalTasks{}, diskHitTasks{};
        std::uint64_t completedPriorityWeight{}, diskHitPriorityWeight{};
        std::atomic_bool compilationPhaseStarted{};
        LARGE_INTEGER compilationPhaseStart{}, totalTime{}, lastCalculation{}, lastReset{}, frequency{};
        std::atomic_llong completionTime{};
        std::atomic_int heavyTasksInFlight{};
        static constexpr int kHeavyPriorityThreshold = 100;
        std::set<ShaderCompilationTask> processedTasks, tasksInProgress;
        std::string GetHumanTime(double value) const { return std::to_string(value); }
        void Complete(const ShaderCompilationTask&);
        void reset()
        {
            cacheHitTasks = completedTasks = failedTasks = totalTasks = diskHitTasks = 0;
            completedPriorityWeight = diskHitPriorityWeight = 0;
            compilationPhaseStarted = false;
            completionTime = 0;
            QueryPerformanceFrequency(&frequency);
            QueryPerformanceCounter(&lastReset);
            lastCalculation = lastReset;
            totalTime = {};
            processedTasks.clear();
            tasksInProgress.clear();
        }
    };
    class ShaderCache
    {
    public:
        enum class ClaimResult { CacheHit, Claimed };
#include "main_shader_cache_record.inc"
        std::mutex mapMutex, hlslMapMutex;
        std::condition_variable mapCV;
        std::map<std::string, ShaderCacheResult> shaderMap;
        std::map<std::string, std::set<hlslRecord>> hlslToShaderMap;
        CompilationSet compilationSet;
        static ShaderCache& Instance() { static ShaderCache cache; return cache; }
        std::pair<ClaimResult, ID3DBlob*> ClaimCompilation(const std::string&);
        void ResolvePendingFailure(const std::string&);
        bool AddCompletedShader(ShaderClass, const RE::BSShader&, uint32_t, ID3DBlob*, bool = false);
        bool IsShaderLoadedFromDisk(const std::string&);
        void IncCacheHitTasks();
        void ValidateDiskCache();
        void WriteDiskCacheInfo();
        void DeleteDiskCache();
        bool diskEnabled = true;
        bool IsDiskCache() const { return diskEnabled; }
        bool UseFileWatcher() const { return false; }
        bool IsSkipUnchangedShaders() const { return true; }
        bool ShaderModifiedSince(const std::string&, system_clock::time_point) const { return false; }
        ID3DBlob* GetCompletedShader(const ShaderCompilationTask& task)
        {
            std::lock_guard lock(mapMutex);
            const auto found = shaderMap.find(task.GetString());
            return found != shaderMap.end() && found->second.status == ShaderCompilationTask::Completed ? found->second.blob : nullptr;
        }
        void reset()
        {
            std::lock_guard lock(mapMutex);
            std::set<ID3DBlob*> owned;
            for (const auto& [key, item] : shaderMap) { (void)key; if (item.blob) owned.insert(item.blob); }
            for (auto* blob : owned) blob->Release();
            shaderMap.clear();
            hlslToShaderMap.clear();
            compilationSet.reset();
        }
    };
    namespace SShaderCache
    {
        static constexpr const char* VertexShaderProfile = "vs_5_0";
        static constexpr const char* PixelShaderProfile = "ps_5_0";
        static constexpr const char* ComputeShaderProfile = "cs_5_0";
        // Only descriptor->macro generation and the image-space engine registry
        // are fixtures; the production consumer assembles/keys the final list.
        static void GetShaderDefines(const RE::BSShader&, uint32_t descriptor, std::span<D3D_SHADER_MACRO> output)
        {
            if (Fixture::realLighting) { require(!output.empty(), "Real Lighting macro span empty"); output[0] = { nullptr, nullptr }; return; }
            static constexpr std::array<const char*, 4> values{ "1", "2", "3", "4" };
            const bool nullCase = (descriptor & 8) != 0;
            require(output.size() >= 5, "Fixture macro span too small");
            output[0] = { "VARIANT_VALUE", nullCase ? "1" : values[descriptor & 3] };
            output[1] = { "ACTIVE_OPTION", !nullCase && (descriptor & 1) ? "1" : "0" };
            output[2] = { "NULL_STYLE", descriptor & 1 ? "" : nullptr };
            output[3] = { "FINAL_DESCRIPTOR_DEFINE", "73" };
            output[4] = { nullptr, nullptr };
        }
        static bool GetImagespaceShaderDescriptor(const RE::BSImagespaceShader&, uint32_t&) { return true; }
#include "main_shader_cache_helpers.inc"
#include "main_shader_cache_compile.inc"
    }
#include "main_shader_cache_methods.inc"
}
#include "main_shader_cache_metadata.inc"

static constexpr const char* sourceA = R"hlsl(#include "tree/branch.hlsli"
#ifndef GLOBAL_VALUE
#define GLOBAL_VALUE 0
#endif
#if ACTIVE_OPTION
#include "optional.hlsli"
#else
#define OPTIONAL_VALUE 0
#endif
#if 0
#include "never-active.hlsli"
#endif
RWStructuredBuffer<uint> Output : register(u0);
[numthreads(1,1,1)] void main(uint3 tid : SV_DispatchThreadID)
{ Output[tid.x] = (SHARED_VALUE + BRANCH_VALUE + OPTIONAL_VALUE) * VARIANT_VALUE + GLOBAL_VALUE + 3u + tid.x; }
[numthreads(1,1,1)] void alternate(uint3 tid : SV_DispatchThreadID)
{ Output[tid.x] = (SHARED_VALUE + BRANCH_VALUE + OPTIONAL_VALUE) * VARIANT_VALUE + GLOBAL_VALUE + 103u + tid.x; }
)hlsl";
static constexpr const char* sourceB = R"hlsl(RWStructuredBuffer<uint> Output : register(u0);
[numthreads(1,1,1)] void main(uint3 tid : SV_DispatchThreadID) { Output[tid.x] = 901u + tid.x; }
)hlsl";
static constexpr const char* sourceC = R"hlsl(#include "../shared/common.hlsli"
RWStructuredBuffer<uint> Output : register(u0);
[numthreads(1,1,1)] void main(uint3 tid : SV_DispatchThreadID) { Output[tid.x] = SHARED_VALUE + 20u + tid.x; }
)hlsl";
static constexpr const char* sourceProfiles = R"hlsl(#if defined(CSHADER)
RWStructuredBuffer<uint> Output : register(u0);
[numthreads(1,1,1)] void main(uint3 tid : SV_DispatchThreadID) { Output[tid.x] = 27u + VARIANT_VALUE + tid.x; }
#elif defined(VSHADER)
float4 main(uint id : SV_VertexID) : SV_Position { return float4(float(id), VARIANT_VALUE, 0, 1); }
#elif defined(PSHADER)
float4 main() : SV_Target { return float4(VARIANT_VALUE, 0.25, 0.5, 1); }
#else
#error missing shader class define
#endif
)hlsl";
struct Observed
{
    Bytes bytes;
    std::uint64_t calls{};
    bool disk{};
    int status{};
    std::uint64_t completed{}, failed{}, diskHits{};
    Json request;
};
struct Harness
{
    fs::path output;
    std::string mode;
    Json assertions = Json::array(), observations = Json::array(), mutations = Json::array();
    unsigned failures{};
    std::uint64_t taskSequence{};
    SIE::ShaderFileDependencyTracker tracker;
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::com_ptr<ID3D11InfoQueue> infoQueue;
    bool debugLayer{};
    fs::path currentFixture;

    Harness(fs::path root, std::string value) : output(std::move(root)), mode(std::move(value))
    {
        require(fs::is_directory(output), "Runner must create the evidence root");
        const auto module = compilerModule();
        saveText(output / (mode + ".compiler-module.json"), Json({ {"path", module.string()}, {"sha256", sha256(readBytes(module))}, {"pid", GetCurrentProcessId()} }).dump(2));
        auto hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put());
        if (SUCCEEDED(hr)) { debugLayer = true; infoQueue = device.try_as<ID3D11InfoQueue>(); }
        else checked(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()), "WARP initialization failed");
        std::cout << "MODE=" << mode << " PID=" << GetCurrentProcessId() << " ACP=" << GetACP() << " COMPILER=" << module.string() << '\n';
    }
    void expect(bool good, const std::string& name, const std::string& detail = {})
    {
        assertions.push_back({ {"name", name}, {"pass", good}, {"detail", detail} });
        if (!good) ++failures;
        std::cout << (good ? "PASS " : "FAIL ") << name << (detail.empty() ? "" : " :: ") << detail << '\n';
    }
    template<class F> void group(const std::string& name, F action)
    {
        try { action(); } catch (const std::exception& error) { expect(false, name + ".exception", error.what()); }
    }
    void reset(bool resetTracker = true)
    {
        SIE::ShaderCache::Instance().reset();
        if (resetTracker) tracker.Clear();
    }
    void defaults()
    {
        Fixture::state.developer = false;
        Fixture::state.enablePartialPrecision = false;
        Fixture::state.enableAvoidFlowControl = false;
        Fixture::state.defines.clear();
        Fixture::state.shaderDefinesString.clear();
        Fixture::feature.loaded = true;
        Fixture::feature.version = "1-21-1";
        Plugin::VERSION.value = "1.9.0-fixture";
        SIE::ShaderCache::Instance().diskEnabled = true;
        Fixture::realLighting = false;
    }
    void fixture(const std::string& name, bool create = true)
    {
        reset();
        defaults();
        currentFixture = output / "fixtures" / name;
        if (create) {
            require(!fs::exists(currentFixture), "Refusing to overwrite fixture " + name);
            fs::create_directories(currentFixture);
        }
        require(fs::is_directory(currentFixture), "Fixture missing " + name);
        fs::current_path(currentFixture);
        if (create) {
            saveText(currentFixture / "Data/Shaders/main/A.hlsl", sourceA);
            saveText(currentFixture / "Data/Shaders/main/B.hlsl", sourceB);
            saveText(currentFixture / "Data/Shaders/main/C.hlsl", sourceC);
            saveText(currentFixture / "Data/Shaders/main/tree/branch.hlsli", "#include \"../shared/common.hlsli\"\n#define BRANCH_VALUE 7\n");
            saveText(currentFixture / "Data/Shaders/shared/common.hlsli", "#define SHARED_VALUE 40\n");
            saveText(currentFixture / "Data/Shaders/main/optional.hlsli", "#define OPTIONAL_VALUE 11\n");
            saveText(currentFixture / "Data/Shaders/main/never-active.hlsli", "#error inactive includes must not affect persistence\n");
            saveText(currentFixture / "Data/Shaders/main/tree/shared/common.hlsli", "#error parent-relative nested resolution is not the main contract\n");
        }
    }
    static fs::path cacheRoot() { return fs::absolute("Data/ShaderCache/MainShaders"); }
    static RE::BSShader shader(const std::string& name) { RE::BSShader result; result.fxpFilename = name; return result; }
    Observed compile(const std::string& name, uint32_t descriptor, const std::string& label, bool disk = true, SIE::ShaderClass shaderClass = SIE::ShaderClass::Compute, bool clear = true)
    {
        if (clear) reset();
        const auto object = shader(name);
        auto& cache = SIE::ShaderCache::Instance();
        const auto key = SIE::SShaderCache::GetShaderString(shaderClass, object, descriptor, true);
        const auto before = threadCompilerCalls;
        const auto completed = cache.compilationSet.completedTasks.load();
        const auto failed = cache.compilationSet.failedTasks.load();
        const auto hits = cache.compilationSet.diskHitTasks.load();
        SIE::ShaderCompilationTask task{ key, ++taskSequence };
        ++cache.compilationSet.totalTasks; // enqueue is a fixture; Complete is exact production.
        auto* blob = SIE::SShaderCache::CompileShader(shaderClass, object, descriptor, disk, &tracker);
        cache.compilationSet.Complete(task);
        int status = -1;
        {
            std::lock_guard lock(cache.mapMutex);
            const auto found = cache.shaderMap.find(key);
            if (found != cache.shaderMap.end()) status = found->second.status;
        }
        Observed result{ blobBytes(blob), threadCompilerCalls - before, cache.IsShaderLoadedFromDisk(key), status,
            cache.compilationSet.completedTasks.load() - completed, cache.compilationSet.failedTasks.load() - failed,
            cache.compilationSet.diskHitTasks.load() - hits, threadCompilerCalls != before ? lastCompilerRequest : Json() };
        saveBytes(output / "bytecode" / (mode + "." + label + ".dxbc"), result.bytes);
        if (result.calls) saveBytes(output / "bytecode" / (mode + "." + label + ".native.dxbc"), lastCompilerBytecode);
        observations.push_back({ {"name", label}, {"shader", name}, {"descriptor", descriptor}, {"class", magic_enum::enum_name(shaderClass)},
            {"compilerCalls", result.calls}, {"loadedFromDisk", result.disk}, {"status", result.status}, {"completedDelta", result.completed},
            {"failedDelta", result.failed}, {"diskHitDelta", result.diskHits}, {"sha256", sha256(result.bytes)}, {"compilerRequest", result.request} });
        std::cout << "COMPILE " << label << " CALLS=" << result.calls << " DISK=" << result.disk << " STATUS=" << result.status << '\n';
        return result;
    }
    Json reflect(const Bytes& bytes, const std::string& label)
    {
        winrt::com_ptr<ID3D11ShaderReflection> reflection;
        checked(D3DReflect(bytes.data(), bytes.size(), __uuidof(ID3D11ShaderReflection), reflection.put_void()), "DXBC reflection failed");
        D3D11_SHADER_DESC description{};
        checked(reflection->GetDesc(&description), "Reflection descriptor failed");
        UINT x{}, y{}, z{};
        reflection->GetThreadGroupSize(&x, &y, &z);
        Json resources = Json::array();
        for (UINT index = 0; index < description.BoundResources; ++index) {
            D3D11_SHADER_INPUT_BIND_DESC binding{};
            checked(reflection->GetResourceBindingDesc(index, &binding), "Reflection resource failed");
            resources.push_back({ {"name", binding.Name}, {"type", binding.Type}, {"slot", binding.BindPoint}, {"count", binding.BindCount}, {"dimension", binding.Dimension}, {"returnType", binding.ReturnType} });
        }
        Json value{ {"version", description.Version}, {"flags", description.Flags}, {"instructions", description.InstructionCount}, {"inputs", description.InputParameters}, {"outputs", description.OutputParameters}, {"group", {x,y,z}}, {"resources", resources} };
        saveText(output / "reflection" / (mode + "." + label + ".json"), value.dump(2));
        return value;
    }
    std::array<uint32_t, 4> dispatch(const Bytes& bytes, const std::string& label)
    {
        winrt::com_ptr<ID3D11ComputeShader> compute;
        checked(device->CreateComputeShader(bytes.data(), bytes.size(), nullptr, compute.put()), "CreateComputeShader rejected DXBC");
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = 16;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = 4;
        winrt::com_ptr<ID3D11Buffer> buffer, staging;
        winrt::com_ptr<ID3D11UnorderedAccessView> view;
        checked(device->CreateBuffer(&desc, nullptr, buffer.put()), "WARP buffer failed");
        checked(device->CreateUnorderedAccessView(buffer.get(), nullptr, view.put()), "WARP UAV failed");
        auto* rawView = view.get();
        context->CSSetUnorderedAccessViews(0, 1, &rawView, nullptr);
        context->CSSetShader(compute.get(), nullptr, 0);
        context->Dispatch(4, 1, 1);
        rawView = nullptr;
        context->CSSetUnorderedAccessViews(0, 1, &rawView, nullptr);
        context->CSSetShader(nullptr, nullptr, 0);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        checked(device->CreateBuffer(&desc, nullptr, staging.put()), "WARP staging failed");
        context->CopyResource(staging.get(), buffer.get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        checked(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped), "WARP readback failed");
        std::array<uint32_t, 4> values{};
        std::memcpy(values.data(), mapped.pData, sizeof(values));
        context->Unmap(staging.get(), 0);
        Bytes raw(sizeof(values));
        std::memcpy(raw.data(), values.data(), raw.size());
        saveBytes(output / "readback" / (mode + "." + label + ".bin"), raw);
        return values;
    }
    void valid(const Observed& result, const std::string& label, std::uint64_t calls, bool disk, uint32_t value)
    {
        expect(result.calls == calls, label + ".exact-real-compiler-calls", "actual=" + std::to_string(result.calls) + " expected=" + std::to_string(calls));
        expect(result.disk == disk, label + ".loadedFromDisk-contract");
        expect(result.status == SIE::ShaderCompilationTask::Completed && !result.bytes.empty(), label + ".completed-DXBC");
        expect(result.completed == 1 && result.failed == 0 && result.diskHits == (disk ? 1u : 0u), label + ".production-Complete-accounting");
        if (result.bytes.empty()) return;
        const auto reflected = reflect(result.bytes, label);
        expect(D3D11_SHVER_GET_TYPE(reflected["version"].get<UINT>()) == D3D11_SHVER_COMPUTE_SHADER, label + ".valid-compute-DXBC-reflection");
        expect(reflected["group"] == Json::array({1,1,1}) && reflected["resources"].size() == 1 && reflected["resources"][0]["slot"] == 0, label + ".compute-resource-contract");
        const auto actual = dispatch(result.bytes, label);
        expect(actual == std::array<uint32_t,4>{value, value+1, value+2, value+3}, label + ".WARP-exact-numeric-result", "actual=" + std::to_string(actual[0]) + " expected=" + std::to_string(value));
    }
    void dependencies(const std::string& label, bool active)
    {
        const auto a = Util::FixFilePath("Data/Shaders/main/A.hlsl");
        const auto branch = tracker.GetDependents(fs::weakly_canonical("Data/Shaders/main/tree/branch.hlsli").string());
        const auto shared = tracker.GetDependents(fs::weakly_canonical("Data/Shaders/shared/common.hlsli").string());
        const auto optional = tracker.GetDependents(fs::weakly_canonical("Data/Shaders/main/optional.hlsli").string());
        expect(std::find(branch.begin(), branch.end(), a) != branch.end() && std::find(shared.begin(), shared.end(), a) != shared.end(), label + ".warm-watcher-restores-nested-and-shared-dependencies");
        expect((std::find(optional.begin(), optional.end(), a) != optional.end()) == active, label + ".watcher-active-include-only");
    }
    void mutate(const fs::path& relative, const std::string& from, const std::string& to)
    {
        const auto path = fs::absolute(relative);
        const auto stamp = fs::last_write_time(path);
        const auto before = readBytes(path);
        std::string text(before.begin(), before.end());
        const auto index = text.find(from);
        require(index != std::string::npos && from.size() == to.size(), "Same-size mutation anchor missing");
        text.replace(index, from.size(), to);
        saveText(path, text);
        fs::last_write_time(path, stamp);
        const auto after = readBytes(path);
        mutations.push_back({ {"file", path.string()}, {"beforeSHA256", sha256(before)}, {"afterSHA256", sha256(after)}, {"beforeMtime", stamp.time_since_epoch().count()}, {"afterMtime", fs::last_write_time(path).time_since_epoch().count()}, {"sameSize", before.size() == after.size()} });
        saveBytes(output / "mutations" / (mode + "." + std::to_string(mutations.size()) + ".before.bin"), before);
        saveBytes(output / "mutations" / (mode + "." + std::to_string(mutations.size()) + ".after.bin"), after);
        expect(before.size() == after.size() && before != after && stamp == fs::last_write_time(path), "mutation.same-size-same-mtime-different-content");
    }
    void warm()
    {
        fixture("warm");
        const auto cold = compile("main/A", 0, "warm.cold");
        valid(cold, "warm.cold", 1, false, 50);
        dependencies("warm.cold", false);
        const auto memory = compile("main/A", 0, "warm.memory", true, SIE::ShaderClass::Compute, false);
        valid(memory, "warm.memory", 0, false, 50);
        expect(SIE::ShaderCache::Instance().compilationSet.cacheHitTasks == 1, "warm.in-memory-claim-increments-production-dedup-counter");
        const fs::path raw = SIE::SShaderCache::GetDiskPath("main/A", 0, SIE::ShaderClass::Compute);
        const auto rawBefore = fs::exists(raw) ? readBytes(raw) : Bytes{};
        const auto rawTime = fs::exists(raw) ? fs::last_write_time(raw) : fs::file_time_type{};
        const auto before = compilerCalls.load();
        const auto cached = compile("main/A", 0, "warm.disk");
        valid(cached, "warm.disk", 0, true, 50);
        expect(compilerCalls.load() == before, "warm.disk.zero-real-compiler-calls");
        expect(cold.bytes == cached.bytes && cached.bytes == memory.bytes, "warm.exact-DXBC-preserved");
        dependencies("warm.disk", false);
        expect(files(cacheRoot()).size() == 1, "warm.one-authenticated-main-entry");
        expect(rawBefore.empty() ? !fs::exists(raw) : readBytes(raw) == rawBefore && fs::last_write_time(raw) == rawTime, "warm.compatibility-raw-export-not-rewritten-on-disk-hit");
    }
    void version()
    {
        fixture("version");
        valid(compile("main/A",0,"version.seed"), "version.seed", 1, false, 50);
        SIE::ShaderCache::Instance().WriteDiskCacheInfo();
        CSimpleIniA ini;
        ini.LoadFile(L"Data/ShaderCache/Info.ini");
        expect(std::string(ini.GetValue("GPUParticles","Version", "")) == "1-21-1" && std::string(ini.GetValue("Cache","PluginVersion", "")) == Plugin::VERSION.string(), "version.production-WriteDiskCacheInfo-persists-feature-and-plugin");
        saveText(currentFixture / "Data/ShaderCache/CustomShaders/untouched.bin", "custom-cache-sibling-survives");
        const auto entries = fingerprint(cacheRoot());
        const auto sibling = fingerprint(currentFixture / "Data/ShaderCache/CustomShaders");
        for (const std::string change : { "feature", "plugin", "missing-info", "corrupt-info" }) {
            if (change == "feature") Fixture::feature.version = "1-21-2";
            else if (change == "plugin") Plugin::VERSION.value = "1.9.0-other-plugin-metadata";
            else if (change == "missing-info") fs::rename("Data/ShaderCache/Info.ini", currentFixture / "Info.pre-interruption.ini");
            else saveText(currentFixture / "Data/ShaderCache/Info.ini", "[broken\nnot-an-ini\nPluginVersion=garbage\n");
            SIE::ShaderCache::Instance().ValidateDiskCache();
            expect(fingerprint(cacheRoot()) == entries && !entries.empty(), "version." + change + ".good-entries-survive");
            expect(fingerprint(currentFixture / "Data/ShaderCache/CustomShaders") == sibling, "version." + change + ".does-not-delete-sibling-cache");
            valid(compile("main/A",0,"version." + change), "version." + change, 0, true, 50);
            dependencies("version." + change, false);
            SIE::ShaderCache::Instance().WriteDiskCacheInfo();
        }
        struct MetadataReadLease
        {
            HANDLE handle;
            ~MetadataReadLease() { if (handle!=INVALID_HANDLE_VALUE) CloseHandle(handle); }
        } lease{CreateFileW(L"Data/ShaderCache/Info.ini",GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
        require(lease.handle!=INVALID_HANDLE_VALUE,"Could not hold metadata read lease");
        SIE::ShaderCache::Instance().ValidateDiskCache();
        expect(fingerprint(cacheRoot())==entries,"version.metadata-save-failure-never-evicts-committed-entries");
        valid(compile("main/A",0,"version.metadata-write-locked"),"version.metadata-write-locked",0,true,50);
    }
    void dependency()
    {
        fixture("dependency");
        const std::array<std::pair<std::string,uint32_t>,4> variants{{{"main/A",0},{"main/A",1},{"main/C",0},{"main/B",0}}};
        auto round = [&](const std::string& name, const std::array<std::uint64_t,4>& calls, const std::array<uint32_t,4>& values) {
            std::array<Bytes,4> bytes;
            for (size_t index=0; index<variants.size(); ++index) {
                const auto label = name + "." + std::to_string(index);
                auto result = compile(variants[index].first,variants[index].second,label);
                valid(result,label,calls[index],calls[index]==0,values[index]);
                bytes[index] = result.bytes;
                if (index<2) dependencies(label,index==1);
            }
            return bytes;
        };
        round("dependency.cold",{1,1,1,1},{50,119,60,901});
        const auto original = round("dependency.warm",{0,0,0,0},{50,119,60,901});
        mutate("Data/Shaders/main/A.hlsl", "+ 3u", "+ 4u");
        const auto mainChanged = round("dependency.source",{1,1,0,0},{51,120,60,901});
        expect(original[2]==mainChanged[2] && original[3]==mainChanged[3] && original[0]!=mainChanged[0], "dependency.source.only-affected-bytecode-changes");
        mutate("Data/Shaders/main/tree/branch.hlsli", "VALUE 7", "VALUE 8");
        round("dependency.branch",{1,1,0,0},{52,122,60,901});
        mutate("Data/Shaders/shared/common.hlsli", "VALUE 40", "VALUE 41");
        round("dependency.nested-shared",{1,1,1,0},{53,124,61,901});
        mutate("Data/Shaders/main/optional.hlsli", "VALUE 11", "VALUE 12");
        round("dependency.active-only",{0,1,0,0},{53,126,61,901});
        mutate("Data/Shaders/main/never-active.hlsli", "inactive", "INACTIVE");
        round("dependency.inactive",{0,0,0,0},{53,126,61,901});
    }
    void variantUnion()
    {
        fixture("vu");
        const auto maximumProbeTemporary=cacheRoot()/(std::wstring(64,L'0')+L".cache.tmp.4294967295.0");
        expect(maximumProbeTemporary.native().size()<static_cast<size_t>(MAX_PATH),"variant-union.cache-publication-stays-within-Win32-path-budget");
        saveText(currentFixture/"Data/Shaders/main/Conditional.hlsl",R"hlsl(#include "variant-common.hlsli"
#if ACTIVE_OPTION
#include "variant-b.hlsli"
#else
#include "variant-a.hlsli"
#endif
RWStructuredBuffer<uint> Output:register(u0);
[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID){Output[id.x]=ACTIVE_VALUE+COMMON_VALUE+id.x;}
)hlsl");
        saveText(currentFixture/"Data/Shaders/main/Independent.hlsl",R"hlsl(#include "independent-only.hlsli"
RWStructuredBuffer<uint> Output:register(u0);
[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID){Output[id.x]=INDEPENDENT_VALUE+id.x;}
)hlsl");
        saveText(currentFixture/"Data/Shaders/main/variant-a.hlsli","#define ACTIVE_VALUE 31\n");
        saveText(currentFixture/"Data/Shaders/main/variant-b.hlsli","#define ACTIVE_VALUE 47\n");
        saveText(currentFixture/"Data/Shaders/main/variant-common.hlsli","#define COMMON_VALUE 5\n");
        saveText(currentFixture/"Data/Shaders/main/independent-only.hlsli","#define INDEPENDENT_VALUE 509\n");
        const auto sourceKey=Util::FixFilePath("Data/Shaders/main/Conditional.hlsl");
        const auto independentKey=Util::FixFilePath("Data/Shaders/main/Independent.hlsl");
        const auto watcherA=fs::weakly_canonical("Data/Shaders/main/variant-a.hlsli").string();
        const auto watcherB=fs::weakly_canonical("Data/Shaders/main/variant-b.hlsli").string();
        const auto watcherCommon=fs::weakly_canonical("Data/Shaders/main/variant-common.hlsli").string();
        const auto watcherIndependent=fs::weakly_canonical("Data/Shaders/main/independent-only.hlsli").string();
        auto onlyDependent=[&](const std::string& path,const std::string& key) {
            const auto found=tracker.GetDependents(path);
            return found.size()==1 && found.front()==key;
        };
        // Seed B on disk, then discard both in-memory maps. The subsequent A
        // compile must be cold and resident when production restores warm B.
        valid(compile("main/Conditional",1,"variant-union.seed-b"),"variant-union.seed-b",1,false,52);
        expect(files(cacheRoot()).size()==1,"variant-union.seed-b.authenticated-entry-published-before-memory-reset");
        reset();
        valid(compile("main/Conditional",0,"variant-union.cold-a",true,SIE::ShaderClass::Compute,false),"variant-union.cold-a",1,false,36);
        expect(onlyDependent(watcherA,sourceKey) && tracker.GetDependents(watcherB).empty(),"variant-union.cold-a-registers-only-active-include");
        valid(compile("main/Independent",0,"variant-union.independent",true,SIE::ShaderClass::Compute,false),"variant-union.independent",1,false,509);
        expect(onlyDependent(watcherA,sourceKey) && onlyDependent(watcherIndependent,independentKey),"variant-union.independent-source-does-not-erase-a");
        const auto aBeforeB=tracker.GetDependents(watcherA);
        valid(compile("main/Conditional",1,"variant-union.warm-b",true,SIE::ShaderClass::Compute,false),"variant-union.warm-b",0,true,52);
        const auto aAfterB=tracker.GetDependents(watcherA);
        expect(aBeforeB==aAfterB && onlyDependent(watcherA,sourceKey),"variant-union.warm-b-preserves-resident-a-exclusive-dependency");
        expect(onlyDependent(watcherB,sourceKey) && onlyDependent(watcherCommon,sourceKey),"variant-union.b-and-common-have-one-source-without-duplicates");
        expect(onlyDependent(watcherIndependent,independentKey),"variant-union.independent-include-keeps-only-its-own-source");
        observations.push_back({{"name","variant-union.production-tracker-before-after-warm-b"},{"aBeforeB",aBeforeB},{"aAfterB",aAfterB},
            {"bAfterB",tracker.GetDependents(watcherB)},{"commonAfterB",tracker.GetDependents(watcherCommon)},{"independentAfterB",tracker.GetDependents(watcherIndependent)}});
        // Reset only object memory, NOT the tracker. No fixture performs a
        // RegisterDependencies call or unions/rewrites any production paths.
        reset(false);
        valid(compile("main/Conditional",0,"variant-union.warm-a",true,SIE::ShaderClass::Compute,false),"variant-union.warm-a",0,true,36);
        valid(compile("main/Conditional",1,"variant-union.warm-b-again",true,SIE::ShaderClass::Compute,false),"variant-union.warm-b-again",0,true,52);
        expect(onlyDependent(watcherA,sourceKey) && onlyDependent(watcherB,sourceKey) && onlyDependent(watcherIndependent,independentKey),"variant-union.repeated-warm-restores-retain-all-resident-edges");
        mutate("Data/Shaders/main/variant-a.hlsli","VALUE 31","VALUE 39");
        expect(onlyDependent(watcherA,sourceKey),"variant-union.changed-exclusive-include-still-reaches-source-query");
        reset(false); // Explicit fixture invalidation, not a claim of efsw event delivery.
        valid(compile("main/Conditional",0,"variant-union.changed-a",true,SIE::ShaderClass::Compute,false),"variant-union.changed-a",1,false,44);
        valid(compile("main/Conditional",1,"variant-union.unchanged-b",true,SIE::ShaderClass::Compute,false),"variant-union.unchanged-b",0,true,52);
        valid(compile("main/Independent",0,"variant-union.unchanged-independent",true,SIE::ShaderClass::Compute,false),"variant-union.unchanged-independent",0,true,509);
        tracker.UnregisterDependencies("Data/Shaders/main/Conditional.hlsl");
        expect(tracker.GetDependents(watcherA).empty() && tracker.GetDependents(watcherB).empty() && tracker.GetDependents(watcherCommon).empty(),"variant-union.Unregister-removes-entire-source-union");
        expect(onlyDependent(watcherIndependent,independentKey),"variant-union.Unregister-preserves-independent-source");
        tracker.Clear();
        expect(tracker.GetDependents(watcherIndependent).empty(),"variant-union.Clear-removes-remaining-edges");
    }
    void encoding(const std::string& request)
    {
        const bool acp936=request.starts_with("936-");
        const bool cold=request.ends_with("-cold");
        const std::string flavor=acp936?"936":"utf8";
        const UINT expectedACP=acp936?936u:65001u;
        expect(GetACP()==expectedACP,"encoding."+flavor+".actual-process-ACP","actual="+std::to_string(GetACP())+" expected="+std::to_string(expectedACP));
        require(GetACP()==expectedACP,"Process-local activeCodePage manifest was not honored");
        fixture(acp936?"c936":"cu8",cold);
        currentFixture/=L"\u4e2d";
        if (cold) fs::create_directories(currentFixture);
        require(fs::is_directory(currentFixture),"CJK installation fixture missing");
        fs::current_path(currentFixture);
        expect(currentFixture.native().find(L'\u4e2d')!=std::wstring::npos,"encoding."+flavor+".real-CJK-installation-directory");
        const auto maximumProbeTemporary=cacheRoot()/(std::wstring(64,L'0')+L".cache.tmp.4294967295.0");
        expect(maximumProbeTemporary.native().size()<static_cast<size_t>(MAX_PATH),"encoding."+flavor+".cache-publication-stays-within-Win32-path-budget");
        if (cold) {
            saveText(currentFixture/"Data/Shaders/main/Encoding.hlsl","#include \"encoding-active.hlsli\"\nRWStructuredBuffer<uint> Output:register(u0);\n[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID){Output[id.x]=ENCODING_VALUE+id.x;}\n");
            saveText(currentFixture/"Data/Shaders/main/encoding-active.hlsli","#define ENCODING_VALUE 214\n");
        }
        const auto canonical=fs::weakly_canonical("Data/Shaders/main/encoding-active.hlsli");
        // This is EXACTLY the watcher-side ACP path.string() contract. Never
        // turn this query or the production tracker into UTF-8 in the fixture.
        const std::string watcherPath=canonical.string();
        const std::string cjkACP=fs::path(L"\u4e2d").string();
        const std::string expectedCjk=acp936?"\xD6\xD0":"\xE4\xB8\xAD";
        expect(cjkACP==expectedCjk && watcherPath.find(cjkACP)!=std::string::npos,"encoding."+flavor+".watcher-query-uses-real-process-codepage-bytes");
        const auto sourceKey=Util::FixFilePath("Data/Shaders/main/Encoding.hlsl");
        const auto label="encoding."+flavor+(cold?".cold":".warm");
        const auto result=compile("main/Encoding",0,label);
        valid(result,label,cold?1u:0u,!cold,214);
        if (cold) expect(files(cacheRoot()).size()==1,label+".authenticated-entry-published-before-process-exit");
        const auto dependents=tracker.GetDependents(watcherPath);
        expect(dependents.size()==1 && dependents.front()==sourceKey,label+".watcher-matches-original-ACP-path");
        const auto utf8=canonical.generic_u8string();
        const std::string utf8Evidence(reinterpret_cast<const char*>(utf8.data()),utf8.size());
        observations.push_back({{"name",label+".unmodified-production-path-boundary"},{"ACP",GetACP()},{"watcherACPBytes",hexBytes(watcherPath)},
            {"CJKComponentACPBytes",hexBytes(cjkACP)},{"canonicalUTF8EvidenceOnly",utf8Evidence},{"dependents",dependents},
            {"fixtureDoesNotNormalizeOrMergeProductionDependencies",true}});
        const auto reference=output/"encoding-reference"/(flavor+".dxbc");
        const auto queryReference=output/"encoding-reference"/(flavor+".watcher-query.hex");
        if (cold) {
            saveBytes(reference,result.bytes);
            saveText(queryReference,hexBytes(watcherPath));
        } else {
            expect(readBytes(reference)==result.bytes,label+".cross-process-exact-DXBC");
            const auto hex=hexBytes(watcherPath);
            expect(readBytes(queryReference)==Bytes(hex.begin(),hex.end()),label+".query-bytes-identical-to-cold-process");
            expect(result.calls==0 && result.disk,label+".zero-real-compiles-with-restored-watcher-registration");
        }
    }
    void inputs()
    {
        fixture("inputs");
        auto run = [&](const std::string& label, uint32_t descriptor, uint32_t value) {
            auto cold=compile("main/A",descriptor,label+".cold"); valid(cold,label+".cold",1,false,value);
            auto hit=compile("main/A",descriptor,label+".warm"); valid(hit,label+".warm",0,true,value);
            expect(cold.bytes==hit.bytes,label+".warm-bytecode-exact"); return cold;
        };
        run("inputs.base",0,50);
        run("inputs.descriptor",1,119);
        Fixture::state.defines={{"GLOBAL_VALUE","9"},{"UNUSED_GLOBAL","1"}};
        run("inputs.global",0,59);
        Fixture::state.defines.back().second="2";
        run("inputs.unused-global-value",0,59);
        std::reverse(Fixture::state.defines.begin(),Fixture::state.defines.end());
        run("inputs.ordered-global-list",0,59);
        Fixture::state.defines.clear();
        for (unsigned index=0; index<50; ++index) Fixture::state.defines.emplace_back("GLOBAL_UNUSED_"+std::to_string(index),std::to_string(index));
        Fixture::state.defines.emplace_back("GLOBAL_VALUE","42");
        const auto complete=run("inputs.full-global-tail",0,92);
        expect(complete.request["macros"].size()==56 && complete.request["macros"][51]["name"]=="GLOBAL_VALUE" && complete.request["macros"].back()["name"]=="FINAL_DESCRIPTOR_DEFINE", "inputs.complete-stage-globals-descriptor-macros-reach-native-compiler");
        Fixture::state.defines={{"NULL_EMPTY_CONTRACT","1"}};
        run("inputs.null-definition",8,50);
        run("inputs.empty-definition",9,50);
        Fixture::state.enablePartialPrecision=true;
        const auto partial=run("inputs.partial-precision",0,50);
        expect((partial.request["flags"].get<UINT>() & D3DCOMPILE_PARTIAL_PRECISION)!=0,"inputs.partial-precision-native-flag");
        Fixture::state.enableAvoidFlowControl=true;
        const auto avoid=run("inputs.avoid-flow",0,50);
        expect((avoid.request["flags"].get<UINT>() & D3DCOMPILE_AVOID_FLOW_CONTROL)!=0,"inputs.avoid-flow-native-flag");
        Fixture::state.developer=true;
        const auto developer=run("inputs.developer",0,50);
        expect((developer.request["flags"].get<UINT>() & D3DCOMPILE_DEBUG)!=0,"inputs.developer-native-flag");
        defaults();
        saveText(currentFixture/"Data/Shaders/main/Profiles.hlsl",sourceProfiles);
        for (const auto shaderClass : {SIE::ShaderClass::Compute,SIE::ShaderClass::Vertex,SIE::ShaderClass::Pixel}) {
            const auto label="inputs.profile-"+std::string(magic_enum::enum_name(shaderClass));
            const auto cold=compile("main/Profiles",0,label+".cold",true,shaderClass);
            const auto hit=compile("main/Profiles",0,label+".warm",true,shaderClass);
            expect(cold.calls==1 && !cold.disk && hit.calls==0 && hit.disk && cold.bytes==hit.bytes,label+".profile-safe-miss-then-hit");
            const auto reflection=reflect(cold.bytes,label);
            const UINT wanted=shaderClass==SIE::ShaderClass::Compute ? D3D11_SHVER_COMPUTE_SHADER : shaderClass==SIE::ShaderClass::Vertex ? D3D11_SHVER_VERTEX_SHADER : D3D11_SHVER_PIXEL_SHADER;
            expect(D3D11_SHVER_GET_TYPE(reflection["version"].get<UINT>())==wanted,label+".native-DXBC-profile");
        }
        // The production main signature fixes entry=main. Exercise the shared
        // entry-point contract explicitly, without claiming an engine entry override.
        saveText(currentFixture/"Data/Shaders/Entry.hlsl", "RWStructuredBuffer<uint> Output:register(u0);\n[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID){Output[id.x]=61u+id.x;}\n[numthreads(1,1,1)] void alternate(uint3 id:SV_DispatchThreadID){Output[id.x]=161u+id.x;}\n");
        for (const char* entry : {"main","alternate"}) {
            SIE::TrackingIncludeHandler include(fs::path("Data/Shaders"));
            const auto before=threadCompilerCalls;
            const auto compiled=Util::ShaderBytecodeCache::Compile("Data/Shaders/Entry.hlsl",nullptr,entry,"cs_5_0",D3DCOMPILE_ENABLE_STRICTNESS,include,true,"Data/ShaderCache/EntryContract","Data/Shaders");
            checked(compiled.result,"Shared entry contract compile failed");
            expect(threadCompilerCalls-before==1,"inputs.entry-contract.safe-miss",entry);
            const auto values=dispatch(blobBytes(compiled.bytecode.get()),std::string("entry-")+entry);
            expect(values[0]==(std::strcmp(entry,"main")==0?61u:161u),"inputs.entry-contract.WARP-entry-semantics",entry);
            SIE::TrackingIncludeHandler warmInclude(fs::path("Data/Shaders"));
            const auto warmBefore=threadCompilerCalls;
            const auto warm=Util::ShaderBytecodeCache::Compile("Data/Shaders/Entry.hlsl",nullptr,entry,"cs_5_0",D3DCOMPILE_ENABLE_STRICTNESS,warmInclude,true,"Data/ShaderCache/EntryContract","Data/Shaders");
            expect(warm.cacheHit && threadCompilerCalls==warmBefore && blobBytes(warm.bytecode.get())==blobBytes(compiled.bytecode.get()),"inputs.entry-contract.warm-zero-compile-exact-DXBC",entry);
        }
    }
    void corrupt()
    {
        fixture("corrupt");
        const auto cold=compile("main/A",0,"corrupt.seed"); valid(cold,"corrupt.seed",1,false,50);
        auto entries=files(cacheRoot());
        require(entries.size()==1,"Expected one authenticated cache entry");
        const auto entry=entries.front();
        valid(compile("main/B",0,"corrupt.independent-seed"),"corrupt.independent-seed",1,false,901);
        const auto original=readBytes(entry);
        saveBytes(output/"corrupt-fixtures"/"original.cache",original);
        for (const std::string damage : {"truncated","bad-checksum","bare-DXBC"}) {
            auto bytes=original;
            if (damage=="truncated") bytes.resize(13);
            else if (damage=="bad-checksum") bytes[bytes.size()/2]^=0x40;
            else bytes=cold.bytes;
            saveBytes(entry,bytes);
            saveBytes(output/"corrupt-fixtures"/(damage+".cache"),bytes);
            valid(compile("main/A",0,"corrupt."+damage),"corrupt."+damage,1,false,50);
            valid(compile("main/B",0,"corrupt."+damage+".independent"),"corrupt."+damage+".independent",0,true,901);
        }
        fixture("legacy-raw");
        const auto wrong=compile("main/B",0,"legacy.wrong-bytecode",false);
        valid(wrong,"legacy.wrong-bytecode",1,false,901);
        const fs::path raw=SIE::SShaderCache::GetDiskPath("main/A",0,SIE::ShaderClass::Compute);
        saveBytes(raw,wrong.bytes);
        fs::last_write_time(raw,fs::last_write_time("Data/Shaders/main/A.hlsl")+std::chrono::hours(1));
        const auto result=compile("main/A",0,"legacy.untrusted-raw");
        valid(result,"legacy.untrusted-raw",1,false,50);
        expect(result.bytes!=wrong.bytes,"legacy.never-publishes-unverified-old-raw-DXBC");
    }
    void failureAndDisabled()
    {
        fixture("missing-include");
        const auto initial=compile("main/A",0,"failure.seed"); valid(initial,"failure.seed",1,false,50);
        const auto inventory=fingerprint(cacheRoot());
        const auto missing=fs::absolute("Data/Shaders/shared/common.hlsli");
        const auto backup=currentFixture/"common.pre-missing.hlsli";
        fs::rename(missing,backup);
        const auto broken=compile("main/A",0,"failure.missing");
        expect(broken.calls==1 && broken.bytes.empty() && broken.status==SIE::ShaderCompilationTask::Failed && !broken.disk,"failure.missing-include-never-publishes-old-blob");
        expect(broken.failed==1 && broken.completed==0 && broken.diskHits==0,"failure.production-Complete-failure-accounting");
        expect(fingerprint(cacheRoot())==inventory,"failure.no-failed-or-old-bytecode-publication");
        const auto dependents=tracker.GetDependents(missing.string());
        expect(std::find(dependents.begin(),dependents.end(),Util::FixFilePath("Data/Shaders/main/A.hlsl"))!=dependents.end(),"failure.failed-include-still-watcher-trackable");
        fs::rename(backup,missing);
        mutate("Data/Shaders/shared/common.hlsli","VALUE 40","VALUE 42");
        // Retain the failed map entry to prove production ClaimCompilation retries it.
        const auto retry=compile("main/A",0,"failure.recovered",true,SIE::ShaderClass::Compute,false);
        valid(retry,"failure.recovered",1,false,52);
        valid(compile("main/A",0,"failure.recovered-warm"),"failure.recovered-warm",0,true,52);
        fixture("disabled");
        const auto enabled=compile("main/A",0,"disabled.enabled-seed"); valid(enabled,"disabled.enabled-seed",1,false,50);
        const auto before=fingerprint(currentFixture/"Data/ShaderCache");
        {
            std::lock_guard lock(watchMutex);
            watchPrefix=fs::absolute("Data/ShaderCache").native();
            watchedOpens=0;
        }
        const auto first=compile("main/A",0,"disabled.first",false);
        valid(first,"disabled.first",1,false,50);
        const auto second=compile("main/A",0,"disabled.second",false);
        valid(second,"disabled.second",1,false,50);
        SIE::ShaderCache::Instance().diskEnabled=false;
        SIE::ShaderCache::Instance().ValidateDiskCache();
        SIE::ShaderCache::Instance().WriteDiskCacheInfo();
        std::uint64_t count{};
        {
            std::lock_guard lock(watchMutex);
            count=watchedOpens;
            watchPrefix.clear();
        }
        expect(count==0 && fingerprint(currentFixture/"Data/ShaderCache")==before,"disabled.no-cache-file-opens-or-modifications");
        expect((first.request["flags"].get<UINT>() & D3DCOMPILE_SKIP_VALIDATION)==0,"disabled.native-flags-preserve-validation-policy");
        expect(fingerprint(currentFixture/"Data/ShaderCache")==before,"disabled.full-Validate-and-Write-do-not-touch-cache");
        fixture("disabled-no-directory");
        valid(compile("main/A",0,"disabled.no-directory",false),"disabled.no-directory",1,false,50);
        expect(!fs::exists("Data/ShaderCache"),"disabled.never-creates-cache-directory");
    }
    void cross(const std::string& change)
    {
        fixture("cross",change=="cold");
        if (change!="cold") {
            if (change=="feature") Fixture::feature.version="1-21-2";
            else if (change=="plugin") Plugin::VERSION.value="plugin-metadata-only-change";
            else if (change=="missing") fs::rename("Data/ShaderCache/Info.ini",currentFixture/"cross-before-missing.ini");
            else if (change=="corrupt") saveText(currentFixture/"Data/ShaderCache/Info.ini","not a valid metadata file\n[Cache\n");
            const auto before=fingerprint(cacheRoot());
            SIE::ShaderCache::Instance().ValidateDiskCache();
            expect(!before.empty() && before==fingerprint(cacheRoot()),"cross."+change+".ValidateDiskCache-preserves-entries");
        }
        for (uint32_t descriptor=0; descriptor<2; ++descriptor) {
            const auto label="cross."+change+"."+std::to_string(descriptor);
            const auto result=compile("main/A",descriptor,label);
            valid(result,label,change=="cold"?1u:0u,change!="cold",descriptor==0?50u:119u);
            dependencies(label,descriptor==1);
            const auto reference=output/"cross-reference"/(std::to_string(descriptor)+".dxbc");
            if (change=="cold") saveBytes(reference,result.bytes);
            else expect(readBytes(reference)==result.bytes,label+".cross-process-DXBC-identical");
        }
        SIE::ShaderCache::Instance().WriteDiskCacheInfo();
    }
    void interruption(const std::string& step)
    {
        fixture("interruption",step=="partial");
        if (step=="partial") {
            valid(compile("main/A",0,"interrupt.partial"),"interrupt.partial",1,false,50);
            expect(!fs::exists("Data/ShaderCache/Info.ini") && files(cacheRoot()).size()==1,"interrupt.entry-durable-before-Info-write");
            return; // deliberate process boundary, not an invented in-memory resume.
        }
        const auto before=fingerprint(cacheRoot());
        SIE::ShaderCache::Instance().ValidateDiskCache();
        expect(before==fingerprint(cacheRoot()) && !before.empty(),"interrupt.no-Info-validation-preserves-partial-progress");
        valid(compile("main/A",0,"interrupt.existing"),"interrupt.existing",0,true,50);
        valid(compile("main/A",1,"interrupt.missing"),"interrupt.missing",step=="resume"?1u:0u,step!="resume",119);
        expect(files(cacheRoot()).size()==2,"interrupt.exactly-two-durable-entries");
        SIE::ShaderCache::Instance().WriteDiskCacheInfo();
    }
    void concurrent()
    {
        fixture("threads");
        constexpr size_t count=6;
        std::array<Bytes,count> results;
        std::array<std::string,count> errors;
        std::barrier gate(static_cast<std::ptrdiff_t>(count));
        std::vector<std::thread> workers;
        const auto before=compilerCalls.load();
        compilerEntered=false; releaseCompiler=false; blockAtCompiler=true;
        for (size_t index=0;index<count;++index) workers.emplace_back([&,index] {
            gate.arrive_and_wait();
            try { const auto object=shader("main/A"); results[index]=blobBytes(SIE::SShaderCache::CompileShader(SIE::ShaderClass::Compute,object,0,true,&tracker)); }
            catch(const std::exception& error) { errors[index]=error.what(); }
        });
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
        while (!compilerEntered && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // The real shared compiler leases the top-level file during D3DCompile.
        HANDLE write=CreateFileW(L"Data/Shaders/main/A.hlsl",GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        const DWORD writeError=GetLastError();
        if (write!=INVALID_HANDLE_VALUE) CloseHandle(write);
        const bool entered=compilerEntered.load();
        releaseCompiler=true;
        for (auto& worker:workers) worker.join();
        expect(entered,"threads.native-compiler-gate-observed");
        expect(write==INVALID_HANDLE_VALUE && writeError==ERROR_SHARING_VIOLATION,"threads.production-input-lease-prevents-mid-compile-write");
        expect(compilerCalls.load()-before==1,"threads.Pending-claim-permits-only-one-native-compile");
        expect(SIE::ShaderCache::Instance().compilationSet.cacheHitTasks==count-1,"threads.production-memory-hit-counter-for-waiters");
        for (size_t index=0;index<count;++index) expect(errors[index].empty() && !results[index].empty() && results[index]==results[0],"threads.same-valid-DXBC-"+std::to_string(index),errors[index]);
        expect(files(cacheRoot()).size()==1,"threads.single-atomic-entry");
        expect(dispatch(results[0],"threads.result")[0]==50,"threads.WARP-correct-result");
        valid(compile("main/A",0,"threads.disk-warm"),"threads.disk-warm",0,true,50);
    }
    void process(const std::string& step)
    {
        fixture("process",step=="prepare");
        if (step=="prepare") return;
        if (step.starts_with("worker-")) {
            saveText(output/(mode+".ready"),"ready");
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
            while (!fs::exists(output/"process-start.gate")) {
                require(std::chrono::steady_clock::now()<deadline,"Process gate timed out");
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const auto result=compile("main/A",0,step);
            expect(result.calls<=1 && !result.bytes.empty(),"process.worker-at-most-one-native-call");
            expect(dispatch(result.bytes,step)[0]==50,"process.worker-WARP-correct");
        } else {
            valid(compile("main/A",0,"process.warm"),"process.warm",0,true,50);
            const auto entries=files(cacheRoot());
            expect(entries.size()==1 && entries[0].extension()==".cache","process.race-publishes-one-valid-entry-no-temp-files");
            dependencies("process.warm",false);
        }
    }
    void real(const std::string& phase)
    {
        fixture("real-lighting",phase=="prepare");
        if (phase=="prepare") return; // Runner copies the complete hashed AIO tree here.
        Fixture::realLighting=true;
        Fixture::state.defines={{"WINPC","1"},{"DX11","1"}};
        const auto before=fingerprint(cacheRoot());
        if (phase=="version") {
            Fixture::feature.version="1-21-2";
            SIE::ShaderCache::Instance().ValidateDiskCache();
            expect(!before.empty() && before==fingerprint(cacheRoot()),"real-lighting.feature-only-bump-preserves-real-entries");
        }
        const auto callsBefore=compilerCalls.load();
        for (const auto shaderClass : {SIE::ShaderClass::Vertex,SIE::ShaderClass::Pixel}) {
            const auto name=std::string(magic_enum::enum_name(shaderClass));
            const auto label="real-lighting."+phase+"."+name;
            const auto result=compile("Lighting",0,label,true,shaderClass);
            expect(!result.bytes.empty() && result.calls==(phase=="version"?0u:1u) && result.disk==(phase=="version"),label+".actual-native-compile-count-and-admission");
            expect(result.completed==1 && result.failed==0 && result.diskHits==(phase=="version"?1u:0u),label+".production-accounting");
            const auto reflected=reflect(result.bytes,label);
            const UINT expectedProfile=shaderClass==SIE::ShaderClass::Vertex?D3D11_SHVER_VERTEX_SHADER:D3D11_SHVER_PIXEL_SHADER;
            expect(D3D11_SHVER_GET_TYPE(reflected["version"].get<UINT>())==expectedProfile,label+".actual-DXBC-profile");
            if (shaderClass==SIE::ShaderClass::Vertex) {
                winrt::com_ptr<ID3D11VertexShader> object;
                checked(device->CreateVertexShader(result.bytes.data(),result.bytes.size(),nullptr,object.put()),"Real Lighting VS rejected by D3D11");
            } else {
                winrt::com_ptr<ID3D11PixelShader> object;
                checked(device->CreatePixelShader(result.bytes.data(),result.bytes.size(),nullptr,object.put()),"Real Lighting PS rejected by D3D11");
            }
            expect(true,label+".actual-D3D11-shader-creation");
            const auto reference=output/"real-lighting-reference"/(name+".dxbc");
            if (phase=="legacy") saveBytes(reference,result.bytes);
            else {
                const auto old=readBytes(reference);
                winrt::com_ptr<ID3DBlob> strippedOld,strippedNew;
                constexpr UINT stripFlags=D3DCOMPILER_STRIP_DEBUG_INFO|D3DCOMPILER_STRIP_TEST_BLOBS|D3DCOMPILER_STRIP_PRIVATE_DATA;
                checked(D3DStripShader(old.data(),old.size(),stripFlags,strippedOld.put()),"Real Lighting legacy strip failed");
                checked(D3DStripShader(result.bytes.data(),result.bytes.size(),stripFlags,strippedNew.put()),"Real Lighting new strip failed");
                saveBytes(output/"bytecode"/(mode+"."+name+".legacy-stripped.dxbc"),blobBytes(strippedOld.get()));
                saveBytes(output/"bytecode"/(mode+"."+name+".current-stripped.dxbc"),blobBytes(strippedNew.get()));
                expect(blobBytes(strippedOld.get())==blobBytes(strippedNew.get()),label+".legacy-stripped-DXBC-identical");
                expect(reflect(old,label+".legacy")==reflected,label+".legacy-reflection-identical");
                const auto warm=compile("Lighting",0,label+".warm",true,shaderClass);
                expect(warm.calls==0 && warm.disk && warm.bytes==result.bytes,label+".warm-zero-compiler-exact-DXBC");
                const auto dependents=tracker.GetDependents(fs::weakly_canonical("Data/Shaders/Common/SharedData.hlsli").string());
                expect(std::find(dependents.begin(),dependents.end(),Util::FixFilePath("Data/Shaders/Lighting.hlsl"))!=dependents.end(),label+".warm-real-include-watcher-restored");
            }
        }
        if (phase=="version") expect(compilerCalls.load()==callsBefore,"real-lighting.feature-only-bump-zero-real-compiler-exports");
        SIE::ShaderCache::Instance().WriteDiskCacheInfo();
        observations.push_back({{"boundary","real Lighting.hlsl bytes and includes are current AIO copies; global WINPC/DX11 and empty basic descriptor/feature define registry are explicit fixtures; no RE relocation, game draw, real material or scene execution"}});
    }
    void compatibility(const std::string& phase)
    {
        fixture("compatibility",phase=="prepare");
        if (phase=="prepare") {
            for (const auto* name : {"Compute-release","Vertex-release","Pixel-release","Compute-developer","Vertex-developer","Pixel-developer"}) saveText(currentFixture/(std::string("Data/Shaders/main/")+name+".hlsl"),sourceProfiles);
            return;
        }
        for (const bool developer : {false,true}) {
            Fixture::state.developer=developer;
            for (const auto shaderClass : {SIE::ShaderClass::Compute,SIE::ShaderClass::Vertex,SIE::ShaderClass::Pixel}) {
                const auto name=std::string(magic_enum::enum_name(shaderClass))+(developer?"-developer":"-release");
                const auto result=compile("main/"+name,0,"compatibility."+name,true,shaderClass);
                expect(result.calls==1 && !result.bytes.empty(),"compatibility."+name+".fresh-native-compilation");
                const auto reflection=reflect(result.bytes,name);
                const auto reference=output/"legacy-reference"/(name+".dxbc");
                if (phase=="legacy") saveBytes(reference,result.bytes);
                else {
                    const auto old=readBytes(reference);
                    const auto oldReflection=reflect(old,name+".legacy");
                    expect(reflection==oldReflection,"compatibility."+name+".legacy-reflection-identical");
                    if (!developer) expect(old==result.bytes,"compatibility."+name+".legacy-DXBC-identical");
                    else {
                        winrt::com_ptr<ID3DBlob> strippedOld,strippedNew;
                        checked(D3DStripShader(old.data(),old.size(),D3DCOMPILER_STRIP_DEBUG_INFO,strippedOld.put()),"Legacy debug strip failed");
                        checked(D3DStripShader(result.bytes.data(),result.bytes.size(),D3DCOMPILER_STRIP_DEBUG_INFO,strippedNew.put()),"New debug strip failed");
                        expect(blobBytes(strippedOld.get())==blobBytes(strippedNew.get()),"compatibility."+name+".legacy-nondebug-DXBC-identical");
                        observations.push_back({{"name","compatibility."+name+".raw-debug-equality"},{"equal",old==result.bytes}});
                    }
                    if (shaderClass==SIE::ShaderClass::Compute) expect(dispatch(old,name+".legacy")==dispatch(result.bytes,name+".new"),"compatibility."+name+".legacy-WARP-identical");
                    const auto hit=compile("main/"+name,0,"compatibility."+name+".warm",true,shaderClass);
                    expect(hit.calls==0 && hit.disk && hit.bytes==result.bytes,"compatibility."+name+".warm-DXBC-exact");
                }
            }
        }
    }
    int finish()
    {
        unsigned warnings{},errors{};
        if (infoQueue) {
            Json messages=Json::array();
            for (UINT64 index=0;index<infoQueue->GetNumStoredMessages();++index) {
                SIZE_T size{};
                checked(infoQueue->GetMessage(index,nullptr,&size),"Debug message size failed");
                std::vector<std::uint8_t> storage(size);
                auto* message=reinterpret_cast<D3D11_MESSAGE*>(storage.data());
                checked(infoQueue->GetMessage(index,message,&size),"Debug message failed");
                if (message->Severity==D3D11_MESSAGE_SEVERITY_WARNING) ++warnings;
                if (message->Severity<=D3D11_MESSAGE_SEVERITY_ERROR) ++errors;
                messages.push_back({{"severity",message->Severity},{"id",message->ID},{"description",message->pDescription}});
            }
            saveText(output/(mode+".d3d11-messages.json"),messages.dump(2));
            expect(warnings==0 && errors==0,"host.zero-D3D11-debug-warnings-and-errors");
        }
        saveText(output/(mode+".assertions.json"),assertions.dump(2));
        saveText(output/(mode+".observations.json"),observations.dump(2));
        saveText(output/(mode+".mutations.json"),mutations.dump(2));
        saveText(output/(mode+".boundary-requests.json"),boundaryRequests.dump(2));
        saveText(output/(mode+".production-logs.json"),Json(Fixture::logs).dump(2));
        saveText(output/(mode+".summary.json"),Json({{"mode",mode},{"assertions",assertions.size()},{"failures",failures},{"compilerCalls",compilerCalls.load()},
            {"D3DCompileFromFileExportCalls",fileApiCalls.load()},{"D3DCompileExportCalls",memoryApiCalls.load()},{"ACP",GetACP()},{"debugLayer",debugLayer},{"D3D11Warnings",warnings},{"D3D11Errors",errors},
            {"scope","Exact production main CompileShader/TrackingIncludeHandler/ValidateDiskCache/WriteDiskCacheInfo/ClaimCompilation/AddCompletedShader/CompilationSet::Complete; real compiler DLL exports, DXBC reflection and WARP; fixture engine registry/descriptor defines/enqueue/lifetime; no game lifecycle"}}).dump(2));
        std::cout << "ASSERTIONS=" << assertions.size() << " FAILURES=" << failures << " COMPILER_CALLS=" << compilerCalls.load() << '\n';
        reset();
        return failures?2:0;
    }
};
int main(int argc,char** argv)
{
    if (argc!=3) { std::cerr << "usage: main_shader_cache_probe <new-run-root> <mode>\n"; return 64; }
    try {
        const auto output=fs::absolute(argv[1]);
        const std::string mode=argv[2];
        Harness host(output,mode);
        BoundaryObserver observer;
        host.group(mode,[&] {
            if (mode=="warm") host.warm();
            else if (mode=="version") host.version();
            else if (mode=="dependency") host.dependency();
            else if (mode=="inputs") host.inputs();
            else if (mode=="variant-union") host.variantUnion();
            else if (mode.starts_with("encoding-")) host.encoding(mode.substr(9));
            else if (mode=="corrupt") host.corrupt();
            else if (mode=="failure-disabled") host.failureAndDisabled();
            else if (mode=="threads") host.concurrent();
            else if (mode.starts_with("cross-")) host.cross(mode.substr(6));
            else if (mode.starts_with("interrupt-")) host.interruption(mode.substr(10));
            else if (mode.starts_with("process-")) host.process(mode.substr(8));
            else if (mode.starts_with("compatibility-")) host.compatibility(mode.substr(14));
            else if (mode.starts_with("real-")) host.real(mode.substr(5));
            else throw std::runtime_error("Unknown mode "+mode);
        });
        return host.finish();
    } catch (const std::exception& error) { std::cerr << "FATAL " << error.what() << '\n'; return 3; }
}
