// Standalone regression: calls the production cache, detours the REAL compiler
// boundary (not its name/address), and executes returned DXBC on D3D11 WARP.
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
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <format>
#include <functional>
#include <memory>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../CommunityShaders/src/Utils/ShaderBytecodeCache.h"

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Bytes = std::vector<std::uint8_t>;
using Compilation = Util::ShaderBytecodeCache::Compilation;
static constexpr UINT DefaultFlags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
static auto compilerExport()
{
    const HMODULE module = GetModuleHandleW(L"d3dcompiler_47.dll");
    if (!module) throw std::runtime_error("linked D3DCompiler_47 DLL is not loaded");
    const auto address = GetProcAddress(module, "D3DCompileFromFile");
    if (!address) throw std::runtime_error("real compiler export is missing");
    return reinterpret_cast<decltype(&D3DCompileFromFile)>(address);
}
static auto actualCompile = compilerExport();
static auto actualMemoryCompile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(GetModuleHandleW(L"d3dcompiler_47.dll"), "D3DCompile"));
static auto actualCreateFile = reinterpret_cast<decltype(&CreateFileW)>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateFileW"));
static std::mutex watchedFileMutex;
static std::wstring watchedCachePrefix;
static std::uint64_t watchedCacheOpens = 0;
static thread_local unsigned compilerDepth = 0;
static thread_local Bytes lastNativeBytecode;
static thread_local std::string lastNativeApi;
static std::atomic_uint64_t compilerCalls{ 0 };
static thread_local std::uint64_t threadCompilerCalls = 0;
static std::mutex actionMutex;
static std::function<void()> nextCompilerAction;
static std::mutex boundaryRequestsMutex;
static Json boundaryRequests = Json::array();

static void require(bool good, const std::string& message)
{
    if (!good) throw std::runtime_error(message);
}
static void check(HRESULT result, const char* message)
{
    if (FAILED(result)) throw std::runtime_error(std::string(message) + " HRESULT=" + std::to_string(static_cast<unsigned>(result)));
}
static Bytes readBytes(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    require(file.good(), "read failed: " + path.string());
    return Bytes(std::istreambuf_iterator<char>(file), {});
}
static void saveBytes(const fs::path& path, const Bytes& bytes)
{
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(file.good(), "write failed: " + path.string());
}
static void saveText(const fs::path& path, const std::string& text)
{
    saveBytes(path, Bytes(text.begin(), text.end()));
}
static std::string sha256(const Bytes& bytes)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    require(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0, "SHA256 provider failed");
    std::array<UCHAR, 32> digest{};
    const NTSTATUS status = BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    require(status >= 0, "SHA256 failed");
    std::ostringstream text;
    for (auto value : digest) text << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(value);
    return text.str();
}
static Bytes blobBytes(const winrt::com_ptr<ID3DBlob>& blob)
{
    if (!blob) return {};
    auto data = static_cast<const std::uint8_t*>(blob->GetBufferPointer());
    return Bytes(data, data + blob->GetBufferSize());
}
// This is the EXISTING downstream D3D.cpp bytecodeIdentity contract, not cache key logic.
static std::uint64_t bytecodeIdentity(const Bytes& bytes)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto value : bytes) { hash ^= value; hash *= 1099511628211ull; }
    return hash;
}
static Json reflectShader(const Bytes& bytes)
{
    winrt::com_ptr<ID3D11ShaderReflection> reflection;
    check(D3DReflect(bytes.data(), bytes.size(), __uuidof(ID3D11ShaderReflection), reflection.put_void()), "shader reflection failed");
    D3D11_SHADER_DESC descriptor{};
    check(reflection->GetDesc(&descriptor), "shader reflection descriptor failed");
    UINT x = 0, y = 0, z = 0;
    reflection->GetThreadGroupSize(&x, &y, &z);
    Json resources = Json::array();
    for (UINT index = 0; index < descriptor.BoundResources; ++index) {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        check(reflection->GetResourceBindingDesc(index, &binding), "binding reflection failed");
        resources.push_back({ {"name", binding.Name}, {"type", binding.Type}, {"slot", binding.BindPoint}, {"count", binding.BindCount},
            {"flags", binding.uFlags}, {"returnType", binding.ReturnType}, {"dimension", binding.Dimension}, {"samples", binding.NumSamples} });
    }
    Json constantBuffers = Json::array();
    for (UINT index = 0; index < descriptor.ConstantBuffers; ++index) {
        auto* buffer = reflection->GetConstantBufferByIndex(index);
        D3D11_SHADER_BUFFER_DESC cb{};
        check(buffer->GetDesc(&cb), "constant buffer reflection failed");
        Json variables = Json::array();
        for (UINT variableIndex = 0; variableIndex < cb.Variables; ++variableIndex) {
            D3D11_SHADER_VARIABLE_DESC variable{};
            check(buffer->GetVariableByIndex(variableIndex)->GetDesc(&variable), "variable reflection failed");
            variables.push_back({ {"name", variable.Name}, {"offset", variable.StartOffset}, {"size", variable.Size}, {"flags", variable.uFlags} });
        }
        constantBuffers.push_back({ {"name", cb.Name}, {"type", cb.Type}, {"size", cb.Size}, {"variables", variables} });
    }
    return { {"version", descriptor.Version}, {"flags", descriptor.Flags}, {"instructions", descriptor.InstructionCount},
        {"inputs", descriptor.InputParameters}, {"outputs", descriptor.OutputParameters},
        {"threadGroup", {x, y, z}}, {"resources", resources}, {"constantBuffers", constantBuffers} };
}
static std::vector<fs::path> cacheFiles(const fs::path& path)
{
    std::vector<fs::path> result;
    if (fs::is_directory(path)) {
        for (const auto& file : fs::recursive_directory_iterator(path)) {
            if (file.is_regular_file()) result.push_back(file.path());
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}
static Json fingerprint(const fs::path& path)
{
    Json result = Json::array();
    for (const auto& file : cacheFiles(path)) {
        const auto bytes = readBytes(file);
        result.push_back({ {"path", fs::relative(file, path).generic_string()}, {"bytes", bytes.size()}, {"sha256", sha256(bytes)} });
    }
    return result;
}
static fs::path addressModulePath(const void* address)
{
    HMODULE module = nullptr;
    require(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(address), &module) != FALSE, "compiler address module lookup failed");
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    require(length > 0 && length < path.size(), "compiler module path failed");
    return fs::path(std::wstring(path.data(), length));
}
static fs::path compilerModulePath()
{
    return addressModulePath(reinterpret_cast<const void*>(compilerExport()));
}
static HANDLE WINAPI countCreateFile(LPCWSTR path, DWORD access, DWORD sharing, LPSECURITY_ATTRIBUTES security,
    DWORD creation, DWORD attributes, HANDLE templateFile)
{
    {
        std::lock_guard lock(watchedFileMutex);
        if (path && !watchedCachePrefix.empty() && _wcsnicmp(path, watchedCachePrefix.c_str(), watchedCachePrefix.size()) == 0) {
            const wchar_t next = path[watchedCachePrefix.size()];
            if (next == L'\\' || next == L'/' || next == L'\0') ++watchedCacheOpens;
        }
    }
    return actualCreateFile(path, access, sharing, security, creation, attributes, templateFile);
}
struct CacheOpenWatch
{
    explicit CacheOpenWatch(const fs::path& cache)
    {
        std::lock_guard lock(watchedFileMutex);
        watchedCachePrefix = fs::absolute(cache).native();
        watchedCacheOpens = 0;
    }
    std::uint64_t count() const { std::lock_guard lock(watchedFileMutex); return watchedCacheOpens; }
    ~CacheOpenWatch() { std::lock_guard lock(watchedFileMutex); watchedCachePrefix.clear(); }
};
struct CompilerDepth
{
    bool outermost = compilerDepth++ == 0;
    ~CompilerDepth() { --compilerDepth; }
};
static void observeCompilerRequest(const std::string& source, const D3D_SHADER_MACRO* macros,
    LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, const char* api)
{
    ++compilerCalls;
    ++threadCompilerCalls;
    lastNativeApi = api;
    lastNativeBytecode.clear();
    Json definitions = Json::array();
    if (macros) {
        for (std::size_t index = 0; macros[index].Name; ++index) {
            definitions.push_back({ {"name", macros[index].Name}, {"value", macros[index].Definition ? Json(macros[index].Definition) : Json(nullptr)} });
        }
    }
    {
        std::lock_guard lock(boundaryRequestsMutex);
        boundaryRequests.push_back({ {"source", source}, {"entry", entry ? entry : ""}, {"api", api},
            {"target", target ? target : ""}, {"flags1", flags1}, {"flags2", flags2}, {"macros", definitions} });
    }
    std::function<void()> action;
    {
        std::lock_guard lock(actionMutex);
        action = std::exchange(nextCompilerAction, {});
    }
    if (action) action();
}
static void captureNativeBytecode(ID3DBlob** bytecode)
{
    if (bytecode && *bytecode) {
        const auto* begin = static_cast<const std::uint8_t*>((*bytecode)->GetBufferPointer());
        lastNativeBytecode.assign(begin, begin + (*bytecode)->GetBufferSize());
    }
}
static HRESULT WINAPI countCompile(LPCWSTR file, const D3D_SHADER_MACRO* macros, ID3DInclude* include,
    LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ID3DBlob** bytecode, ID3DBlob** diagnostics)
{
    CompilerDepth depth;
    if (depth.outermost) observeCompilerRequest(winrt::to_string(file), macros, entry, target, flags1, flags2, "D3DCompileFromFile");
    const auto result = actualCompile(file, macros, include, entry, target, flags1, flags2, bytecode, diagnostics);
    if (depth.outermost) captureNativeBytecode(bytecode);
    return result;
}
static HRESULT WINAPI countMemoryCompile(LPCVOID source, SIZE_T size, LPCSTR sourceName, const D3D_SHADER_MACRO* macros,
    ID3DInclude* include, LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ID3DBlob** bytecode, ID3DBlob** diagnostics)
{
    CompilerDepth depth;
    if (depth.outermost) observeCompilerRequest(sourceName ? sourceName : "", macros, entry, target, flags1, flags2, "D3DCompile");
    const auto result = actualMemoryCompile(source, size, sourceName, macros, include, entry, target, flags1, flags2, bytecode, diagnostics);
    if (depth.outermost) captureNativeBytecode(bytecode);
    return result;
}
struct CompilerBoundaryObserver
{
    fs::path before;
    CompilerBoundaryObserver() : before(compilerModulePath())
    {
        require(DetourTransactionBegin() == NO_ERROR, "Detours begin failed");
        require(DetourUpdateThread(GetCurrentThread()) == NO_ERROR, "Detours thread failed");
        require(actualMemoryCompile != nullptr, "real D3DCompile export missing");
        require(DetourAttach(reinterpret_cast<PVOID*>(&actualCompile), reinterpret_cast<PVOID>(&countCompile)) == NO_ERROR, "Detours attach failed");
        require(DetourAttach(reinterpret_cast<PVOID*>(&actualMemoryCompile), reinterpret_cast<PVOID>(&countMemoryCompile)) == NO_ERROR, "Detours memory attach failed");
        require(actualCreateFile != nullptr && DetourAttach(reinterpret_cast<PVOID*>(&actualCreateFile), reinterpret_cast<PVOID>(&countCreateFile)) == NO_ERROR, "Detours file-open attach failed");
        require(DetourTransactionCommit() == NO_ERROR, "Detours commit failed");
        require(before == compilerModulePath(), "observer changed compiler module identity");
    }
    ~CompilerBoundaryObserver()
    {
        if (DetourTransactionBegin() == NO_ERROR) {
            DetourUpdateThread(GetCurrentThread());
            DetourDetach(reinterpret_cast<PVOID*>(&actualCompile), reinterpret_cast<PVOID>(&countCompile));
            DetourDetach(reinterpret_cast<PVOID*>(&actualMemoryCompile), reinterpret_cast<PVOID>(&countMemoryCompile));
            DetourDetach(reinterpret_cast<PVOID*>(&actualCreateFile), reinterpret_cast<PVOID>(&countCreateFile));
            DetourTransactionCommit();
        }
    }
};

// Exactly the existing CustomInclude path contract: root / requested name;
// IncludeType and pParentData deliberately do NOT select a parent directory.
struct RootInclude : ID3DInclude
{
    fs::path root;
    std::function<void(const fs::path&)> afterRead;
    std::vector<std::string> opened;
    explicit RootInclude(fs::path value) : root(std::move(value)) {}
    HRESULT Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* size) override
    {
        *data = nullptr;
        *size = 0;
        try {
            const fs::path path = root / fs::path(name);
            const Bytes bytes = readBytes(path);
            auto allocation = std::make_unique<char[]>(bytes.size());
            if (!bytes.empty()) std::memcpy(allocation.get(), bytes.data(), bytes.size());
            opened.push_back(path.generic_string());
            if (afterRead) afterRead(path);
            *size = static_cast<UINT>(bytes.size());
            *data = allocation.release();
            return S_OK;
        } catch (...) {
            return E_FAIL;
        }
    }
    HRESULT Close(LPCVOID data) override
    {
        delete[] static_cast<const char*>(data);
        return S_OK;
    }
};
// Named, deliberately small engine fixtures. The included CustomInclude and
// CompileShader bodies below are byte-for-byte extracted from current D3D.cpp.
namespace ShaderBytecodeCacheWiringFixture
{
    struct State
    {
        bool developer = false;
        std::atomic_bool enablePartialPrecision{ false };
        std::atomic_bool enableAvoidFlowControl{ false };
        std::vector<std::pair<std::string, std::string>> defines;
        bool IsDeveloperMode() const { return developer; }
        const auto* GetDefines() const { return &defines; }
    };
    struct ShaderCache
    {
        bool enabled = true;
        bool IsDiskCache() const { return enabled; }
    };
    inline State state;
    inline ShaderCache shaderCache;
    inline std::vector<std::string> logs;
    template<class... Arguments> void Log(std::format_string<Arguments...> format, Arguments&&... arguments)
    {
        logs.push_back(std::format(format, std::forward<Arguments>(arguments)...));
    }
}
namespace globals
{
    inline auto* state = &ShaderBytecodeCacheWiringFixture::state;
    inline auto* shaderCache = &ShaderBytecodeCacheWiringFixture::shaderCache;
    namespace d3d { inline ID3D11Device* device = nullptr; }
}
namespace logger
{
    template<class... Arguments> void error(std::format_string<Arguments...> format, Arguments&&... arguments) { ShaderBytecodeCacheWiringFixture::Log(format, std::forward<Arguments>(arguments)...); }
    template<class... Arguments> void warn(std::format_string<Arguments...> format, Arguments&&... arguments) { ShaderBytecodeCacheWiringFixture::Log(format, std::forward<Arguments>(arguments)...); }
    template<class... Arguments> void info(std::format_string<Arguments...> format, Arguments&&... arguments) { ShaderBytecodeCacheWiringFixture::Log(format, std::forward<Arguments>(arguments)...); }
    template<class... Arguments> void debug(std::format_string<Arguments...> format, Arguments&&... arguments) { ShaderBytecodeCacheWiringFixture::Log(format, std::forward<Arguments>(arguments)...); }
}
namespace DX { inline void ThrowIfFailed(HRESULT value) { check(value, "production shader creation failed"); } }
namespace Util
{
    inline std::string WStringToString(const wchar_t* value) { return fs::path(value).string(); }
    inline std::string DefinesToString(const std::vector<D3D_SHADER_MACRO>& definitions) { return "fixture-definition-count=" + std::to_string(definitions.size()); }
#include "shader_bytecode_cache_production_wiring.inc"
}

struct Request
{
    fs::path source;
    fs::path includeRoot;
    fs::path cache;
    std::vector<D3D_SHADER_MACRO> macros{ { nullptr, nullptr } };
    const char* entry = "main";
    const char* profile = "cs_5_0";
    UINT flags = DefaultFlags;
    bool enabled = true;
};
struct Observed
{
    Compilation compilation;
    std::uint64_t calls = 0;
    Bytes bytes;
};
static const std::string ShaderSource = R"hlsl(#include "tree/branch.hlsli"
#ifndef SCALE
#define SCALE 1
#endif
#ifndef ACTIVE_OPTION
#define ACTIVE_OPTION 0
#endif
#if ACTIVE_OPTION
#include "optional.hlsli"
#else
#define OPTIONAL_VALUE 0
#endif
RWStructuredBuffer<uint> Output : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    Output[tid.x] = (ROOT_VALUE + BRANCH_VALUE + OPTIONAL_VALUE) * SCALE + 3u + tid.x;
}
[numthreads(1, 1, 1)]
void alternate(uint3 tid : SV_DispatchThreadID)
{
    Output[tid.x] = (ROOT_VALUE + BRANCH_VALUE + OPTIONAL_VALUE) * SCALE + 103u + tid.x;
}
)hlsl";

struct Harness
{
    fs::path directory;
    std::string mode;
    Json assertions = Json::array();
    Json observations = Json::array();
    Json mutations = Json::array();
    unsigned failures = 0;
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::com_ptr<ID3D11InfoQueue> infoQueue;
    bool debugLayer = false;
    unsigned debugWarnings = 0;
    unsigned debugErrors = 0;

    Harness(fs::path output, std::string value) : directory(std::move(output)), mode(std::move(value))
    {
        require(fs::is_directory(directory), "runner must create a new evidence directory first");
        const auto module = compilerModulePath();
        saveText(directory / (mode + ".compiler-module-path.txt"), module.string());
        const auto compilerHash = sha256(readBytes(module));
        saveText(directory / (mode + ".compiler-module-sha256.txt"), compilerHash);
        saveText(directory / (mode + ".import-address-module.txt"), addressModulePath(reinterpret_cast<const void*>(&D3DCompileFromFile)).string());
        const auto productionIdentity = Util::ShaderBytecodeCache::Detail::CompilerIdentity();
        saveText(directory / (mode + ".production-compiler-identity.txt"), productionIdentity);
        expect(productionIdentity == fs::weakly_canonical(module).generic_string() + ":" + compilerHash,
            mode + ".production-identity-is-real-compiler-DLL");
        std::cout << "MODE=" << mode << " COMPILER=" << module.string() << " PID=" << GetCurrentProcessId() << '\n';
        HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
            nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put());
        if (SUCCEEDED(result)) {
            debugLayer = true;
            infoQueue = device.try_as<ID3D11InfoQueue>();
        } else {
            std::cout << "DEBUG_DEVICE_HRESULT=" << static_cast<unsigned>(result) << " FALLBACK_WITHOUT_DEBUG=1\n";
            check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()), "WARP creation failed");
        }
    }
    void expect(bool good, const std::string& name, const std::string& detail = {})
    {
        assertions.push_back({ {"name", name}, {"pass", good}, {"detail", detail} });
        if (!good) ++failures;
        std::cout << (good ? "PASS " : "FAIL ") << name << (detail.empty() ? "" : " :: ") << detail << '\n';
    }
    template<class Function> void group(const std::string& name, Function action)
    {
        try { action(); }
        catch (const std::exception& error) { expect(false, name + ".exception", error.what()); }
    }
    void recordInput(const fs::path& path, const std::string& reason)
    {
        const auto bytes = readBytes(path);
        mutations.push_back({ {"path", fs::relative(path, directory).generic_string()}, {"reason", reason},
            {"bytes", bytes.size()}, {"sha256", sha256(bytes)}, {"mtime", fs::last_write_time(path).time_since_epoch().count()} });
        saveBytes(directory / "fixture-versions" / (mode + "-" + std::to_string(mutations.size()) + ".bin"), bytes);
    }
    void writeInput(const fs::path& path, const std::string& content)
    {
        saveText(path, content);
        recordInput(path, "create");
    }
    void editInput(const fs::path& path, const std::string& before, const std::string& after, bool preserveTime)
    {
        recordInput(path, "before-edit");
        const auto timestamp = fs::last_write_time(path);
        const auto bytes = readBytes(path);
        std::string content(bytes.begin(), bytes.end());
        const auto position = content.find(before);
        require(position != std::string::npos, "mutation anchor missing");
        content.replace(position, before.size(), after);
        saveText(path, content);
        if (preserveTime) fs::last_write_time(path, timestamp);
        recordInput(path, "after-edit");
        expect(!preserveTime || (before.size() == after.size() && fs::last_write_time(path) == timestamp),
            "mutation.same-size-and-preserved-mtime", path.filename().string());
    }
    Request fixture(const std::string& name)
    {
        const fs::path base = directory / "fixtures" / name;
        const fs::path root = base / "Data" / "Shaders";
        Request request{ root / "main.hlsl", root, base / "cache" };
        require(!fs::exists(base), "fixture already exists: " + name);
        writeInput(request.source, ShaderSource);
        writeInput(root / "tree" / "branch.hlsli", "#include \"shared.hlsli\"\n#define BRANCH_VALUE 7\n");
        writeInput(root / "shared.hlsli", "#define ROOT_VALUE 41\n");
        writeInput(root / "tree" / "shared.hlsli", "#error parent-relative include resolution is forbidden\n");
        writeInput(root / "optional.hlsli", "#define OPTIONAL_VALUE 11\n");
        return request;
    }
    Observed cached(const Request& request, const std::string& name, RootInclude* custom = nullptr)
    {
        RootInclude include(request.includeRoot);
        auto& resolver = custom ? *custom : include;
        const auto before = threadCompilerCalls;
        auto result = Util::ShaderBytecodeCache::Compile(request.source, request.macros.data(), request.entry,
            request.profile, request.flags, resolver, request.enabled, request.cache, request.includeRoot);
        Observed observed{ std::move(result), threadCompilerCalls - before, {} };
        observed.bytes = blobBytes(observed.compilation.bytecode);
        if (observed.calls == 1 && SUCCEEDED(observed.compilation.result)) {
            expect(observed.bytes == lastNativeBytecode && bytecodeIdentity(observed.bytes) == bytecodeIdentity(lastNativeBytecode),
                name + ".fresh-output-preserves-exact-native-DXBC-and-FNV");
            saveBytes(directory / "bytecode" / (name + ".native-return.dxbc"), lastNativeBytecode);
        }
        const auto diagnostics = blobBytes(observed.compilation.diagnostics);
        saveBytes(directory / "bytecode" / (name + ".cached.dxbc"), observed.bytes);
        saveBytes(directory / "diagnostics" / (name + ".cached.txt"), diagnostics);
        observations.push_back({ {"name", name}, {"result", static_cast<unsigned>(observed.compilation.result)},
            {"hit", observed.compilation.cacheHit}, {"stored", observed.compilation.cacheStored},
            {"reason", observed.compilation.cacheReason}, {"compilerCalls", observed.calls}, {"nativeAPI", observed.calls ? lastNativeApi : "none"},
            {"bytecodeSHA256", sha256(observed.bytes)}, {"bytecodeIdentity", bytecodeIdentity(observed.bytes)},
            {"includeOpenPaths", resolver.opened} });
        std::cout << "COMPILE " << name << " HIT=" << observed.compilation.cacheHit << " STORED=" << observed.compilation.cacheStored
            << " CALLS=" << observed.calls << " HR=" << static_cast<unsigned>(observed.compilation.result)
            << " REASON=" << observed.compilation.cacheReason << '\n';
        return observed;
    }
    Bytes direct(const Request& request, const std::string& name, ID3DInclude* provided = nullptr)
    {
        RootInclude include(request.includeRoot);
        auto* resolver = provided ? provided : &include;
        winrt::com_ptr<ID3DBlob> bytecode;
        winrt::com_ptr<ID3DBlob> diagnostics;
        const auto before = threadCompilerCalls;
        const auto result = D3DCompileFromFile(request.source.c_str(), request.macros.data(), resolver,
            request.entry, request.profile, request.flags, 0, bytecode.put(), diagnostics.put());
        saveBytes(directory / "diagnostics" / (name + ".direct.txt"), blobBytes(diagnostics));
        expect(threadCompilerCalls - before == 1, name + ".direct-real-compiler-boundary-counted");
        check(result, "direct D3DCompileFromFile failed");
        const Bytes bytes = blobBytes(bytecode);
        saveBytes(directory / "bytecode" / (name + ".direct.dxbc"), bytes);
        return bytes;
    }
    std::array<std::uint32_t, 4> dispatch(const Bytes& bytes, const std::string& name, ID3D11ComputeShader* supplied = nullptr)
    {
        require(!bytes.empty(), "dispatch has no bytecode");
        winrt::com_ptr<ID3D11ComputeShader> shader;
        if (supplied) shader.copy_from(supplied);
        else check(device->CreateComputeShader(bytes.data(), bytes.size(), nullptr, shader.put()), "CreateComputeShader failed");
        D3D11_BUFFER_DESC descriptor{};
        descriptor.ByteWidth = 16;
        descriptor.Usage = D3D11_USAGE_DEFAULT;
        descriptor.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        descriptor.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        descriptor.StructureByteStride = 4;
        winrt::com_ptr<ID3D11Buffer> output;
        winrt::com_ptr<ID3D11UnorderedAccessView> view;
        check(device->CreateBuffer(&descriptor, nullptr, output.put()), "output creation failed");
        check(device->CreateUnorderedAccessView(output.get(), nullptr, view.put()), "UAV creation failed");
        auto* rawView = view.get();
        context->CSSetUnorderedAccessViews(0, 1, &rawView, nullptr);
        context->CSSetShader(shader.get(), nullptr, 0);
        context->Dispatch(4, 1, 1);
        rawView = nullptr;
        context->CSSetUnorderedAccessViews(0, 1, &rawView, nullptr);
        context->CSSetShader(nullptr, nullptr, 0);
        descriptor.Usage = D3D11_USAGE_STAGING;
        descriptor.BindFlags = 0;
        descriptor.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        winrt::com_ptr<ID3D11Buffer> staging;
        check(device->CreateBuffer(&descriptor, nullptr, staging.put()), "staging creation failed");
        context->CopyResource(staging.get(), output.get());
        D3D11_MAPPED_SUBRESOURCE map{};
        check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &map), "readback failed");
        std::array<std::uint32_t, 4> values{};
        std::memcpy(values.data(), map.pData, sizeof(values));
        context->Unmap(staging.get(), 0);
        Bytes raw(sizeof(values));
        std::memcpy(raw.data(), values.data(), raw.size());
        saveBytes(directory / "readback" / (name + ".bin"), raw);
        return values;
    }
    void debugContrast(const Bytes& first, const Bytes& second, const std::string& name)
    {
        winrt::com_ptr<ID3DBlob> firstStripped;
        winrt::com_ptr<ID3DBlob> secondStripped;
        check(D3DStripShader(first.data(), first.size(), D3DCOMPILER_STRIP_DEBUG_INFO, firstStripped.put()), "first debug strip failed");
        check(D3DStripShader(second.data(), second.size(), D3DCOMPILER_STRIP_DEBUG_INFO, secondStripped.put()), "second debug strip failed");
        saveBytes(directory / "bytecode" / (name + ".first.stripped.dxbc"), blobBytes(firstStripped));
        saveBytes(directory / "bytecode" / (name + ".second.stripped.dxbc"), blobBytes(secondStripped));
        const auto firstReflection = reflectShader(first);
        const auto secondReflection = reflectShader(second);
        saveText(directory / "bytecode" / (name + ".first.reflection.json"), firstReflection.dump(2));
        saveText(directory / "bytecode" / (name + ".second.reflection.json"), secondReflection.dump(2));
        observations.push_back({ {"debugContrast", name}, {"rawEqual", first == second},
            {"debugStrippedEqual", blobBytes(firstStripped) == blobBytes(secondStripped)}, {"reflectionEqual", firstReflection == secondReflection} });
        expect(blobBytes(firstStripped) == blobBytes(secondStripped), name + ".all-nondebug-DXBC-chunks-identical");
        expect(firstReflection == secondReflection, name + ".reflection-contract-identical");
        for (unsigned index = 0; index < 2; ++index) {
            const auto& bytes = index == 0 ? first : second;
            winrt::com_ptr<ID3DBlob> assembly;
            check(D3DDisassemble(bytes.data(), bytes.size(), 0, nullptr, assembly.put()), "debug disassemble failed");
            saveBytes(directory / "bytecode" / (name + "." + std::to_string(index) + ".asm"), blobBytes(assembly));
        }
    }
    void compare(const Request& request, const Observed& observed, const std::string& name, std::uint32_t expected)
    {
        expect(SUCCEEDED(observed.compilation.result) && !observed.bytes.empty(), name + ".successful-bytecode");
        check(observed.compilation.result, "cache compile failed");
        const auto original = direct(request, name);
        expect(blobBytes(observed.compilation.diagnostics) == readBytes(directory / "diagnostics" / (name + ".direct.txt")),
            name + ".native-diagnostics-identical");
        if ((request.flags & D3DCOMPILE_DEBUG) != 0) {
            const auto repeat = direct(request, name + "-direct-repeat");
            const bool nativeDebugUnstable = original != repeat;
            observations.push_back({ {"rawDebugComparison", name}, {"cacheVersusNativeEqual", observed.bytes == original},
                {"nativeRepeatEqual", !nativeDebugUnstable}, {"baselineFNVEqual", bytecodeIdentity(observed.bytes) == bytecodeIdentity(original)} });
            expect(observed.bytes == original || nativeDebugUnstable, name + ".raw-difference-qualified-by-native-repeat-control");
            debugContrast(observed.bytes, original, name + ".cached-versus-direct");
            debugContrast(original, repeat, name + ".direct-repeat");
        } else {
            expect(observed.bytes == original, name + ".D3DCompileFromFile-DXBC-identical");
            expect(bytecodeIdentity(observed.bytes) == bytecodeIdentity(original), name + ".bytecodeIdentity-identical");
        }
        const auto actual = dispatch(observed.bytes, name + ".cached");
        const auto baseline = dispatch(original, name + ".direct");
        const std::array<std::uint32_t, 4> wanted{ expected, expected + 1, expected + 2, expected + 3 };
        expect(actual == baseline && actual == wanted, name + ".WARP-exact-readback",
            "actual=" + std::to_string(actual[0]) + " expected=" + std::to_string(expected));
    }
    void miss(const Observed& observed, const std::string& name, bool stored = true)
    {
        expect(!observed.compilation.cacheHit && observed.calls == 1, name + ".miss-compiles-exactly-once");
        expect(observed.compilation.cacheStored == stored, name + (stored ? ".stored" : ".not-stored"));
    }
    void hit(const Observed& observed, const std::string& name)
    {
        expect(observed.compilation.cacheHit && observed.calls == 0, name + ".hit-skips-real-compiler");
    }
    void suite()
    {
        group("cold-warm", [&] {
            auto request = fixture("cold-warm");
            const auto cold = cached(request, "cold");
            miss(cold, "cold");
            compare(request, cold, "cold", 51);
            const auto warm = cached(request, "warm");
            hit(warm, "warm");
            compare(request, warm, "warm", 51);
            expect(cold.bytes == warm.bytes, "cold-warm.bytecode-identical");
            fs::last_write_time(request.source, fs::last_write_time(request.source) + std::chrono::hours(1));
            fs::last_write_time(request.includeRoot / "shared.hlsli", fs::last_write_time(request.includeRoot / "shared.hlsli") + std::chrono::hours(1));
            hit(cached(request, "timestamp-only"), "timestamp-only");
            editInput(request.source, "+ 3u", "+ 5u", true);
            const auto sourceChanged = cached(request, "source-same-mtime");
            miss(sourceChanged, "source-same-mtime");
            compare(request, sourceChanged, "source-same-mtime", 53);
            editInput(request.includeRoot / "shared.hlsli", "41", "43", true);
            const auto nestedChanged = cached(request, "nested-same-mtime");
            miss(nestedChanged, "nested-same-mtime");
            compare(request, nestedChanged, "nested-same-mtime", 55);
        });
        group("selective-shared", [&] {
            auto affected = fixture("selective-shared");
            auto independent = affected;
            independent.source = affected.includeRoot / "independent.hlsl";
            auto independentSource = ShaderSource;
            independentSource.replace(independentSource.find("tree/branch.hlsli"), std::strlen("tree/branch.hlsli"), "independent_branch.hlsli");
            writeInput(independent.source, independentSource);
            writeInput(affected.includeRoot / "independent_branch.hlsli", "#include \"independent_leaf.hlsli\"\n#define BRANCH_VALUE 7\n");
            writeInput(affected.includeRoot / "independent_leaf.hlsli", "#define ROOT_VALUE 17\n");
            miss(cached(affected, "shared-A-cold"), "shared-A-cold");
            miss(cached(independent, "shared-B-cold"), "shared-B-cold");
            editInput(affected.includeRoot / "shared.hlsli", "41", "43", true);
            const auto unchanged = cached(independent, "shared-B-unaffected");
            hit(unchanged, "shared-B-unaffected");
            compare(independent, unchanged, "shared-B-unaffected", 27);
            const auto changed = cached(affected, "shared-A-affected");
            miss(changed, "shared-A-affected");
            compare(affected, changed, "shared-A-affected", 53);
        });
        group("diagnostics-roundtrip", [&] {
            auto request = fixture("diagnostics-roundtrip");
            editInput(request.source, "RWStructuredBuffer", "static float3 WarningFixture = float4(1,2,3,4);\nRWStructuredBuffer", false);
            const auto cold = cached(request, "diagnostics-cold");
            miss(cold, "diagnostics-cold");
            compare(request, cold, "diagnostics-cold", 51);
            const auto coldMessages = blobBytes(cold.compilation.diagnostics);
            expect(!coldMessages.empty() && coldMessages.back() == 0, "diagnostics.real-native-warning-is-NUL-terminated");
            const auto warm = cached(request, "diagnostics-warm");
            hit(warm, "diagnostics-warm");
            expect(blobBytes(warm.compilation.diagnostics) == coldMessages, "diagnostics.cold-warm-exact-blob-including-NUL");
            compare(request, warm, "diagnostics-warm", 51);
        });
        group("conditional-includes", [&] {
            auto request = fixture("conditional-includes");
            miss(cached(request, "inactive-cold"), "inactive-cold");
            editInput(request.includeRoot / "optional.hlsli", "#define OPTIONAL_VALUE 11", "#error inactive include must not compile", false);
            hit(cached(request, "inactive-edit"), "inactive-edit");
            fs::rename(request.includeRoot / "optional.hlsli", request.includeRoot / "optional.hlsli.absent");
            hit(cached(request, "inactive-absent"), "inactive-absent");
            writeInput(request.includeRoot / "optional.hlsli", "#define OPTIONAL_VALUE 11\n");
            request.macros = { {"ACTIVE_OPTION", "1"}, {nullptr, nullptr} };
            const auto active = cached(request, "active-cold");
            miss(active, "active-cold");
            compare(request, active, "active-cold", 62);
            editInput(request.includeRoot / "optional.hlsli", "11", "13", true);
            const auto changed = cached(request, "active-edited");
            miss(changed, "active-edited");
            compare(request, changed, "active-edited", 64);
        });
        group("disabled", [&] {
            auto request = fixture("disabled");
            const auto seed = cached(request, "disabled-seed");
            miss(seed, "disabled-seed");
            {
                CacheOpenWatch watch(request.cache);
                hit(cached(request, "disabled-file-observer-control"), "disabled-file-observer-control");
                expect(watch.count() > 0, "disabled.file-open-observer-positive-control");
            }
            const auto before = fingerprint(request.cache);
            request.enabled = false;
            const auto disabled = [&] {
                CacheOpenWatch watch(request.cache);
                auto value = cached(request, "disabled-existing");
                expect(watch.count() == 0, "disabled.zero-native-cache-file-open-attempts");
                return value;
            }();
            miss(disabled, "disabled-existing", false);
            compare(request, disabled, "disabled-existing", 51);
            expect(before == fingerprint(request.cache), "disabled.existing-cache-not-written");
            request.cache = request.cache.parent_path() / "disabled-empty-cache";
            const auto empty = [&] {
                CacheOpenWatch watch(request.cache);
                auto value = cached(request, "disabled-empty");
                expect(watch.count() == 0, "disabled.new-cache-zero-native-file-open-attempts");
                return value;
            }();
            miss(empty, "disabled-empty", false);
            compare(request, empty, "disabled-empty", 51);
            expect(!fs::exists(request.cache), "disabled.no-cache-directory-created");
        });
        group("unwritable-cache", [&] {
            auto request = fixture("unwritable-cache");
            writeInput(request.cache, "ordinary file deliberately blocks cache directory creation\n");
            const auto before = readBytes(request.cache);
            const auto value = cached(request, "unwritable-cache");
            miss(value, "unwritable-cache", false);
            compare(request, value, "unwritable-cache", 51);
            expect(before == readBytes(request.cache), "unwritable-cache.blocking-file-unchanged");
        });
        group("missing-header", [&] {
            auto request = fixture("missing-header");
            miss(cached(request, "missing-header-seed"), "missing-header-seed");
            const auto before = fingerprint(request.cache);
            fs::rename(request.includeRoot / "shared.hlsli", request.includeRoot / "shared.hlsli.absent");
            const auto missing = cached(request, "missing-header");
            expect(FAILED(missing.compilation.result) && !missing.compilation.cacheHit && !missing.compilation.cacheStored
                && missing.bytes.empty() && missing.calls == 1, "missing-header.fail-not-stale-hit");
            expect(before == fingerprint(request.cache), "missing-header.no-success-entry-written");
        });
        group("compiler-failure", [&] {
            auto request = fixture("compiler-failure");
            editInput(request.source, "#include", "#error deliberately invalid\n#include", false);
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                const auto failed = cached(request, "failure-" + std::to_string(attempt));
                expect(FAILED(failed.compilation.result) && failed.calls == 1 && !failed.compilation.cacheHit && !failed.compilation.cacheStored
                    && failed.bytes.empty(), "failure.not-cached-" + std::to_string(attempt));
                expect(cacheFiles(request.cache).empty(), "failure.no-success-files-" + std::to_string(attempt));
            }
            editInput(request.source, "#error deliberately invalid\n", "", false);
            const auto fixed = cached(request, "failure-fixed");
            miss(fixed, "failure-fixed");
            compare(request, fixed, "failure-fixed", 51);
        });
        group("macro-identity", [&] {
            auto request = fixture("macro-identity");
            std::vector<Bytes> results;
            const std::array<std::vector<D3D_SHADER_MACRO>, 4> variants{{
                {{"UNUSED", nullptr}, {nullptr, nullptr}},
                {{"UNUSED", ""}, {nullptr, nullptr}},
                {{"FIRST", "1"}, {"SECOND", "2"}, {nullptr, nullptr}},
                {{"SECOND", "2"}, {"FIRST", "1"}, {nullptr, nullptr}}
            }};
            for (std::size_t index = 0; index < variants.size(); ++index) {
                request.macros = variants[index];
                const auto name = "macro-identity-" + std::to_string(index);
                const auto value = cached(request, name);
                miss(value, name);
                compare(request, value, name, 51);
                hit(cached(request, name + "-warm"), name + "-warm");
                results.push_back(value.bytes);
            }
            expect(std::all_of(results.begin(), results.end(), [&](const Bytes& b) { return b == results.front(); }),
                "macro-null-empty-order.isolated-even-with-identical-DXBC");
            request.macros = { {"SCALE", "2"}, {nullptr, nullptr} };
            const auto value = cached(request, "macro-value");
            miss(value, "macro-value");
            compare(request, value, "macro-value", 99);
        });
        group("flags-entry-profile", [&] {
            auto request = fixture("flags-entry-profile");
            miss(cached(request, "identity-base"), "identity-base");
            request.entry = "alternate";
            const auto entry = cached(request, "identity-entry");
            miss(entry, "identity-entry");
            compare(request, entry, "identity-entry", 151);
            request.entry = "main";
            request.profile = "cs_4_0";
            const auto profile = cached(request, "identity-profile");
            miss(profile, "identity-profile");
            compare(request, profile, "identity-profile", 51);
            request.profile = "cs_5_0";
            request.flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
            const auto flags = cached(request, "identity-flags");
            miss(flags, "identity-flags");
            compare(request, flags, "identity-flags", 51);
            const auto warmFlags = cached(request, "identity-flags-warm");
            hit(warmFlags, "identity-flags-warm");
            expect(warmFlags.bytes == flags.bytes && bytecodeIdentity(warmFlags.bytes) == bytecodeIdentity(flags.bytes),
                "debug.cold-warm-FULL-DXBC-and-FNV-identical");
        });
        group("source-root-identity", [&] {
            auto request = fixture("source-root-identity");
            const auto first = cached(request, "source-identity-first");
            miss(first, "source-identity-first");
            auto second = request;
            second.source = request.includeRoot / "copy.hlsl";
            writeInput(second.source, ShaderSource);
            const auto copy = cached(second, "source-identity-copy");
            miss(copy, "source-identity-copy");
            compare(second, copy, "source-identity-copy", 51);
            // Both roots contain the SAME source; production intentionally declines
            // persistence for a source outside its declared include root.
            const fs::path otherRoot = request.includeRoot.parent_path();
            for (const auto& file : cacheFiles(request.includeRoot)) {
                const fs::path destination = otherRoot / fs::relative(file, request.includeRoot);
                saveBytes(destination, readBytes(file));
                recordInput(destination, "copy-include-root");
            }
            second = request;
            second.includeRoot = otherRoot;
            const auto rootCopy = cached(second, "include-root-identity");
            miss(rootCopy, "include-root-identity");
            compare(second, rootCopy, "include-root-identity", 51);
            hit(cached(request, "include-root-original-warm"), "include-root-original-warm");
        });
        for (const auto& kind : { "cache-header", "truncated", "blob-corrupt", "metadata-invalid", "diagnostics-invalid" }) {
            group(kind, [&] { corruption(kind); });
        }
        group("unwritable", [&] {
            auto request = fixture("unwritable");
            const auto obstruction = request.cache.parent_path() / "not-a-directory";
            writeInput(obstruction, "regular file deliberately blocks cache creation\n");
            request.cache = obstruction / "cache";
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                const auto name = "unwritable-" + std::to_string(attempt);
                const auto value = cached(request, name);
                miss(value, name, false);
                compare(request, value, name, 51);
            }
        });
        group("unsupported-external-include", [&] {
            auto request = fixture("unsupported-external-include");
            writeInput(request.includeRoot.parent_path() / "external.hlsli", "#define ROOT_VALUE 41\n#define BRANCH_VALUE 7\n");
            editInput(request.source, "tree/branch.hlsli", "../external.hlsli", false);
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                const auto name = "unsupported-external-" + std::to_string(attempt);
                const auto result = cached(request, name);
                miss(result, name, false);
                compare(request, result, name, 51);
                expect(cacheFiles(request.cache).empty(), name + ".legacy-include-compiles-without-persistence");
            }
        });
        group("redirected-mod-overlay", [&] {
            auto request = fixture("redirected-mod-overlay");
            const fs::path externalMod = request.includeRoot.parent_path() / "external-mod-shaders";
            const fs::path junction = request.includeRoot / "mod_overlay";
            writeInput(externalMod / "overlay_shader.hlsl", ShaderSource);
            writeInput(externalMod / "overlay_branch.hlsli", "#include \"shared.hlsli\"\n#define BRANCH_VALUE 7\n");
            struct JunctionGuard
            {
                fs::path link;
                ~JunctionGuard()
                {
                    std::error_code ec;
                    fs::remove(link, ec);
                }
            } guard{ junction };
            const std::wstring cmd = L"cmd /c mklink /J \"" + junction.wstring() + L"\" \"" + externalMod.wstring() + L"\" >nul 2>&1";
            require(_wsystem(cmd.c_str()) == 0, "mklink /J failed for redirected-mod-overlay");

            auto modShader = request;
            modShader.source = junction / "overlay_shader.hlsl";
            const auto cold = cached(modShader, "redirected-shader-cold");
            miss(cold, "redirected-shader-cold", true);
            compare(modShader, cold, "redirected-shader-cold", 51);
            const auto warm = cached(modShader, "redirected-shader-warm");
            hit(warm, "redirected-shader-warm");
            compare(modShader, warm, "redirected-shader-warm", 51);

            editInput(request.source, "tree/branch.hlsli", "mod_overlay/overlay_branch.hlsli", false);
            const auto coldInc = cached(request, "redirected-include-cold");
            miss(coldInc, "redirected-include-cold", true);
            compare(request, coldInc, "redirected-include-cold", 51);
            const auto warmInc = cached(request, "redirected-include-warm");
            hit(warmInc, "redirected-include-warm");
            compare(request, warmInc, "redirected-include-warm", 51);
        });
        group("thread-concurrent", [&] { concurrentThreads(); });
        group("stable-source-publication", [&] { stablePublication(false); });
        group("stable-include-publication", [&] { stablePublication(true); });
    }
    void corruption(const std::string& kind)
    {
        auto request = fixture(kind);
        const auto seed = cached(request, kind + "-seed");
        miss(seed, kind + "-seed");
        const auto files = cacheFiles(request.cache);
        require(!files.empty(), "stored cache has no files");
        bool changed = false;
        for (const auto& file : files) {
            auto bytes = readBytes(file);
            if (bytes.empty()) continue;
            constexpr std::array<std::uint8_t, 4> dxbcMagic{ 'D', 'X', 'B', 'C' };
            const auto marker = std::search(bytes.begin(), bytes.end(), dxbcMagic.begin(), dxbcMagic.end());
            const bool hasBlob = marker != bytes.end();
            if (kind == "blob-corrupt" && !hasBlob) continue;
            saveBytes(directory / "tamper" / (kind + ".before.bin"), bytes);
            if (kind == "truncated") bytes.resize(std::max<std::size_t>(1, bytes.size() / 2));
            else if (kind == "blob-corrupt") {
                const auto offset = static_cast<std::size_t>(marker - bytes.begin());
                bytes[std::min(bytes.size() - 1, offset + 32)] ^= 0x5a;
            } else if (kind == "diagnostics-invalid") {
                require(bytes.size() > 12 + 64, "cache too short for diagnostics tamper");
                std::uint32_t length = 0;
                std::memcpy(&length, bytes.data() + 8, sizeof(length));
                require(length < bytes.size() - 12 - 64, "cache metadata length invalid");
                auto metadata = Json::parse(bytes.begin() + 12, bytes.begin() + 12 + length);
                metadata["diagnostics"] = "intentionally not NUL terminated";
                const auto text = metadata.dump();
                const auto newLength = static_cast<std::uint32_t>(text.size());
                Bytes malformed(bytes.begin(), bytes.begin() + 8);
                const auto* sizeBytes = reinterpret_cast<const std::uint8_t*>(&newLength);
                malformed.insert(malformed.end(), sizeBytes, sizeBytes + sizeof(newLength));
                malformed.insert(malformed.end(), text.begin(), text.end());
                malformed.insert(malformed.end(), bytes.begin() + 12 + length, bytes.end() - 64);
                const auto digest = sha256(malformed);
                malformed.insert(malformed.end(), digest.begin(), digest.end());
                bytes = std::move(malformed);
            } else if (kind == "metadata-invalid") {
                // Exercise the real metadata decoder, not only the integrity gate:
                // leave size/layout intact, invalidate JSON, recompute the footer.
                require(bytes.size() > 12 + 64 && std::memcmp(bytes.data(), "CSSBC02", 7) == 0, "cache format changed");
                bytes[12] = '!';
                const auto digest = sha256(Bytes(bytes.begin(), bytes.end() - 64));
                std::copy(digest.begin(), digest.end(), bytes.end() - 64);
            } else if (kind == "diagnostics-invalid") {
                // Mutate only a stored record's diagnostics; keep its original key,
                // source/dependencies and bytecode, with a valid integrity footer.
                require(bytes.size() > 12 + 64, "cache record too short");
                std::uint32_t metadataSize = 0;
                std::memcpy(&metadataSize, bytes.data() + 8, sizeof(metadataSize));
                require(metadataSize < bytes.size() - 12 - 64, "metadata size invalid");
                auto metadata = Json::parse(bytes.begin() + 12, bytes.begin() + 12 + metadataSize);
                metadata["diagnostics"] = "nonempty-without-NUL";
                const auto encoded = metadata.dump();
                Bytes replacement(bytes.begin(), bytes.begin() + 12);
                const auto newSize = static_cast<std::uint32_t>(encoded.size());
                std::memcpy(replacement.data() + 8, &newSize, sizeof(newSize));
                replacement.insert(replacement.end(), encoded.begin(), encoded.end());
                replacement.insert(replacement.end(), bytes.begin() + 12 + metadataSize, bytes.end() - 64);
                const auto digest = sha256(replacement);
                replacement.insert(replacement.end(), digest.begin(), digest.end());
                bytes = std::move(replacement);
            } else bytes.front() ^= 0x7f;
            saveBytes(file, bytes);
            saveBytes(directory / "tamper" / (kind + ".after.bin"), bytes);
            observations.push_back({ {"tamper", kind}, {"file", fs::relative(file, directory).generic_string()}, {"sha256", sha256(bytes)} });
            changed = true;
            break;
        }
        require(changed, "could not identify a cache file for " + kind);
        const auto repaired = cached(request, kind + "-repair");
        miss(repaired, kind + "-repair");
        compare(request, repaired, kind + "-repair", 51);
        hit(cached(request, kind + "-warm"), kind + "-warm");
    }
    void concurrentThreads()
    {
        auto request = fixture("thread-concurrent");
        constexpr unsigned Count = 8;
        std::barrier start(static_cast<std::ptrdiff_t>(Count));
        std::array<Bytes, Count> bytecodes;
        std::array<HRESULT, Count> results{};
        std::array<bool, Count> hits{};
        std::array<std::string, Count> errors;
        std::vector<std::thread> threads;
        const auto before = compilerCalls.load();
        for (unsigned index = 0; index < Count; ++index) {
            threads.emplace_back([&, index] {
                RootInclude include(request.includeRoot);
                start.arrive_and_wait();
                try {
                    const auto result = Util::ShaderBytecodeCache::Compile(request.source, request.macros.data(), request.entry,
                        request.profile, request.flags, include, true, request.cache, request.includeRoot);
                    results[index] = result.result;
                    hits[index] = result.cacheHit;
                    bytecodes[index] = blobBytes(result.bytecode);
                } catch (const std::exception& error) {
                    results[index] = E_FAIL;
                    errors[index] = error.what();
                }
            });
        }
        for (auto& thread : threads) thread.join();
        const auto actualCalls = compilerCalls.load() - before;
        expect(actualCalls >= 1 && actualCalls <= Count, "threads.real-compiler-count-in-cold-range", std::to_string(actualCalls));
        const auto baseline = direct(request, "threads-baseline");
        for (unsigned index = 0; index < Count; ++index) {
            expect(SUCCEEDED(results[index]) && bytecodes[index] == baseline && errors[index].empty(),
                "threads.valid-identical-bytecode-" + std::to_string(index), errors[index]);
            observations.push_back({ {"thread", index}, {"hit", hits[index]}, {"result", static_cast<unsigned>(results[index])} });
            saveBytes(directory / "bytecode" / ("thread-" + std::to_string(index) + ".dxbc"), bytecodes[index]);
        }
        const auto warm = cached(request, "threads-warm");
        hit(warm, "threads-warm");
        compare(request, warm, "threads-warm", 51);
    }
    bool tryStableMutation(const fs::path& path, const std::string& before, const std::string& after)
    {
        const auto bytes = readBytes(path);
        std::string text(bytes.begin(), bytes.end());
        const auto position = text.find(before);
        require(position != std::string::npos && before.size() == after.size(), "stable-mutation anchor");
        text.replace(position, before.size(), after);
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            observations.push_back({ {"stableMutation", path.generic_string()}, {"blocked", true}, {"win32Error", error} });
            expect(error == ERROR_SHARING_VIOLATION, "stable-input.write-blocked-by-share-lease", path.filename().string());
            const HANDLE deletion = CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            const DWORD deleteError = deletion == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
            if (deletion != INVALID_HANDLE_VALUE) CloseHandle(deletion);
            expect(deletion == INVALID_HANDLE_VALUE && deleteError == ERROR_SHARING_VIOLATION,
                "stable-input.delete-open-blocked-by-share-lease", path.filename().string());
            return false;
        }
        DWORD written = 0;
        const bool success = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != FALSE && written == text.size();
        CloseHandle(file);
        observations.push_back({ {"stableMutation", path.generic_string()}, {"blocked", false}, {"writeSucceeded", success} });
        require(success, "mutation opened file but write failed");
        recordInput(path, "during-compile-mutation");
        return true;
    }
    void stablePublication(bool includeMutation)
    {
        const std::string name = includeMutation ? "stable-include" : "stable-source";
        auto request = fixture(name);
        bool attempted = false;
        bool changed = false;
        RootInclude include(request.includeRoot);
        if (includeMutation) {
            include.afterRead = [&](const fs::path& path) {
                if (path.filename() == "shared.hlsli" && !attempted) {
                    attempted = true;
                    changed = tryStableMutation(path, "41", "43");
                }
            };
        } else {
            std::lock_guard lock(actionMutex);
            nextCompilerAction = [&] {
                attempted = true;
                changed = tryStableMutation(request.source, "+ 3u", "+ 5u");
            };
        }
        const auto result = cached(request, name + "-first", &include);
        expect(attempted, name + ".mutation-at-real-boundary-attempted");
        expect(SUCCEEDED(result.compilation.result), name + ".compile-successful");
        expect(!changed || !result.compilation.cacheStored, name + ".changed-input-never-published");
        const auto settled = cached(request, name + "-settled");
        compare(request, settled, name + "-settled", changed ? 53u : 51u);
        hit(cached(request, name + "-warm"), name + "-warm");
        const fs::path leasedPath = includeMutation ? request.includeRoot / "shared.hlsli" : request.source;
        const HANDLE released = CreateFileW(leasedPath.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        expect(released != INVALID_HANDLE_VALUE, name + ".lease-released-after-Compile-return");
        if (released != INVALID_HANDLE_VALUE) CloseHandle(released);
    }
    void sdkCompatibility()
    {
        struct FileMacroInclude : ID3DInclude
        {
            std::vector<std::string> names;
            HRESULT Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* size) override
            {
                names.emplace_back(name ? name : "");
                const std::string content = "#define FILE_VALUE 23u\n";
                auto* bytes = new char[content.size()];
                std::memcpy(bytes, content.data(), content.size());
                *data = bytes;
                *size = static_cast<UINT>(content.size());
                return S_OK;
            }
            HRESULT Close(LPCVOID data) override { delete[] static_cast<const char*>(data); return S_OK; }
        };
        const fs::path base = directory / "sdk-inputs";
        require(!fs::exists(base), "SDK inputs already exist");
        const std::string goodSource = "#include \"virtual.hlsli\"\nRWStructuredBuffer<uint> Output : register(u0);\nstatic float3 Warn = float4(1,2,3,4);\n[numthreads(1,1,1)] void main(uint3 tid:SV_DispatchThreadID) { Output[tid.x] = FILE_VALUE + uint(Warn.x) + tid.x; }\n";
        const std::string badSource = "#include \"virtual.hlsli\"\n[numthreads(1,1,1)] void main() { deliberately_unknown_symbol = FILE_VALUE; }\n";
        const std::string fileMacroSource = "#include __FILE__\n[numthreads(1,1,1)] void main() {}\n";
        const std::array<fs::path, 3> paths{ fs::path("sdk-inputs/relative.hlsl"), base / "absolute.hlsl", base / fs::path(L"\u7f13\u5b58\u7c92\u5b50.hlsl") };
        const std::array<UINT, 3> flags{ DefaultFlags, DefaultFlags | D3DCOMPILE_DEBUG, D3DCOMPILE_DEBUG };
        for (std::size_t pathIndex = 0; pathIndex < paths.size(); ++pathIndex) {
            const fs::path path = paths[pathIndex];
            for (unsigned invalid = 0; invalid < 3; ++invalid) {
                const auto& source = invalid == 0 ? goodSource : invalid == 1 ? badSource : fileMacroSource;
                saveText(path, source);
                for (std::size_t flagIndex = 0; flagIndex < flags.size(); ++flagIndex) {
                    const auto name = "sdk-p" + std::to_string(pathIndex) + "-f" + std::to_string(flagIndex) + "-invalid" + std::to_string(invalid);
                    const auto inputHashBefore = sha256(readBytes(path));
                    saveText(directory / "sdk" / (name + ".input.hlsl"), source);
                    FileMacroInclude fileInclude;
                    winrt::com_ptr<ID3DBlob> fileBytecode, fileDiagnostics;
                    const auto fileResult = D3DCompileFromFile(path.c_str(), nullptr, &fileInclude, "main", "cs_5_0", flags[flagIndex], 0, fileBytecode.put(), fileDiagnostics.put());
                    const auto fileBytes = blobBytes(fileBytecode);
                    const auto fileMessages = blobBytes(fileDiagnostics);
                    saveBytes(directory / "sdk" / (name + ".from-file.dxbc"), fileBytes);
                    saveBytes(directory / "sdk" / (name + ".from-file.diagnostics.txt"), fileMessages);
                    bool nativeDebugUnstable = false;
                    if (!invalid && SUCCEEDED(fileResult) && (flags[flagIndex] & D3DCOMPILE_DEBUG) != 0) {
                        FileMacroInclude repeatInclude;
                        winrt::com_ptr<ID3DBlob> repeatBytecode, repeatDiagnostics;
                        check(D3DCompileFromFile(path.c_str(), nullptr, &repeatInclude, "main", "cs_5_0", flags[flagIndex], 0, repeatBytecode.put(), repeatDiagnostics.put()), "SDK debug repeat failed");
                        const auto repeat = blobBytes(repeatBytecode);
                        nativeDebugUnstable = fileBytes != repeat;
                        observations.push_back({ {"sdkDirectRepeat", name}, {"rawEqual", !nativeDebugUnstable} });
                        saveBytes(directory / "sdk" / (name + ".from-file-repeat.dxbc"), repeat);
                        debugContrast(fileBytes, repeat, name + ".direct-repeat");
                    }
                    const auto nativeName = path.u8string();
                    const auto genericName = path.generic_u8string();
                    for (unsigned generic = 0; generic < 2; ++generic) {
                        const auto& utf8 = generic ? genericName : nativeName;
                        const std::string sourceName(reinterpret_cast<const char*>(utf8.data()), utf8.size());
                        FileMacroInclude memoryInclude;
                        winrt::com_ptr<ID3DBlob> memoryBytecode, memoryDiagnostics;
                        const auto memoryResult = D3DCompile(source.data(), source.size(), sourceName.c_str(), nullptr, &memoryInclude,
                            "main", "cs_5_0", flags[flagIndex], 0, memoryBytecode.put(), memoryDiagnostics.put());
                        const auto memoryBytes = blobBytes(memoryBytecode);
                        const auto memoryMessages = blobBytes(memoryDiagnostics);
                        const auto flavor = name + (generic ? ".generic-name" : ".native-name");
                        saveBytes(directory / "sdk" / (flavor + ".from-memory.dxbc"), memoryBytes);
                        saveBytes(directory / "sdk" / (flavor + ".from-memory.diagnostics.txt"), memoryMessages);
                        observations.push_back({ {"sdkCompatibility", flavor}, {"sourceNameUTF8", sourceName}, {"flags", flags[flagIndex]},
                            {"fromFileResult", static_cast<unsigned>(fileResult)}, {"fromMemoryResult", static_cast<unsigned>(memoryResult)},
                            {"fromFileIncludeNames", fileInclude.names}, {"fromMemoryIncludeNames", memoryInclude.names},
                            {"DXBCEqual", fileBytes == memoryBytes}, {"diagnosticsEqual", fileMessages == memoryMessages},
                            {"inputSHA256Before", inputHashBefore}, {"inputSHA256After", sha256(readBytes(path))} });
                        expect(inputHashBefore == sha256(readBytes(path)), flavor + ".source-file-hash-unchanged-between-APIs");
                        expect(invalid ? FAILED(fileResult) && FAILED(memoryResult) : SUCCEEDED(fileResult) && SUCCEEDED(memoryResult), flavor + ".expected-success-or-rejection");
                        expect(fileResult == memoryResult, flavor + ".HRESULT-identical");
                        expect(fileInclude.names == memoryInclude.names, flavor + ".include-callback-names-identical");
                        expect(fileMessages == memoryMessages, flavor + ".diagnostics-identical");
                        if (!invalid && (flags[flagIndex] & D3DCOMPILE_DEBUG) != 0) {
                            expect(fileBytes == memoryBytes || nativeDebugUnstable, flavor + ".raw-difference-qualified-by-native-repeat-control");
                        } else expect(fileBytes == memoryBytes, flavor + ".raw-DXBC-identical");
                        if (!invalid && SUCCEEDED(fileResult) && SUCCEEDED(memoryResult)) {
                            expect(dispatch(memoryBytes, flavor) == std::array<std::uint32_t,4>{24,25,26,27}, flavor + ".memory-DXBC-WARP");
                            if ((flags[flagIndex] & D3DCOMPILE_DEBUG) != 0) debugContrast(fileBytes, memoryBytes, flavor);
                        }
                    }
                }
            }
        }
    }
    void wiring()
    {
        auto request = fixture("production-wiring");
        struct RestoreDirectory
        {
            fs::path before = fs::current_path();
            ~RestoreDirectory() { fs::current_path(before); }
        } restore;
        fs::current_path(request.includeRoot.parent_path().parent_path());
        request.source = L"Data\\Shaders\\main.hlsl";
        globals::d3d::device = device.get();
        auto& state = ShaderBytecodeCacheWiringFixture::state;
        auto& diskCache = ShaderBytecodeCacheWiringFixture::shaderCache;
        state.defines = { {"RUNTIME_ONE", "7"}, {"RUNTIME_EMPTY", ""} };
        const std::vector<std::pair<const char*, const char*>> userDefines{
            {"SCALE", "2"}, {"UNUSED_NULL", nullptr}, {"UNUSED_EMPTY", ""}, {"", "ignored"}, {nullptr, "ignored"}
        };
        for (unsigned variant = 0; variant < 3; ++variant) {
            const auto name = "wiring-" + std::to_string(variant);
            state.developer = variant == 1;
            state.enablePartialPrecision = variant == 1;
            state.enableAvoidFlowControl = variant == 1;
            diskCache.enabled = variant != 2;
            request.flags = state.developer ? D3DCOMPILE_DEBUG : DefaultFlags;
            if (variant == 1) request.flags |= D3DCOMPILE_PARTIAL_PRECISION | D3DCOMPILE_AVOID_FLOW_CONTROL;
            if (diskCache.enabled) request.flags |= D3DCOMPILE_SKIP_VALIDATION;
            request.macros = { {"SCALE", "2"}, {"UNUSED_NULL", nullptr}, {"UNUSED_EMPTY", ""} };
            if (state.developer) {
                request.macros.push_back({"D3DCOMPILE_SKIP_OPTIMIZATION", ""});
                request.macros.push_back({"D3DCOMPILE_DEBUG", ""});
            }
            for (const auto& definition : state.defines) request.macros.push_back({definition.first.c_str(), definition.second.c_str()});
            request.macros.push_back({"COMPUTESHADER", ""});
            request.macros.push_back({"WINPC", ""});
            request.macros.push_back({"DX11", ""});
            request.macros.push_back({nullptr, nullptr});
            Json expectedMacros = Json::array();
            for (std::size_t index = 0; request.macros[index].Name; ++index) {
                const auto& definition = request.macros[index];
                expectedMacros.push_back({ {"name", definition.Name}, {"value", definition.Definition ? Json(definition.Definition) : Json(nullptr)} });
            }
            const auto boundaryBefore = threadCompilerCalls;
            Bytes returned{0xde, 0xad};
            std::uint64_t identity = ~std::uint64_t{0};
            winrt::com_ptr<ID3D11DeviceChild> shader;
            shader.attach(Util::CompileShader(request.source.c_str(), userDefines, request.profile, request.entry, &identity, &returned));
            expect(shader && threadCompilerCalls - boundaryBefore == 1, name + ".cold-real-compiler-and-WARP-object");
            require(static_cast<bool>(shader), "production CompileShader did not create a shader");
            expect(returned == lastNativeBytecode && identity == bytecodeIdentity(returned), name + ".actual-native-DXBC-and-independent-production-FNV");
            Json forwarded;
            {
                std::lock_guard lock(boundaryRequestsMutex);
                forwarded = boundaryRequests.back();
            }
            expect(forwarded.at("flags1") == request.flags && forwarded.at("flags2") == 0 && forwarded.at("macros") == expectedMacros
                && forwarded.at("entry") == request.entry && forwarded.at("target") == request.profile, name + ".full-flags-ordered-macros-entry-profile-forwarded");
            Util::CustomInclude originalInclude;
            winrt::com_ptr<ID3DBlob> original;
            winrt::com_ptr<ID3DBlob> errors;
            check(D3DCompileFromFile(request.source.c_str(), request.macros.data(), &originalInclude, request.entry,
                request.profile, request.flags, 0, original.put(), errors.put()), "wiring original compiler failed");
            const auto baseline = blobBytes(original);
            saveBytes(directory / "bytecode" / (name + ".production-output.dxbc"), returned);
            saveBytes(directory / "bytecode" / (name + ".original.dxbc"), baseline);
            if ((request.flags & D3DCOMPILE_DEBUG) != 0) {
                Util::CustomInclude repeatedInclude;
                const auto repeat = direct(request, name + ".direct-repeat", &repeatedInclude);
                const bool nativeDebugUnstable = baseline != repeat;
                observations.push_back({ {"rawDebugComparison", name}, {"productionVersusNativeEqual", returned == baseline},
                    {"nativeRepeatEqual", !nativeDebugUnstable}, {"baselineFNVEqual", identity == bytecodeIdentity(baseline)} });
                expect(returned == baseline || nativeDebugUnstable, name + ".raw-difference-qualified-by-native-repeat-control");
                debugContrast(returned, baseline, name + ".production-versus-direct");
                debugContrast(baseline, repeat, name + ".direct-repeat");
            } else {
                expect(returned == baseline && identity == bytecodeIdentity(baseline), name + ".original-DXBC-and-real-production-FNV-identical");
            }
            const auto returnedCompute = shader.as<ID3D11ComputeShader>();
            expect(dispatch(returned, name + ".returned-object", returnedCompute.get()) == std::array<std::uint32_t, 4>{99, 100, 101, 102}, name + ".returned-WARP-shader-executes");
            const auto warmBefore = threadCompilerCalls;
            Bytes warmBytes;
            std::uint64_t warmIdentity = 0;
            winrt::com_ptr<ID3D11DeviceChild> warm;
            warm.attach(Util::CompileShader(request.source.c_str(), userDefines, request.profile, request.entry, &warmIdentity, &warmBytes));
            expect(warm && threadCompilerCalls - warmBefore == (diskCache.enabled ? 0u : 1u), name + ".IsDiskCache-controls-real-warm-compiler-call");
            expect(warmBytes == returned && warmIdentity == identity, name + ".cold-warm-production-output-identical");
            const auto warmCompute = warm.as<ID3D11ComputeShader>();
            expect(dispatch(warmBytes, name + ".warm-object", warmCompute.get()) == std::array<std::uint32_t, 4>{99, 100, 101, 102}, name + ".warm-returned-WARP-shader-executes");
            const auto optionalBefore = threadCompilerCalls;
            Bytes bytecodeOnly;
            winrt::com_ptr<ID3D11DeviceChild> onlyBytes;
            onlyBytes.attach(Util::CompileShader(request.source.c_str(), userDefines, request.profile, request.entry, nullptr, &bytecodeOnly));
            std::uint64_t identityOnly = 0;
            winrt::com_ptr<ID3D11DeviceChild> onlyIdentity;
            onlyIdentity.attach(Util::CompileShader(request.source.c_str(), userDefines, request.profile, request.entry, &identityOnly, nullptr));
            expect(onlyBytes && onlyIdentity && bytecodeOnly == returned && identityOnly == identity, name + ".independently-requested-bytecode-and-identity");
            expect(threadCompilerCalls - optionalBefore == (diskCache.enabled ? 0u : 2u), name + ".optional-outputs-preserve-cache-policy");
        }
        diskCache.enabled = true;
        state.developer = false;
        state.enablePartialPrecision = false;
        state.enableAvoidFlowControl = false;
        auto failure = [&](const wchar_t* path, const char* profile, const std::string& name) {
            Bytes bytes{0xde, 0xad};
            std::uint64_t identity = ~std::uint64_t{0};
            winrt::com_ptr<ID3D11DeviceChild> result;
            result.attach(Util::CompileShader(path, userDefines, profile, "main", &identity, &bytes));
            expect(!result && bytes.empty() && identity == 0, name + ".failure-clears-both-production-outputs");
        };
        failure(L"Data\\Shaders\\absent.hlsl", "cs_5_0", "wiring-missing-source");
        failure(request.source.c_str(), "not_a_profile", "wiring-unsupported-profile");
        editInput(fs::absolute(request.source), "#include", "#error wiring failure fixture\n#include", false);
        failure(request.source.c_str(), "cs_5_0", "wiring-compile-failure");
        saveText(directory / "wiring.fixture-logs.json", Json(ShaderBytecodeCacheWiringFixture::logs).dump(2));
        globals::d3d::device = nullptr;
    }
    Request persistentRequest(const std::string& name, bool create)
    {
        if (create) return fixture(name);
        const auto base = directory / "fixtures" / name;
        return { base / "Data" / "Shaders" / "main.hlsl", base / "Data" / "Shaders", base / "cache" };
    }
    void persistent(const std::string& name, bool create, bool expectHit)
    {
        const auto request = persistentRequest(name, create);
        const auto result = cached(request, mode);
        if (expectHit) hit(result, mode); else miss(result, mode);
        compare(request, result, mode, 51);
    }
    void prepareProcessConcurrency()
    {
        const auto request = fixture("process-concurrent");
        const auto baseline = direct(request, mode);
        expect(dispatch(baseline, mode) == std::array<std::uint32_t, 4>{ 51, 52, 53, 54 }, "process-prepare.baseline-WARP");
        expect(!fs::exists(request.cache), "process-prepare.cache-still-cold");
    }
    void processWorker()
    {
        saveText(directory / (mode + ".ready"), "ready");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!fs::exists(directory / "process-start.gate")) {
            require(std::chrono::steady_clock::now() < deadline, "process concurrency gate timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const auto request = persistentRequest("process-concurrent", false);
        const auto result = cached(request, mode);
        expect(SUCCEEDED(result.compilation.result) && (result.compilation.cacheHit ? result.calls == 0 : result.calls == 1), mode + ".correct-compiler-count");
        compare(request, result, mode, 51);
    }
    int finish()
    {
        Json debug = Json::array();
        if (infoQueue) {
            for (UINT64 index = 0; index < infoQueue->GetNumStoredMessagesAllowedByRetrievalFilter(); ++index) {
                SIZE_T size = 0;
                check(infoQueue->GetMessage(index, nullptr, &size), "debug queue size failed");
                Bytes data(size);
                auto* message = reinterpret_cast<D3D11_MESSAGE*>(data.data());
                check(infoQueue->GetMessage(index, message, &size), "debug queue read failed");
                const std::string description(message->pDescription, message->DescriptionByteLength);
                debug.push_back({ {"severity", message->Severity}, {"id", message->ID}, {"description", description} });
                if (message->Severity == D3D11_MESSAGE_SEVERITY_WARNING) ++debugWarnings;
                if (message->Severity == D3D11_MESSAGE_SEVERITY_ERROR || message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION) ++debugErrors;
            }
            expect(debugErrors == 0 && debugWarnings == 0, "D3D11-debug-layer.no-errors-or-warnings");
        }
        saveText(directory / (mode + ".debug-layer.json"), Json{ {"enabled", debugLayer}, {"errors", debugErrors}, {"warnings", debugWarnings}, {"messages", debug} }.dump(2));
        saveText(directory / (mode + ".assertions.json"), assertions.dump(2));
        saveText(directory / (mode + ".observations.json"), observations.dump(2));
        saveText(directory / (mode + ".native-boundary-requests.json"), boundaryRequests.dump(2));
        saveText(directory / (mode + ".real-compiler-requests.json"), boundaryRequests.dump(2));
        saveText(directory / (mode + ".fixture-hashes.json"), mutations.dump(2));
        saveText(directory / (mode + ".summary.json"), Json{ {"mode", mode}, {"assertions", assertions.size()},
            {"failures", failures}, {"realCompilerCalls", compilerCalls.load()}, {"debugLayer", debugLayer},
            {"debugWarnings", debugWarnings}, {"debugErrors", debugErrors},
            {"productionCacheHeader", "CommunityShaders/src/Utils/ShaderBytecodeCache.h"},
            {"fullD3DCompileShaderWiringExecuted", mode == "wiring"} }.dump(2));
        std::cout << "ASSERTIONS=" << assertions.size() << " FAILURES=" << failures << " REAL_COMPILER_CALLS=" << compilerCalls.load()
            << " DEBUG_LAYER=" << debugLayer << " DEBUG_WARNINGS=" << debugWarnings << " DEBUG_ERRORS=" << debugErrors << '\n';
        return failures ? 2 : 0;
    }
};
int main(int argc, char** argv)
try {
    require(argc == 3, "usage: shader_bytecode_cache_probe <new-run-directory> <mode>");
    const std::string mode = argv[2];
    std::optional<CompilerBoundaryObserver> observer;
    if (mode != "identity-unobserved") observer.emplace();
    Harness harness(fs::absolute(argv[1]), mode);
    if (mode == "identity-unobserved") { /* Identity negative control has NO Detours transaction. */ }
    else if (mode == "sdk-compatibility") harness.group("SDK-compatibility", [&] { harness.sdkCompatibility(); });
    else if (mode == "suite") harness.suite();
    else if (mode == "wiring") harness.group("production-wiring", [&] { harness.wiring(); });
    else if (mode == "cross-cold") harness.persistent("cross-host", true, false);
    else if (mode == "cross-warm") harness.persistent("cross-host", false, true);
    else if (mode == "compiler-cold") harness.persistent("compiler-identity", true, false);
    else if (mode == "compiler-alternate") harness.persistent("compiler-identity", false, false);
    else if (mode == "compiler-alternate-warm") harness.persistent("compiler-identity", false, true);
    else if (mode == "process-prepare") harness.prepareProcessConcurrency();
    else if (mode.starts_with("process-worker-")) harness.processWorker();
    else if (mode == "process-warm") harness.persistent("process-concurrent", false, true);
    else throw std::runtime_error("unknown mode");
    return harness.finish();
} catch (const std::exception& error) {
    std::cerr << "FATAL " << error.what() << '\n';
    return 1;
}
