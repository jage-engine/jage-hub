#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "jage/build/hub_package.hpp"

namespace jage::hub {

// This program's SemVer (from the Hub's tags with the engine's rule), its version with the commit, the commit and the pinned engine commit.
[[nodiscard]] std::string_view hub_version_name() noexcept;
[[nodiscard]] std::string_view hub_version() noexcept;
[[nodiscard]] std::string_view hub_build_commit() noexcept;
[[nodiscard]] std::string_view hub_engine_pin() noexcept;
// The address of the open engine's public source and the name of its feed (JAGE_HUB_PUBLIC_SOURCE, JAGE_HUB_PUBLIC_SOURCE_NAME); an empty address: none.
[[nodiscard]] std::string_view hub_public_source() noexcept;
[[nodiscard]] std::string_view hub_public_source_name() noexcept;
// The page the JAGE Hub's files are downloaded from (-DJAGE_HUB_DOWNLOAD_PAGE).
[[nodiscard]] std::string_view hub_download_page() noexcept;

// What About shows of this program and the logs Learn names.
struct Identity {
    std::string version, commit;                // the Hub's: <semver>+<commit>, and the commit
    std::string engine_version, engine_commit;  // the pinned engine it is built on
    std::string editor_log, hub_log;
    std::vector<build::HubKey> keys;  // the Hub keys this build trusts
    bool build_folder = false;        // it runs from a build folder (hub_from_build_folder)
    bool setup_updates = false;       // no publisher signed this Windows Hub: it never updates itself, a newer version comes as a new setup program
};
// What the install page and About say of such a Hub, and of a trial, which is on no page.
inline constexpr std::string_view kSetupUpdates = "This JAGE Hub does not update itself: a new version comes as a new setup program from the download page.";
inline constexpr std::string_view kTrialUpdates = "This is a trial: a newer version comes as a new setup program.";
// This build's identity; `state` holds hub.log.
[[nodiscard]] Identity compiled_identity(std::string_view state);
// The program runs from a build folder (a folder above it holds CMakeCache.txt) or JAGE_HUB names it: such a Hub never updates itself.
[[nodiscard]] bool hub_from_build_folder();
// Whether `key` is the development Hub key, also where it is compiled in as a trial's key.
[[nodiscard]] inline bool development_hub_key(const build::HubKey& key) { return key.development || key.public_key == build::hub_development_key().public_hex(); }
[[nodiscard]] inline bool trial_hub(const Identity& id) { return build::hub_keys_compiled() && std::ranges::any_of(id.keys, development_hub_key); }

}  // namespace jage::hub
