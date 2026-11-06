#include "../../CommunityShaders/src/Features/GPUParticlesVolumeAsset.h"
#include <iostream>
#include <functional>
#include <cstring>

namespace V = GPUParticlesVolumeAsset;
int checks = 0;
void Check(bool ok) { ++checks; if (!ok) throw std::runtime_error("check " + std::to_string(checks)); }
void Reject(const std::function<void()>& fn) { bool rejected = false; try { fn(); } catch (const std::runtime_error&) { rejected = true; } Check(rejected); }
void Put(std::vector<unsigned char>& b, std::size_t p, std::uint64_t n, int size = 4) { for (int i = 0; i < size; ++i) b[p + i] = static_cast<unsigned char>(n >> (8 * i)); }
void Float(std::vector<unsigned char>& b, std::size_t p, float f) { std::uint32_t n; std::memcpy(&n, &f, 4); Put(b, p, n); }
int main(int argc, char** argv) {
    try {
        if (argc != 2 && argc != 3) throw std::runtime_error("expected fixture directory and optional real cache");
        const auto path = std::filesystem::path(argv[1]) / "fixture.gpvol";
        std::vector<unsigned char> valid(176, 0);
        const char magic[8] = {'G','P','V','O','L',0,0,0};
        std::memcpy(valid.data(), magic, 8);
        Put(valid, 8, 1); Put(valid, 12, 128); Put(valid, 16, 1);
        Put(valid, 24, 2); Put(valid, 28, 3); Put(valid, 32, 4);
        Put(valid, 36, static_cast<std::uint32_t>(-2)); Put(valid, 40, 5); Put(valid, 44, static_cast<std::uint32_t>(-7)); Put(valid, 48, 48, 8);
        Float(valid, 60, 2); Float(valid, 72, -3); Float(valid, 96, 4);
        Float(valid, 104, 11); Float(valid, 108, 22); Float(valid, 112, 33); Float(valid, 116, 1);
        for (int i = 0; i < 24; ++i) Put(valid, 128 + i * 2, 0x3c00 + i, 2);
        auto write = [&](const auto& data) { std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char*>(data.data()), data.size()); if (!file) throw std::runtime_error("fixture write failed"); };
        write(valid);
        auto asset = V::Load(path);
        Check(asset.dimensions == std::array<std::uint32_t, 3>{2,3,4});
        Check(asset.indexMinimum == std::array<std::int32_t, 3>{-2,5,-7});
        Check(asset.indexToWorld[12] == 11 && asset.indexToWorld[1] == 2 && asset.indexToWorld[4] == -3);
        Check(asset.density.front() == 0x3c00 && asset.density.back() == 0x3c17);
        Check(asset.GpuBytes() == 48);
        Check(asset.IndexBoundsMinimum()[0] == -2.5 && asset.IndexBoundsMaximum()[2] == -3.5);
        auto bad = [&](std::size_t p, std::uint64_t n, int size = 4) { auto b = valid; Put(b, p, n, size); write(b); Reject([&] { V::Load(path); }); };
        bad(0, 0); bad(8, 2); bad(12, 127); bad(16, 2); bad(20, 1); bad(120, 1);
        bad(24, 0); bad(24, 2049); bad(24, 0xffffffff); bad(48, 47, 8); bad(48, ~std::uint64_t{0}, 8);
        bad(36, 0x7fffffff); bad(56, 0x7fc00000); bad(56, 0x7f800000); bad(60, 0); bad(68, 0x3f800000); bad(116, 0);
        bad(128, 0x7e00, 2); bad(128, 0x7c00, 2); bad(128, 0xbc00, 2);
        auto b = valid; b.pop_back(); write(b); Reject([&] { V::Load(path); });
        b = valid; b.push_back(0); write(b); Reject([&] { V::Load(path); });
        b.resize(32); write(b); Reject([&] { V::Load(path); });
        Reject([&] { V::Load(path.parent_path() / "missing.gpvol"); });
        for (auto p : {"../x.vdb", "a/../x.vdb", "/x.vdb", "C:/x.vdb", "C:x.vdb", "\\\\host\\x.vdb", "x.vdb:stream", "x.gpvol", "a//x.vdb", "a/./x.vdb", "CON.vdb", "a /x.vdb", "x.vdb.", "", "a\\..\\x.vdb"})
            Reject([&] { V::ValidateRelativeVdbPath(p); });
        Check(V::ValidateRelativeVdbPath("JangaFX\\CloudPack\\CLOUD.VDB") == "jangafx/cloudpack/cloud.vdb");
        Check(V::CachePath("Data/Volumes", "a/b.vdb") == std::filesystem::path("Data/Volumes/a/b.vdb.gpvol"));
        Check(V::EstimateGpuBytes({512,512,256}) == V::BudgetBytes);
        Reject([&] { V::EstimateGpuBytes({0xffffffff,0xffffffff,0xffffffff}); });
        V::SharedBudget budget;
        Check(budget.TryReserve("a.vdb", V::BudgetBytes));
        Check(budget.TryReserve("A.VDB", V::BudgetBytes));
        Check(!budget.TryReserve("b.vdb", 2));
        Check(budget.UsedBytes() == V::BudgetBytes);
        V::SharedBudget over;
        Check(!over.TryReserve("a.vdb", V::BudgetBytes + 2)); Check(over.UsedBytes() == 0);
        Check(over.TryReserve("a.vdb", 2)); Reject([&] { over.TryReserve("A.vdb", 4); });
        // A real exact-budget file exercises allocation and full payload validation.
        b = valid; b.resize(128);
        Put(b, 24, 512); Put(b, 28, 512); Put(b, 32, 256); Put(b, 48, V::BudgetBytes, 8);
        b.resize(static_cast<std::size_t>(128 + V::BudgetBytes), 0); write(b);
        { auto boundary = V::Load(path); Check(boundary.GpuBytes() == V::BudgetBytes); }
        Put(b, 32, 257); write(b); Reject([&] { V::Load(path); });
        // Python converter fixture: checks both sides agree on x-fast and half rounding.
        const auto converted = V::Load(path.parent_path() / "converted.vdb.gpvol");
        Check(converted.dimensions == std::array<std::uint32_t, 3>{2,3,4});
        Check(converted.indexMinimum == std::array<std::int32_t, 3>{-2,5,-7});
        Check(converted.density[0] == 0x3092 && converted.density[1] == 0x3f6e);
        Check(converted.indexToWorld[12] == 11 && converted.indexToWorld[1] == 2);
        if (argc == 3) {
            const auto real = V::Load(argv[2]);
            Check(!real.density.empty()); Check(real.GpuBytes() <= V::BudgetBytes);
            std::cout << "REAL_CACHE dimensions=" << real.dimensions[0] << ',' << real.dimensions[1] << ',' << real.dimensions[2]
                << " indexMinimum=" << real.indexMinimum[0] << ',' << real.indexMinimum[1] << ',' << real.indexMinimum[2]
                << " GPU_BYTES=" << real.GpuBytes() << '\n';
        }
        std::cout << "VOLUME_ASSET_CHECKS=" << checks << " PASS\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
