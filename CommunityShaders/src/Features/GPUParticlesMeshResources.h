#pragma once

#include "GPUParticlesMeshAsset.h"
#include <limits>
#include <memory>
#include <stdexcept>

namespace GPUParticlesMesh::Resources
{
	/** @brief One owned resource stream; names and backend selection belong to Skyrim, not the OS filesystem.
	 * Payload ceilings bound caller-owned bytes. Skyrim's internal open/decompression/cache allocations
	 * have no capacity contract here; consumers must not accumulate streams or claim Size() bounds them.
	 */
	class Stream
	{
	public:
		virtual ~Stream() = default;
		/** @brief Advertised resource length, checked before allocating a consumer buffer. */
		virtual uint64_t Size() const = 0;
		/** @brief Read bounded bytes from this same stream, rejecting short reads and length changes. */
		virtual Asset::Result<std::string> ReadAll(uint64_t maximum) = 0;
	};

	/** @brief Explicit resource namespace injected into the loader; offline fixtures implement the same boundary. */
	class Provider
	{
	public:
		virtual ~Provider() = default;
		/** @brief Open a safe Data-relative resource under a byte ceiling, without selecting a physical directory. */
		virtual Asset::Result<std::unique_ptr<Stream>> OpenResource(std::string_view reference, uint64_t maximum) const = 0;
	};

	/** @brief Bounded adapter for BSResourceNiBinaryStream; the template also exercises the exact adapter with offline streams. */
	template<class BinaryStream>
	class EngineProvider final : public Provider
	{
		class Resource final : public Stream
		{
			BinaryStream stream_;
			uint64_t bytes_ = 0;
		public:
			explicit Resource(const std::string& name) : stream_(name)
			{
				if (Good()) bytes_ = stream_.stream->totalSize;
			}
			bool Good() const { return stream_.good() && bool(stream_.stream); }
			uint64_t Size() const override { return bytes_; }
			Asset::Result<std::string> ReadAll(uint64_t maximum) override
			{
				using namespace Asset;
				if (bytes_ > maximum || bytes_ > std::numeric_limits<size_t>::max() - 1 || bytes_ > UINT32_MAX)
					return Fail(ErrorCode::Limit, "Engine resource source exceeds byte budget");
				if (!Good() || stream_.stream->totalSize != bytes_) return Fail(ErrorCode::Path, "Engine resource length changed before read");
				try {
					// NiBinaryStream::seek is relative and signed 32-bit. Rewind without a narrowing overflow.
					while (const uint32_t position = stream_.tell()) {
						const auto step = std::min<uint32_t>(position, INT32_MAX);
						stream_.seek(-static_cast<int32_t>(step));
						if (stream_.tell() != position - step) return Fail(ErrorCode::Path, "Cannot rewind engine resource stream");
					}
					std::string content(static_cast<size_t>(bytes_), '\0');
					size_t position = 0;
					while (position < content.size()) {
						const auto chunk = static_cast<uint32_t>(std::min<size_t>(content.size() - position, 1024 * 1024));
						if (!stream_.read(content.data() + position, chunk) || stream_.tell() != position + chunk)
							return Fail(ErrorCode::Syntax, "Engine resource source was truncated or unreadable");
						position += chunk;
					}
					if (!Good() || stream_.stream->totalSize != bytes_) return Fail(ErrorCode::Path, "Engine resource length changed during read");
					return content;
				} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "Engine resource source allocation failed"); }
				catch (const std::length_error&) { return Fail(ErrorCode::Limit, "Engine resource source length is not representable"); }
			}
		};
	public:
		/** @brief Use Skyrim's resource name resolver; no CreateFile, final-path query or physical same-root condition. */
		Asset::Result<std::unique_ptr<Stream>> OpenResource(std::string_view reference, uint64_t maximum) const override
		{
			using namespace Asset;
			if (!Paths::SafeRelative(reference)) return Fail(ErrorCode::Path, "Unsafe relative engine resource reference");
			try {
				auto name = Paths::NormalizeRelative(reference);
				std::replace(name.begin(), name.end(), '/', '\\');
				auto resource = std::make_unique<Resource>(name);
				if (!resource->Good()) return Fail(ErrorCode::Path, "Cannot open Skyrim resource stream");
				if (resource->Size() > maximum) return Fail(ErrorCode::Limit, "Engine resource source file byte limit exceeded");
				return std::unique_ptr<Stream>(std::move(resource));
			} catch (const std::bad_alloc&) { return Fail(ErrorCode::Memory, "Engine resource stream allocation failed"); }
		}
	};

	/** @brief Construct the game provider backed only by RE::BSResourceNiBinaryStream; unavailable in offline builds. */
	std::shared_ptr<Provider> CreateEngineProvider();
}
