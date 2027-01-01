#pragma once
#include <atomic>
#include <string>
#include <string_view>

#include "jage/build/feed.hpp"
#include "jage/build/hub_package.hpp"

// The public source at the release pages of GitHub (docs/development.md "The public source"): signed lists at fixed addresses, files at the
// places a list names, both brought into a folder feed of the home, from which the package library reads and installs.
namespace jage::hub {

inline constexpr std::string_view kReleaseFolder = "public-source";       // below the home
inline constexpr std::string_view kReleaseList = "jage-release-list";     // the format of both lists
inline constexpr std::string_view kEngineList = "engines.json";
inline constexpr std::string_view kHubList = "hub.json";

// The folder feed of the home as feeds.json names it.
[[nodiscard]] std::string release_folder(std::string_view home);
// Makes the folder for the source at `address`; one that held another address is emptied and its generations are forgotten.
[[nodiscard]] bool prepare_release_folder(std::string_view home, std::string_view address, std::string& error);

// A file's place below the address: <repository>/releases/download/<tag>/<name>, the repository one of ours.
[[nodiscard]] bool release_place_valid(std::string_view place, std::string_view name) noexcept;

// The newest signed list of engines of the two addresses into the folder; one that does not verify, or none at all, is an error. `note`: which address gave
// no list while the other one did.
[[nodiscard]] bool refresh_engine_list(std::string_view home, std::string_view address, std::string& note, std::string& error);
// The same for the list of Hubs; `none`: the address has none.
[[nodiscard]] bool refresh_hub_list(std::string_view home, std::string_view address, bool& none, std::string& error);

// The engine of `options` the folder's list names: its file, then the library's install from the folder. The file goes afterwards, a broken one stays.
[[nodiscard]] bool install_engine_from_release(std::string_view home, std::string_view address, const build::FeedSource& source, const build::EngineInstallOptions& options,
                                               build::InstalledEngine& out, std::string& error, build::ProgressSink* progress);
// The Hub package of a verified entry into the folder's listing folder.
[[nodiscard]] bool bring_hub_file(std::string_view home, std::string_view address, const build::HubListingEntry& entry, build::ProgressSink* progress, const std::atomic<bool>* cancel,
                                  std::string& error);
void drop_hub_file(std::string_view home, const build::HubListingEntry& entry);

}  // namespace jage::hub
