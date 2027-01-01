#pragma once
#include <cstddef>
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

// One package of a project's closure as package.list names it; every text cleaned for a page.
struct PackageRow {
    std::string name, version, display_name, source, cls, signing, location, state, linked_version, range_from, range_below;
    bool direct = false, yanked = false;
    std::vector<std::string> dependencies, dependents, parts;
    std::int64_t bytes = 0;
};
// The object of package.list and of the result of every package change.
struct PackageList {
    std::string project, engine, lock, stale_reason;
    std::vector<PackageRow> packages;
    std::vector<std::string> notes;
    std::vector<std::string> changed;  // "<name> <from> to <to>" per change of a result
};
[[nodiscard]] PackageList read_package_list(const core::json::Value& v);

// A package the feeds offer for the project's engine (package.search).
struct SearchRow {
    std::string name, display_name, description, cls, feed, state, candidate, newest, licence;
};
struct FeedReach {
    std::string location;
    bool reachable = true;
    std::string why;  // the engine's note that names the location, for a feed it did not reach
};
struct PackageSearch {
    std::vector<FeedReach> feeds;
    std::vector<SearchRow> packages;
    std::vector<std::string> needs_key;  // the vendor classes whose key file this user lacks
    std::vector<std::string> notes;
};
[[nodiscard]] PackageSearch read_package_search(const core::json::Value& v);

// One row of package.outdated, and what Update all changes: one line per package whose candidate is not its locked version.
struct OutdatedRow {
    std::string name, locked, candidate, newest, reason;
    bool direct = false;
};
struct Outdated {
    std::vector<OutdatedRow> packages;
    std::vector<std::string> notes;
};
[[nodiscard]] Outdated read_outdated(const core::json::Value& v);
// What Update all changes: "<name> <locked> to <candidate>" for a newer candidate, and "<name>: fetched again from <host>" for each git package of the list.
[[nodiscard]] std::vector<std::string> update_all_changes(const Outdated& outdated, const PackageList& list);
// Whether a note of the engine says a feed was not reached ("the feed <location> is not reachable: ...").
[[nodiscard]] bool feed_unreached(const std::vector<std::string>& notes);

// package.info of a name: the descriptor's description and licence, whether this engine is admitted, the versions the feeds offer.
struct PackageVersion {
    std::string version, reason;
    bool yanked = false, candidate = false;
};
struct PackageInfo {
    std::string name, description, licence, reason;
    bool admits_engine = true;
    std::int64_t bytes = 0;
    std::vector<PackageVersion> versions;
};
[[nodiscard]] PackageInfo read_package_info(const core::json::Value& v);
// The version choice of a detail: the locked version first, then the candidates newer than it, newest first; never a yanked one or one the engine does not take.
[[nodiscard]] std::vector<std::string> version_choices(const PackageInfo& info, std::string_view locked);

// package.cache list: the store's folder and its entries.
struct StoreEntry {
    std::string name, version, source;
    std::int64_t bytes = 0;
};
struct PackageStore {
    std::string store;
    std::vector<StoreEntry> entries;
    std::int64_t bytes = 0;
};
[[nodiscard]] PackageStore read_package_store(const core::json::Value& v);

// What one listed project uses, as its own engine's package.list answered (no project evicts another's package).
struct ProjectUse {
    std::string folder;
    bool asked = false;     // its engine answered package.list
    std::string why;        // why it could not be asked
    bool current = false;   // its lock is current, so its versions are the ones it uses
    std::vector<std::pair<std::string, std::string>> packages;  // name and version of each package of its closure
};
// "Remove unused": versioned store entries no listed project keeps.
struct StoreSweep {
    std::vector<StoreEntry> remove;
    std::vector<std::string> unasked;  // "<folder>: <why>" of each project that could not be asked
};
[[nodiscard]] StoreSweep unused_entries(const PackageStore& store, const std::vector<ProjectUse>& projects);
[[nodiscard]] ProjectUse project_use(std::string folder, const PackageList& list);

// Search rows: the state a row shows ("installed" means in the store, which every project shares) and whether Add is offered for it.
[[nodiscard]] std::string search_state(const SearchRow& r, bool in_project);
[[nodiscard]] bool offers_add(const SearchRow& r, bool in_project);
// A signing that gets a warning badge: unsigned and development; release and the list's unverified do not.
[[nodiscard]] bool signing_warns(std::string_view signing);

// The host of a git URL (https://, ssh://, file:// and user@host:path), "a local repository" for file://; never its user, path or query.
[[nodiscard]] std::string git_host(std::string_view url);
// What a page shows for a package's location: a git source by its host alone, a URL without its user part, a folder as it is.
[[nodiscard]] std::string shown_location(std::string_view source, std::string_view location);

// The banner over the list: Resolve for a stale or missing lock, Restore for a current lock that misses a package; no action: no banner.
struct Banner {
    std::string text, action;  // action: "resolve", "restore" or empty
};
[[nodiscard]] Banner package_banner(const PackageList& list);

// The rows in the page's order: each direct package, then what it requires indented below it, every package once.
struct ShownRow {
    std::size_t index = 0;
    int depth = 0;
};
[[nodiscard]] std::vector<ShownRow> package_tree(const PackageList& list);

// The engine that manages a project's packages: the project's engine (its file, then the list), else the current one, else the newest.
struct PackageEngine {
    bool ok = false;
    std::string refusal;  // no such engine, or one whose features lack package.list ("packages need engine <version> or newer")
    InstalledEngineRef engine;
    std::shared_ptr<EngineClient> client;
};
// A query: never on the window's thread.
[[nodiscard]] PackageEngine package_engine(std::string_view state, std::string_view home, std::string_view folder);
// The sentence of a control whose feature the engine lacks; empty when it is offered.
[[nodiscard]] std::string package_gate(const EngineClient& client, std::string_view feature);
// Whether the engine adds a package by its name from the feeds: the form came with the ids package.add and package.update (P3).
[[nodiscard]] std::string add_by_name_gate(const EngineClient& client);

// A vendor class's key file as the CLI reads it: false with the sentence when it is no key file or holds the key of another class.
[[nodiscard]] bool check_key_file(std::string_view path, std::string_view access, std::string& error);

}  // namespace jage::hub
