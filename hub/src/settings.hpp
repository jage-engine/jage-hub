#pragma once
#include <string>
#include <string_view>

#include "jage/core/json.hpp"

namespace jage::hub {

// <state>/settings.json: {"format": "jage-hub-settings", "version": 1, ...}; members this Hub does not know are kept as they are.
[[nodiscard]] std::string settings_path(std::string_view state);

// The settings on disk; a missing, broken or newer file gives the empty settings with a warning and stays as it is.
[[nodiscard]] core::json::Value read_settings(std::string_view state);

// One member read: the page the window showed last, empty when none is recorded.
[[nodiscard]] std::string last_page(const core::json::Value& settings);

// The switch "Look for updates when JAGE Hub opens": on unless the settings hold false.
[[nodiscard]] bool check_feeds(const core::json::Value& settings);

// Sets one member under the file's lock, moving a broken file to settings.json.bad first; a newer file is never written.
bool write_setting(std::string_view state, std::string_view key, core::json::Value value);

}  // namespace jage::hub
