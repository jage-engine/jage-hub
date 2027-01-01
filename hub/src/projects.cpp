#include "projects.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "process_identity.hpp"
#include "project_file.hpp"
#include "public_source.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kFormat = "jage-hub-projects";
constexpr std::int64_t kVersion = 1;
constexpr std::size_t kMinCommit = 7;
constexpr std::size_t kNameChars = 200;

enum class FileState : unsigned char { Missing, Valid, Newer, Bad };

std::string text_member(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

FileState load(const std::string& file, std::vector<ProjectEntry>& out, std::string& why) {
    out.clear();
    if (!platform::exists(file)) return FileState::Missing;
    std::string text;
    if (!platform::read_text(file, text)) { why = "it cannot be read"; return FileState::Bad; }
    j::Value v;
    j::ParseError error;
    if (!j::parse(text, v, error)) { why = error.message; return FileState::Bad; }
    if (v.type() != j::Type::Object || text_member(v, "format") != kFormat) { why = "another format"; return FileState::Bad; }
    const j::Value* version = v.find("version");
    if (version == nullptr || version->type() != j::Type::Int || version->as_int() < 1) { why = "no version"; return FileState::Bad; }
    if (version->as_int() > kVersion) return FileState::Newer;
    const j::Value* list = v.find("projects");
    if (list == nullptr || list->type() != j::Type::Array) { why = "no projects"; return FileState::Bad; }
    for (const j::Value& e : list->as_array()) {
        ProjectEntry p;
        p.folder = text_member(e, "folder");
        if (p.folder.empty() || !platform::is_absolute(p.folder)) continue;
        p.name = clean_line(text_member(e, "name"), kNameChars);
        p.engine = clean_word(text_member(e, "engine"));
        p.commit = text_member(e, "commit");
        if (!commit_word(p.commit)) p.commit.clear();
        if (const j::Value* o = e.find("opened"); o != nullptr && o->type() == j::Type::Int) p.opened = o->as_int();
        out.push_back(std::move(p));
    }
    return FileState::Valid;
}

std::string write_list(const std::vector<ProjectEntry>& list) {
    j::Array rows;
    for (const ProjectEntry& p : list) {
        j::Object o;
        o.emplace_back("folder", j::Value(p.folder));
        o.emplace_back("name", j::Value(p.name));
        o.emplace_back("engine", j::Value(p.engine));
        o.emplace_back("commit", j::Value(p.commit));
        o.emplace_back("opened", j::Value(p.opened));
        rows.emplace_back(std::move(o));
    }
    j::Object doc;
    doc.emplace_back("format", j::Value(kFormat));
    doc.emplace_back("version", j::Value(kVersion));
    doc.emplace_back("projects", j::Value(std::move(rows)));
    return j::write(j::Value(std::move(doc)));
}

void report_newer(const std::string& file) {
    core::emit(core::Severity::Warning, "hub", file + " was written by a newer JAGE Hub: this JAGE Hub reads its projects as none and leaves the file as it is");
}

bool same_folder(std::string_view a, std::string_view b) {
#if defined(_WIN32)
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
#else
    return a == b;
#endif
}

// Changes the list under its lock: `edit` returns false to leave the file as it is.
template <typename Edit>
bool edit_list(std::string_view state, Edit edit) {
    const std::string file = projects_path(state);
    if (!platform::create_private_directories(state)) {
        core::emit(core::Severity::Warning, "hub", "cannot make " + std::string(state) + " a folder of its owner alone: " + file + " stays as it is");
        return false;
    }
    platform::FileLock lock;
    if (!lock_state_file(file, lock)) return false;
    std::vector<ProjectEntry> list;
    std::string why;
    switch (load(file, list, why)) {
        case FileState::Valid:
        case FileState::Missing: break;
        case FileState::Newer: report_newer(file); return false;
        case FileState::Bad: {
            const std::string bad = file + ".bad";
            (void)platform::remove_file(bad);
            const bool moved = platform::rename(file, bad);
            core::emit(core::Severity::Warning, "hub", file + " is no project list of JAGE Hub (" + why + ")" + (moved ? ": moved to " + bad + ", the list starts empty" : ": it stays, since it cannot be moved"));
            if (!moved) return false;
            list.clear();
            break;
        }
    }
    if (!edit(list)) return false;
    const std::string temp = platform::temp_sibling(file);
    if (!platform::write_text(temp, write_list(list)) || !platform::replace_file(temp, file)) {
        (void)platform::remove_file(temp);
        core::emit(core::Severity::Warning, "hub", "cannot write " + file);
        return false;
    }
    return true;
}

std::string last_component(std::string_view folder) {
    const std::string n = platform::normalize(folder);
    return std::string(platform::file_name(n));
}

std::int64_t now_seconds() { return platform::wall_ns() / 1'000'000'000; }

}  // namespace

std::string projects_path(std::string_view state) { return platform::join(state, "projects.json"); }

std::string project_key(std::string_view folder) {
    const std::string plain = platform::normalize(folder);
    std::string_view head = plain;
    std::string rest;
    while (true) {
        if (const std::string resolved = platform::resolved_path(head); !resolved.empty()) return rest.empty() ? resolved : platform::join(resolved, rest);
        const std::string_view up = platform::parent_path(head);
        if (up.empty() || up == head) return plain;
        const std::string_view leaf = platform::file_name(head);
        rest = rest.empty() ? std::string(leaf) : platform::join(leaf, rest);
        head = up;
    }
}

std::vector<ProjectEntry> read_projects(std::string_view state) {
    const std::string file = projects_path(state);
    std::vector<ProjectEntry> list;
    std::string why;
    switch (load(file, list, why)) {
        case FileState::Valid: return list;
        case FileState::Missing: break;
        case FileState::Newer: report_newer(file); break;
        case FileState::Bad:
            core::emit(core::Severity::Warning, "hub", file + " is no project list of JAGE Hub (" + why + "): the list reads empty, and the next write moves it to " + file + ".bad");
            break;
    }
    return {};
}

const ProjectEntry* find_project(const std::vector<ProjectEntry>& list, std::string_view folder) {
    const std::string key = project_key(folder);
    for (const ProjectEntry& p : list)
        if (same_folder(p.folder, key)) return &p;
    return nullptr;
}

bool record_project(std::string_view state, ProjectEntry entry) {
    entry.folder = project_key(entry.folder);
    return edit_list(state, [&](std::vector<ProjectEntry>& list) {
        std::erase_if(list, [&](const ProjectEntry& p) { return same_folder(p.folder, entry.folder); });
        list.insert(list.begin(), entry);
        if (list.size() > kMaxProjects) list.resize(kMaxProjects);
        return true;
    });
}

bool forget_project(std::string_view state, std::string_view folder) {
    const std::string key = project_key(folder);
    const std::string plain = platform::normalize(folder);
    return edit_list(state, [&](std::vector<ProjectEntry>& list) {
        const std::size_t before = list.size();
        std::erase_if(list, [&](const ProjectEntry& p) { return same_folder(p.folder, key) || same_folder(p.folder, plain); });
        return list.size() != before;
    });
}

std::string engine_home() { return build::export_home(); }

namespace {
struct IdentityModule { std::string name, version, commit; };
std::vector<IdentityModule> identity_modules(std::string_view folder, std::string_view commit) {
    std::vector<IdentityModule> out;
    std::string text;
    j::Value identity;
    j::ParseError why;
    if (modules_key(commit).empty() || !platform::read_text(platform::join(folder, build::kEngineIdentity), text) || !j::parse(text, identity, why) || identity.type() != j::Type::Object) return out;
    const j::Value* modules = identity.find("modules");
    if (text_member(identity, "commit") != commit || modules == nullptr || modules->type() != j::Type::Array) return out;
    for (const j::Value& entry : modules->as_array()) {
        if (entry.type() != j::Type::Object) continue;
        IdentityModule m{clean_line(text_member(entry, "name"), 64), clean_word(text_member(entry, "version")), clean_word(text_member(entry, "commit"))};
        if (!m.name.empty()) out.push_back(std::move(m));
    }
    return out;
}
}  // namespace

std::string module_names(std::string_view folder, std::string_view commit) {
    std::string names;
    for (const IdentityModule& m : identity_modules(folder, commit)) {
        names += (names.empty() ? "" : ", ") + m.name + (m.version.empty() ? "" : " " + m.version);
        if (m.version.find('-') != std::string::npos && !m.commit.empty()) names += " " + m.commit.substr(0, kMinCommit);
    }
    return names;
}

std::vector<std::string> module_set(std::string_view folder, std::string_view commit) {
    std::vector<std::string> names;
    for (IdentityModule& m : identity_modules(folder, commit)) names.push_back(std::move(m.name));
    std::sort(names.begin(), names.end());
    return names;
}

std::string module_words(std::string_view commit, std::string_view modules) {
    if (modules_key(commit).empty()) return {};
    if (modules.empty()) return " with modules";
    std::string names(modules);
    if (const std::size_t last = names.rfind(", "); last != std::string::npos) names.replace(last, 2, " and ");
    return " with " + names;
}

std::string engine_text(std::string_view version, std::string_view commit, std::string_view modules) {
    const std::string words = module_words(commit, modules), named = version.empty() ? std::string() : clean_word(version);
    if (commit.empty()) return named;
    const std::string digits = clean_word(commit.substr(0, commit.find("-m")).substr(0, 12));
    return named.empty() ? digits + words : named + words + " (" + digits + ")";
}

std::string engine_text(const InstalledEngineRef& engine) { return engine_text(engine.version, engine.commit, engine.modules); }

std::string modules_of(const std::vector<InstalledEngineRef>& engines, std::string_view commit) {
    for (const InstalledEngineRef& e : engines)
        if (e.commit == commit) return e.modules;
    return {};
}

std::vector<InstalledEngineRef> installed_engines(std::string_view home) {
    std::vector<build::InstalledEngine> found;
    std::vector<std::string> problems;
    std::string error;
    std::vector<InstalledEngineRef> out;
    if (!build::list_engines(home, found, problems, error)) {
        core::emit(core::Severity::Warning, "hub", "cannot list the engines of " + std::string(home) + ": " + error);
        return out;
    }
    for (const std::string& p : problems) core::emit(core::Severity::Warning, "hub", "an engine folder of " + std::string(home) + " is skipped: " + p);
    for (const build::InstalledEngine& x : found)
        out.push_back(InstalledEngineRef{x.manifest.engine_commit, clean_word(x.manifest.engine_version), x.folder, x.current, module_names(x.folder, x.manifest.engine_commit)});
    std::stable_sort(out.begin(), out.end(), [](const InstalledEngineRef& a, const InstalledEngineRef& b) {
        bool valid = true;
        const int c = build::compare_engine_versions(a.version, b.version, valid);
        if (valid && c != 0) return c > 0;
        return a.commit < b.commit;
    });
    return out;
}

bool commit_word(std::string_view word) noexcept {
    if (const std::size_t modules = word.find("-m"); modules != std::string_view::npos) {
        if (word.size() - modules != 14 || word.find_first_not_of("0123456789abcdef", modules + 2) != std::string_view::npos) return false;
        word = word.substr(0, modules);
    }
    if (word.size() < kMinCommit || word.size() > 40) return false;
    for (const char c : word)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    return true;
}

const InstalledEngineRef* find_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit) {
    if (!commit_word(commit)) return nullptr;
    // a whole name first: an engine with modules has its commit's digits before its own part
    for (const InstalledEngineRef& e : engines)
        if (e.commit == commit) return &e;
    const InstalledEngineRef* found = nullptr;
    for (const InstalledEngineRef& e : engines) {
        if (!same_commit(e.commit, commit)) continue;
        if (found != nullptr) return nullptr;
        found = &e;
    }
    return found;
}

std::string ambiguous_commit(std::string_view word, const std::vector<std::string>& commits, std::string_view what) {
    std::string list;
    for (std::size_t i = 0; i < commits.size(); ++i) list += (i == 0 ? "" : i + 1 == commits.size() ? " and " : ", ") + clean_word(commits[i]);
    return "the commit " + clean_word(word) + " names " + std::to_string(commits.size()) + " " + std::string(what) + ": " + list;
}

const InstalledEngineRef* find_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit, std::string_view version, std::string* ambiguous) {
    ProjectFile pin;
    pin.commit = std::string(commit);
    pin.version = std::string(version);
    // a development version names no engine without its commit
    if (commit.empty() && version.find('-') != std::string_view::npos) return nullptr;
    const InstalledEngineRef* one = nullptr;
    std::vector<std::string> hits;
    for (const InstalledEngineRef& e : engines)
        if (pin_answer(pin, e.version, e.commit, 0) == PinAnswer::Named) {
            one = &e;
            hits.push_back(e.commit);
        }
    if (hits.size() < 2) return one;
    if (ambiguous != nullptr) *ambiguous = ambiguous_commit(commit.empty() ? version : commit, hits, "installed engines");
    return nullptr;
}

const InstalledEngineRef* find_engine_word(const std::vector<InstalledEngineRef>& engines, std::string_view word, std::string& refusal) {
    refusal.clear();
    std::vector<std::string> hits;
    const InstalledEngineRef* found = nullptr;
    for (const InstalledEngineRef& e : engines)
        if (e.commit == word) return &e;
    for (const InstalledEngineRef& e : engines)
        if (same_commit(e.commit, word)) {
            hits.push_back(e.commit);
            found = &e;
        }
    if (hits.size() == 1) return found;
    refusal = hits.empty() ? "no engine of commit " + clean_word(word) + " is installed" : ambiguous_commit(word, hits, "installed engines");
    return nullptr;
}

const InstalledEngineRef* current_engine(const std::vector<InstalledEngineRef>& engines) {
    for (const InstalledEngineRef& e : engines)
        if (e.current) return &e;
    return nullptr;
}

std::string engine_label(std::string_view home, const InstalledEngineRef& engine) {
    return "engine " + engine_text(engine) + " at " + EngineClient::program_of(home, engine.commit);
}

EngineClient engine_client(std::string_view state, std::string_view home, const InstalledEngineRef& engine) {
    EngineClient client(EngineClient::program_of(home, engine.commit), Limits{}, run_directory(state));
    (void)client.handshake_cached(state, engine.commit, EngineClient::manifest_sha256(home, engine.commit));
    return client;
}

namespace {

std::string editors_path(std::string_view state) { return platform::join(state, "editors.json"); }

std::vector<EditorRecord> read_editors(const std::string& file) {
    std::vector<EditorRecord> out;
    std::string text;
    j::Value v;
    j::ParseError perr;
    if (!platform::read_text(file, text) || !j::parse(text, v, perr) || v.type() != j::Type::Object) return out;
    const j::Value* list = v.find("editors");
    if (list == nullptr || list->type() != j::Type::Array) return out;
    for (const j::Value& e : list->as_array()) {
        const j::Value* c = e.type() == j::Type::Object ? e.find("commit") : nullptr;
        const j::Value* p = e.type() == j::Type::Object ? e.find("project") : nullptr;
        const j::Value* pid = e.type() == j::Type::Object ? e.find("pid") : nullptr;
        if (c == nullptr || p == nullptr || pid == nullptr || c->type() != j::Type::String || p->type() != j::Type::String || pid->type() != j::Type::Int || pid->as_int() <= 0 ||
            pid->as_int() > 0xFFFFFFFFll)
            continue;
        out.push_back(EditorRecord{c->as_string(), p->as_string(), static_cast<std::uint32_t>(pid->as_int()), text_member(e, "started")});
    }
    return out;
}

// A freed id soon names another process. A record without a start time is judged by the program: one of the engine it names.
bool editor_runs(const EditorRecord& e) {
    if (!platform::process_alive(e.pid)) return false;
    if (!e.started.empty()) return process_started(e.pid) == e.started;
    return process_program(e.pid).find("/" + e.commit + "/engine/") != std::string::npos;
}

}  // namespace

bool record_editor(std::string_view state, const EditorRecord& editor) {
    const std::string file = editors_path(state);
    if (!platform::create_private_directories(state)) return false;
    platform::FileLock lock;
    if (!lock_state_file(file, lock)) return false;
    std::vector<EditorRecord> list = read_editors(file);
    std::erase_if(list, [&](const EditorRecord& e) { return e.pid == editor.pid || !editor_runs(e); });
    list.push_back(editor);
    list.back().started = process_started(editor.pid);
    j::Array rows;
    for (const EditorRecord& e : list) {
        j::Object row{{"commit", j::Value(e.commit)}, {"project", j::Value(e.project)}, {"pid", j::Value(static_cast<std::int64_t>(e.pid))}};
        if (!e.started.empty()) row.emplace_back("started", j::Value(e.started));
        rows.emplace_back(std::move(row));
    }
    const std::string temp = platform::temp_sibling(file);
    if (!platform::write_text(temp, j::write(j::Value(j::Object{{"format", j::Value("jage-hub-editors")}, {"version", j::Value(std::int64_t{1})}, {"editors", j::Value(std::move(rows))}}))) ||
        !platform::replace_file(temp, file)) {
        (void)platform::remove_file(temp);
        core::emit(core::Severity::Warning, "hub", "cannot write " + file);
        return false;
    }
    return true;
}

std::vector<EditorRecord> running_editors(std::string_view state, std::string_view commit) {
    std::vector<EditorRecord> out;
    for (EditorRecord& e : read_editors(editors_path(state)))
        if ((commit.empty() || e.commit == commit) && editor_runs(e)) out.push_back(std::move(e));
    return out;
}

std::string_view modules_key(std::string_view commit) noexcept {
    const std::size_t at = commit.find("-m");
    return at == std::string_view::npos ? std::string_view() : commit.substr(at);
}

bool lists_engine(const build::FeedEntry& e, std::string_view system, bool core) {
    if (e.kind != build::kKindEngine || !commit_word(e.engine_commit)) return false;
    const std::string listed = std::string(system) + (modules_key(e.engine_commit).empty() ? "" : "-modules");
    return e.platform == listed || (core && e.platform == listed + "-" + std::string(build::kEngineCore));
}

namespace {
EngineOffer select_offer(std::string_view home, std::string_view commit, std::string_view version, std::string_view feed,
                         const std::vector<build::FeedSource>& sources) {
    EngineOffer out;
    const std::string which = engine_text(version, commit);
    std::string error;
    if (!feed.empty() && std::none_of(sources.begin(), sources.end(), [&](const auto& source) { return source.name == feed; })) {
        out.refusal = "there is no feed " + clean_word(feed);
        return out;
    }
    const std::string system(core::build_platform());
    ProjectFile pin;
    pin.commit = std::string(commit);
    pin.version = std::string(version);
    std::vector<std::string> named;
    std::string silent;
    for (const build::FeedSource& source : sources) {
        if (!feed.empty() && source.name != feed) continue;
        build::FeedView view;
        if (!read_source_view(home, source, view, error)) {
            silent += (silent.empty() ? "" : "; ") + source.name + ": " + clean_line(error, 400);
            continue;
        }
        for (const build::FeedIndex& index : view.classes)
            for (const build::FeedEntry& e : index.packages) {
                if (!lists_engine(e, system, true) || pin_answer(pin, e.engine_version, e.engine_commit, 0) != PinAnswer::Named) continue;
                if (std::find(named.begin(), named.end(), e.engine_commit) == named.end()) named.push_back(e.engine_commit);
                std::string none;
                if (!out.feed.empty() || build::choose_engine(index.packages, e.engine_commit, none) == nullptr) continue;
                out.feed = source.name;
                out.version = e.engine_version;
                out.commit = e.engine_commit;
            }
    }
    if (named.size() > 1) out.refusal = ambiguous_commit(commit.empty() ? version : commit, named, "engines of the feeds");
    else if (!out.feed.empty()) return out;
    else if (!silent.empty()) out.refusal = "a feed gave no answer (" + silent + "), and no other configured feed offers the engine " + which + " for this system";
    else out.refusal = "no configured feed offers the engine " + which + " for this system";
    out.feed.clear();
    return out;
}

}  // namespace

EngineOffer engine_offer(std::string_view home, std::string_view commit, std::string_view version) {
    std::vector<build::FeedSource> sources;
    EngineOffer result;
    if (!build::read_feed_sources(home, sources, result.refusal)) return result;
    return select_offer(home, commit, version, {}, sources);
}

bool install_offered_engine(std::string_view home, std::string_view feed, std::string_view commit, bool use, build::ProgressSink* progress,
                            build::InstalledEngine& out, std::string& error) {
    if (!commit_word(commit)) {
        error = "--commit names no engine commit (7 to 40 hex digits): " + clean_word(commit);
        return false;
    }
    std::vector<build::FeedSource> sources;
    if (!build::read_feed_sources(home, sources, error)) return false;
    const EngineOffer offer = select_offer(home, commit, {}, feed, sources);
    if (offer.feed.empty()) {
        error = offer.refusal;
        return false;
    }
    for (const build::FeedSource& source : sources) {
        if (source.name != offer.feed) continue;
        build::EngineInstallOptions o;
        o.commit = offer.commit;
        o.home = std::string(home);
        o.use = use;
        if (!install_from_source(home, source, o, out, error, progress)) return false;
        // what the new engine needs of the tool home, as jage engine install writes it; one that does not answer is asked again by prune
        std::vector<build::ToolNeed> needs;
        std::string unanswered;
        if (build::ask_engine_needs(home, out, nullptr, needs, unanswered)) (void)build::write_tool_needs(home, out.manifest.engine_commit, needs, unanswered);
        return true;
    }
    error = "there is no feed " + clean_word(feed);
    return false;
}

namespace {
// The commit count an installed engine names in its identity, 0 when it names none.
std::uint64_t engine_revision(const InstalledEngineRef& engine) {
    std::string text;
    j::Value v;
    j::ParseError why;
    if (!platform::read_text(platform::join(engine.folder, build::kEngineIdentity), text) || !j::parse(text, v, why) || v.type() != j::Type::Object) return 0;
    const j::Value* r = v.find("revision");
    return r != nullptr && r->type() == j::Type::Int && r->as_int() > 0 ? static_cast<std::uint64_t>(r->as_int()) : 0;
}
}  // namespace

ProjectEngine project_engine(std::string_view state, std::string_view home, std::string_view folder, const std::vector<InstalledEngineRef>& engines,
                             const ProjectEntry* entry, const InstalledEngineRef* named) {
    ProjectEngine out;
    if (!platform::is_directory(folder)) {
        out.refusal = "there is no folder " + std::string(folder);
        return out;
    }
    if (entry != nullptr) {
        out.commit = entry->commit;
        out.version = entry->engine;
    }
    const ProjectFile file = read_project_file(folder);
    out.pin_refusal = file.refusal;
    const InstalledEngineRef* pinned = nullptr;
    if (file.names_engine()) {
        out.version = file.version;
        out.from_file = true;
        pinned = find_engine(engines, file.commit, file.version, &out.pin_refusal);
        out.commit = pinned != nullptr ? pinned->commit : file.commit;
        if (pinned == nullptr)
            for (const InstalledEngineRef& e : engines)
                if (pin_answer(file, e.version, e.commit, engine_revision(e)) == PinAnswer::Compatible) {
                    out.compatible = e.commit;
                    break;
                }
    }
    // the record never stands in for a member that cannot be read, and another engine may refuse a project of a newer one
    if (!file.refusal.empty()) out.commit = out.version = std::string();
    if (named == nullptr && pinned == nullptr && (file.names_engine() || !file.refusal.empty())) {
        out.ok = true;
        out.name = file.name.empty() ? clean_line(last_component(folder), kNameChars) : file.name;
        return out;
    }
    std::vector<const InstalledEngineRef*> asked;
    const auto candidate = [&](const InstalledEngineRef* e) {
        if (e != nullptr && std::find(asked.begin(), asked.end(), e) == asked.end()) asked.push_back(e);
    };
    candidate(named);
    candidate(pinned);
    candidate(entry != nullptr ? find_engine(engines, entry->commit, entry->engine) : nullptr);
    candidate(current_engine(engines));
    for (const InstalledEngineRef& e : engines) candidate(&e);
    for (const InstalledEngineRef* e : asked) {
        const EngineClient client = engine_client(state, home, *e);
        if (!client.gate("project.info").offered) continue;
        Params p;
        p.folder = std::string(folder);
        const Answer a = client.query("project.info", p);
        if (a.failure == Failure::Refused && (named == nullptr || e == named)) {
            out.refusal = a.sentence;
            return out;
        }
        if (a.failure == Failure::Refused) {
            core::emit(core::Severity::Info, "hub", "project.info: " + engine_label(home, *e) + " refuses " + std::string(folder) + " (" + a.sentence + "); the engine chosen decides");
            continue;
        }
        if (!a.ok()) {
            const std::string what = engine_label(home, *e) + " gave no usable answer to project.info for " + std::string(folder) + ": " + a.sentence;
            if (e == named) {
                out.refusal = what;
                return out;
            }
            core::emit(core::Severity::Warning, "hub", what + "; the next engine is asked");
            continue;
        }
        const std::string name = clean_line(text_member(a.value, "name"), kNameChars);
        out.ok = true;
        out.asked = e->commit;
        out.name = name.empty() ? clean_line(last_component(folder), kNameChars) : name;
        return out;
    }
    // no engine that answers project.info: the file's or the folder's name and the record decide
    const std::string path = platform::join(folder, "project.json");
    if (!platform::exists(path) || platform::is_directory(path)) {
        out.refusal = std::string(folder) + " holds no project.json: it is no JAGE project";
        return out;
    }
    out.ok = true;
    out.name = file.name.empty() ? clean_line(last_component(folder), kNameChars) : file.name;
    return out;
}

OpenResult add_project(std::string_view state, std::string_view home, std::string_view folder, std::string_view engine, bool opened) {
    OpenResult out;
    if (!platform::is_absolute(folder)) {
        out.refusal = "a project folder is named by its absolute path: " + std::string(folder);
        return out;
    }
    if (!engine.empty() && !commit_word(engine)) {
        out.refusal = "--engine names no engine commit (7 to 40 hex digits): " + clean_word(engine);
        return out;
    }
    const std::vector<InstalledEngineRef> engines = installed_engines(home);
    const std::vector<ProjectEntry> list = read_projects(state);
    const ProjectEntry* entry = find_project(list, folder);
    std::string which;
    const InstalledEngineRef* named = engine.empty() ? nullptr : find_engine_word(engines, engine, which);
    if (named == nullptr && !engine.empty() && which.starts_with("the commit ")) {
        out.refusal = which;
        return out;
    }
    const ProjectEngine pe = project_engine(state, home, folder, engines, entry, named);
    if (!pe.ok) {
        out.refusal = pe.refusal;
        return out;
    }
    ProjectEntry e;
    e.folder = std::string(folder);
    e.name = pe.name;
    e.commit = pe.commit;
    e.engine = pe.version;
    if (!engine.empty() && !pe.from_file) {
        // the engine an editor names is the one the project was opened with
        e.commit = named != nullptr ? named->commit : std::string(engine);
        e.engine = named != nullptr ? named->version : std::string();
    }
    e.opened = opened ? now_seconds() : (entry != nullptr ? entry->opened : 0);
    if (!record_project(state, e)) {
        out.refusal = "the project list " + projects_path(state) + " stays as it is: hub.log says why";
        return out;
    }
    out.ok = true;
    out.project = project_key(folder);
    out.name = e.name;
    out.commit = e.commit;
    out.version = e.engine;
    return out;
}

OpenResult open_project(std::string_view state, std::string_view home, std::string_view folder, std::string_view engine) {
    OpenResult out;
    if (!platform::is_absolute(folder)) {
        out.refusal = "a project folder is named by its absolute path: " + std::string(folder);
        return out;
    }
    const std::vector<InstalledEngineRef> engines = installed_engines(home);
    const std::vector<ProjectEntry> list = read_projects(state);
    const ProjectEntry* entry = find_project(list, folder);
    const InstalledEngineRef* target = nullptr;
    if (!engine.empty()) {
        target = find_engine_word(engines, engine, out.refusal);
        if (target == nullptr) return out;
    }
    const ProjectEngine pe = project_engine(state, home, folder, engines, entry, target);
    if (!pe.ok) {
        out.refusal = pe.refusal;
        return out;
    }
    if (target == nullptr && !pe.pin_refusal.empty()) {
        out.name = pe.name;
        out.project = project_key(folder);
        out.refusal = pe.pin_refusal + ": correct it, or choose an installed engine (Open with, --engine <commit>)";
        return out;
    }
    if (target == nullptr && (pe.from_file || !pe.commit.empty())) {
        target = find_engine(engines, pe.commit, pe.version);
        if (target == nullptr) {
            out.engine_missing = true;
            out.from_file = pe.from_file;
            out.compatible = pe.compatible;
            out.commit = pe.commit;
            out.version = pe.version;
            out.name = pe.name;
            out.project = project_key(folder);
            out.refusal = "the engine " + engine_text(pe.version, pe.commit) + " of " + std::string(folder) + " is not installed: install it, or open the project with --engine <commit> of an installed engine";
            return out;
        }
    }
    if (target == nullptr) target = current_engine(engines);
    if (target == nullptr && !engines.empty()) target = &engines.front();
    if (target == nullptr) {
        out.refusal = "no engine is installed: install one, then open the project";
        return out;
    }
    const EngineClient client = engine_client(state, home, *target);
    const Gate g = client.gate("editor");
    if (!g.offered) {
        out.refusal = "engine " + engine_text(*target) + " " + g.sentence;
        if (!client.known().output.empty()) out.refusal += ": " + clean_line(client.known().output, 400);
        return out;
    }
    std::string why;
    const std::int64_t started_ms = platform::wall_ns() / 1'000'000;
    const std::uint32_t pid = client.open_editor(project_key(folder), {}, started_ms, why);
    if (pid == 0) {
        out.refusal = why;
        return out;
    }
    ProjectEntry e;
    e.folder = std::string(folder);
    e.name = pe.name;
    e.commit = pe.from_file ? pe.commit : target->commit;
    e.engine = pe.from_file ? pe.version : target->version;
    e.opened = now_seconds();
    (void)record_project(state, e);
    (void)record_editor(state, EditorRecord{target->commit, project_key(folder), pid, {}});
    out.ok = true;
    out.pid = pid;
    out.commit = target->commit;
    out.version = target->version;
    out.project = project_key(folder);
    out.name = pe.name;
    if (pe.from_file && find_engine(engines, pe.commit, pe.version) != target) out.named = engine_text(pe.version, pe.commit);
    return out;
}

}  // namespace jage::hub
