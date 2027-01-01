#include "app/instance.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>

#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

constexpr std::string_view kFormat = "jage-hub-request";
constexpr std::size_t kStampDigits = 20;

// "<20 digits>-<pid><suffix>": the stamp of a request's or a writer's file name
bool name_stamp(std::string_view name, std::string_view suffix, std::int64_t& stamp) {
    if (name.size() <= kStampDigits + 1 + suffix.size() || !name.ends_with(suffix) || name[kStampDigits] != '-') return false;
    std::int64_t v = 0;
    for (std::size_t i = 0; i < kStampDigits; ++i) {
        if (name[i] < '0' || name[i] > '9') return false;
        if (v > (INT64_MAX - 9) / 10) return false;
        v = v * 10 + (name[i] - '0');
    }
    for (std::size_t i = kStampDigits + 1; i < name.size() - suffix.size(); ++i)
        if (name[i] < '0' || name[i] > '9') return false;
    stamp = v;
    return true;
}

bool remove_entry(const std::string& path, const platform::FileInfo& e) {
    if (e.directory && !e.link) return platform::remove_directory(path);
    return platform::remove_file(path) || platform::remove_directory(path);
}

}  // namespace

std::string instance_lock_path(std::string_view state) { return platform::join(state, "instance.lock"); }
std::string requests_directory(std::string_view state) { return platform::join(state, "requests"); }

bool make_state_directory(std::string_view state, std::string& error) {
    for (const std::string& dir : {std::string(state), requests_directory(state)}) {
        if (!platform::create_private_directories(dir)) {
            error = "cannot make " + dir + " a folder of its owner alone";
            return false;
        }
    }
    return true;
}

bool write_request(std::string_view state, const OpenRequest& request, std::string& file, std::string& error) {
    if (!make_state_directory(state, error)) return false;
    const std::string dir = requests_directory(state);
    char base[64];
    std::snprintf(base, sizeof base, "%020lld-%u", static_cast<long long>(platform::wall_ns()), static_cast<unsigned>(platform::current_process_id()));
    core::json::Object o;
    o.emplace_back("format", core::json::Value(kFormat));
    o.emplace_back("version", core::json::Value(std::int64_t{1}));
    o.emplace_back("command", core::json::Value("open"));
    o.emplace_back("page", core::json::Value(request.page));
    if (!request.project.empty()) o.emplace_back("project", core::json::Value(request.project));
    if (!request.engine.empty()) o.emplace_back("engine", core::json::Value(request.engine));
    if (request.uninstall) o.emplace_back("uninstall", core::json::Value(true));
    if (request.add_feed) o.emplace_back("add_feed", core::json::Value(true));
    const std::string text = core::json::write(core::json::Value(std::move(o)));
    const std::string part = platform::join(dir, std::string(base) + ".part");
    file = platform::join(dir, std::string(base) + ".json");
    if (!platform::create_private(part, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()))) {
        error = "cannot write " + part;
        return false;
    }
    if (!platform::rename(part, file)) {
        (void)platform::remove_file(part);
        error = "cannot write " + file;
        return false;
    }
    return true;
}

std::vector<OpenRequest> take_requests(std::string_view state) {
    std::vector<OpenRequest> out;
    const std::string dir = requests_directory(state);
    std::vector<platform::FileInfo> entries;
    if (!platform::list_directory(dir, entries)) return out;
    const std::int64_t now = platform::wall_ns();
    for (const platform::FileInfo& e : entries) {
        const std::string file = platform::join(dir, e.name);
        const bool plain = !e.directory && !e.link;
        std::int64_t stamp = 0;
        if (plain && name_stamp(e.name, ".part", stamp) && now - e.modified_ns < kPartLifeNs) continue;
        std::vector<std::uint8_t> bytes;
        const bool read = plain && name_stamp(e.name, ".json", stamp) && platform::read_owner_only_bounded(file, kMaxRequestBytes, bytes);
        if (!remove_entry(file, e)) core::emit(core::Severity::Warning, "hub", "cannot remove " + file + " from the request folder");
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        core::json::Value v;
        core::json::ParseError error;
        const core::json::Value* format = nullptr;
        if (!read || !core::json::parse(text, v, error) || (format = v.find("format")) == nullptr || format->type() != core::json::Type::String ||
            format->as_string() != kFormat) {
            core::emit(core::Severity::Warning, "hub", "removed " + file + ": it is no request of JAGE Hub");
            continue;
        }
        OpenRequest r;
        r.written_ns = stamp;
        if (const core::json::Value* page = v.find("page"); page != nullptr && page->type() == core::json::Type::String) r.page = page->as_string();
        if (const core::json::Value* project = v.find("project"); project != nullptr && project->type() == core::json::Type::String) r.project = project->as_string();
        if (const core::json::Value* engine = v.find("engine"); engine != nullptr && engine->type() == core::json::Type::String) r.engine = engine->as_string();
        for (const auto& [key, flag] : {std::pair<const char*, bool*>{"uninstall", &r.uninstall}, {"add_feed", &r.add_feed}})
            if (const core::json::Value* b = v.find(key); b != nullptr && b->type() == core::json::Type::Bool) *flag = b->as_bool();
        out.push_back(std::move(r));
    }
    return out;
}

bool take_start_request(std::string_view state, std::int64_t now_ns, OpenRequest& out) {
    bool found = false;
    for (OpenRequest& r : take_requests(state)) {
        if (now_ns - r.written_ns > kFreshRequestNs) {
            core::emit(core::Severity::Info, "hub", "open: dropped a request of " + std::to_string((now_ns - r.written_ns) / 1'000'000'000) + " s ago");
            continue;
        }
        out = std::move(r);
        found = true;
    }
    return found;
}

Forwarded forward_request(std::string_view state, const OpenRequest& request, platform::FileLock& lock, std::int64_t wait_ns, std::string& error) {
    std::string file;
#if defined(_WIN32)
    (void)::AllowSetForegroundWindow(ASFW_ANY);  // the person started this process: the running window may come to the front in its place
#endif
    if (!write_request(state, request, file, error)) return Forwarded::Failed;
    const std::int64_t until = platform::monotonic_ns() + wait_ns;
    while (true) {
        if (!platform::exists(file)) return Forwarded::Taken;
        bool busy = false;
        if (lock.acquire(instance_lock_path(state), &busy)) {
            (void)platform::remove_file(file);
            return Forwarded::TakeOver;
        }
        if (!busy) {
            (void)platform::remove_file(file);
            error = "cannot open " + instance_lock_path(state);
            return Forwarded::Failed;
        }
        if (platform::monotonic_ns() >= until) return Forwarded::Waiting;
        platform::sleep_ns(20'000'000);
    }
}

}  // namespace jage::hub
