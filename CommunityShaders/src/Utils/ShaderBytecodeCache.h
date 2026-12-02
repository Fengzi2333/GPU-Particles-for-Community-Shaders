#pragma once

#include <Windows.h>
#include <bcrypt.h>
#include <d3dcompiler.h>
#include <winrt/base.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace Util::ShaderBytecodeCache
{
	/** @brief The actual compiler result, including whether disk bytecode replaced a native compilation. */
	struct Compilation
	{
		HRESULT result{ E_FAIL };
		winrt::com_ptr<ID3DBlob> bytecode;
		winrt::com_ptr<ID3DBlob> diagnostics;
		bool cacheHit{};
		bool cacheStored{};
		std::string cacheReason;
		// Restored on disk hits as well as cold compilation for file-watcher wiring.
		std::vector<std::string> dependencies;
	};

	namespace Detail
	{
		inline constexpr size_t maximumFileBytes = 64 * 1024 * 1024;
		inline constexpr size_t maximumMetadataBytes = 2 * 1024 * 1024;
		inline constexpr size_t maximumDependencies = 4096;
		inline constexpr std::string_view magic{ "CSSBC02\0", 8 };

		inline std::string PathText(const std::filesystem::path& path)
		{
			const auto text = path.generic_u8string();
			return { reinterpret_cast<const char*>(text.data()), text.size() };
		}

		inline std::filesystem::path Canonical(const std::filesystem::path& path)
		{
			// Do NOT call std::filesystem::weakly_canonical here: on Windows it invokes
			// GetFinalPathNameByHandleW, which penetrates MO2 USVFS and resolves files
			// from separate mod folders to physical paths outside Data\Shaders, causing
			// Within() to reject them ("unavailable" / "compiled-without-persistence").
			// Lexical normalization resolves '.' and '..' against the logical absolute
			// path, preserving traversal protection while staying inside the USVFS view.
			auto normalized = std::filesystem::absolute(path).lexically_normal();
			if (normalized.has_relative_path() && normalized.filename().empty())
				normalized = normalized.parent_path();
			return normalized;
		}

		struct HashAlgorithm
		{
			BCRYPT_ALG_HANDLE handle{};
			ULONG objectBytes{};
			HashAlgorithm()
			{
				if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
					throw std::runtime_error("Cannot open SHA256 provider");
				ULONG received{};
				if (BCryptGetProperty(handle, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectBytes), sizeof(objectBytes), &received, 0) < 0 ||
					received != sizeof(objectBytes) || objectBytes == 0 || objectBytes > 1024 * 1024) {
					BCryptCloseAlgorithmProvider(handle, 0);
					throw std::runtime_error("Invalid SHA256 provider object size");
				}
			}
			~HashAlgorithm() { BCryptCloseAlgorithmProvider(handle, 0); }
			HashAlgorithm(const HashAlgorithm&) = delete;
			HashAlgorithm& operator=(const HashAlgorithm&) = delete;
		};

		inline std::string Hash(const void* data, size_t size)
		{
			if (size > (std::numeric_limits<ULONG>::max)())
				throw std::runtime_error("Shader cache hash input exceeds CNG limit");
			static const HashAlgorithm algorithm;
			std::vector<unsigned char> storage(algorithm.objectBytes);
			struct HashState
			{
				BCRYPT_HASH_HANDLE handle{};
				~HashState() { if (handle) BCryptDestroyHash(handle); }
			} state;
			std::array<unsigned char, 32> digest{};
			if (BCryptCreateHash(algorithm.handle, &state.handle, storage.data(), static_cast<ULONG>(storage.size()), nullptr, 0, 0) < 0 ||
				(size && BCryptHashData(state.handle, const_cast<PUCHAR>(static_cast<const unsigned char*>(data)), static_cast<ULONG>(size), 0) < 0) ||
				BCryptFinishHash(state.handle, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
				throw std::runtime_error("Shader cache SHA256 failed");
			constexpr char digits[] = "0123456789abcdef";
			std::string text;
			text.reserve(64);
			for (const auto value : digest) {
				text.push_back(digits[value >> 4]);
				text.push_back(digits[value & 15]);
			}
			return text;
		}

		// Deny writes/deletion while source bytes are fingerprinted and compiled.
		// This is a per-compilation lease, never a persistent/per-frame file lock.
		struct LockedInput
		{
			HANDLE handle{ INVALID_HANDLE_VALUE };
			std::vector<unsigned char> bytes;
			std::filesystem::path path;
			LockedInput() = default;
			LockedInput(const LockedInput&) = delete;
			LockedInput& operator=(const LockedInput&) = delete;
			LockedInput(LockedInput&& other) noexcept :
				handle(std::exchange(other.handle, INVALID_HANDLE_VALUE)), bytes(std::move(other.bytes)), path(std::move(other.path)) {}
			~LockedInput()
			{
				if (handle != INVALID_HANDLE_VALUE)
					CloseHandle(handle);
			}

			void Open(const std::filesystem::path& input, size_t maximum = maximumFileBytes)
			{
				path = Canonical(input);
				handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (handle == INVALID_HANDLE_VALUE)
					throw std::runtime_error("Shader cache input is missing, busy or unreadable");
				LARGE_INTEGER size{};
				if (!GetFileSizeEx(handle, &size) || size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > maximum)
					throw std::runtime_error("Shader cache input size is invalid");
				bytes.resize(static_cast<size_t>(size.QuadPart));
				DWORD read{};
				if (!bytes.empty() && (!ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) || read != bytes.size()))
					throw std::runtime_error("Shader cache input read failed");
			}
		};

		inline std::string CompilerIdentity()
		{
			// The loaded compiler cannot change within a process. Hash its real DLL,
			// not the plugin version or a tool filename/mtime approximation.
			static const std::string identity = [] {
				HMODULE module{};
				if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						reinterpret_cast<LPCWSTR>(&D3DCompileFromFile), &module))
					throw std::runtime_error("Cannot identify loaded HLSL compiler");
				// MSVC may take the address of an executable's import thunk. The
				// Windows SDK import library uses D3DCOMPILER_47; require its real
				// exports before hashing, never fingerprint an EXE as the compiler.
				if (!GetProcAddress(module, "D3DCompileFromFile") || !GetProcAddress(module, "D3DCompile"))
					module = GetModuleHandleW(L"d3dcompiler_47.dll");
				if (!module || !GetProcAddress(module, "D3DCompileFromFile") || !GetProcAddress(module, "D3DCompile"))
					throw std::runtime_error("Cannot resolve actual HLSL compiler exports");
				std::wstring path(32768, L'\0');
				const DWORD count = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
				if (count == 0 || count >= path.size())
					throw std::runtime_error("Cannot resolve loaded HLSL compiler");
				path.resize(count);
				LockedInput file;
				file.Open(path);
				return PathText(std::filesystem::weakly_canonical(file.path)) + ":" + Hash(file.bytes.data(), file.bytes.size());
			}();
			return identity;
		}

		inline bool Within(const std::filesystem::path& path, const std::filesystem::path& root)
		{
			auto value = path.begin();
			for (auto part = root.begin(); part != root.end(); ++part, ++value) {
				if (value == path.end() || _wcsicmp(value->c_str(), part->c_str()) != 0)
					return false;
			}
			return value != path.end();
		}

		inline std::filesystem::path ResolveInclude(const std::filesystem::path& root, const std::string& name,
			const std::filesystem::path& base = {})
		{
			if (name.empty() || name.size() > 32768)
				throw std::runtime_error("Invalid shader cache include name");
			const std::filesystem::path relative(name);
			if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory())
				throw std::runtime_error("Shader cache include is not root-relative");
			const auto path = Canonical((base.empty() ? root : base) / relative);
			if (!Within(path, root))
				throw std::runtime_error("Shader cache include escapes the include root");
			return path;
		}

		class TrackingInclude final : public ID3DInclude
		{
		public:
			TrackingInclude(ID3DInclude& includeHandler, std::filesystem::path includeDirectory,
				std::filesystem::path baseDirectory = {}) :
				delegate(includeHandler), root(std::move(includeDirectory)), base(std::move(baseDirectory)) {}

			HRESULT Open(D3D_INCLUDE_TYPE type, LPCSTR name, LPCVOID parent, LPCVOID* data, UINT* size) override
			{
				// Preserve the caller's original include lookup and exact returned bytes.
				// An unsupported include disables persistence, not HLSL compilation.
				LockedInput input;
				try {
					if (leases.size() >= maximumDependencies)
						throw std::runtime_error("Too many shader cache dependencies");
					input.Open(ResolveInclude(root, name ? name : "", base));
				} catch (...) {
					cacheable = false;
				}
				const HRESULT result = delegate.Open(type, name, parent, data, size);
				if (SUCCEEDED(result) && cacheable) {
					try {
						if (input.bytes.size() != *size || (*size && std::memcmp(input.bytes.data(), *data, *size) != 0))
							throw std::runtime_error("Shader include bytes changed while compiling");
						dependencies.push_back({ { "name", name }, { "path", PathText(input.path) }, { "sha256", Hash(*data, *size) } });
						std::vector<unsigned char>().swap(input.bytes);
						leases.push_back(std::move(input));
					} catch (...) {
						cacheable = false;
					}
				}
				return result;
			}

			HRESULT Close(LPCVOID data) override { return delegate.Close(data); }
			bool cacheable{ true };
			nlohmann::json dependencies = nlohmann::json::array();

		private:
			ID3DInclude& delegate;
			std::filesystem::path root;
			std::filesystem::path base;
			std::vector<LockedInput> leases;
		};

		inline winrt::com_ptr<ID3DBlob> Blob(const void* bytes, size_t size)
		{
			winrt::com_ptr<ID3DBlob> blob;
			winrt::check_hresult(D3DCreateBlob(size, blob.put()));
			if (size)
				std::memcpy(blob->GetBufferPointer(), bytes, size);
			return blob;
		}

		inline bool Load(const std::filesystem::path& file, const std::string& key, const std::string& sourceHash,
			const std::filesystem::path& includeRoot, Compilation& output, const std::filesystem::path& includeBaseDirectory = {})
		{
			try {
				LockedInput input;
				input.Open(file, maximumFileBytes + maximumMetadataBytes + 128);
				const auto& bytes = input.bytes;
				if (bytes.size() < 12 + 64 + 4 || std::memcmp(bytes.data(), magic.data(), magic.size()) != 0)
					return false;
				const size_t payloadSize = bytes.size() - 64;
				if (Hash(bytes.data(), payloadSize) != std::string(reinterpret_cast<const char*>(bytes.data() + payloadSize), 64))
					return false;
				uint32_t metadataSize{};
				std::memcpy(&metadataSize, bytes.data() + 8, sizeof(metadataSize));
				if (metadataSize > maximumMetadataBytes || metadataSize > payloadSize - 12)
					return false;
				const auto metadata = nlohmann::json::parse(bytes.begin() + 12, bytes.begin() + 12 + metadataSize, nullptr, false);
				if (!metadata.is_object() || metadata.at("version") != 2 || metadata.at("key") != key || metadata.at("source_sha256") != sourceHash)
					return false;
				const auto& dependencies = metadata.at("dependencies");
				if (!dependencies.is_array() || dependencies.size() > maximumDependencies)
					return false;
				std::vector<LockedInput> leases;
				std::vector<std::string> validatedDependencies;
				for (const auto& dependency : dependencies) {
					LockedInput dependencyFile;
					dependencyFile.Open(ResolveInclude(includeRoot, dependency.at("name").get<std::string>(), includeBaseDirectory));
					if (PathText(dependencyFile.path) != dependency.at("path").get<std::string>() ||
						Hash(dependencyFile.bytes.data(), dependencyFile.bytes.size()) != dependency.at("sha256").get<std::string>())
						return false;
					validatedDependencies.push_back(PathText(dependencyFile.path));
					std::vector<unsigned char>().swap(dependencyFile.bytes);
					leases.push_back(std::move(dependencyFile));
				}
				const size_t offset = 12 + metadataSize;
				const size_t size = payloadSize - offset;
				if (size < 4 || size > maximumFileBytes || std::memcmp(bytes.data() + offset, "DXBC", 4) != 0)
					return false;
				auto bytecode = Blob(bytes.data() + offset, size);
				const auto diagnostics = metadata.at("diagnostics").get<std::string>();
				if (!diagnostics.empty() && diagnostics.back() != '\0')
					return false;
				auto messages = diagnostics.empty() ? winrt::com_ptr<ID3DBlob>{} : Blob(diagnostics.data(), diagnostics.size());
				output.bytecode = std::move(bytecode);
				output.diagnostics = std::move(messages);
				output.result = S_OK;
				output.cacheHit = true;
				output.cacheReason = "hit";
				output.dependencies = std::move(validatedDependencies);
				return true;
			} catch (...) {
				return false;
			}
		}

		inline bool Store(const std::filesystem::path& file, const std::string& key, const std::string& sourceHash,
			const TrackingInclude& include, const Compilation& compilation)
		{
			std::filesystem::path temporary;
			HANDLE handle = INVALID_HANDLE_VALUE;
			bool stored = false;
			bool ownsTemporary = false;
			try {
				const auto bytecodeSize = compilation.bytecode->GetBufferSize();
				if (bytecodeSize > maximumFileBytes)
					return false;
				const auto diagnosticSize = compilation.diagnostics ? compilation.diagnostics->GetBufferSize() : 0;
				if (diagnosticSize > maximumMetadataBytes)
					return false;
				const std::string diagnostics = diagnosticSize ? std::string(static_cast<const char*>(compilation.diagnostics->GetBufferPointer()), diagnosticSize) : std::string{};
				const auto metadata = nlohmann::json{ { "version", 2 }, { "key", key }, { "source_sha256", sourceHash },
					{ "dependencies", include.dependencies }, { "diagnostics", diagnostics } }.dump();
				if (metadata.size() > maximumMetadataBytes)
					return false;
				const auto metadataSize = static_cast<uint32_t>(metadata.size());
				std::vector<unsigned char> bytes(12 + metadata.size() + bytecodeSize);
				std::memcpy(bytes.data(), magic.data(), magic.size());
				std::memcpy(bytes.data() + 8, &metadataSize, sizeof(metadataSize));
				std::memcpy(bytes.data() + 12, metadata.data(), metadata.size());
				std::memcpy(bytes.data() + 12 + metadata.size(), compilation.bytecode->GetBufferPointer(), bytecodeSize);
				const auto digest = Hash(bytes.data(), bytes.size());
				bytes.insert(bytes.end(), digest.begin(), digest.end());
				std::filesystem::create_directories(file.parent_path());
				static std::atomic<uint64_t> sequence{};
				temporary = file;
				temporary += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(sequence.fetch_add(1));
				handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (handle == INVALID_HANDLE_VALUE)
					throw std::runtime_error("Cannot create shader cache entry");
				ownsTemporary = true;
				DWORD written{};
				if (!WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || written != bytes.size() || !FlushFileBuffers(handle))
					throw std::runtime_error("Cannot write shader cache entry");
				CloseHandle(handle);
				handle = INVALID_HANDLE_VALUE;
				stored = MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
			} catch (...) {
				// An inaccessible disk cache must not prevent an otherwise valid shader.
			}
			if (handle != INVALID_HANDLE_VALUE)
				CloseHandle(handle);
			if (!stored && ownsTemporary)
				DeleteFileW(temporary.c_str()); // only our own uncommitted temporary file
			return stored;
		}
	}

	/**
	 * @brief Reuse validated HLSL DXBC, or compile the exact dependency-leased source bytes.
	 * @details Actual active includes are leased and hashed using the caller's unchanged include handler.
	 * Enabled caching freezes top-level bytes for D3DCompile; uncached fallback retains D3DCompileFromFile.
	 * Disabled/unavailable/corrupt caches never suppress compilation, and compiler failures are never cached.
	 * @param source Original source spelling passed unchanged to D3DCompileFromFile.
	 * @param macros Complete ordered macro list, including the terminating null entry.
	 * @param entryPoint HLSL entry point.
	 * @param target Shader model profile.
	 * @param flags Exact D3D compiler flags.
	 * @param include Existing root-relative include handler; its lookup semantics are not replaced.
	 * @param enabled Whether the existing disk-cache setting permits reads and writes.
	 * @param directory Cache directory owned by the existing Data/ShaderCache lifecycle.
	 * @param includeRoot Safety boundary for shader sources and resolved dependencies.
	 * @param includeBaseDirectory Existing handler's resolution base; empty retains the root-relative custom-pass contract.
	 */
	inline Compilation Compile(const std::filesystem::path& source, const D3D_SHADER_MACRO* macros,
		const char* entryPoint, const char* target, UINT flags, ID3DInclude& include, bool enabled,
		const std::filesystem::path& directory = L"Data\\ShaderCache\\CustomShaders",
		const std::filesystem::path& includeRoot = L"Data\\Shaders",
		const std::filesystem::path& includeBaseDirectory = {})
	{
		Compilation output;
		std::string key;
		std::string sourceHash;
		std::filesystem::path root;
		std::filesystem::path base;
		std::filesystem::path cacheFile;
		Detail::LockedInput sourceInput;
		std::unique_lock<std::mutex> compilationLock;
		if (enabled) {
			try {
				sourceInput.Open(source);
				root = Detail::Canonical(includeRoot);
				if (!Detail::Within(sourceInput.path, root))
					throw std::runtime_error("Shader source is outside the include root");
				if (!includeBaseDirectory.empty()) {
					base = Detail::Canonical(includeBaseDirectory);
					if (_wcsicmp(base.c_str(), root.c_str()) != 0 && !Detail::Within(base, root))
						throw std::runtime_error("Shader include base is outside the include root");
				}
				nlohmann::json definitions = nlohmann::json::array();
				if (macros) {
					for (size_t i = 0; macros[i].Name; ++i) {
						if (i >= 1024)
							throw std::runtime_error("Too many shader cache macros");
						definitions.push_back({ { "name", macros[i].Name }, { "value", macros[i].Definition ? nlohmann::json(macros[i].Definition) : nlohmann::json(nullptr) } });
					}
				}
				auto identity = nlohmann::json{ { "format", "CS-CustomShaderCache-v2" }, { "compiler", Detail::CompilerIdentity() },
					{ "source", Detail::PathText(sourceInput.path) }, { "source_spelling", Detail::PathText(source) }, { "include_root", Detail::PathText(root) },
					{ "entry", entryPoint ? entryPoint : "" }, { "target", target ? target : "" }, { "flags", flags }, { "macros", definitions } };
				// Preserve existing custom-pass keys; main shaders additionally qualify their original include base.
				if (!base.empty())
					identity["include_base"] = Detail::PathText(base);
				const auto request = identity.dump();
				key = Detail::Hash(request.data(), request.size());
				sourceHash = Detail::Hash(sourceInput.bytes.data(), sourceInput.bytes.size());
				cacheFile = directory / (key + ".cache");
				static std::array<std::mutex, 64> locks;
				compilationLock = std::unique_lock(locks[static_cast<unsigned char>(key.front()) % locks.size()]);
				if (Detail::Load(cacheFile, key, sourceHash, root, output, base))
					return output;
				output.cacheReason = "miss";
			} catch (...) {
				enabled = false;
				output.cacheReason = "unavailable";
			}
		} else {
			output.cacheReason = "disabled";
		}

		if (enabled) {
			Detail::TrackingInclude tracked(include, root, base);
			// Compile the exact leased top-level bytes, not a second resolution of
			// the original path (whose directory aliases can change independently).
			const auto sourceName = winrt::to_string(source.native());
			output.result = D3DCompile(sourceInput.bytes.data(), sourceInput.bytes.size(), sourceName.c_str(), macros, &tracked,
				entryPoint, target, flags, 0, output.bytecode.put(), output.diagnostics.put());
			for (const auto& dependency : tracked.dependencies)
				output.dependencies.push_back(dependency.at("path").get<std::string>());
			if (SUCCEEDED(output.result) && output.bytecode && tracked.cacheable)
				output.cacheStored = Detail::Store(cacheFile, key, sourceHash, tracked, output);
			if (SUCCEEDED(output.result) && !output.cacheStored)
				output.cacheReason = "compiled-without-persistence";
		} else {
			output.result = D3DCompileFromFile(source.c_str(), macros, &include, entryPoint, target, flags, 0, output.bytecode.put(), output.diagnostics.put());
		}
		return output;
	}
}
