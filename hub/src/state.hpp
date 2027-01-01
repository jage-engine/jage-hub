#pragma once
#include <string>
#include <string_view>

#include "jage/platform/file.hpp"

namespace jage::hub {

// The engine's folder in the user data, where the Hub keeps its own beside it.
[[nodiscard]] std::string jage_folder();
// The folder JAGE_HUB_STATE names; empty when it is not set.
[[nodiscard]] std::string named_state_directory();
// The Hub's per-user state folder: named_state_directory, else hub in jage_folder (docs/development.md "State and log").
[[nodiscard]] std::string state_directory();

// <state>/logs/hub.log, the log every process of the Hub appends to.
[[nodiscard]] std::string log_path(std::string_view state);

// Routes diagnostics of Info and above into hub.log in the owner-only state folder, and in a console run warnings and errors to stderr.
void install_diagnostics(std::string_view state, bool console, bool rotate);
// Closes hub.log, so the state folder can be removed; diagnostics go to stderr in a console run from then on.
void close_log();
// Keeps hub.log as hub-prev.log, as a person's window does at its start (`rotate` above).
void rotate_log(std::string_view state);

// "2026-12-07T10:15:02.123Z": the stamp of a log line.
[[nodiscard]] std::string log_stamp();

// JAGE_BATCH set to anything but empty or 0: a scripted run, which opens no window, dialog or program of the system.
[[nodiscard]] bool batch_run();

// Takes `<file>.lock`, tried every 20 ms for at most 1 s; false with one warning when another process keeps it.
[[nodiscard]] bool lock_state_file(std::string_view file, platform::FileLock& lock);

}  // namespace jage::hub
