#include "settings.hpp"

#include <string>
#include <utility>

#include "jage/core/diagnostics.hpp"
#include "jage/platform/file.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

constexpr std::string_view kFormat = "jage-hub-settings";
constexpr std::int64_t kVersion = 1;

core::json::Value empty_settings() {
    core::json::Object o;
    o.emplace_back("format", core::json::Value(kFormat));
    o.emplace_back("version", core::json::Value(kVersion));
    return core::json::Value(std::move(o));
}

enum class FileState : unsigned char { Missing, Valid, Newer, Bad };

FileState load(const std::string& file, core::json::Value& out, std::string& why) {
    if (!platform::exists(file)) return FileState::Missing;
    std::string text;
    if (!platform::read_text(file, text)) { why = "it cannot be read"; return FileState::Bad; }
    core::json::ParseError error;
    if (!core::json::parse(text, out, error)) { why = error.message; return FileState::Bad; }
    const core::json::Value* format = out.type() == core::json::Type::Object ? out.find("format") : nullptr;
    const core::json::Value* version = out.type() == core::json::Type::Object ? out.find("version") : nullptr;
    if (format == nullptr || format->type() != core::json::Type::String || format->as_string() != kFormat) { why = "another format"; return FileState::Bad; }
    if (version == nullptr || version->type() != core::json::Type::Int || version->as_int() < 1) { why = "no version"; return FileState::Bad; }
    return version->as_int() > kVersion ? FileState::Newer : FileState::Valid;
}

void report_newer(const std::string& file) {
    static bool reported = false;
    if (reported) return;
    reported = true;
    core::emit(core::Severity::Warning, "hub", file + " was written by a newer JAGE Hub: this JAGE Hub leaves it as it is, starts with empty settings and saves none");
}

}  // namespace

std::string settings_path(std::string_view state) { return platform::join(state, "settings.json"); }

core::json::Value read_settings(std::string_view state) {
    const std::string file = settings_path(state);
    core::json::Value v;
    std::string why;
    switch (load(file, v, why)) {
        case FileState::Valid: return v;
        case FileState::Missing: break;
        case FileState::Newer: report_newer(file); break;
        case FileState::Bad:
            core::emit(core::Severity::Warning, "hub", file + " is not a settings file of JAGE Hub (" + why + "): the settings start empty, and the next write moves it to " + file + ".bad");
            break;
    }
    return empty_settings();
}

std::string last_page(const core::json::Value& settings) {
    const core::json::Value* page = settings.find("last_page");
    return page != nullptr && page->type() == core::json::Type::String ? page->as_string() : std::string();
}

bool check_feeds(const core::json::Value& settings) {
    const core::json::Value* v = settings.type() == core::json::Type::Object ? settings.find("check_feeds") : nullptr;
    return v == nullptr || v->type() != core::json::Type::Bool || v->as_bool();
}

bool write_setting(std::string_view state, std::string_view key, core::json::Value value) {
    const std::string file = settings_path(state);
    platform::FileLock lock;
    if (!lock_state_file(file, lock)) return false;
    core::json::Value settings;
    std::string why;
    switch (load(file, settings, why)) {
        case FileState::Valid: break;
        case FileState::Missing: settings = empty_settings(); break;
        case FileState::Newer: report_newer(file); return false;
        case FileState::Bad: {
            const std::string bad = file + ".bad";
            (void)platform::remove_file(bad);
            const bool moved = platform::rename(file, bad);
            core::emit(core::Severity::Warning, "hub", file + " is not a settings file of JAGE Hub (" + why + ")" + (moved ? ": moved to " + bad : ": it stays, since it cannot be moved"));
            if (!moved) return false;
            settings = empty_settings();
            break;
        }
    }
    settings.set(key, std::move(value));
    const std::string temp = platform::temp_sibling(file);
    if (!platform::write_text(temp, core::json::write(settings)) || !platform::replace_file(temp, file)) {
        (void)platform::remove_file(temp);
        core::emit(core::Severity::Warning, "hub", "cannot write " + file);
        return false;
    }
    return true;
}

}  // namespace jage::hub
