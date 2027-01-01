#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "engines.hpp"
#include "jage/build/codesign.hpp"
#include "jage/build/feed.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"

namespace jage::hub {

// The Hub's own update: source, choice, download, three signature checks, install beside, switch, watch, way back.
// Every function takes the home and the running Hub as values, so the suite drives them as any Hub would.

struct RunningHub {
    std::string version, commit, system;  // version: <semver>+<commit>, so two builds of one SemVer are two versions
};
// This program: the Hub's version and commit from its tags, the engine's system name.
[[nodiscard]] RunningHub running_hub();

// The platform's own signature of an unpacked version against the running Hub's.
using PlatformCheck = build::PlatformCheck;
// codesign::verify, or the suite's stand-in with fixture reports.
using VerifyCode = std::function<bool(std::string_view path, build::codesign::Kind kind, build::codesign::Report& report, std::string& error)>;

// The running Hub's own platform signature: a vendor's, verified but no vendor's (ad hoc, unsigned, a dry run), unreadable, or none on its system.
enum class OwnSignature : unsigned char { Vendor, NotVendor, Unreadable, None };
struct OwnPlatform {
    OwnSignature state = OwnSignature::None;
    build::codesign::Report report;
    std::string why;
};
[[nodiscard]] OwnPlatform own_platform_signature(std::string_view system, const VerifyCode& verify);

// The engine's http::request ends every request after 60 s in total; a download request of the Hub has that long.
inline constexpr std::int64_t kRequestLimitMs = 60000;

inline constexpr std::int64_t kWatchMs = 30000;  // how long the old Hub waits for the new one's confirmation

struct UpdateSetup {
    std::string home, state;
    RunningHub running;
    std::vector<build::HubKey> keys;  // the trusted Hub keys: an entry signed with another key is never offered
    std::string channel = "stable";   // nightly takes both channels
    std::string source;               // the settings' source, a configured feed's name; empty: state.json's source, else the first feed that lists a Hub
    bool build_folder = false;        // a Hub in a build folder or named by JAGE_HUB never updates itself
    PlatformCheck platform_check;
    std::int64_t watch_ms = kWatchMs;
    std::int64_t request_limit_ms = kRequestLimitMs;  // one download request's time, the engine's http::request limit
};
// The setup of this program: identity, trusted keys, channel, source, the platform check against its own signature.
// JAGE_HUB_TEST_SELF_UPDATE=1 lets a build-tree program without compiled Hub keys update itself (as JAGE_HUB_TEST_KEYS).
[[nodiscard]] UpdateSetup update_setup(std::string_view state, std::string_view home);
// The platform check of this program: a version's signature against its own. An install from an archive or a feed asks the same.
[[nodiscard]] PlatformCheck own_platform_check();
inline constexpr std::string_view kBuildFolderSentence = "this JAGE Hub runs from a build folder: it never updates itself";

// <home>/hub/state.json read whole, so members another version wrote stay; its empty form when there is none.
[[nodiscard]] bool read_update_state(std::string_view home, core::json::Value& out, std::string& error);
// Written through a sibling and one rename; only under the lock of the group hub.
[[nodiscard]] bool write_update_state(std::string_view home, const core::json::Value& state, std::string& error);
// <home>/locks/hub.lock with `what` and this process as its note; a holder is named in the refusal, `busy` says one holds it.
[[nodiscard]] bool lock_hub_group(std::string_view home, platform::FileLock& lock, std::string_view what, std::string& error, bool* busy = nullptr);

// Step 2 on a verified listing: the running Hub's sequence, and the entry offered, if any; `reason` says why none is.
[[nodiscard]] bool choose_update(const build::HubListing& listing, const core::json::Value& state, const UpdateSetup& setup, std::string_view source_location,
                                 std::uint64_t& running_sequence, build::HubListingEntry& out, std::string& reason);

struct CheckResult {
    std::string source_name, source_location;
    bool listed = false;  // the source holds a listing
    std::uint64_t generation = 0;
    std::int64_t expires = 0;
    std::uint64_t running_sequence = 0;
    bool offered = false;
    build::HubListingEntry offer;
    std::vector<std::string> engines_outside;  // installed engines the offered Hub does not speak the contract of, each with what stays possible
    std::string reason;                        // why nothing is offered
};
// Step 1 and 2: the source's listing read (generation remembered, expiry checked), the choice made; `source` gets the feed read.
[[nodiscard]] bool check_update(const UpdateSetup& setup, build::FeedSource& source, CheckResult& out, std::string& error);

struct ReadyHub {
    std::string version, commit, key, folder, source, platform_note;
    std::uint64_t sequence = 0;
    std::vector<std::string> engines_outside;  // the check's lines: a ready version with any is applied by a person's click only
};
// Step 3: download, size and SHA-256, Hub key, kind, system, files, unpacked beside, platform signature, one rename; state.json records it ready.
[[nodiscard]] bool fetch_update(const UpdateSetup& setup, const build::FeedSource& source, const build::HubListingEntry& entry, StepSink* sink, const std::atomic<bool>* cancel,
                                ReadyHub& out, std::string& error, const std::vector<std::string>& engines_outside = {});

// What a switch waits on: the program the new version is started as, and how.
enum class NewHubFace : unsigned char { Window, Console };
struct ApplyResult {
    bool confirmed = false;
    std::string version, previous, token, why;
    std::vector<std::string> log;  // what hub.log gained while the new Hub ran, its last lines
    std::uint32_t pid = 0;
};
// Steps 5 to 7: the ready version checked again, pending written and current switched, the new Hub started and watched; else the way back.
// `busy` says whether the caller runs an operation itself.
[[nodiscard]] bool apply_update(const UpdateSetup& setup, NewHubFace face, bool busy, ApplyResult& out, std::string& error);
// The ready version state.json names: installed, not failed, not held, not the running one, not lower and of a higher number from its source.
[[nodiscard]] bool ready_update(const UpdateSetup& setup, ReadyHub& out);
// The ready version against its signed manifest and the platform check, at the switch; `why` names what no longer holds.
[[nodiscard]] bool ready_still_good(const UpdateSetup& setup, const ReadyHub& ready, std::string& why);
// The way back by hand: use_hub, then every newer installed version held back until an entry above it appears; its failed row goes.
[[nodiscard]] bool use_version(const UpdateSetup& setup, std::string_view version, build::InstalledHub& out, std::vector<std::string>& held, std::string& error);
// A switch nobody confirmed and whose watch is gone: the version before it is current again and `back` names it; the
// switched one stays ready, so that Hub's start tries it once more under a watch. A watch that still runs changes nothing.
[[nodiscard]] bool end_open_switch(std::string_view home, std::string& back, std::string& error);
// The token of such a switch to `version`, which a window of `version` confirms itself after its first paint; empty: none.
[[nodiscard]] std::string open_switch_token(std::string_view home, std::string_view version);
// Ends a new Hub that did not confirm, and what it started, so it holds no lock of the old one.
void end_process(std::uint32_t pid) noexcept;

// Step 6 on the new Hub's side, after its own check: `confirmed` written for `token`, then every version but itself and the previous one removed.
[[nodiscard]] bool confirm_update(std::string_view home, std::string_view token, std::string_view version, std::vector<std::string>& removed, std::string& error);
// The new Hub's check of itself before it confirms: its home tier answers `engine list`.
[[nodiscard]] bool self_check(std::string_view home, std::string& error);

// The comparison of two platform signatures: signer, issuer, key, the team and the notarisation ticket on macOS, the secure timestamp.
[[nodiscard]] bool vendor_signed(const build::codesign::Report& r) noexcept;
[[nodiscard]] bool same_vendor(const build::codesign::Report& running, const build::codesign::Report& candidate, bool macos, std::string& why);
// Step 3 against `own` for a package of `system`: every program and library of the folder under the vendor's seal, or a refusal.
// Only `skip_allowed` (a build tree without compiled Hub keys) passes without the comparison, and says so.
[[nodiscard]] PlatformCheck platform_check_against(OwnPlatform own, std::string system, bool skip_allowed, VerifyCode verify);

[[nodiscard]] core::json::Value entry_json(const build::HubListingEntry& e);
[[nodiscard]] core::json::Value check_json(const CheckResult& r);
[[nodiscard]] core::json::Value ready_json(const ReadyHub& r);

}  // namespace jage::hub
