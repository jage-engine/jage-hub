#include "state.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

#include "jage/core/diagnostics.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

struct LogSink {
    platform::AppendFile file;
    bool console = false;
};

LogSink& log_sink() {
    static LogSink sink;
    return sink;
}

const char* severity_name(core::Severity s) {
    switch (s) {
        case core::Severity::Trace: return "trace";
        case core::Severity::Info: return "info";
        case core::Severity::Warning: return "warning";
        case core::Severity::Error: return "error";
        case core::Severity::Fatal: return "fatal";
    }
    return "info";
}

void hub_sink(const core::Diagnostic& d, void* user) {
    LogSink& sink = *static_cast<LogSink*>(user);
    if (d.severity < core::Severity::Info) return;
    if (sink.file.is_open()) {
        const std::string line = log_stamp() + " " + severity_name(d.severity) + " " + std::string(d.subsystem) + ": " + std::string(d.message) + "\n";
        (void)sink.file.write(line);
    }
    if (sink.console && d.severity >= core::Severity::Warning)
        std::fprintf(stderr, "%.*s: %.*s\n", static_cast<int>(d.subsystem.size()), d.subsystem.data(), static_cast<int>(d.message.size()), d.message.data());
}

}  // namespace

std::string jage_folder() { return platform::engine_data_directory(); }

std::string named_state_directory() {
    std::string named;
    return platform::get_env("JAGE_HUB_STATE", named) ? named : std::string();
}

std::string state_directory() {
    const std::string named = named_state_directory();
    return named.empty() ? platform::join(jage_folder(), "hub") : named;
}

std::string log_path(std::string_view state) { return platform::join(platform::join(state, "logs"), "hub.log"); }

void rotate_log(std::string_view state) {
    const std::string log = log_path(state);
    if (!platform::exists(log)) return;
    const std::string prev = platform::join(platform::parent_path(log), "hub-prev.log");
    (void)platform::remove_file(prev);
    (void)platform::rename(log, prev);
}

void install_diagnostics(std::string_view state, bool console, bool rotate) {
    LogSink& sink = log_sink();
    sink.console = console;
    sink.file.close();
    const std::string log = log_path(state);
    const bool folders = platform::create_private_directories(state) && platform::create_private_directories(platform::parent_path(log));
    if (folders && rotate) rotate_log(state);
    if (!folders || !sink.file.open(log)) sink.file.close();
    core::set_diagnostic_sink(&hub_sink, &sink);
    if (!folders) core::emit(core::Severity::Warning, "hub", "cannot make " + std::string(state) + " a folder of its owner alone: this run writes no hub.log");
}

void close_log() { log_sink().file.close(); }

std::string log_stamp() {
    const std::int64_t now = platform::wall_ns();
    char utc[21];
    platform::format_utc(now, utc);
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "%.19s.%03dZ", utc, static_cast<int>((now / 1'000'000) % 1000));
    return stamp;
}

bool batch_run() {
    std::string batch;
    return platform::get_env("JAGE_BATCH", batch) && !batch.empty() && batch != "0";
}

bool lock_state_file(std::string_view file, platform::FileLock& lock) {
    const std::string path = std::string(file) + ".lock";
    (void)platform::create_directories(platform::parent_path(file));
    const std::int64_t until = platform::monotonic_ns() + 1'000'000'000;
    while (true) {
        bool busy = false;
        if (lock.acquire(path, &busy)) return true;
        if (!busy || platform::monotonic_ns() >= until) break;
        platform::sleep_ns(20'000'000);
    }
    core::emit(core::Severity::Warning, "hub", "another JAGE Hub process holds " + path + ": " + std::string(platform::file_name(file)) + " stays as it is");
    return false;
}

}  // namespace jage::hub
