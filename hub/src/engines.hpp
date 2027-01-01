#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine_client.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/core/json.hpp"

namespace jage::hub {

// The home tier of the Engines page: the package library's functions, never an installed engine's files.

// An installed engine with what its start check said.
struct EngineRow {
    build::InstalledEngine engine;
    Handshake handshake;
    std::string modules;
    [[nodiscard]] const std::string& commit() const noexcept { return engine.manifest.engine_commit; }
};
// The engines of `home` with the handshake of each from <state>/engines.json, else run and recorded; `problems` the folders that do not read.
// A query per engine without a record: never on the window's thread.
[[nodiscard]] std::vector<EngineRow> engine_rows(std::string_view state, std::string_view home, std::vector<std::string>& problems, std::string& error);
// The row as `engine list --json` prints it: build::engine_json with the member "contract" (reading, standing, line, major, minor, version_text).
[[nodiscard]] core::json::Value engine_row_json(const EngineRow& row);
[[nodiscard]] core::json::Value handshake_summary(const Handshake& h);

// One engine package of this system a feed offers.
struct Offer {
    std::string commit, version, access, file;
    std::uint64_t sequence = 0, size = 0;
    bool installed = false, newer = false;
    std::vector<std::string> modules{};  // the names of an engine's modules, sorted; empty too where the pinned engine library reads none from the index
};
// A configured feed as the page shows it, and what reading it gave.
struct FeedRow {
    std::string name, location, token_file, pin;
    bool read = false, reachable = false;
    bool open_source = false;  // the compiled public source, which no person added
    std::string error;         // why it could not be read, cleaned
    std::string note;          // one of the two addresses of the public source gave no list
    std::vector<Offer> offers;
};
// What the feeds offer: each feed's engines of this system, the newer ones marked by the rule of section 5, and "Update to" over all feeds.
struct Available {
    std::vector<FeedRow> feeds;
    bool has_update = false;
    Offer update;
    std::string update_feed;
};
// The configured feeds without reading them; a broken feeds.json is `error`.
[[nodiscard]] bool configured_feeds(std::string_view home, std::vector<FeedRow>& out, std::string& error);
// Reads every configured feed; `report` (may be null) gets each feed's name before it is read and returns false to stop. Nothing is read without a feed.
using FeedReport = bool (*)(void* user, std::string_view feed);
[[nodiscard]] bool read_available(std::string_view home, const std::vector<build::InstalledEngine>& installed, Available& out, std::string& error, FeedReport report = nullptr,
                                  void* user = nullptr);
// The installed and newer marks of every offer and "Update to", for the engines installed now.
void settle_available(Available& a, const std::vector<build::InstalledEngine>& installed);
// What `engine list --feeds --json` printed, read back with every text cleaned again.
[[nodiscard]] bool available_from_json(const core::json::Value& v, Available& out);
// Section 5, "What newer means", for one feed's classes and the current engine (null: none, so nothing is newer); only an engine with modules of the same names is.
void mark_newer(std::vector<Offer>& offers, const build::InstalledEngine* current);
[[nodiscard]] core::json::Value available_json(const Available& a);

// A feed row's text: the location, "token file" and "pin" when set; never a token.
[[nodiscard]] core::json::Value feed_json(const FeedRow& f);

// The platforms whose export packages are installed for `engine`, asked of that engine through export.available; false with `why` when it did not answer.
[[nodiscard]] bool installed_platforms(std::string_view state, std::string_view home, const EngineRow& engine, std::vector<std::string>& out, std::string& why);

// The steps of an install or update, reported to a progress sink; false stops.
class StepSink {
public:
    virtual ~StepSink() = default;
    virtual bool step(std::string_view step, std::uint64_t done, std::uint64_t total) = 0;
};

// One export package installed by the new engine after an install or an update.
struct PlatformStep {
    std::string platform, state, detail;  // state: installed, skipped or failed
};
[[nodiscard]] core::json::Value platform_steps_json(const std::vector<PlatformStep>& steps);
// `engine install`: the engine from a configured feed, its start check, its tool needs and the export packages of `platforms` by the new engine
// itself, which looks for each in every configured feed.
struct InstallResult {
    EngineRow row;
    std::vector<PlatformStep> platforms;
};
[[nodiscard]] bool install_engine_with_platforms(std::string_view state, std::string_view home, std::string_view feed, std::string_view commit, bool use,
                                                 const std::vector<std::string>& platforms, StepSink* sink, InstallResult& out, std::string& error);
// `engine install --file`: an engine archive a person chose, checked by its signature as a feed's is, its tool needs and its start check.
[[nodiscard]] bool install_engine_archive(std::string_view state, std::string_view home, std::string_view archive, bool use, StepSink* sink, InstallResult& out,
                                          std::string& error);

// `engine update`: the newest engine by section 5 downloaded with its progress, its start check, then build::update_engine with every configured
// feed (the chosen one first) for the export packages and the switch; engines projects record or editors run from stay.
struct UpdateResult {
    bool updated = false;
    std::string previous, feed;
    EngineRow row;
    std::vector<PlatformStep> platforms;
    std::vector<std::string> removed, warnings;
};
[[nodiscard]] bool update_current_engine(std::string_view state, std::string_view home, std::uint32_t keep, StepSink* sink, UpdateResult& out, std::string& error);

// Verify: every mismatch, and the start check run again.
struct VerifyResult {
    EngineRow row;
    std::vector<std::string> mismatches;
};
[[nodiscard]] bool verify_installed_engine(std::string_view state, std::string_view home, std::string_view commit, VerifyResult& out, std::string& error);

// The feeds: by hand (a folder or an https URL with a token file and a pin) or from an access file, and removed by name.
// An access file is read from a copy of this user's alone in <home>/feed-access; a newer file for the same feed takes the copy's place.
inline constexpr std::string_view kFeedAccessFolder = "feed-access";
// What a person reads where this system has no TLS for the Hub.
inline constexpr std::string_view kNoHttpsSentence =
    "JAGE Hub cannot open https addresses on this system. Engines from a file, from a feed folder and from an http feed on this machine install without it";
// A sentence of the package library as the Hub shows it: cleaned, a missing TLS in the words above.
[[nodiscard]] std::string library_sentence(std::string_view text);
[[nodiscard]] bool add_feed(std::string_view home, std::string_view name, std::string_view location, std::string_view token_file, std::string_view pin, FeedRow& out,
                            std::string& error);
[[nodiscard]] bool add_feed_from_access(std::string_view home, std::string_view access_file, std::string_view name, FeedRow& out, std::string& error);
[[nodiscard]] bool remove_feed(std::string_view home, std::string_view name, std::string& error);

// "0.1.0-dev 0ff3a47041d9", with modules as engine_text says it: how the page names an engine.
[[nodiscard]] std::string engine_name(std::string_view version, std::string_view commit, std::string_view modules = {});
[[nodiscard]] std::string engine_name(const EngineRow& row);
[[nodiscard]] std::string engine_name(const Offer& offer);

}  // namespace jage::hub
