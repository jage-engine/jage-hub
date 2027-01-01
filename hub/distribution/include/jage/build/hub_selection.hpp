#pragma once
#include <cstddef>
#include <string_view>

// The current JAGE Hub of a home (docs/development.md, "Packaging"): <home>/hub/current/selected names its version, read by jage, the Hub and the Hub launcher alike.
namespace jage::build {

inline constexpr std::string_view kHubCurrent = "current";             // <home>/hub/current: the selection and, on Windows, the launcher JAGE Hub.exe
inline constexpr std::string_view kHubSelection = "selected";          // in <home>/hub/current: one line, "<version>"
inline constexpr std::string_view kHubLauncher = "jage-hub-launcher";  // copied to <home>/hub/current/JAGE Hub.exe on Windows
inline constexpr std::string_view kHubWindowProgram = "JAGE Hub.exe";  // the Windows window program of a version, and the launcher's name in current
inline constexpr std::size_t kHubSelectionLimit = 128;                 // the most bytes a selection is read with

// A Hub version as a folder name below <home>/hub: 1 to 96 of a-z, A-Z, 0-9, '.', '-' and '+', a digit first; the library checks SemVer besides.
[[nodiscard]] constexpr bool hub_version_folder_name(std::string_view v) noexcept {
    if (v.empty() || v.size() > 96 || v[0] < '0' || v[0] > '9') return false;
    for (const char c : v)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+')) return false;
    return true;
}

// The version a selection's text names: one hub_version_folder_name with one line end at most; empty when the text is no selection.
[[nodiscard]] constexpr std::string_view hub_selection_version(std::string_view text) noexcept {
    if (text.ends_with("\r\n")) text.remove_suffix(2);
    else if (text.ends_with("\n")) text.remove_suffix(1);
    return hub_version_folder_name(text) ? text : std::string_view{};
}

}  // namespace jage::build
