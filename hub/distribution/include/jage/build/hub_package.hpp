#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/build/hub_selection.hpp"
#include "jage/build/pack.hpp"

// JAGE Hub packages in the Hub (docs/development.md, "Packaging"): the kind hub, its listing in a feed, its keys.
namespace jage::build {

inline constexpr std::string_view kHubFolder = "hub";                // a Hub package's files, a feed's listing folder, the home's Hub folder
inline constexpr std::string_view kHubListing = "hub.json";
inline constexpr std::string_view kHubListingSignature = "hub.sig";
inline constexpr std::string_view kHubState = "state.json";          // <home>/hub/state.json
inline constexpr std::string_view kHubFeedsSeen = "hub-feeds-seen.json";
inline constexpr std::string_view kHubBundle = "JAGE Hub.app";        // the macOS window
inline constexpr std::string_view kHubBundleProgram = "JAGE Hub.app/Contents/MacOS/JAGE Hub";
inline constexpr std::size_t kHubKeysMax = 3;

// The console program below a Hub's folder: bin/jage-hub, bin/jage-hub.exe on Windows.
[[nodiscard]] std::string hub_program_name();
// The console program of the Hub in `folder`.
[[nodiscard]] std::string hub_program_in(std::string_view folder);

// One trusted Hub key: the public key, its id (its first 16 hex digits) and whether it is the published development key.
struct HubKey {
    std::string public_key, id;
    bool development = false;
};
[[nodiscard]] bool engine_in_build_tree();

namespace distribution {
// The Hub keys this Hub trusts: JAGE_HUB_PUBLIC_KEY as compiled (up to three). Without one, a build-tree build (JAGE_BUILD_TREE) trusts the
// development key or JAGE_HUB_TEST_KEYS (keys separated by commas), and any other build trusts no Hub key.
[[nodiscard]] std::vector<HubKey> trusted_hub_keys();
// trusted_hub_keys' rule on its inputs: the compiled list (keys separated by commas), whether JAGE_BUILD_TREE applies, the test keys.
[[nodiscard]] std::vector<HubKey> hub_key_list(std::string_view compiled, bool build_tree, std::string_view test_keys);
[[nodiscard]] bool hub_keys_compiled();
// The Apple team whose Developer ID signature proves a Hub version its disk image installed: JAGE_HUB_APPLE_TEAM_ID as compiled; without it, a
// build-tree build (JAGE_BUILD_TREE) takes JAGE_HUB_TEST_TEAM, where "-" accepts an ad hoc signature; any other build names none.
[[nodiscard]] std::string hub_vendor_team();
inline constexpr std::string_view kHubTestAdHocTeam = "-";
// hub_vendor_team's rule on its inputs: a team is 10 upper-case letters and digits; empty when none applies.
[[nodiscard]] std::string hub_team_rule(std::string_view compiled, bool build_tree, std::string_view test_team);
// The development key of the kind hub, whose seed is published in the engine source.
[[nodiscard]] SigningKey hub_development_key();
[[nodiscard]] std::string hub_key_id(std::string_view public_key);
}  // namespace distribution
using distribution::hub_development_key;
using distribution::hub_key_id;
using distribution::hub_key_list;
using distribution::hub_keys_compiled;
using distribution::hub_team_rule;
using distribution::hub_vendor_team;
using distribution::trusted_hub_keys;
using distribution::kHubTestAdHocTeam;

// The key a Hub package and listing are signed with: JAGE_HUB_SIGNING_KEY, else the development key; it must be one this Hub trusts.
// `previous`: JAGE_HUB_SIGNING_KEY_PREVIOUS, which signs a listing a second time during a rollover; empty when unset.
[[nodiscard]] bool hub_signing_keys(SigningKey& key, std::vector<SigningKey>& previous, std::string& error);

struct HubManifest {
    std::string hub_version, hub_commit, system, channel;  // channel: stable or nightly
    bool window = false;                                   // the program has a window on its system
    std::string engine_version, engine_commit;             // the engine it is built on
    std::int64_t contract_min = 0, contract_max = 0;       // the contract majors it speaks
    std::vector<std::string> keys;                         // the trusted Hub keys it is compiled with
    std::vector<ExportFile> files;                         // hub/<path>, sorted
};
[[nodiscard]] std::string write_hub_manifest(const HubManifest& m);
// The kind hub of format version 2; `error` names the member.
[[nodiscard]] bool read_hub_manifest(std::string_view text, HubManifest& out, std::string& error);
// hub-<system>-<version>+<commit>.jageexport, the version without its build metadata.
[[nodiscard]] std::string hub_file_name(const HubManifest& m);

struct HubPackOptions {
    std::string root;     // the Hub's install folder
    std::string out;      // the archive
    std::string channel;  // stable or nightly
    bool without_signature = false;  // no key is read and the signature file stays empty: a release's archive, which its download carries and the Hub key signs later
};
struct HubPackResult {
    HubManifest manifest;
    std::string archive, sha256, key;  // key: the id of the key that signed it, empty without a signature
    bool development = false;           // signed with the development key, or without a signature a program that trusts one
    std::uint64_t size = 0;
};
// The root's program asked for its identity (hub status --json), its files packed below hub/, the manifest signed with the Hub key.
[[nodiscard]] bool pack_hub(const HubPackOptions& o, HubPackResult& out, std::string& error);
// An archive's signature against the trusted Hub keys before a byte of its manifest is parsed, then its kind, then every file.
[[nodiscard]] bool verify_hub_archive(std::string_view archive, HubManifest& out, std::string& key, std::vector<std::string>& mismatches, std::string& error);
// The archive a download carries, named by its SHA-256: with a signature it is verified as every other, without one `key` stays empty and its files are
// compared with its manifest. Any other bytes are refused.
[[nodiscard]] bool verify_carried_archive(std::string_view archive, std::string_view sha256, HubManifest& out, std::string& key, std::vector<std::string>& mismatches, std::string& error);
// The same archive with the Hub key's signature over its manifest, written to `signed_archive`; one that has a signature already is refused.
[[nodiscard]] bool sign_carried_archive(std::string_view archive, std::string_view signed_archive, HubPackResult& out, std::string& error);

struct HubListingEntry {
    std::string file, system, hub_version, hub_commit, channel, key, engine_version, engine_commit, sha256;
    std::uint64_t sequence = 0, size = 0;
    bool window = false, bridge = false;
    std::int64_t contract_min = 0, contract_max = 0;
};
struct HubListing {
    std::uint64_t generation = 0;
    std::int64_t expires = 0;  // Unix seconds: the end of the days a publish signs the listing for
    std::vector<HubListingEntry> files;
};
// A listing against its signature lines (one per key, "<hex> hub:<key id>"): one line must verify with a trusted key before a byte is parsed.
[[nodiscard]] bool parse_hub_listing(std::string_view text, std::span<const std::string> signatures, HubListing& out, std::string& error);
// Adds verified archives to hub.json and signs it under the feed lock; keep > 0 prunes nightlies, bridge entries trust two keys.
// No archive renews the listing (docs/development.md, "Packaging"); `days`: how long the signed listing counts.
inline constexpr std::uint32_t kListingDays = 30;
[[nodiscard]] bool publish_hub(std::string_view feed, std::span<const std::string> archives, std::uint32_t keep, bool bridge, std::vector<HubListingEntry>& added, std::string& error,
                               std::uint32_t days = kListingDays);
// A folder feed's hub/hub.json with the signatures that may belong to it (hub.sig, and hub.sig.next while a writer is between its steps), unverified;
// `none` when the folder holds no listing.
[[nodiscard]] bool read_hub_listing_files(std::string_view feed, std::string& text, std::vector<std::string>& signatures, bool& none, std::string& error);
// The listing a feed (folder or service) offers, verified and no older than one this home read; `remember` keeps a newer generation.
// `none`: the feed holds no listing (a folder without hub/hub.json, a service that answers 404), which is no error.
[[nodiscard]] bool read_hub_listing(std::string_view home, const FeedSource& source, bool remember, HubListing& out, bool& none, std::string& error);
// The generations of `location` forgotten from <home>/hub-feeds-seen.json; `forgotten` counts the rows.
[[nodiscard]] bool forget_hub_generations(std::string_view home, std::string_view location, std::string& error, std::size_t* forgotten = nullptr);
// A listing is offered for install and update until its signed expiry; past it, the refusal names the feed.
[[nodiscard]] bool hub_listing_current(const HubListing& listing, std::string_view location, std::string& error);
// The entry to install from a listing: this system, the channel (nightly takes both), `version` when named; the highest sequence.
[[nodiscard]] const HubListingEntry* choose_hub(const HubListing& listing, std::string_view version, std::string_view channel, std::string& error);

// What proves an installed version: its manifest's Hub key signature, the signature of the vendor's bundle that installed itself, or the SHA-256 of the
// manifest a setup brought without a signature, recorded in state.json when it was installed.
inline constexpr std::string_view kProofManifest = "manifest", kProofBundle = "bundle", kProofSetup = "setup";

struct InstalledHub {
    HubManifest manifest;
    std::string folder;             // <home>/hub/<version>
    std::string proof = std::string(kProofManifest);
    std::string key;                // the id of the key that signed it
    std::string manifest_sha256;    // of its manifest's bytes, which name its cache of verified files
    std::uint64_t sequence = 0;
    bool current = false;
};
// The system's own signature of an unpacked version in `folder`; `note` says what was checked or why nothing was.
using PlatformCheck = std::function<bool(const std::string& folder, std::string& note, std::string& error)>;
struct HubInstallOptions {
    std::string from;     // an archive, a folder feed, a feed service's URL or a configured feed's name; empty: the first configured feed with a listing
    std::string version;  // from a feed: this version; empty: the newest
    std::string channel = "stable";
    std::string token_file, pin;  // a feed service's, as jage engine install takes them
    bool use = false;     // make it the current Hub; also done when none is current
    bool older = false;   // also when the Hub in use has a higher version
    std::string carried_sha256;  // the archive `from` came inside the running download and is named by this SHA-256: its signature may be missing
    std::string home;
    PlatformCheck platform_check;  // asked of a macOS version before it is in its place; without it only a build tree without compiled Hub keys installs one
};
[[nodiscard]] bool install_hub(const HubInstallOptions& o, InstalledHub& out, std::string& error);
[[nodiscard]] bool list_hubs(std::string_view home, std::vector<InstalledHub>& out, std::vector<std::string>& problems, std::string& error);
[[nodiscard]] bool use_hub(std::string_view home, std::string_view version, InstalledHub& out, std::string& error);
[[nodiscard]] bool remove_hub(std::string_view home, std::string_view version, bool& was_current, std::string& error);
// use_hub for a caller that holds <home>/locks/hub.lock itself (a Hub's own update switch and its way back).
[[nodiscard]] bool use_hub_locked(std::string_view home, std::string_view version, InstalledHub& out, std::string& error);
// The current Hub's version from <home>/hub/current/selected, read and checked as manual 01 "JAGE Hub in the home" says, an earlier Hub's link as
// it stands; empty when none is current, false with the refusal's reason for a selection that is refused. Writes nothing.
[[nodiscard]] bool current_hub(std::string_view home, std::string& version, std::string& error);
// <home>/hub/current/JAGE Hub.exe: the Hub launcher the Windows Start menu and uninstall entries name, a path that never changes and is no link.
[[nodiscard]] std::string hub_launcher_path(std::string_view home);
// Under hub.lock, on Windows: jage-hub-launcher.exe of the current version, else the one beside this program, at hub_launcher_path; false
// when there is none. Other systems need no stable path: true, nothing placed. The second for a caller that holds hub.lock itself.
[[nodiscard]] bool place_hub_launcher(std::string_view home, std::string& error);
[[nodiscard]] bool place_hub_launcher_locked(std::string_view home, std::string& error);
// An installed Hub against its signed manifest; bin/jage-hub of a macOS Hub is the link install made and is exempt.
[[nodiscard]] bool verify_hub(std::string_view home, std::string_view version, InstalledHub& out, std::vector<std::string>& mismatches, std::string& error);
// Through the cache of verified files (docs/development.md, "Packaging"), <user cache>/JAGE/hub-verified/<manifest_sha256>.json: `files`
// checked, `hashed` read, `skipped` not read because a row of this manifest's hash still describes them.
struct HubVerifyCount {
    std::size_t files = 0, hashed = 0, skipped = 0;
};
// verify_hub with its counts; `trust_cache` false hashes every file (jage-hub-package verify), and either form writes the rows of the files that match.
[[nodiscard]] bool verify_hub(std::string_view home, std::string_view version, bool trust_cache, InstalledHub& out, std::vector<std::string>& mismatches, HubVerifyCount& count,
                              std::string& error);
// The version folder <home>/hub/<version> that `program`, a final path as executable_path gives it (no link is resolved here), names as
// bin/jage-hub, bin/jage-hub.exe, JAGE Hub.exe or JAGE Hub.app/Contents/MacOS/JAGE Hub; empty for any other path.
[[nodiscard]] std::string hub_version_folder(std::string_view program);
// The Hub this program runs from, through the cache; `packaged` false and nothing checked when hub_version_folder is empty.
// is true (JAGE_BUILD_TREE). A non-build-tree binary outside an installed version folder is refused. What a Hub asks before every install.
[[nodiscard]] bool check_hub_program(std::string_view program, InstalledHub& out, std::vector<std::string>& mismatches, bool& packaged, HubVerifyCount& count, std::string& error);
[[nodiscard]] bool check_running_hub(InstalledHub& out, std::vector<std::string>& mismatches, bool& packaged, HubVerifyCount& count, std::string& error);
// The rows of a version folder that was just written from a verified archive, without reading its files: install_hub records its own, a Hub that
// unpacks an update itself calls it after the rename. The folder's manifest must verify with a trusted Hub key.
[[nodiscard]] bool record_hub_verified(std::string_view folder, std::string& error);
// The signature of a signed archive put into the folder of a version its setup installed, when both hold the same manifest.
[[nodiscard]] bool take_signature(const InstalledHub& installed, const std::vector<std::uint8_t>& archive, std::string_view name, std::string& error);
// An installed version before it starts: every file against its manifest through the cache; a vendor's bundle is the system's to check.
[[nodiscard]] bool check_hub_start(std::string_view home, std::string_view version, std::string& error);
[[nodiscard]] bool check_running_start(std::string& error);

// <user data>/JAGE/hub/instance.lock, which a running Hub window holds (docs/development.md, "Packaging").
[[nodiscard]] std::string hub_instance_lock_path();
[[nodiscard]] bool hub_window_runs();
// `program` resolved lies below `folder` resolved.
[[nodiscard]] bool program_runs_below(std::string_view program, std::string_view folder);
// A project folder as a Hub's command line carries it: resolved and absolute.
[[nodiscard]] std::string hub_folder_argument(std::string_view folder);

// The Hub an engine hands over to: JAGE_HUB names its console program, else hub_program_in of the version current_hub names; `window` from state.json.
struct FoundHub {
    std::string program;
    bool window = false;
    bool named = false;  // JAGE_HUB named it
    std::string refused;  // when none is found: why the home's selection is refused; empty when no JAGE Hub is current
};
[[nodiscard]] bool find_hub(FoundHub& out);
// The two command lines an engine starts a Hub with (docs/development.md, "Packaging"), recorded in tests/contract/hub/: empty values are left out,
// a folder goes as hub_folder_argument makes it.
[[nodiscard]] std::vector<std::string> hub_open_arguments(std::string_view page, std::string_view project, std::string_view engine_commit);
[[nodiscard]] std::vector<std::string> hub_project_add_arguments(std::string_view folder, std::string_view engine_commit);

}  // namespace jage::build
