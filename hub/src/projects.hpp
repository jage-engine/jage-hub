#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine_client.hpp"
#include "jage/build/feed.hpp"

namespace jage::hub {

// One row of <state>/projects.json: the folder as the system resolves it, its name, its engine's version and commit.
struct ProjectEntry {
    std::string folder, name, engine, commit;
    std::int64_t opened = 0;  // Unix seconds of the last open, 0 when it was never opened through the Hub or an editor
};

inline constexpr std::size_t kMaxProjects = 200;

[[nodiscard]] std::string projects_path(std::string_view state);
// The key of a folder in the list: its resolved path; once it is gone, the resolved path of its nearest existing parent with the rest.
[[nodiscard]] std::string project_key(std::string_view folder);
// The list, newest first; a missing, broken or newer file reads as empty with a warning and stays as it is.
[[nodiscard]] std::vector<ProjectEntry> read_projects(std::string_view state);
// The entry of `folder`, null when it has none.
[[nodiscard]] const ProjectEntry* find_project(const std::vector<ProjectEntry>& list, std::string_view folder);
// Writes `entry` first under projects.json.lock, replacing the entry of its folder and dropping the oldest past kMaxProjects; a broken file is
// moved to projects.json.bad first, a newer one is never written, a lock held past 1 s leaves the file untouched.
bool record_project(std::string_view state, ProjectEntry entry);
// Drops the entry of `folder`; false when there is none or the file stays as it is.
bool forget_project(std::string_view state, std::string_view folder);

// An installed engine of the home as the Hub lists it.
struct InstalledEngineRef {
    std::string commit, version, folder;
    bool current = false;
    std::string modules{};  // the modules it was built with, "Weather 1.2.0, Terrain 2.0.1"; empty without modules
};
// The modules the identity file of the engine in `folder` names, a version before its release with its commit; empty for an engine without modules.
[[nodiscard]] std::string module_names(std::string_view folder, std::string_view commit);
[[nodiscard]] std::vector<std::string> module_set(std::string_view folder, std::string_view commit);  // the names alone, sorted
// " with Weather 1.2.0 and Terrain 2.0.1" of `modules`, " with modules" where nothing here knows their names, empty for an engine without modules.
[[nodiscard]] std::string module_words(std::string_view commit, std::string_view modules = {});
// An engine as a person reads it: "0.1.0 (abcdef012345)", "0.1.0 with Weather 1.2.0 (abcdef012345)".
[[nodiscard]] std::string engine_text(std::string_view version, std::string_view commit, std::string_view modules = {});
[[nodiscard]] std::string engine_text(const InstalledEngineRef& engine);
// The modules of the engine `commit` in the list, empty when it is not installed.
[[nodiscard]] std::string modules_of(const std::vector<InstalledEngineRef>& engines, std::string_view commit);
// The export home of this user (JAGE_EXPORT_HOME, else the user data folder), where engines are installed.
[[nodiscard]] std::string engine_home();
// The engines installed in `home`, newest version first (equal versions by commit).
[[nodiscard]] std::vector<InstalledEngineRef> installed_engines(std::string_view home);
// A commit as a project file, an editor or a person may name it: 7 to 40 hex digits and an optional -m plus 12 lower-case hex digits.
[[nodiscard]] bool commit_word(std::string_view word) noexcept;
// The engine whose commit `commit` names (one is a prefix of the other, at least 7 digits), null when none is installed.
[[nodiscard]] const InstalledEngineRef* find_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit);
// The one installed engine an entry of the list or a project file names: by its commit, else by its released version; null for none or, with
// `ambiguous` set, for several.
[[nodiscard]] const InstalledEngineRef* find_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit, std::string_view version,
                                                    std::string* ambiguous = nullptr);
// A commit or prefix a person typed: the one engine it names, else null with `refusal` (none installed, or every engine it names listed).
[[nodiscard]] const InstalledEngineRef* find_engine_word(const std::vector<InstalledEngineRef>& engines, std::string_view word, std::string& refusal);
// "the commit <word> names <n> <what>: a, b and c" for a prefix that names more than one.
[[nodiscard]] std::string ambiguous_commit(std::string_view word, const std::vector<std::string>& commits, std::string_view what);
[[nodiscard]] const InstalledEngineRef* current_engine(const std::vector<InstalledEngineRef>& engines);
// "engine <engine_text> at <its jage>": how a log line or a refusal names one installed engine.
[[nodiscard]] std::string engine_label(std::string_view home, const InstalledEngineRef& engine);
// A client of an installed engine with its handshake, cached in <state>/engines.json by commit and manifest hash.
[[nodiscard]] EngineClient engine_client(std::string_view state, std::string_view home, const InstalledEngineRef& engine);

// Whether `e` lists an engine for `system`, with `core` also by its core. One with modules stands under "<system>-modules", so a program that takes the
// newest engine of a system never takes it.
[[nodiscard]] bool lists_engine(const build::FeedEntry& e, std::string_view system, bool core);
// The part of an engine's key that names its modules, "-m123456abcdef"; empty without modules.
[[nodiscard]] std::string_view modules_key(std::string_view commit) noexcept;

// What the configured feeds answer for one engine of this system.
struct EngineOffer {
    std::string feed, version, commit;  // the first feed that offers it, empty when none does
    std::string refusal;                // no offer: why, with a feed that gave no answer or every engine a short commit names
};
// Looks for the engine of `commit`, or of the released `version` when `commit` is empty. Reads feeds: never on the window's thread.
[[nodiscard]] EngineOffer engine_offer(std::string_view home, std::string_view commit, std::string_view version = {});
// Installs the engine of `commit` from the configured feed `feed` (empty: the first that offers it); `progress` gets the steps and stops it
// with false. False with the library's sentence.
[[nodiscard]] bool install_offered_engine(std::string_view home, std::string_view feed, std::string_view commit, bool use, build::ProgressSink* progress,
                                          build::InstalledEngine& out, std::string& error);

// An editor a Hub process started: <state>/editors.json, so `engine remove` and an update leave an engine whose editor runs (any process of the Hub).
struct EditorRecord {
    std::string commit, project;
    std::uint32_t pid = 0;
    std::string started;  // process_started of pid, taken by record_editor; empty in a record of an older Hub
};
// Adds the record under editors.json.lock, dropping those whose process ended or whose id another process has now; false when the file stays as it is.
bool record_editor(std::string_view state, const EditorRecord& editor);
// The recorded editors whose process runs and is the one that was recorded, of `commit` (a full commit) or of every engine when it is empty.
[[nodiscard]] std::vector<EditorRecord> running_editors(std::string_view state, std::string_view commit = {});

// What `project_engine` found: the name, the engine the project belongs to, and the engine it asked.
struct ProjectEngine {
    bool ok = false;
    std::string refusal;          // why the folder is no project the Hub takes
    std::string name;             // from project.info, else the project file, else the folder's last component
    std::string commit, version;  // the project file's engine member, else this user's entry; a released version may stand without its commit
    bool from_file = false;       // the project file names the engine
    std::string pin_refusal;      // the file's engine member breaks a rule or names several installed engines: only a person picks an engine
    std::string compatible;       // the named engine is not installed: an installed one of the file's range, for a person to choose
    std::string asked;            // the commit of the engine that answered project.info, empty when none could
};
// The engine of a project (docs/development.md "Projects"): the project file's engine member, else the record. The name comes from `named`, else the engine
// the file names, else the recorded, the current, then the others; a broken answer is `named`'s error or a warning. Never on the window's thread.
[[nodiscard]] ProjectEngine project_engine(std::string_view state, std::string_view home, std::string_view folder, const std::vector<InstalledEngineRef>& engines,
                                           const ProjectEntry* entry, const InstalledEngineRef* named = nullptr);

// The result of opening a project in an editor.
struct OpenResult {
    bool ok = false;
    bool engine_missing = false;  // the project's engine is not installed: `commit` and `version` name it
    bool from_file = false;       // the project file names that engine, so an open installs it from a configured feed
    std::string compatible;       // an installed engine of the file's range, for a person to choose
    std::string named;            // opened in an engine the project file does not name: the engine it names
    std::string refusal;
    std::string commit, version, project, name;
    std::uint32_t pid = 0;
};
// Starts the editor of `engine` (a commit; empty: the project's engine, else the current one) on `folder` detached and records the entry as opened.
[[nodiscard]] OpenResult open_project(std::string_view state, std::string_view home, std::string_view folder, std::string_view engine);
// Adds `folder` to the list with its name and engine (`engine`: the commit an editor names, else the project's); `opened` marks it opened now.
[[nodiscard]] OpenResult add_project(std::string_view state, std::string_view home, std::string_view folder, std::string_view engine, bool opened);

}  // namespace jage::hub
