#pragma once
#include <cstdint>
// Test observer for actual callsites only. Does not implement/validate spdlog,
// production trace gating, elapsed time, or unwind logging. No allocations: the
// consumer deliberately injects std::bad_alloc and counts operator new calls.
namespace GPUParticlesReloadTrace {
inline uint64_t observedMarks = 0, observedScopes = 0, activeScopes = 0;
inline const char* lastMark = nullptr;
template<class... T> inline void Mark(const char* label, T&&...) noexcept { ++observedMarks; lastMark = label; }
struct Scope {
    explicit Scope(const char*) noexcept { ++observedScopes; ++activeScopes; }
    ~Scope() noexcept { --activeScopes; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
}
