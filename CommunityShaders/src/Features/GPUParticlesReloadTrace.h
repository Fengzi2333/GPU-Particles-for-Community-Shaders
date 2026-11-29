#pragma once

#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <spdlog/spdlog.h>

/** @brief Trace-level diagnostics for the existing Ribbon reload/resource checkpoints.
 * Uses the project's logger, without a second sink, file, forced flush or GPU query.
 * Normal info-level operation does not format messages or sample the clock.
 */
namespace GPUParticlesReloadTrace
{
    /** @brief Records a named checkpoint and optional count when trace logging is enabled.
     * Logging failure must never turn a resource diagnostic into a game exception.
     */
    inline void Mark(std::string_view phase, std::uint64_t value = 0) noexcept
    {
        try {
            auto logger = spdlog::default_logger();
            if (logger && logger->should_log(spdlog::level::trace))
                logger->log(spdlog::level::trace, "[GPU Particles] reload checkpoint={} value={}", phase, value);
        } catch (...) {
            // The observer cannot change the producer's success/failure semantics.
        }
    }

    /** @brief Measures a checkpoint scope only for an explicitly enabled trace logger.
     * Owns its label and logger for the scope lifetime and reports exception unwinding.
     */
    class Scope
    {
    public:
        /** @brief Starts optional tracing without adding a failure path to the operation. */
        explicit Scope(std::string_view phase) noexcept
        {
            try {
                auto logger = spdlog::default_logger();
                if (!logger || !logger->should_log(spdlog::level::trace)) return;
                phase_ = phase;
                logger_ = std::move(logger);
                exceptions_ = std::uncaught_exceptions();
                started_ = std::chrono::steady_clock::now();
                logger_->log(spdlog::level::trace, "[GPU Particles] reload begin={}", phase_);
            } catch (...) { logger_.reset(); }
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        Scope(Scope&&) = delete;
        Scope& operator=(Scope&&) = delete;

        /** @brief Reports elapsed microseconds; never flushes or throws from teardown. */
        ~Scope() noexcept
        {
            if (!logger_) return;
            try {
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - started_).count();
                logger_->log(spdlog::level::trace, "[GPU Particles] reload end={} elapsed_us={} unwinding={}",
                    phase_, elapsed, std::uncaught_exceptions() > exceptions_);
            } catch (...) {
                // Preserve the original exception if this scope is unwinding.
            }
        }
    private:
        std::shared_ptr<spdlog::logger> logger_;
        std::string phase_;
        std::chrono::steady_clock::time_point started_{};
        int exceptions_ = 0;
    };
}
