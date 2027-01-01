#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "projects.hpp"
#include "jage/core/json.hpp"

namespace jage::hub {

// One page of an engine's manual as `jage manual list --json` names it.
struct ManualChapter {
    std::int64_t number = 0;
    std::string title, file;
};

// One game-creator guide of an engine's documentation as `jage manual list --json` names it (contract 1.18).
struct ManualGuide {
    std::string id, title, summary, category, level, file;
    std::int64_t minutes = 0;
};

// The manual of one installed engine, or why there is none to show.
struct Manual {
    bool ok = false;
    std::string refusal;          // no engine, the gate's sentence, or the engine's own (an engine without its pages names the Markdown)
    std::string commit, version;  // the engine asked
    std::string folder;           // its installed folder, which every page of its manual lies in
    std::string index;
    std::vector<ManualGuide> guides;  // empty for an engine before contract 1.18
    std::vector<ManualChapter> chapters;
    core::json::Value answer;  // the engine's JSON as it came
};

// The engine of an engine-scoped page or command: `commit` when named (null with the refusal when it is not installed), else the current one,
// else the newest installed one.
[[nodiscard]] const InstalledEngineRef* chosen_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit, std::string& refusal);
// Asks the engine for `manual`. A query: never on the window's thread.
[[nodiscard]] Manual read_manual(std::string_view state, std::string_view home, const InstalledEngineRef& engine);
// The page of chapter `number`, the index for 0; empty when the manual holds none.
[[nodiscard]] std::string manual_page(const Manual& m, std::int64_t number);
// The page of `number` when the manual names it and it is an HTML file inside the engine's folder, the one check before the system's
// opener gets a path; else empty with the sentence.
[[nodiscard]] std::string checked_manual_page(const Manual& m, std::int64_t number, std::string& refusal);
// The page of the guide `id`, checked as checked_manual_page checks a chapter's; else empty with the sentence.
[[nodiscard]] std::string checked_guide_page(const Manual& m, std::string_view id, std::string& refusal);
// Opens a checked page in the program the user set for HTML files; a batch run opens nothing. False when nothing opened.
bool open_manual_page(std::string_view file);

}  // namespace jage::hub
