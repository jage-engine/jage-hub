#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine_client.hpp"
#include "projects.hpp"
#include "jage/core/json.hpp"

namespace jage::hub {

// A finding of a module, of `jage doctor` or of a module's verify; every text cleaned for a page.
struct Finding {
    std::string id, severity, summary, detail, fix;
    bool runnable = false;
};
[[nodiscard]] std::vector<Finding> read_findings(const core::json::Value& v);

// One part of a platform module as module.list names it.
struct ModulePart {
    std::string id, title, version, installed_version, state, folder, licence;
    std::int64_t bytes = 0;
};
// One platform's module: the runtime it found installed, the tools' state and where they come from, the parts and the module's findings.
struct ModuleRow {
    std::string platform, runtime_state, state, source;
    std::int64_t bytes = 0;
    std::vector<ModulePart> parts;
    std::vector<Finding> findings;
};
[[nodiscard]] std::vector<ModuleRow> read_module_list(const core::json::Value& v);

// One platform's runtime as export.available names it, and the feeds' problems.
struct RuntimeRow {
    std::string platform, display_name, state, cls, feed, file, detail;
};
struct Runtimes {
    std::vector<RuntimeRow> platforms;
    std::vector<std::string> problems;
};
[[nodiscard]] Runtimes read_runtimes(const core::json::Value& v);

// The devices `jage engine devices` lists for one platform, and the program that listed them.
struct Device {
    std::string id, name, model, state, os, detail, why;
    bool usable = false;
    bool asked = true;  // the engine read the device's system and ABIs; below contract 1.20 it asked every device
};
// Connected and not spoken to: the page offers "Check this device".
[[nodiscard]] bool device_waits(const Device& d) noexcept;
struct DeviceList {
    std::string platform, tool;
    std::vector<Device> devices;
    std::string connect;  // what the engine says to do when none is connected, where it says so
};
[[nodiscard]] DeviceList read_devices(const core::json::Value& v);
// A device's line: its name, model and system, then "usable", "connected" for one that waits, or why not.
[[nodiscard]] std::string device_line(const Device& d);
// The platforms whose devices the page lists, each time a person presses "Look for connected devices".
[[nodiscard]] bool lists_devices(std::string_view platform) noexcept;
// What the row says when no device is connected: the engine's own steps, else the Hub's.
[[nodiscard]] std::string no_device_line(const DeviceList& list, std::string_view platform);

// What an install reads: each part's archive and size, and the licences of the module with whether each asks a person's acceptance.
struct PlanPart {
    std::string id, file;
    std::int64_t size = 0;
};
struct PlanLicence {
    std::string id, title, terms_url;
    bool accept = false;
};
struct ModulePlan {
    std::vector<PlanPart> parts;
    std::string licence_source;
    std::vector<PlanLicence> licences;
};
[[nodiscard]] ModulePlan read_module_plan(const core::json::Value& v);

// A licence text as module.licence gave it. `text` is the engine's exactly, never cleaned: it is hashed for the acceptance.
struct LicenceText {
    std::string id, sha256, text, source, terms_url;
    bool accepted = false;
};
[[nodiscard]] std::vector<LicenceText> read_licences(const core::json::Value& v);
// A code point that draws nothing or changes how others draw: Cc, Cf, Zl, Zp and Unicode's default-ignorable code points (tags, variation selectors).
[[nodiscard]] bool invisible_mark(char32_t c) noexcept;
// Whether the window shows `text` as it is: only printable characters, line breaks and tabs, no control, direction or invisible mark.
[[nodiscard]] bool shown_as_written(std::string_view text);
// The text as the dialog shows it: line breaks kept, a CR dropped, every invisible mark as U+FFFD, everything else as clean_line has it.
[[nodiscard]] std::string licence_shown(std::string_view text);
// The argument of --accept-licence for a text a person accepted: "<id>=<the first 12 hex digits of the SHA-256 of the text shown>";
// empty with the sentence when the text is not the one the engine hashed or not shown as written.
[[nodiscard]] std::string acceptance(const LicenceText& l, std::string& refusal);

// "Android" for "android": how a row or a card names a platform when no feed gave a display name.
[[nodiscard]] std::string display_of(std::string_view platform);

// A size as the page shows it: bytes, KiB, MiB or GiB.
[[nodiscard]] std::string size_text(std::int64_t bytes);
// "<done> of <total> <unit>", both in the unit of the total, as a status row shows a download.
[[nodiscard]] std::string progress_text(std::int64_t done, std::int64_t total);
// The bytes an install of the plan downloads.
[[nodiscard]] std::int64_t plan_bytes(const ModulePlan& plan) noexcept;

// One row of the Platforms page: a platform the engine knows, its runtime, its module, and the findings of the module and of `doctor`.
struct PlatformRow {
    std::string platform, name;
    bool has_runtime = false;  // export.available names it
    RuntimeRow runtime;
    bool has_module = false;  // module.list names it
    ModuleRow module;
    std::vector<Finding> findings;  // the module's, then doctor's of this platform that the module did not report
    std::int64_t download = -1;     // what an install of the missing tools downloads, from module.plan; -1 unread
};
// The rows: every platform of module.list in its order, then those only export.available names; doctor's findings placed by their id's
// prefix platform.<p>. or as exports.<p>.
[[nodiscard]] std::vector<PlatformRow> platform_rows(const std::vector<ModuleRow>& modules, const Runtimes& runtimes, const std::vector<Finding>& doctor);
// Doctor's findings that are no platform's (the disk, the C# toolchain, signing): those that are not ok, for the page's machine section.
[[nodiscard]] std::vector<Finding> machine_findings(const std::vector<Finding>& doctor, const std::vector<PlatformRow>& rows);
// The platforms named to doctor: every platform a row would show, sorted, so a named platform keeps its errors.
[[nodiscard]] std::vector<std::string> doctor_platforms(const std::vector<ModuleRow>& modules, const Runtimes& runtimes);

// The row's button and its line.
enum class RowAction : std::uint8_t { None, Install, InstallTools, InstallRuntime, Update, AddFeed };
struct RowState {
    RowAction action = RowAction::None;
    std::string text;    // the state the row shows
    std::string button;  // "Install Android", "Update", "Install the runtime"
    bool verify_remove = false;
};
// `feeds`: a feed is configured. `module_gate`: empty when the engine lists module.list, else its sentence.
[[nodiscard]] RowState row_state(const PlatformRow& row, bool feeds, std::string_view module_gate);
// Whether the runtime is installed and whether a feed offers it to install.
[[nodiscard]] bool runtime_installed(const PlatformRow& row) noexcept;
[[nodiscard]] bool runtime_offered(const PlatformRow& row) noexcept;
// The parts of a row's module an install takes: every part that is not in place now.
[[nodiscard]] bool tools_missing(const PlatformRow& row) noexcept;

// The local id a module's fix takes for a finding of this row, or the runtime install for exports.<p>; empty when the finding has none the page runs.
enum class FixRoute : std::uint8_t { None, Module, Runtime };
[[nodiscard]] FixRoute fix_route(const PlatformRow& row, const Finding& f) noexcept;

// What the Platforms page reads of one engine, off the window's thread: its handshake, the module list, the runtimes, each missing module's plan.
struct PlatformsRead {
    InstalledEngineRef engine;
    std::shared_ptr<EngineClient> client;
    std::string engine_line;  // the engine's standing when it is no contract engine
    std::string module_gate, runtime_gate, doctor_gate, devices_gate, fix_gate;
    Answer modules, runtimes;
    std::vector<std::pair<std::string, Answer>> plans;  // module.plan of each platform whose tools are missing or of another version
};
// Why no device list is asked of an engine, empty when it is: one below contract 1.20 speaks to every connected device.
[[nodiscard]] std::string device_list_gate(const Handshake& engine);
[[nodiscard]] std::string device_list_gate(const PlatformsRead& read);
// Queries, never on the window's thread; `stop` set ends the one running as cancelled.
[[nodiscard]] PlatformsRead read_platforms(std::string_view state, std::string_view home, const InstalledEngineRef& engine, const std::atomic<bool>* stop);
// doctor of the named platforms with the feeds read, so a runtime a feed offers is a runnable finding; the feed limit, ended by `stop`.
[[nodiscard]] Answer read_doctor(const EngineClient& client, const std::vector<std::string>& platforms, const std::atomic<bool>* stop);
// Sets each row's download from the plans the read holds.
void place_downloads(std::vector<PlatformRow>& rows, const std::vector<std::pair<std::string, Answer>>& plans);

}  // namespace jage::hub
