#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "jage/build/codesign.hpp"
#include "jage/platform/integration.hpp"

// The first install and the uninstall of JAGE Hub (docs/development.md "The first install").
namespace jage::hub {

// What a person's window does at its start: run where it lies, hand over to the home's Hub, or show the install page.
enum class StartWay : unsigned char { Run, HandOver, Install };
struct StartFacts {
    bool keys_compiled = false;  // a Hub without a compiled Hub key installs nothing and runs where it lies
    bool build_folder = false;   // a build tree or JAGE_HUB
    bool below_home = false;     // the program lies below <home>/hub
    bool current = false;        // <home>/hub/current names an installed Hub
    bool newer = false;          // this program's version is above the current one's by SemVer precedence
};
[[nodiscard]] StartWay start_way(const StartFacts& f) noexcept;
// This program's facts. JAGE_HUB_TEST_FIRST_INSTALL=1 lets a build-tree program without compiled Hub keys take a packaged Hub's way.
[[nodiscard]] StartFacts start_facts(std::string_view home);

// Starts a program detached; the suite records the calls in its place.
using Launch = std::function<std::uint32_t(std::string_view program, std::span<const std::string_view> args)>;
[[nodiscard]] Launch system_launch();
// The home's current Hub started through the system's open call with `open_args` after "open": macOS its bundle with open -n, Windows JAGE Hub.exe.
[[nodiscard]] bool start_installed_hub(std::string_view home, std::span<const std::string> open_args, const Launch& launch, std::string& error);
// The start of a copy outside the home: a switch that stayed open ended first (end_open_switch), then start_installed_hub.
[[nodiscard]] bool hand_over(std::string_view home, std::span<const std::string> open_args, const Launch& launch, std::string& error);

// Where this program installs itself from: its own macOS bundle, the archive a Windows setup program carries, or an archive file.
enum class InstallKind : unsigned char { None, Bundle, Resource, Archive };
struct InstallSource {
    InstallKind kind = InstallKind::None;
    std::string path;  // the bundle or the archive; empty for the resource
};
// The bundle this program runs from (macOS), else the setup resource (Windows window program), else none.
[[nodiscard]] InstallSource own_install_source();
// The version of the current Hub of `home` when it is above this program's, else empty.
[[nodiscard]] std::string newer_current_hub(std::string_view home);
// The archive the Windows setup program carries as its RCDATA resource JAGE_HUB_ARCHIVE; false elsewhere or without one.
[[nodiscard]] bool setup_archive(std::vector<std::uint8_t>& out);
inline constexpr std::string_view kSetupResource = "JAGE_HUB_ARCHIVE";

// The Windows setup program: a copy of the window program `window` with `archive` as its resource JAGE_HUB_ARCHIVE, written to `out` unsigned.
[[nodiscard]] bool make_setup_program(std::string_view window, std::string_view archive, std::string_view out, std::string& error);

// The setup program's data folder: its archive verified with a trusted Hub key, then hub/share/jage-hub of the manifest written below `folder`.
[[nodiscard]] bool unpack_setup_data(const std::vector<std::uint8_t>& archive, std::string_view folder, std::string& data, std::string& error);

// The bytes an install needs in the home: the bundle's files, or the archive's unpacked size.
[[nodiscard]] bool install_bytes(const InstallSource& from, std::uint64_t& out, std::string& error);

// The checks of a bundle through the system: the signer against a requirement, Gatekeeper, the sealed JageHubVersion (into `answer`).
enum class BundleProbe : unsigned char { Requirement, Gatekeeper, Version };
using BundleCode = std::function<build::codesign::Verdict(BundleProbe probe, std::string_view bundle, std::string_view requirement, std::string& answer)>;
[[nodiscard]] BundleCode system_bundle_code();
// The bundle signed by `team` (build::kHubTestAdHocTeam: ad hoc, no Apple anchor), accepted by Gatekeeper unless ad hoc, of `version`.
[[nodiscard]] bool check_bundle(std::string_view bundle, std::string_view version, std::string_view team, const BundleCode& code, std::string& error);
// An installed version whose proof is bundle: nothing in its folder but the bundle and the link bin/jage-hub into it, the bundle checked.
[[nodiscard]] bool check_bundle_version(std::string_view folder, std::string_view version, std::string_view team, const BundleCode& code, std::vector<std::string>& mismatches,
                                        std::string& error);

// The free bytes of the volume of a path; the suite answers in its place.
using FreeBytes = std::function<bool(std::string_view path, std::uint64_t& out)>;

struct BundleInstall {
    std::string home, bundle, version, commit, team;
    bool window = true;
    BundleCode code;
    FreeBytes free_bytes;
};
struct Installed {
    std::string version, commit, folder, proof;
    std::vector<std::string> entries;  // the integration entries written, by kind
};
// macOS: the bundle checked, copied into <home>/hub/.<version>.partial-<pid>, checked again, renamed to <home>/hub/<version>, the link
// bin/jage-hub, the state.json row with the proof bundle, then current; refused before a byte is copied when the home lacks the space.
[[nodiscard]] bool install_bundle(const BundleInstall& in, Installed& out, std::string& error);
// The archive this program itself carried (the Windows setup resource, the Linux install file's), through a file in <home>/downloads: named by the
// SHA-256 of these bytes, so it is taken without the Hub key's signature, and the SHA-256 of its manifest is recorded.
[[nodiscard]] bool install_carried(std::string_view home, const std::vector<std::uint8_t>& archive, const FreeBytes& free_bytes, Installed& out, std::string& error, bool older = false);
// The Linux install file: a script with the archive behind its last line and the archive's size and SHA-256 in it (tools/ci/hub_package.py writes it).
[[nodiscard]] bool is_install_script(std::string_view file);
[[nodiscard]] bool script_archive(std::string_view file, std::vector<std::uint8_t>& archive, std::string& error);
// Its archive installed; without the Hub key's signature only by the program that lies in that archive and runs outside an installed Hub.
[[nodiscard]] bool install_script(std::string_view home, std::string_view file, const FreeBytes& free_bytes, Installed& out, std::string& error, bool older = false);
// An archive file through the package library with the Hub key's signature, made current.
[[nodiscard]] bool install_archive(std::string_view home, std::string_view archive, const FreeBytes& free_bytes, Installed& out, std::string& error, bool older = false);

// The integration entries of an installed Hub (Windows: the Start menu entry and the uninstall entry through <home>\hub\current, <home>\current\bin in the user's PATH),
// recorded in <home>/hub/integration.json; nothing on macOS and Linux, whose menu entry is the person's own click.
[[nodiscard]] bool integrate(std::string_view home, std::string_view system, const platform::IntegrationRoots& roots, std::vector<std::string>& written, std::string& error);
[[nodiscard]] std::string integration_record_path(std::string_view home);
// Linux: the entry of the desktop's applications menu, made and removed by a click on About alone and recorded like the others.
[[nodiscard]] bool menu_entry_written(std::string_view home);
[[nodiscard]] bool write_menu_entry(std::string_view home, const platform::IntegrationRoots& roots, std::string_view program, std::string& error);
// An entry the person has starts this program from now on: an update or a moved folder leaves no dead entry. A deleted one stays deleted.
void follow_menu_entry(std::string_view home, const platform::IntegrationRoots& roots, std::string_view program);
[[nodiscard]] bool remove_menu_entry(std::string_view home, const platform::IntegrationRoots& roots, std::string& error);
// What the person has to know about `jage` in a terminal after `integrate`; empty where it writes no PATH entry.
[[nodiscard]] std::string_view terminal_sentence(std::string_view system) noexcept;
// The user's roots; JAGE_HUB_TEST_INTEGRATION=<folder> puts a build-tree program without compiled Hub keys into that folder and a hive file in it.
[[nodiscard]] platform::IntegrationRoots hub_integration_roots();

// What hub uninstall removes, named before anything goes; projects are never in it.
struct UninstallPlan {
    std::string home, state, hub_folder, tools, downloads;
    std::vector<std::string> hub_versions, engines;
    bool engines_too = false;
    std::vector<std::string> remove;  // the folders and files, in order
    std::vector<std::string> kept;    // what stays, each with its reason: a project inside it, or not JAGE's
};
// Where an uninstall may remove anything: never a volume's root, the user's home or a folder holding it, never two folders holding one another,
// and a released Hub only its default folders (JAGE_EXPORT_HOME and JAGE_HUB_STATE refused).
struct UninstallScope {
    std::string user_home;
    bool release = false, overridden = false;
};
[[nodiscard]] bool uninstall_scope(std::string_view home, std::string_view state, const UninstallScope& scope, std::string& error);
[[nodiscard]] UninstallScope this_uninstall_scope();
// What stops an uninstall now: an editor started from the home's engines, an operation's lock in <home>/locks.
[[nodiscard]] std::vector<std::string> uninstall_blockers(std::string_view home, std::string_view state);
// Only what JAGE wrote, by name or by its signed manifest, and never a folder with a project inside; the folders once empty.
[[nodiscard]] bool plan_uninstall(std::string_view home, std::string_view state, bool engines_too, UninstallPlan& out, std::string& error);
struct UninstallResult {
    std::vector<std::string> removed, entries, failed;
};
// The integration entries undone from their record first (a failure stops it there), then the plan's folders and files.
[[nodiscard]] bool run_uninstall(const UninstallPlan& plan, const platform::IntegrationRoots& roots, UninstallResult& out, std::string& error);
// The sentence that names the copy outside the home the person keeps: the application on macOS, the unpacked folder of `program` on Linux.
[[nodiscard]] std::string outside_copy_note(std::string_view system, std::string_view home, std::string_view program);

}  // namespace jage::hub
