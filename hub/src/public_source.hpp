#pragma once
#include <string>
#include <string_view>

#include "jage/build/feed.hpp"
#include "jage/core/json.hpp"

// The public source of the open engine, compiled in (docs/development.md "The public source"): it needs no key, no access file and no account.
namespace jage::hub {

struct PublicSource {
    std::string name, location;  // the https address; empty: this Hub has none
    [[nodiscard]] bool there() const noexcept { return !location.empty(); }
};
// The compiled source. JAGE_HUB_TEST_SOURCE=<address or off> takes its place in a build-tree program without compiled Hub keys.
[[nodiscard]] PublicSource public_source();

// Whether the person kept it: on unless the settings hold "public_source": false, which a removal writes.
[[nodiscard]] bool public_source_kept(const core::json::Value& settings);

// Writes the source among the feeds of `home`, where an installed engine's own jage reads it too, unless it is there, was removed or a script runs.
[[nodiscard]] bool keep_public_source(std::string_view state, std::string_view home, std::string& error);
// The person's way back after a removal.
[[nodiscard]] bool add_public_source(std::string_view state, std::string_view home, std::string& error);

// Whether a configured feed is the public source: the folder of the home its lists and files come into.
[[nodiscard]] bool is_public_source(std::string_view home, std::string_view location);

// What a configured feed offers; of the public source the newest list is brought first. `note`: one of its two addresses gave no list, which hub.log says once too.
[[nodiscard]] bool read_source_view(std::string_view home, const build::FeedSource& source, build::FeedView& out, std::string& error, bool* unreachable = nullptr, std::string* note = nullptr);
// An engine the view just read offers; from the public source its file is brought first.
[[nodiscard]] bool install_from_source(std::string_view home, const build::FeedSource& source, const build::EngineInstallOptions& options, build::InstalledEngine& out, std::string& error,
                                       build::ProgressSink* progress);

// Removes a feed by name; the public source stays away until add_public_source.
[[nodiscard]] bool remove_configured_feed(std::string_view state, std::string_view home, std::string_view name, std::string& error);

}  // namespace jage::hub
