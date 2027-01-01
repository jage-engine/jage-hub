// hub.packages: what the Packages page and `jage-hub package` read of the engine's package answers.
#include <cstdio>
#include <string>
#include <vector>

#include "packages.hpp"
#include "jage/build/export_package.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/test/test.hpp"
#include "standin.hpp"

namespace p = jage::platform;
namespace h = jage::hub;
namespace j = jage::core::json;

namespace {

j::Value parsed(std::string_view text) {
    j::Value v;
    j::ParseError error;
    if (!j::parse(text, v, error)) std::printf("    %s\n", error.message.c_str());
    return v;
}

// The first recorded run of `feature` whose arguments hold `word`, as the engine printed it.
j::Value recorded_answer(std::string_view feature, std::string_view word) {
    j::Value doc;
    if (!hubtest::read_json(p::join(hubtest::recorded(hubtest::recorded_numbers().back()), std::string(feature) + ".json"), doc)) return {};
    for (const j::Value& run : doc.find("runs")->as_array()) {
        bool holds = false;
        for (const j::Value& a : run.find("args")->as_array()) holds = holds || a.as_string() == word;
        if (!holds) continue;
        std::string out = run.find("stdout")->as_string();
        // an operation's answer is its last record
        if (const std::size_t last = out.rfind("\n{", out.size() >= 2 ? out.size() - 2 : 0); last != std::string::npos && out.starts_with("{\"progress\"")) out = out.substr(last + 1);
        return parsed(out);
    }
    return {};
}

}  // namespace

JAGE_TEST(packages, the_list_reads_every_member_the_page_shows_and_the_tree_puts_what_a_package_requires_below_it) {
    const j::Value v = recorded_answer("package.list", "{work}/Fixture");
    const h::PackageList empty = h::read_package_list(v);
    JAGE_CHECK(empty.lock == "current" && empty.packages.empty() && empty.engine == "0.1.0-dev");
    const j::Value resolved = recorded_answer("package.resolve", "{work}/Resolved");
    const h::PackageList list = h::read_package_list(*resolved.find("result"));
    JAGE_CHECK(list.packages.size() == 2 && list.lock == "written" && list.changed == std::vector<std::string>({"kit added to 1.4.0", "sf-audio added to 1.2.0"}));
    JAGE_CHECK(list.packages[1].name == "sf-audio" && list.packages[1].dependencies == std::vector<std::string>({"kit"}) && list.packages[0].dependents == std::vector<std::string>({"sf-audio"}));
    JAGE_CHECK(list.packages[0].signing == "unsigned" && list.packages[0].source == "path" && list.packages[0].location == "../kit" && list.packages[0].bytes == 119);
    // a transitive package stands below the first direct package that requires it, each package once
    h::PackageList tree;
    tree.packages = {h::PackageRow{}, h::PackageRow{}, h::PackageRow{}, h::PackageRow{}};
    tree.packages[0].name = "base";
    tree.packages[1].name = "game";
    tree.packages[1].direct = true;
    tree.packages[1].dependencies = {"base", "mid"};
    tree.packages[2].name = "mid";
    tree.packages[2].dependencies = {"base"};
    tree.packages[3].name = "tool";
    tree.packages[3].direct = true;
    tree.packages[3].dependencies = {"base"};
    const std::vector<h::ShownRow> rows = h::package_tree(tree);
    JAGE_CHECK(rows.size() == 4 && rows[0].index == 1 && rows[0].depth == 0 && rows[1].index == 0 && rows[1].depth == 1 && rows[2].index == 2 && rows[2].depth == 1);
    JAGE_CHECK(rows[3].index == 3 && rows[3].depth == 0);
    // one no package requires still shows, indented
    tree.packages[1].dependencies = {"mid"};
    const std::vector<h::ShownRow> orphan = h::package_tree(tree);
    JAGE_CHECK(orphan.size() == 4 && orphan[1].index == 2 && orphan[2].index == 0 && orphan[2].depth == 2 && orphan[3].index == 3);
}

JAGE_TEST(packages, the_banner_offers_resolve_for_a_stale_or_missing_lock_and_restore_for_a_missing_package) {
    h::PackageList list;
    list.lock = "current";
    JAGE_CHECK(h::package_banner(list).action.empty());
    // the engine's reason ends with the terminal's command, which is the banner's button
    list.lock = "stale";
    list.stale_reason = "kit's range changed: run jage package resolve";
    JAGE_CHECK(h::package_banner(list).action == "resolve" && h::package_banner(list).text == "The lock is stale: kit's range changed.");
    list.lock = "missing";
    list.stale_reason = "the project has no packages.lock.json: run jage package resolve";
    JAGE_CHECK(h::package_banner(list).action == "resolve" && h::package_banner(list).text == "The project has no lock yet: Resolve writes it.");
    list.lock = "current";
    list.stale_reason.clear();
    list.packages.resize(3);
    list.packages[0].state = "missing";
    list.packages[1].state = "ok";
    list.packages[2].state = "linked";
    JAGE_CHECK(h::package_banner(list).action == "restore" && h::package_banner(list).text == "1 package is not installed.");
    list.packages[2].state = "missing";
    JAGE_CHECK(h::package_banner(list).text == "2 packages are not installed.");
}

JAGE_TEST(packages, search_outdated_and_info_read_as_the_engine_answers_and_update_all_names_what_it_changes) {
    const h::PackageSearch s = h::read_package_search(recorded_answer("package.search", "{work}/vendor-feed"));
    JAGE_CHECK(s.packages.size() == 1 && s.packages[0].name == "tone" && s.packages[0].candidate == "1.0.0" && s.packages[0].state == "installed");
    JAGE_CHECK(s.needs_key == std::vector<std::string>({"nda:acme"}) && s.feeds.size() == 3 && s.feeds[2].reachable);
    // installed means in the store, which every project shares: a project that does not list it gets Add
    JAGE_CHECK(h::search_state(s.packages[0], false) == "in the store" && h::offers_add(s.packages[0], false));
    JAGE_CHECK(h::search_state(s.packages[0], true) == "in the project" && !h::offers_add(s.packages[0], true));
    h::SearchRow closed = s.packages[0];
    closed.state = "needs-licence";
    JAGE_CHECK(!h::offers_add(closed, false));
    closed.state = "available";
    closed.candidate.clear();
    JAGE_CHECK(!h::offers_add(closed, false));
    // a feed that is not reached carries the engine's note that names it
    const h::PackageSearch unreached = h::read_package_search(parsed(
        R"({"feeds": [{"location": "https://feeds.example.com/a", "reachable": false}, {"location": "/feeds/b", "reachable": true}], "packages": [], "needs_key": [],)"
        R"( "notes": ["the feed https://feeds.example.com/a is not reachable: timed out"]})"));
    JAGE_CHECK(!unreached.feeds[0].reachable && unreached.feeds[0].why == "the feed https://feeds.example.com/a is not reachable: timed out" && unreached.feeds[1].why.empty());
    JAGE_CHECK(h::feed_unreached(unreached.notes) && !h::feed_unreached(s.notes));
    const h::Outdated outdated = h::read_outdated(recorded_answer("package.outdated", "{work}/Fed"));
    JAGE_CHECK(outdated.packages.size() == 2 && outdated.packages[0].reason.starts_with("a path package") && h::update_all_changes(outdated, h::PackageList{}).empty());
    // a newer candidate is a change, a lower one never is; a git package is fetched again
    h::Outdated newer;
    newer.packages = {{"tone", "1.0.0", "1.2.0", "1.3.0", "", true}, {"kit", "1.4.0", "", "", "a path package", true}, {"glow", "", "2.0.0", "2.0.0", "", false},
                      {"old", "2.0.0", "1.9.0", "2.0.0", "", true}, {"same", "1.10.0", "1.9.0", "1.10.0", "", true}};
    h::PackageList with_git;
    with_git.packages.resize(1);
    with_git.packages[0].name = "shader-kit";
    with_git.packages[0].source = "git";
    with_git.packages[0].location = "https://user:secret@git.example.com/team/shader-kit.git";
    JAGE_CHECK(h::update_all_changes(newer, with_git) ==
               std::vector<std::string>({"tone 1.0.0 to 1.2.0", "glow (not locked) to 2.0.0", "shader-kit: fetched again from git.example.com"}));
    const h::PackageInfo info = h::read_package_info(recorded_answer("package.info.name", "tone"));
    JAGE_CHECK(info.licence == "MIT" && info.admits_engine && info.versions.size() == 1 && info.versions[0].version == "1.0.0" && info.versions[0].candidate && info.bytes == 1701);
    // the version choice starts at the locked version, then the newer candidates newest first; never a yanked one or one the engine does not take
    h::PackageInfo many;
    many.versions = {{"1.0.0", "", false, true}, {"1.3.0", "", true, true}, {"1.4.0", "", false, true}, {"1.5.0", "", false, true}, {"1.10.0", "", false, true}, {"1.6.0", "for engine 2", false, false}};
    JAGE_CHECK(h::version_choices(many, "1.4.0") == std::vector<std::string>({"1.4.0", "1.10.0", "1.5.0"}));
    JAGE_CHECK(h::version_choices(many, "") == std::vector<std::string>({"1.10.0", "1.5.0", "1.4.0", "1.0.0"}));
}

JAGE_TEST(packages, remove_unused_keeps_what_any_listed_project_uses_and_everything_while_one_cannot_be_asked) {
    const h::PackageStore recorded = h::read_package_store(recorded_answer("package.cache", "list"));
    JAGE_CHECK(recorded.entries.size() == 1 && recorded.entries[0].name == "tone" && recorded.entries[0].source == "feed" && recorded.bytes == 1311 && recorded.store == "{work}/store");
    h::PackageStore store;
    store.entries = {{"tone", "1.0.0", "feed", 10}, {"tone", "1.1.0", "feed", 10}, {"sf-audio", "1.2.0", "feed", 10}, {"kit", "1.4.0", "feed", 10},
                     {"shader-kit", "", "git", 10}, {"old", "", "legacy", 10}};
    h::PackageList a;
    a.lock = "current";
    a.packages.resize(1);
    a.packages[0].name = "tone";
    a.packages[0].version = "1.1.0";
    h::PackageList b = a;
    b.packages[0].name = "sf-audio";
    b.packages[0].version = "1.2.0";
    const auto names = [](const h::StoreSweep& s) {
        std::vector<std::string> out;
        for (const h::StoreEntry& e : s.remove) out.push_back(e.name + " " + e.version);
        return out;
    };
    // the package another listed project uses stays; a version no project uses goes; an entry without a version or placed by hand never
    const h::StoreSweep two = h::unused_entries(store, {h::project_use("/games/A", a), h::project_use("/games/B", b)});
    JAGE_CHECK(names(two) == std::vector<std::string>({"tone 1.0.0", "kit 1.4.0"}) && two.unasked.empty());
    // a project without a lock keeps every entry of the names it lists, whatever their version
    h::PackageList unlocked;
    unlocked.lock = "missing";
    unlocked.packages.resize(1);
    unlocked.packages[0].name = "tone";
    JAGE_CHECK(names(h::unused_entries(store, {h::project_use("/games/A", b), h::project_use("/games/C", unlocked)})) == std::vector<std::string>({"kit 1.4.0"}));
    // a project whose engine cannot answer keeps every entry, and is named
    h::ProjectUse silent;
    silent.folder = "/games/D";
    silent.why = "engine 0.1.0-dev gave no answer to package.list within 30 s";
    const h::StoreSweep kept = h::unused_entries(store, {h::project_use("/games/A", a), silent});
    JAGE_CHECK(kept.remove.empty() && kept.unasked == std::vector<std::string>({"/games/D: engine 0.1.0-dev gave no answer to package.list within 30 s"}));
}

JAGE_TEST(packages, only_unsigned_and_development_packages_carry_a_warning_badge) {
    // package.list answers unverified for every feed row: no warning for it
    JAGE_CHECK(!h::signing_warns("unverified") && !h::signing_warns("release") && h::signing_warns("unsigned") && h::signing_warns("development"));
    const h::PackageList listed = h::read_package_list(*recorded_answer("package.resolve", "{work}/Resolved").find("result"));
    JAGE_CHECK(!listed.packages.empty() && h::signing_warns(listed.packages[0].signing));
}

JAGE_TEST(packages, a_text_of_a_feed_or_a_package_is_cleaned_and_a_git_location_shows_its_host_alone) {
    const h::PackageList list = h::read_package_list(parsed(
        "{\"lock\": \"current\", \"packages\": [{\"name\": \"evil\\u001b[2J\", \"version\": \"1.0.0\", \"display_name\": \"a\\u202eb\", \"source\": \"git\","
        " \"location\": \"https://user:secret@git.example.com:8443/team/evil.git?token=abc\", \"state\": \"ok\", \"direct\": true}]}"));
    JAGE_CHECK(list.packages.size() == 1 && list.packages[0].name.find('\x1b') == std::string::npos && list.packages[0].display_name.find("\xe2\x80\xae") == std::string::npos);
    const std::string shown = h::shown_location(list.packages[0].source, list.packages[0].location);
    JAGE_CHECK(shown == "git.example.com");
    JAGE_CHECK(h::git_host("git@forge.example.org:team/kit.git") == "forge.example.org" && h::git_host("ssh://git@host.example:22/x.git") == "host.example");
    JAGE_CHECK(h::git_host("file:///Users/someone/repos/kit") == "a local repository" && h::git_host("kit") == "a git repository");
    JAGE_CHECK(h::git_host("https://[2001:db8::1]:8443/x.git") == "[2001:db8::1]");
    JAGE_CHECK(h::git_host("https://git.example.com#v1") == "git.example.com");
    JAGE_CHECK(h::shown_location("path", "../kit") == "../kit");
    // a feed location keeps no user part
    JAGE_CHECK(h::shown_location("feed", "https://studio@feeds.example.com/jage") == "https://feeds.example.com/jage");
    // marks that hide characters are replaced too
    const std::string hidden = h::clean_line("tone\xe2\x80\x8b\xef\xbb\xbf\xe2\x81\xa0x", 100);
    JAGE_CHECK(hidden.find("\xe2\x80\x8b") == std::string::npos && hidden.find("\xef\xbb\xbf") == std::string::npos && hidden.find("\xe2\x81\xa0") == std::string::npos);
    JAGE_CHECK(hidden == "tone\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbdx");
}

JAGE_TEST(packages, a_key_file_is_checked_as_the_cli_reads_it_and_must_hold_the_key_of_its_class) {
    const jage::test::TempDir tmp("hub-packages-key");
    std::string error;
    JAGE_CHECK(!h::check_key_file("", "nda:acme", error) && error == "name the key file of the class nda:acme");
    JAGE_CHECK(p::write_text(tmp.child("not-a-key.txt"), "hello\n"));
    JAGE_CHECK(!h::check_key_file(tmp.child("not-a-key.txt"), "nda:acme", error) && error.starts_with("the key file " + tmp.child("not-a-key.txt") + " cannot be used: "));
    JAGE_CHECK(!h::check_key_file(tmp.child("missing.key"), "nda:acme", error));
    namespace b = jage::build;
    const std::string hex = b::export_development_key(b::kKindExport, "public").public_hex();
    JAGE_CHECK(p::write_text(tmp.child("acme.key"), b::write_export_key_file({"nda:acme", hex, false})) &&
               p::write_text(tmp.child("other.key"), b::write_export_key_file({"nda:other", hex, false})));
    JAGE_CHECK(h::check_key_file(tmp.child("acme.key"), "nda:acme", error));
    JAGE_CHECK(!h::check_key_file(tmp.child("other.key"), "nda:acme", error) && error == "the key file " + tmp.child("other.key") + " holds the key of the class nda:other, not of nda:acme");
}
