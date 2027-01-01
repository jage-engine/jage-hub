#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine_client.hpp"
#include "projects.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"

namespace jage::hub {

// One template of an engine's gallery as `templates` names it; every text cleaned for a page or a terminal.
struct TemplateCard {
    std::string id, title, description, thumbnail;
    std::int64_t order = 0;
    std::vector<std::string> tags, platforms;
    bool builtin = false;
};
// The templates of an answer in the engine's order; an entry without an id that is a template id (lower-case letters, digits, - and _) is left out.
// At most `limit` are kept; `more` counts the templates past it.
[[nodiscard]] std::vector<TemplateCard> read_templates(const core::json::Value& v, std::size_t limit = SIZE_MAX, std::size_t* more = nullptr);
// The templates the New project page shows of one engine.
inline constexpr std::size_t kPageTemplates = 64;
// A template id as the engine takes one: 1 to 64 lower-case letters, digits, - and _, not starting with - or _.
[[nodiscard]] bool template_word(std::string_view id) noexcept;

// The picture of a card, by the path the engine's JSON names: an absolute .png path to a file inside that engine's folder once links are
// resolved; else empty with the sentence.
[[nodiscard]] std::string checked_thumbnail(std::string_view path, std::string_view engine_folder, std::string& refusal);

// What `jage new --check` answered: whether the project would start, the engine's sentence and the files of the template already there.
struct NewCheck {
    bool ok = false;
    std::string error;
    std::vector<std::string> conflicts;
};
[[nodiscard]] NewCheck read_new_check(const core::json::Value& v);

// What a typed location is, by the form of the system's paths.
enum class LocationForm : std::uint8_t {
    Empty,
    Full,           // POSIX "/x"; Windows "C:/x", "C:\x" or a share "//server/x"
    Home,           // "~" or "~/x": below the person's home
    DriveRelative,  // Windows "C:x": against that drive's current folder
    RootRelative,   // Windows "/x" or "\x": against the current drive
    Relative        // anything else, "~name" included
};
[[nodiscard]] LocationForm location_form(std::string_view text, platform::PathForm form = platform::host_path_form()) noexcept;
// A location as the page, Create and `project new` take it: a full path, or "~" expanded with `home`; every other form is refused with a
// sentence that names it, so nothing is read against the Hub's own folders. Empty `out` and `refusal` for an empty text.
[[nodiscard]] bool resolve_location(std::string_view text, std::string_view home, std::string& out, std::string& refusal,
                                    platform::PathForm form = platform::host_path_form());
// The person's home: HOME, on Windows USERPROFILE; empty when it is not a full path.
[[nodiscard]] std::string person_home();

// The project folder of a name below a resolved location.
[[nodiscard]] std::string project_target(std::string_view location, std::string_view name);
// Where the page proposes new projects at first: the folder JAGE Projects in the person's home, empty when the system names no home.
[[nodiscard]] std::string default_location();

// The engine New project and `project new` use: the commit named (a refusal when it is not installed), else the current engine, else the newest.
[[nodiscard]] const InstalledEngineRef* new_project_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit, std::string& refusal);

// A project made from a template by an engine's `jage new` (4.4 `project new`).
struct CreateRequest {
    std::string name, folder, template_id;
    std::string engine;  // a commit or prefix; empty: the current engine, else the newest
    bool open = false;   // the editor started on it with --created-from and --started-at
    std::int64_t started_at_ms = -1;
};
struct CreateResult {
    bool ok = false;
    std::string refusal;          // the project was not made
    std::string project, name, template_id, commit, version;
    std::uint32_t pid = 0;        // the editor, when `open` started one
    std::string open_refusal;     // the project was made, its editor did not start
    // the engine ran and ended without its answer (the limit, a crash, a broken answer): `folder` may hold part of a project
    bool incomplete = false;
    std::string folder;
};
// The line for an incomplete run: the folder, what it may hold, and that the Hub removed nothing.
[[nodiscard]] std::string incomplete_text(std::string_view folder);
// The engine's `jage new` as a write (the fix limit, never ended by a person), the entry, with `open` the editor; the engine refuses what is
// there, the Hub never makes, overwrites or removes a folder itself. A query: never on the window's thread.
[[nodiscard]] CreateResult create_project(std::string_view state, std::string_view home, const CreateRequest& request, const Limits& limits = {});

}  // namespace jage::hub
