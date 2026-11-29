#pragma once

// Offline physical-file fixtures only. The game Mesh loader uses GPUParticlesMeshResources.h instead.
#include "GPUParticlesMeshResources.h"
#include <Windows.h>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace GPUParticlesMesh::Files
{
	using Asset::ErrorCode;
	using Asset::Fail;
	using Asset::Result;

	/** @brief Move-only Win32 asset handle; no write/delete access is ever requested. */
	class Handle
	{
	public:
		Handle() = default;
		explicit Handle(HANDLE value) : value_(value) {}
		Handle(const Handle&) = delete;
		Handle& operator=(const Handle&) = delete;
		Handle(Handle&& other) noexcept : value_(other.value_) { other.value_ = INVALID_HANDLE_VALUE; }
		Handle& operator=(Handle&& other) noexcept
		{
			if (this != &other) { Close(); value_ = other.value_; other.value_ = INVALID_HANDLE_VALUE; }
			return *this;
		}
		~Handle() { Close(); }
		HANDLE Get() const { return value_; }
	private:
		void Close() { if (value_ != INVALID_HANDLE_VALUE) { CloseHandle(value_); value_ = INVALID_HANDLE_VALUE; } }
		HANDLE value_ = INVALID_HANDLE_VALUE;
	};

	/** @brief Gets the final path of the opened object, not a lexical/canonical guess made before opening. */
	inline Result<std::wstring> FinalPath(HANDLE handle)
	{
		const DWORD needed = GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
		if (!needed || needed > 32768) return Fail(ErrorCode::Path, "Cannot resolve opened asset path");
		std::wstring result(needed, L'\0');
		const DWORD written = GetFinalPathNameByHandleW(handle, result.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
		if (!written || written >= needed) return Fail(ErrorCode::Path, "Opened asset path changed during resolution");
		result.resize(written);
		return result;
	}

	/** @brief Converts complete UTF-8 authored paths; invalid encoding is rejected, never substituted. */
	inline Result<std::wstring> WidePath(std::string_view path)
	{
		if (path.empty() || path.size() > 32760) return Fail(ErrorCode::Path, "Asset path length is invalid");
		const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()), nullptr, 0);
		if (!count) return Fail(ErrorCode::Path, "Asset path is not valid UTF-8");
		std::wstring result(static_cast<size_t>(count), L'\0');
		if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()), result.data(), count) != count)
			return Fail(ErrorCode::Path, "Asset path UTF-8 conversion failed");
		return result;
	}

	/** @brief One opened immutable-by-sharing asset; keeping it alive prevents replacement during import. */
	struct OpenedFile : Resources::Stream
	{
		Handle handle;
		uint64_t bytes = 0;
		BY_HANDLE_FILE_INFORMATION identity{};
		std::string reference;

		/** @brief Length of this offline fixture file. */
		uint64_t Size() const override { return bytes; }

		/** @brief Reads the bounded file via its already-validated handle, without reopening a path. */
		Result<std::string> ReadAll(uint64_t maximum) override
		{
			if (bytes > maximum || bytes > std::numeric_limits<size_t>::max() - 1)
				return Fail(ErrorCode::Limit, "Asset source exceeds byte budget");
			try {
				std::string text(static_cast<size_t>(bytes), '\0');
				LARGE_INTEGER origin{};
				if (!SetFilePointerEx(handle.Get(), origin, nullptr, FILE_BEGIN)) return Fail(ErrorCode::Path, "Cannot rewind asset handle");
				size_t position = 0;
				while (position < text.size()) {
					const auto chunk = static_cast<DWORD>(std::min<size_t>(text.size() - position, 1024 * 1024));
					DWORD read = 0;
					if (!ReadFile(handle.Get(), text.data() + position, chunk, &read, nullptr) || read != chunk)
						return Fail(ErrorCode::Syntax, "Asset source was truncated or unreadable");
					position += read;
				}
				BY_HANDLE_FILE_INFORMATION current{};
				if (!GetFileInformationByHandle(handle.Get(), &current) || current.nFileSizeHigh != identity.nFileSizeHigh ||
					current.nFileSizeLow != identity.nFileSizeLow || CompareFileTime(&current.ftLastWriteTime, &identity.ftLastWriteTime) != 0)
					return Fail(ErrorCode::Path, "Asset identity changed during import");
				return text;
			} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "Asset source allocation failed"); }
		}
	};

	/** @brief Physical content-root capability for offline fixtures, never the game resource namespace. */
	class ContentRoot : public Resources::Provider
	{
	public:
		ContentRoot(const ContentRoot&) = delete;
		ContentRoot& operator=(const ContentRoot&) = delete;
		ContentRoot(ContentRoot&&) = default;
		ContentRoot& operator=(ContentRoot&&) = default;

		/** @brief Pins and resolves the caller-authorized content directory without following authored absolute paths. */
		static Result<ContentRoot> Open(const std::filesystem::path& trustedRoot)
		{
			// Attribute-only handles do not enforce data-sharing constraints on directory rename.
			// FILE_LIST_DIRECTORY participates in sharing; omitting FILE_SHARE_DELETE pins this root.
			Handle root(CreateFileW(trustedRoot.c_str(), FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
				nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
			if (root.Get() == INVALID_HANDLE_VALUE) return Fail(ErrorCode::Path, "Cannot open authorized content root");
			BY_HANDLE_FILE_INFORMATION information{};
			if (!GetFileInformationByHandle(root.Get(), &information) || !(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				return Fail(ErrorCode::Path, "Authorized content root is not a directory");
			auto resolved = FinalPath(root.Get());
			if (!resolved) return std::unexpected(resolved.error());
			while (resolved->size() > 1 && (resolved->back() == L'\\' || resolved->back() == L'/')) resolved->pop_back();
			resolved->push_back(L'\\');
			return ContentRoot(std::move(root), std::move(*resolved));
		}

		/** @brief Opens a relative reference and rejects a physical reparse escape after opening the actual file. */
		Result<OpenedFile> OpenFile(std::string_view reference, uint64_t maximum) const
		{
			if (!Paths::SafeRelative(reference)) return Fail(ErrorCode::Path, "Unsafe relative asset reference");
			if (!RootIdentityMatches()) return Fail(ErrorCode::Path, "Authorized content root changed identity");
			auto relative = WidePath(reference);
			if (!relative) return std::unexpected(relative.error());
			std::replace(relative->begin(), relative->end(), L'/', L'\\');
			const auto fullPath = resolved_ + *relative;
			Handle file(CreateFileW(fullPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
				FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
			if (file.Get() == INVALID_HANDLE_VALUE) return Fail(ErrorCode::Path, "Cannot open relative asset source");
			auto final = FinalPath(file.Get());
			if (!final) return std::unexpected(final.error());
			if (!RootIdentityMatches()) return Fail(ErrorCode::Path, "Authorized content root changed during asset open");
			if (final->size() <= resolved_.size() || CompareStringOrdinal(final->data(), static_cast<int>(resolved_.size()),
				resolved_.data(), static_cast<int>(resolved_.size()), TRUE) != CSTR_EQUAL)
				return Fail(ErrorCode::Path, "Asset reparse target escapes authorized content root");
			OpenedFile result;
			if (!GetFileInformationByHandle(file.Get(), &result.identity) || (result.identity.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				return Fail(ErrorCode::Path, "Asset source is not a regular file");
			result.bytes = (uint64_t(result.identity.nFileSizeHigh) << 32) | result.identity.nFileSizeLow;
			if (result.bytes > maximum) return Fail(ErrorCode::Limit, "Asset source file byte limit exceeded");
			result.handle = std::move(file);
			result.reference = Paths::NormalizeRelative(reference);
			return result;
		}

		/** @brief Adapt a physical offline fixture to the loader's resource-stream boundary. */
		Result<std::unique_ptr<Resources::Stream>> OpenResource(std::string_view reference, uint64_t maximum) const override
		{
			auto file = OpenFile(reference, maximum);
			if (!file) return std::unexpected(file.error());
			return std::unique_ptr<Resources::Stream>(std::make_unique<OpenedFile>(std::move(*file)));
		}
	private:
		bool RootIdentityMatches() const
		{
			auto current = FinalPath(handle_.Get());
			if (!current) return false;
			while (current->size() > 1 && (current->back() == L'\\' || current->back() == L'/')) current->pop_back();
			current->push_back(L'\\');
			return current->size() == resolved_.size() && CompareStringOrdinal(current->data(), static_cast<int>(current->size()),
				resolved_.data(), static_cast<int>(resolved_.size()), TRUE) == CSTR_EQUAL;
		}
		ContentRoot(Handle handle, std::wstring resolved) : handle_(std::move(handle)), resolved_(std::move(resolved)) {}
		Handle handle_;
		std::wstring resolved_;
	};
}
