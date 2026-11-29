#include "../../CommunityShaders/src/Features/GPUParticlesReloadTrace.h"
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/base_sink.h>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <type_traits>

namespace {
unsigned assertions = 0;
void Check(bool value, const char* message) { ++assertions; if (!value) throw std::runtime_error(message); }
struct RestoreLogger {
    std::shared_ptr<spdlog::logger> previous = spdlog::default_logger();
    ~RestoreLogger() { try { spdlog::set_default_logger(previous); } catch (...) {} }
};
struct ThrowingSink : spdlog::sinks::base_sink<std::mutex> {
    void sink_it_(const spdlog::details::log_msg&) override { throw std::runtime_error("diagnostic sink failure"); }
    void flush_() override { throw std::runtime_error("diagnostic flush failure"); }
};
}

int main() try {
    using namespace GPUParticlesReloadTrace;
    static_assert(std::is_nothrow_constructible_v<Scope, std::string_view> && std::is_nothrow_destructible_v<Scope>);
    RestoreLogger restore;
    std::ostringstream output;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
    auto logger = std::make_shared<spdlog::logger>("mesh-trace-memory", sink);
    logger->set_pattern("%v"); logger->set_level(spdlog::level::info); spdlog::set_default_logger(logger);
    Mark("disabled", 7); { Scope scope("disabled-scope"); }
    Check(output.str().empty(), "info level unexpectedly emits trace diagnostics");
    logger->set_level(spdlog::level::trace);
    Mark("checkpoint", 42); { Scope scope(std::string("owned-temporary-label")); }
    auto text = output.str();
    Check(text.find("checkpoint=checkpoint value=42") != std::string::npos, "checkpoint/value not recorded");
    Check(text.find("begin=owned-temporary-label") != std::string::npos, "scope begin missing");
    Check(text.find("end=owned-temporary-label elapsed_us=") != std::string::npos, "scope exit missing/label not owned");
    Check(text.find("unwinding=false") != std::string::npos, "normal scope exit misreported");
    try { Scope scope("unwinding"); throw std::runtime_error("original-operation"); }
    catch(const std::runtime_error& error) { Check(std::string(error.what()) == "original-operation", "observer changed operation exception"); }
    Check(output.str().find("unwinding=true") != std::string::npos, "unwinding not reported");
    auto broken = std::make_shared<spdlog::logger>("broken-sink", std::make_shared<ThrowingSink>());
    broken->set_level(spdlog::level::trace);
    broken->set_error_handler([](const std::string&) { throw std::runtime_error("diagnostic handler failure"); });
    spdlog::set_default_logger(broken);
    Mark("sink-failure", 9); { Scope scope("sink-failure"); }
    Check(true, "throwing sink escaped noexcept diagnostic boundary");
    spdlog::set_default_logger(nullptr);
    Mark("before-logger"); { Scope scope("before-logger"); }
    Check(true, "uninitialized logger boundary failed");
    spdlog::set_default_logger(logger);
    { Scope scope("held-logger"); spdlog::set_default_logger(nullptr); }
    Check(output.str().find("end=held-logger") != std::string::npos, "scope logger lifetime not retained");
    std::cout << "MESH_RELOAD_TRACE_ASSERTIONS=" << assertions << "\n";
    std::cout << "SCOPE=real spdlog memory/throwing sinks, trace gating and RAII; no game logging/performance claim\n";
    return 0;
} catch(const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
