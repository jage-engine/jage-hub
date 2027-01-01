#include "new_project.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include "manual.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::size_t kTextChars = 400;

std::string text_member(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

std::vector<std::string> words_member(const j::Value& v, std::string_view key) {
    std::vector<std::string> out;
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    if (m == nullptr || m->type() != j::Type::Array) return out;
    for (const j::Value& e : m->as_array())
        if (e.type() == j::Type::String) out.push_back(clean_line(e.as_string(), 64));
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

}  // namespace

bool template_word(std::string_view id) noexcept {
    if (id.empty() || id.size() > 64 || id.front() == '-' || id.front() == '_') return false;
    return std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; });
}

std::vector<TemplateCard> read_templates(const j::Value& v, std::size_t limit, std::size_t* more) {
    std::vector<TemplateCard> out;
    if (more != nullptr) *more = 0;
    const j::Value* list = v.type() == j::Type::Object ? v.find("templates") : nullptr;
    if (list == nullptr || list->type() != j::Type::Array) return out;
    for (const j::Value& t : list->as_array()) {
        TemplateCard c;
        c.id = text_member(t, "id");
        if (!template_word(c.id) || std::any_of(out.begin(), out.end(), [&](const TemplateCard& o) { return o.id == c.id; })) continue;
        if (out.size() >= limit) {
            if (more != nullptr) ++*more;
            continue;
        }
        c.title = clean_line(text_member(t, "title"), 80);
        if (c.title.empty()) c.title = c.id;
        c.description = clean_line(text_member(t, "description"), kTextChars);
        c.thumbnail = text_member(t, "thumbnail");
        if (const j::Value* o = t.find("order"); o != nullptr && o->type() == j::Type::Int) c.order = o->as_int();
        c.tags = words_member(t, "tags");
        for (const std::string& p : words_member(t, "platforms"))
            if (!p.empty()) c.platforms.push_back(clean_word(p));
        if (const j::Value* b = t.find("builtin"); b != nullptr && b->type() == j::Type::Bool) c.builtin = b->as_bool();
        out.push_back(std::move(c));
    }
    return out;
}

std::string checked_thumbnail(std::string_view path, std::string_view engine_folder, std::string& refusal) {
    refusal.clear();
    if (path.empty()) return {};
    const std::string shown = clean_line(path, 2000);
    if (!platform::is_absolute(path) || lower(platform::extension(path)) != ".png") {
        refusal = "the template picture " + shown + " is no PNG file by its absolute path";
        return {};
    }
    const std::string resolved = platform::resolved_path(path), root = platform::resolved_path(engine_folder);
    if (resolved.empty() || !platform::exists(resolved)) {
        refusal = "the template picture " + shown + " is not there";
        return {};
    }
    // a FIFO or a device would block the loader that opens it
    if (!platform::is_regular_file(resolved)) {
        refusal = "the template picture " + shown + " is no file";
        return {};
    }
    if (root.empty() || !resolved.starts_with(root + "/")) {
        refusal = "the template picture " + shown + " lies outside that engine's folder " + clean_line(engine_folder, 2000);
        return {};
    }
    return resolved;
}

NewCheck read_new_check(const j::Value& v) {
    NewCheck c;
    if (const j::Value* ok = v.type() == j::Type::Object ? v.find("ok") : nullptr; ok != nullptr && ok->type() == j::Type::Bool) c.ok = ok->as_bool();
    c.error = clean_line(text_member(v, "error"), 2000);
    if (const j::Value* list = v.type() == j::Type::Object ? v.find("conflicts") : nullptr; list != nullptr && list->type() == j::Type::Array)
        for (const j::Value& f : list->as_array())
            if (f.type() == j::Type::String) c.conflicts.push_back(clean_line(f.as_string(), 400));
    // an answer that says no without a sentence still says no
    if (!c.ok && c.error.empty()) c.error = "the engine does not start a project there";
    return c;
}

LocationForm location_form(std::string_view text, platform::PathForm form) noexcept {
    if (text.empty()) return LocationForm::Empty;
    const auto slash = [&](char c) { return c == '/' || (form == platform::PathForm::Windows && c == '\\'); };
    if (text == "~" || (text.size() > 1 && text[0] == '~' && slash(text[1]))) return LocationForm::Home;
    if (form == platform::PathForm::Posix) return text[0] == '/' ? LocationForm::Full : LocationForm::Relative;
    if (text.size() >= 2 && slash(text[0]) && slash(text[1])) return LocationForm::Full;
    if (slash(text[0])) return LocationForm::RootRelative;
    const bool drive = text.size() >= 2 && text[1] == ':' && ((text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z'));
    if (drive) return text.size() >= 3 && slash(text[2]) ? LocationForm::Full : LocationForm::DriveRelative;
    return LocationForm::Relative;
}

bool resolve_location(std::string_view text, std::string_view home, std::string& out, std::string& refusal, platform::PathForm form) {
    out.clear();
    refusal.clear();
    const std::string shown = clean_line(text, 2000);
    switch (location_form(text, form)) {
    case LocationForm::Empty:
        return false;
    case LocationForm::Full:
        out = form == platform::host_path_form() ? platform::normalize(text) : std::string(text);
        return true;
    case LocationForm::Home:
        if (home.empty() || location_form(home, form) != LocationForm::Full) {
            refusal = shown + " names the home folder, which this system does not name: choose the folder by its full path";
            return false;
        }
        out = text.size() <= 2 ? std::string(home) : platform::join(home, text.substr(2));
        if (form == platform::host_path_form()) out = platform::normalize(out);
        return true;
    case LocationForm::DriveRelative:
        refusal = shown + " is relative to the current folder of drive " + std::string(1, text[0]) + ": choose the folder by its full path, such as " +
                  std::string(text.substr(0, 2)) + "/" + clean_line(text.substr(2), 2000);
        return false;
    case LocationForm::RootRelative:
        refusal = shown + " names no drive: choose the folder by its full path with its drive, such as C:" + shown;
        return false;
    case LocationForm::Relative:
        break;
    }
    refusal = shown + " is a relative path: choose the folder by its full path";
    return false;
}

std::string person_home() {
    std::string home;
#if defined(_WIN32)
    const bool found = platform::get_env("USERPROFILE", home);
#else
    const bool found = platform::get_env("HOME", home);
#endif
    if (!found || location_form(home) != LocationForm::Full) return {};
    return platform::normalize(home);
}

std::string project_target(std::string_view location, std::string_view name) {
    if (location.empty() || name.empty()) return {};
    return platform::normalize(platform::join(location, name));
}

std::string default_location() {
    const std::string home = person_home();
    return home.empty() ? std::string() : platform::normalize(platform::join(home, "JAGE Projects"));
}

std::string incomplete_text(std::string_view folder) {
    return clean_line(folder, 2000) + " may hold an incomplete project: JAGE Hub removed nothing, look at the folder before you use it again";
}

const InstalledEngineRef* new_project_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit, std::string& refusal) {
    return chosen_engine(engines, commit, refusal);
}

CreateResult create_project(std::string_view state, std::string_view home, const CreateRequest& request, const Limits& limits) {
    CreateResult out;
    out.template_id = request.template_id;
    std::string folder;
    if (!resolve_location(request.folder, person_home(), folder, out.refusal)) {
        if (out.refusal.empty()) out.refusal = "a project folder is needed";
        return out;
    }
    if (!template_word(request.template_id)) {
        out.refusal = "--template names no template id (lower-case letters, digits, - and _): " + clean_line(request.template_id, 80);
        return out;
    }
    const std::vector<InstalledEngineRef> engines = installed_engines(home);
    const InstalledEngineRef* engine = new_project_engine(engines, request.engine, out.refusal);
    if (engine == nullptr) return out;
    EngineClient client(EngineClient::program_of(home, engine->commit), limits, run_directory(state));
    (void)client.handshake_cached(state, engine->commit, EngineClient::manifest_sha256(home, engine->commit));
    const std::string label = "engine " + engine_text(*engine);
    if (const Gate g = client.gate("new"); !g.offered) {
        out.refusal = label + " " + g.sentence;
        return out;
    }
    Params p;
    p.name = request.name;
    p.folder = folder;
    p.template_id = request.template_id;
    const Answer a = client.query("new", p);
    if (!a.ok()) {
        out.refusal = a.sentence;
        // a refusal is the engine's, which removes what it wrote; any other end after the start may leave part of the project
        out.incomplete = a.started && a.failure == Failure::Broken;
        if (out.incomplete) out.folder = folder;
        return out;
    }
    out.ok = true;
    out.commit = engine->commit;
    out.version = engine->version;
    out.project = project_key(p.folder);
    out.name = clean_line(text_member(a.value, "name"), 200);
    if (out.name.empty()) out.name = clean_line(request.name, 200);
    core::emit(core::Severity::Info, "hub", "project new: " + label + " made " + out.project + " from the template " + request.template_id);
    ProjectEntry e;
    e.folder = out.project;
    e.name = out.name;
    e.commit = engine->commit;
    e.engine = engine->version;
    e.opened = request.open ? platform::wall_ns() / 1'000'000'000 : 0;
    if (!record_project(state, e)) core::emit(core::Severity::Warning, "hub", "project new: the project list stays as it is, " + out.project + " is not in it");
    if (!request.open) return out;
    std::string why;
    out.pid = client.open_editor(out.project, request.template_id, request.started_at_ms, why);
    if (out.pid == 0) {
        out.open_refusal = why;
        return out;
    }
    (void)record_editor(state, EditorRecord{engine->commit, out.project, out.pid, {}});
    return out;
}

}  // namespace jage::hub
