#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// GPVOL v1: LE 128-byte header, then x-fast R16_FLOAT density (no mipmaps).
// 0 magic[8]="GPVOL\0\0\0"; 8 version u32=1; 12 headerBytes u32=128;
// 16 format u32=1; 20 flags u32=0; 24 dimensions[3] u32;
// 36 indexMinimum[3] i32; 48 payloadBytes u64; 56 indexToWorld[16] f32;
// 120 reserved[8]=0. No checksum in v1. Unknown fields/flags are rejected.
// Source coordinates/units are preserved; caller MUST supply source-to-game mapping.
namespace GPUParticlesVolumeAsset
{
    inline constexpr std::uint64_t BudgetBytes = 128ull * 1024 * 1024;

    /// Estimate a single mip R16F 3D texture; validates D3D11 axis limits before multiplying.
    inline std::uint64_t EstimateGpuBytes(const std::array<std::uint32_t, 3>& dimensions)
    {
        std::uint64_t bytes = 2;
        for (auto dimension : dimensions) {
            if (dimension == 0 || dimension > 2048) throw std::runtime_error("GPVOL dimension outside [1,2048]");
            if (bytes > (std::numeric_limits<std::uint64_t>::max)() / dimension) throw std::runtime_error("GPVOL byte count overflow");
            bytes *= dimension;
        }
        return bytes;
    }

    struct Asset
    {
        std::array<std::uint32_t, 3> dimensions{};
        std::array<std::int32_t, 3> indexMinimum{};
        std::array<float, 16> indexToWorld{};  // row vector, row major; original index space
        std::vector<std::uint16_t> density;  // raw IEEE 754 binary16, x fastest

        /// GPU resource bytes, excluding driver allocation overhead.
        [[nodiscard]] std::uint64_t GpuBytes() const { return EstimateGpuBytes(dimensions); }
        /// Half-voxel edges, not center coordinates. Transform all 8 corners for world bounds.
        [[nodiscard]] std::array<double, 3> IndexBoundsMinimum() const
        {
            return {indexMinimum[0] - 0.5, indexMinimum[1] - 0.5, indexMinimum[2] - 0.5};
        }
        /// Exclusive upper edge in original index space, preserving crop offset.
        [[nodiscard]] std::array<double, 3> IndexBoundsMaximum() const
        {
            return {double(indexMinimum[0]) + dimensions[0] - 0.5, double(indexMinimum[1]) + dimensions[1] - 0.5, double(indexMinimum[2]) + dimensions[2] - 0.5};
        }
    };

    /// Validate a path relative to Data/Volumes; returns case-folded slash-separated sharing key.
    /// Rejects Windows aliases/ADS/UNC/drives and traversal on every host OS.
    inline std::string ValidateRelativeVdbPath(std::string_view path)
    {
        if (path.empty()) throw std::runtime_error("volume path is empty");
        std::string key;
        for (unsigned char ch : path) {
            if (ch < 32 || ch >= 127 || ch == ':' || ch == '"' || ch == '<' || ch == '>' || ch == '|' || ch == '?' || ch == '*')
                throw std::runtime_error("volume path contains forbidden character");
            key.push_back(ch == '\\' ? '/' : char(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch));
        }
        std::size_t start = 0;
        while (start <= key.size()) {
            const auto end = key.find('/', start);
            const auto part = key.substr(start, end == std::string::npos ? end : end - start);
            if (part.empty() || part == "." || part == ".." || part.front() == ' ' || part.back() == ' ' || part.back() == '.')
                throw std::runtime_error("volume path is absolute, ambiguous or traverses directories");
            const auto stem = part.substr(0, part.find('.'));
            if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
                (stem.size() == 4 && (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt") && stem[3] >= '0' && stem[3] <= '9'))
                throw std::runtime_error("volume path uses a reserved device name");
            if (end == std::string::npos) break;
            start = end + 1;
        }
        if (key.size() < 5 || key.substr(key.size() - 4) != ".vdb") throw std::runtime_error("volume path must reference a relative .vdb");
        return key;
    }

    /// Resolve the offline sidecar. Root must be the trusted Data/Volumes directory.
    /// Deployment must not place symlinks/reparse points escaping that trusted root.
    inline std::filesystem::path CachePath(const std::filesystem::path& volumesRoot, std::string_view relativeVdb)
    {
        return volumesRoot / (ValidateRelativeVdbPath(relativeVdb) + ".gpvol");
    }

    /// Session-level accounting: each canonical relative path is charged once, no eviction/fallback.
    class SharedBudget
    {
        std::map<std::string, std::uint64_t> entries;
        std::uint64_t used = 0;
    public:
        /// False rejects the affected emitter; repeated paths must agree on allocation size.
        bool TryReserve(std::string_view relativeVdb, std::uint64_t bytes)
        {
            const auto key = ValidateRelativeVdbPath(relativeVdb);
            if (bytes == 0 || bytes % 2 != 0) throw std::runtime_error("invalid volume GPU byte count");
            if (const auto it = entries.find(key); it != entries.end()) {
                if (it->second != bytes) throw std::runtime_error("shared volume size changed");
                return true;
            }
            if (bytes > BudgetBytes - used) return false;
            entries.emplace(key, bytes);
            used += bytes;
            return true;
        }
        /// Total unique R16F texture bytes, not source file or driver overhead.
        [[nodiscard]] std::uint64_t UsedBytes() const { return used; }
    };

    namespace Detail
    {
        inline std::uint64_t Read(const unsigned char* p, unsigned count)
        {
            std::uint64_t value = 0;
            for (unsigned i = 0; i < count; ++i) value |= std::uint64_t(p[i]) << (i * 8);
            return value;
        }
        inline void ValidateTransform(const std::array<float, 16>& m)
        {
            for (float value : m) if (!std::isfinite(value)) throw std::runtime_error("GPVOL transform is not finite");
            if (m[3] != 0 || m[7] != 0 || m[11] != 0 || m[15] != 1) throw std::runtime_error("GPVOL transform is not affine");
            const double determinant = double(m[0]) * (double(m[5]) * m[10] - double(m[6]) * m[9]) -
                double(m[1]) * (double(m[4]) * m[10] - double(m[6]) * m[8]) + double(m[2]) * (double(m[4]) * m[9] - double(m[5]) * m[8]);
            if (determinant == 0) throw std::runtime_error("GPVOL transform is singular");
        }
    }

    /// Load and validate a little-endian sidecar without PCH, Windows headers or graphics libraries.
    /// Throws runtime_error for all malformed or over-budget assets; no normalization/downsampling.
    inline Asset Load(const std::filesystem::path& path)
    {
        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) throw std::runtime_error("cannot open GPVOL: " + path.string());
        const auto length = file.tellg();
        if (length < 128) throw std::runtime_error("GPVOL truncated header");
        file.seekg(0);
        std::array<unsigned char, 128> header{};
        if (!file.read(reinterpret_cast<char*>(header.data()), header.size())) throw std::runtime_error("GPVOL header read failed");
        const auto read = [&](std::size_t p, unsigned n = 4) { return Detail::Read(header.data() + p, n); };
        const unsigned char magic[8] = {'G', 'P', 'V', 'O', 'L', 0, 0, 0};
        if (std::memcmp(header.data(), magic, 8) != 0) throw std::runtime_error("GPVOL bad magic");
        if (read(8) != 1 || read(12) != 128 || read(16) != 1 || read(20) != 0 || read(120, 8) != 0)
            throw std::runtime_error("GPVOL unsupported version/header/format/flags/reserved");
        Asset result;
        for (std::size_t i = 0; i < 3; ++i) {
            result.dimensions[i] = static_cast<std::uint32_t>(read(24 + 4 * i));
            const auto bits = static_cast<std::uint32_t>(read(36 + 4 * i));
            std::memcpy(&result.indexMinimum[i], &bits, 4);
        }
        const auto bytes = result.GpuBytes();
        if (bytes > BudgetBytes) throw std::runtime_error("GPVOL exceeds 128 MiB GPU budget");
        if (read(48, 8) != bytes || static_cast<std::uint64_t>(length) != 128 + bytes)
            throw std::runtime_error("GPVOL payload length mismatch/truncated/trailing data");
        for (std::size_t i = 0; i < 3; ++i) {
            const auto maximum = std::int64_t(result.indexMinimum[i]) + result.dimensions[i] - 1;
            if (maximum > (std::numeric_limits<std::int32_t>::max)()) throw std::runtime_error("GPVOL index bounds overflow");
        }
        for (std::size_t i = 0; i < 16; ++i) {
            const auto bits = static_cast<std::uint32_t>(read(56 + 4 * i));
            std::memcpy(&result.indexToWorld[i], &bits, 4);
        }
        Detail::ValidateTransform(result.indexToWorld);
        result.density.resize(static_cast<std::size_t>(bytes / 2));
        // Decode in bounded chunks: no second full-volume CPU allocation, host endian independent.
        std::array<unsigned char, 8192> chunk{};
        std::size_t offset = 0;
        while (offset < result.density.size()) {
            const auto count = (std::min)(chunk.size() / 2, result.density.size() - offset);
            if (!file.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(count * 2))) throw std::runtime_error("GPVOL truncated density");
            for (std::size_t i = 0; i < count; ++i) {
                const auto half = static_cast<std::uint16_t>(Detail::Read(chunk.data() + i * 2, 2));
                if ((half & 0x7c00) == 0x7c00 || ((half & 0x8000) != 0 && (half & 0x7fff) != 0))
                    throw std::runtime_error("GPVOL density is non-finite or negative");
                result.density[offset + i] = half;
            }
            offset += count;
        }
        // Detect growth after the initial file size check as well.
        if (file.peek() != std::char_traits<char>::eof()) throw std::runtime_error("GPVOL trailing data");
        return result;
    }
}
