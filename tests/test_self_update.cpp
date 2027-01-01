// hub.self_update and hub.self_update_window: the Hub's own update; the cases are listed in docs/development.md, "Tests", hub.self_update.
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "first_install.hpp"
#include "hub_fixture.hpp"
#include "self_update.hpp"
#include "jage/assets/http.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/json.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/net.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/platform/tls.hpp"
#include "jage/test/network.hpp"
#include "jage/test/test.hpp"
#include "app/hub_app.hpp"
#include "identity.hpp"

namespace p = jage::platform;
namespace j = jage::core::json;
namespace b = jage::build;
namespace h = jage::hub;

namespace {

const std::string kSystem(jage::core::build_platform());

// A home with one folder feed "main", the test key `a` trusted, a running Hub 1.0.0 and a platform check that records what it saw.
struct Rig {
    jage::test::TempDir tmp;
    std::string home, state, feed;
    b::SigningKey a = hubtest::test_key('1'), c = hubtest::test_key('3');
    hubtest::Env env;
    h::UpdateSetup setup;
    std::vector<std::string> checked;
    explicit Rig(const char* name, const std::string& trusted = {}) : tmp(name) {
        home = tmp.child("home");
        state = tmp.child("state");
        feed = tmp.child("feed");
        (void)p::create_directories(home);
        (void)p::create_directories(state);
        (void)p::create_directories(p::join(feed, "hub"));
        env.set("JAGE_HUB_TEST_KEYS", trusted.empty() ? a.public_hex() : trusted);
        env.set("JAGE_EXPORT_HOME", home);
        env.set("JAGE_HUB_STATE", state);
        std::string error;
        if (!b::add_feed_source(home, b::FeedSource{"main", feed, {}, {}}, error)) std::printf("    %s\n", error.c_str());
        setup.home = home;
        setup.state = state;
        setup.running = h::RunningHub{"1.0.0", "aaaaaaaaaaaa", kSystem};
        setup.keys = b::trusted_hub_keys();
        setup.platform_check = [this](const std::string& folder, std::string& note, std::string&) {
            checked.push_back(folder);
            note = "checked by the suite";
            return true;
        };
    }
    hubtest::Release release(std::string version, std::string commit) const { return hubtest::release_of(std::move(version), std::move(commit), kSystem); }
    // the running Hub installed from an archive and made current, so the way back has its folder
    bool install_running(const std::string& version = "1.0.0", const std::string& commit = "aaaaaaaaaaaa") {
        const std::string archive = tmp.child("running-" + version + ".jageexport");
        b::HubInstallOptions o;
        o.from = archive;
        o.use = true;
        o.home = home;
        b::InstalledHub x;
        std::string error;
        if (!hubtest::write_release(archive, release(version, commit), a) || !b::install_hub(o, x, error)) {
            std::printf("    %s\n", error.c_str());
            return false;
        }
        return true;
    }
    std::string current() const {
        std::string version, error;
        if (!b::current_hub(home, version, error)) std::printf("    %s\n", error.c_str());
        return version;
    }
    j::Value hub_state() const {
        j::Value v;
        std::string error;
        (void)h::read_update_state(home, v, error);
        return v;
    }
};

// a member; a missing one fails its own check and reads as null, so no check ends the whole suite
const j::Value& at(const j::Value& v, const char* key) {
    static const j::Value none;
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    if (m == nullptr) std::printf("    no member %s\n", key);
    JAGE_CHECK(m != nullptr);
    return m != nullptr ? *m : none;
}

std::string member(const j::Value& v, const char* key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

bool no_partial(const std::string& home) {
    std::vector<p::FileInfo> entries;
    if (!p::list_directory(p::join(home, "hub"), entries)) return true;
    return std::none_of(entries.begin(), entries.end(), [](const p::FileInfo& e) { return e.name.find(".partial-") != std::string::npos; });
}

b::HubListingEntry entry(std::string version, std::string commit, std::uint64_t sequence, std::string key, std::string channel = "stable", bool bridge = false) {
    b::HubListingEntry e;
    e.file = "hub-" + kSystem + "-" + version + "+" + commit + ".jageexport";
    e.system = kSystem;
    e.hub_version = std::move(version);
    e.hub_commit = std::move(commit);
    e.channel = std::move(channel);
    e.key = std::move(key);
    e.sequence = sequence;
    e.bridge = bridge;
    e.contract_min = e.contract_max = 1;
    return e;
}

bool waits_for_end(std::uint32_t pid) {
    for (int i = 0; i < 300 && p::process_alive(pid); ++i) p::sleep_ns(50'000'000);
    if (!p::process_alive(pid)) return true;
    std::printf("    process %u still runs\n", pid);
#if defined(__linux__)
    for (const char* file : {"cmdline", "stat", "wchan"}) {
        // a file of /proc has the size 0, so it is read to its end
        std::string text(512, ' ');
        std::FILE* f = std::fopen(("/proc/" + std::to_string(pid) + "/" + file).c_str(), "rb");
        text.resize(f != nullptr ? std::fread(text.data(), 1, text.size(), f) : 0);
        if (f != nullptr) std::fclose(f);
        std::replace(text.begin(), text.end(), '\0', ' ');
        std::printf("    %s: %s\n", file, text.c_str());
    }
#endif
    return false;
}

}  // namespace

JAGE_TEST(self_update, the_listing_is_read_with_its_signature_its_generation_and_its_expiry) {
    Rig r("hub-self-update-listing");
    b::HubListingEntry e;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 1, false, e));
    const std::int64_t later = hubtest::unix_now() + 3600;
    b::FeedSource source;
    h::CheckResult c;
    std::string error;
    // a listing signed with a key the Hub does not trust is refused before a byte of it is read
    JAGE_CHECK(hubtest::write_listing(r.feed, {e}, 5, later, {r.c}));
    JAGE_CHECK(!h::check_update(r.setup, source, c, error) && error.find("does not trust") != std::string::npos);
    JAGE_CHECK(hubtest::write_listing(r.feed, {e}, 5, later, {r.a}));
    JAGE_CHECK(h::check_update(r.setup, source, c, error) && c.listed && c.offered && c.offer.hub_version == "2.0.0" && c.generation == 5 && c.source_name == "main");
    // an older generation than this home read is a replay
    JAGE_CHECK(hubtest::write_listing(r.feed, {e}, 4, later, {r.a}));
    JAGE_CHECK(!h::check_update(r.setup, source, c, error) && error.find("older JAGE Hub listing") != std::string::npos);
    const std::string backup = r.tmp.child("backup");
    JAGE_CHECK(p::create_directories(backup) && b::add_feed_source(r.home, b::FeedSource{"backup", backup, {}, {}}, error));
    JAGE_CHECK(hubtest::write_listing(backup, {e}, 6, later, {r.a}));
    JAGE_CHECK(!h::check_update(r.setup, source, c, error) && !c.offered && error.find("older JAGE Hub listing") != std::string::npos);
    JAGE_CHECK(b::remove_feed_source(r.home, "backup", error));
    // a listing past its expiry is refused with its feed and generation named
    JAGE_CHECK(hubtest::write_listing(r.feed, {e}, 6, hubtest::unix_now() - 10, {r.a}));
    JAGE_CHECK(!h::check_update(r.setup, source, c, error) && error.find("expired") != std::string::npos && error.find("generation 6") != std::string::npos);
}

JAGE_TEST(self_update, the_choice_takes_the_highest_sequence_never_a_lower_version_a_failed_one_or_an_untrusted_key) {
    Rig r("hub-self-update-choice");
    const std::string ka = b::hub_key_id(r.a.public_hex()), kc = b::hub_key_id(r.c.public_hex());
    const std::string loc = "/feeds/main";
    j::Value state;
    std::string error;
    JAGE_CHECK(h::read_update_state(r.home, state, error));
    b::HubListing l;
    std::uint64_t running = 0;
    b::HubListingEntry pick;
    std::string reason;
    // two entries of one version: the higher sequence, above the running Hub's own entry
    l.files = {entry("1.0.0", "aaaaaaaaaaaa", 3, ka), entry("1.1.0", "b1b1b1b1b1b1", 4, ka), entry("1.1.0", "b2b2b2b2b2b2", 5, ka)};
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && running == 3 && pick.hub_commit == "b2b2b2b2b2b2");
    // the running entry pruned: the sequence this home recorded at its install from this source
    l.files = {entry("1.1.0", "b2b2b2b2b2b2", 5, ka)};
    state.set("source", j::Value(loc));
    state.set("installed", j::Value(j::Array{j::Value(j::Object{{"version", j::Value("1.0.0")}, {"commit", j::Value("aaaaaaaaaaaa")}, {"sequence", j::Value(std::int64_t{5})}})}));
    JAGE_CHECK(!h::choose_update(l, state, r.setup, loc, running, pick, reason) && running == 5 && reason.find("newest") != std::string::npos);
    state.set("installed", j::Value(j::Array{j::Value(j::Object{{"version", j::Value("1.0.0")}, {"commit", j::Value("aaaaaaaaaaaa")}, {"sequence", j::Value(std::int64_t{4})}})}));
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && running == 4);
    // a lower version is never taken, whatever its sequence
    l.files = {entry("0.9.0", "c0c0c0c0c0c0", 9, ka)};
    JAGE_CHECK(!h::choose_update(l, state, r.setup, loc, running, pick, reason) && reason.find("lower") != std::string::npos);
    // a failed version is not offered again; an entry of a higher sequence is
    state.set("failed", j::Value(j::Array{j::Value(j::Object{{"version", j::Value("1.2.0")}, {"commit", j::Value("d1d1d1d1d1d1")}})}));
    l.files = {entry("1.1.0", "b2b2b2b2b2b2", 6, ka), entry("1.2.0", "d1d1d1d1d1d1", 7, ka)};
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && pick.hub_commit == "b2b2b2b2b2b2");
    l.files.push_back(entry("1.2.1", "d2d2d2d2d2d2", 8, ka));
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && pick.hub_commit == "d2d2d2d2d2d2");
    // the channel: a stable Hub takes stable entries, a nightly one both
    l.files = {entry("1.3.0-dev", "e1e1e1e1e1e1", 10, ka, "nightly")};
    JAGE_CHECK(!h::choose_update(l, state, r.setup, loc, running, pick, reason) && reason.find("stable channel") != std::string::npos);
    h::UpdateSetup nightly = r.setup;
    nightly.channel = "nightly";
    JAGE_CHECK(h::choose_update(l, state, nightly, loc, running, pick, reason) && pick.hub_commit == "e1e1e1e1e1e1");
    // the bridge: a Hub that trusts only the old key takes the highest entry it can verify, then the newest once it trusts the new key
    l.files = {entry("1.4.0", "f1f1f1f1f1f1", 11, ka, "stable", true), entry("1.5.0", "f2f2f2f2f2f2", 12, kc), entry("1.6.0", "f3f3f3f3f3f3", 13, kc)};
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && pick.hub_commit == "f1f1f1f1f1f1" && pick.bridge);
    h::UpdateSetup bridged = r.setup;
    bridged.keys = b::hub_key_list("", true, r.a.public_hex() + "," + r.c.public_hex());
    bridged.running = h::RunningHub{"1.4.0", "f1f1f1f1f1f1", kSystem};
    JAGE_CHECK(h::choose_update(l, state, bridged, loc, running, pick, reason) && running == 11 && pick.hub_commit == "f3f3f3f3f3f3");
    // only untrusted entries: nothing, and the reason says so
    l.files = {entry("1.5.0", "f2f2f2f2f2f2", 12, kc)};
    JAGE_CHECK(!h::choose_update(l, state, r.setup, loc, running, pick, reason) && reason.find("signed with a Hub key this JAGE Hub trusts") != std::string::npos);
    // an entry of another system is never chosen, whatever its number
    b::HubListingEntry foreign = entry("1.7.0", "a7a7a7a7a7a7", 99, ka);
    foreign.system = "plan9-x64";
    l.files = {foreign, entry("1.6.1", "a6a6a6a6a6a6", 20, ka)};
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && pick.hub_commit == "a6a6a6a6a6a6");
    l.files = {foreign};
    JAGE_CHECK(!h::choose_update(l, state, r.setup, loc, running, pick, reason));
    // the running Hub's number counts for the source it came from only: another feed's counter never mixes in
    state.set("source", j::Value("/feeds/other"));
    state.set("installed", j::Value(j::Array{j::Value(j::Object{{"version", j::Value("1.0.0")}, {"commit", j::Value("aaaaaaaaaaaa")}, {"sequence", j::Value(std::int64_t{50})},
                                                               {"source", j::Value("/feeds/other")}})}));
    l.files = {entry("1.6.1", "a6a6a6a6a6a6", 20, ka)};
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && running == 0);
    JAGE_CHECK(!h::choose_update(l, state, r.setup, "/feeds/other", running, pick, reason) && running == 50);
    // a version left by hand: nothing at or below its number from its source, an entry above it is offered
    state.set("held", j::Value(j::Array{j::Value(j::Object{{"version", j::Value("1.6.1")}, {"commit", j::Value("a6a6a6a6a6a6")}, {"sequence", j::Value(std::int64_t{20})},
                                                          {"source", j::Value(loc)}})}));
    l.files = {entry("1.6.0", "a5a5a5a5a5a5", 19, ka), entry("1.6.1", "a6a6a6a6a6a6", 20, ka)};
    JAGE_CHECK(!h::choose_update(l, state, r.setup, loc, running, pick, reason) && reason.find("left with hub use") != std::string::npos);
    l.files.push_back(entry("1.6.2", "a8a8a8a8a8a8", 21, ka));
    JAGE_CHECK(h::choose_update(l, state, r.setup, loc, running, pick, reason) && pick.hub_commit == "a8a8a8a8a8a8");
}

JAGE_TEST(self_update, the_source_is_the_setting_else_the_recorded_feed_else_the_first_feed_that_lists_a_hub) {
    Rig r("hub-self-update-source");
    const std::string empty = r.tmp.child("empty");
    std::string error;
    JAGE_CHECK(p::create_directories(empty));
    // "empty" comes first in feeds.json and holds no listing
    JAGE_CHECK(b::remove_feed_source(r.home, "main", error) && b::add_feed_source(r.home, b::FeedSource{"empty", empty, {}, {}}, error) &&
               b::add_feed_source(r.home, b::FeedSource{"main", r.feed, {}, {}}, error));
    b::HubListingEntry e;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 1, false, e) && hubtest::write_listing(r.feed, {e}, 1, hubtest::unix_now() + 3600, {r.a}));
    b::FeedSource source;
    h::CheckResult c;
    JAGE_CHECK(h::check_update(r.setup, source, c, error) && c.listed && c.source_name == "main" && c.offered);
    // the setting names a feed that is not configured
    h::UpdateSetup named = r.setup;
    named.source = "elsewhere";
    JAGE_CHECK(!h::check_update(named, source, c, error) && error.find("no configured feed") != std::string::npos);
    // the setting wins over every other feed
    named.source = "empty";
    JAGE_CHECK(h::check_update(named, source, c, error) && !c.listed && !c.offered && c.reason.find("holds no JAGE Hub listing") != std::string::npos);
    // the feed the running Hub was installed from, as state.json records it
    j::Value state;
    JAGE_CHECK(h::read_update_state(r.home, state, error));
    state.set("source", j::Value(b::feed_location(empty)));
    JAGE_CHECK(h::write_update_state(r.home, state, error));
    JAGE_CHECK(h::check_update(r.setup, source, c, error) && !c.listed && c.reason.find("holds no JAGE Hub listing") != std::string::npos);
    // a recorded feed that was removed is read no more
    JAGE_CHECK(b::remove_feed_source(r.home, "empty", error));
    JAGE_CHECK(!h::check_update(r.setup, source, c, error) && error.find("no configured feed now") != std::string::npos);
}

JAGE_TEST(self_update, a_tampered_foreign_or_untrusted_archive_is_refused_before_anything_lands) {
    Rig r("hub-self-update-refusals");
    b::FeedSource source{"main", r.feed, {}, {}};
    const auto refused = [&](const b::HubListingEntry& e, std::string_view expect) {
        h::ReadyHub ready;
        std::string error;
        const bool ok = h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error);
        if (ok || error.find(expect) == std::string::npos) std::printf("    expected a refusal naming '%.*s', got: %s\n", static_cast<int>(expect.size()), expect.data(), error.c_str());
        return !ok && error.find(expect) != std::string::npos && !p::exists(p::join(p::join(r.home, "hub"), e.hub_version)) && no_partial(r.home);
    };
    b::HubListingEntry e;
    // bytes that differ from the listing's size and SHA-256
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 1, false, e));
    std::vector<std::uint8_t> bytes;
    JAGE_CHECK(p::read_file(p::join(p::join(r.feed, "hub"), e.file), bytes));
    bytes.push_back(0);
    JAGE_CHECK(p::write_file(p::join(p::join(r.feed, "hub"), e.file), bytes));
    JAGE_CHECK(refused(e, "larger than the listing says"));
    bytes.pop_back();
    bytes[bytes.size() / 2] ^= 1;
    JAGE_CHECK(p::write_file(p::join(p::join(r.feed, "hub"), e.file), bytes));
    JAGE_CHECK(refused(e, "another size or SHA-256"));
    // a file that differs from the signed manifest, with a listing made for those very bytes
    hubtest::Release tampered = r.release("2.0.1", "b3b3b3b3b3b3");
    tampered.tamper = true;
    JAGE_CHECK(hubtest::add_release(r.feed, tampered, r.a, 2, false, e));
    JAGE_CHECK(refused(e, "does not match its signed manifest"));
    // another system in the manifest than the entry names
    hubtest::Release foreign = r.release("2.0.2", "b4b4b4b4b4b4");
    foreign.system = "plan9-x64";
    JAGE_CHECK(hubtest::add_release(r.feed, foreign, r.a, 3, false, e));
    e.system = kSystem;
    JAGE_CHECK(refused(e, "package is for plan9-x64"));
    // an entry of another system is refused before a byte is read
    e.system = "plan9-x64";
    JAGE_CHECK(refused(e, "listing entry"));
    // a manifest that names a file over its own signed manifest
    hubtest::Release shadow = r.release("2.0.9", "b9b9b9b9b9b9");
    shadow.extra.push_back(hubtest::ExtraFile{std::string(b::kArchiveNames.manifest), "{}", false});
    JAGE_CHECK(hubtest::add_release(r.feed, shadow, r.a, 8, false, e));
    JAGE_CHECK(refused(e, "its own signed manifest"));
    // an export package's manifest signed with the Hub key
    hubtest::Release kind = r.release("2.0.3", "b5b5b5b5b5b5");
    kind.export_kind = true;
    JAGE_CHECK(hubtest::add_release(r.feed, kind, r.a, 4, false, e));
    JAGE_CHECK(refused(e, "kind"));
    // an archive signed with a key the Hub does not trust: named by its entry, or hidden behind the trusted key's id
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.4", "b6b6b6b6b6b6"), r.c, 5, false, e));
    JAGE_CHECK(refused(e, "does not trust"));
    e.key = b::hub_key_id(r.a.public_hex());
    JAGE_CHECK(refused(e, "does not trust"));
    // a package signed with the development key, refused by a Hub configured with a real key, both by the choice and by the download
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.5", "b7b7b7b7b7b7"), b::hub_development_key(), 6, false, e));
    b::HubListing listing;
    listing.files = {e};
    j::Value state;
    std::string reason, error;
    std::uint64_t running = 0;
    b::HubListingEntry pick;
    JAGE_CHECK(h::read_update_state(r.home, state, error) && !h::choose_update(listing, state, r.setup, {}, running, pick, reason));
    JAGE_CHECK(refused(e, "does not trust"));
    // the platform signature refused: the unpacked version never reaches its place
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.6", "b8b8b8b8b8b8"), r.a, 7, false, e));
    r.setup.platform_check = [](const std::string&, std::string&, std::string& why) {
        why = "the new JAGE Hub is signed by Someone Else: refused";
        return false;
    };
    JAGE_CHECK(refused(e, "Someone Else"));
}

JAGE_TEST(self_update, an_archive_signed_with_another_trusted_key_than_its_entry_names_is_refused) {
    const b::SigningKey a = hubtest::test_key('1'), c = hubtest::test_key('3');
    Rig r("hub-self-update-two-keys", a.public_hex() + "," + c.public_hex());
    b::HubListingEntry e;
    h::ReadyHub ready;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), c, 1, false, e));
    e.key = b::hub_key_id(a.public_hex());
    JAGE_CHECK(!h::fetch_update(r.setup, b::FeedSource{"main", r.feed, {}, {}}, e, nullptr, nullptr, ready, error) && error.find("not with " + e.key) != std::string::npos &&
               !p::exists(p::join(p::join(r.home, "hub"), "2.0.0")) && no_partial(r.home));
}

JAGE_TEST(self_update, the_update_installs_beside_switches_under_the_lock_and_the_new_hub_confirms) {
    Rig r("hub-self-update-confirm");
    // the running Hub is a version below this program's, which a switch requires
    r.setup.running = h::RunningHub{"0.0.5", "aaaaaaaaaaaa", kSystem};
    JAGE_CHECK(r.install_running("0.0.4", "999999999999") && r.install_running("0.0.5"));
    JAGE_CHECK(r.current() == "0.0.5");
    // the new version is this very program, which confirms through hub status --after-update as a new console Hub does
    hubtest::Release next = r.release(std::string(h::running_hub().version), h::running_hub().commit);
    next.program = HUB_PROGRAM;
    b::HubListingEntry e;
    JAGE_CHECK(hubtest::add_release(r.feed, next, r.a, 2, false, e));
    h::ReadyHub ready;
    std::string error;
    JAGE_CHECK(h::fetch_update(r.setup, b::FeedSource{"main", r.feed, {}, {}}, e, nullptr, nullptr, ready, error));
    // installed beside, checked before its rename, recorded as ready; nothing switched yet
    JAGE_CHECK(ready.version == next.version && p::is_directory(ready.folder) && r.checked.size() == 1 && r.checked[0].find(".partial-") != std::string::npos);
    JAGE_CHECK(r.current() == "0.0.5" && member(at(r.hub_state(), "ready"), "version") == next.version);
    JAGE_CHECK(!p::exists(p::join(p::join(r.home, "downloads"), e.file)));
    h::ApplyResult a;
    const bool applied = h::apply_update(r.setup, h::NewHubFace::Console, false, a, error);
    if (!applied || !a.confirmed) std::printf("    %s; %s; %s\n", error.c_str(), a.why.c_str(), a.log.empty() ? "" : a.log.back().c_str());
    JAGE_CHECK(applied && a.confirmed && a.previous == "0.0.5" && r.current() == next.version);
    const j::Value s = r.hub_state();
    JAGE_CHECK(member(s, "confirmed") == a.token && at(s, "pending").type() == j::Type::Null && at(s, "ready").type() == j::Type::Null);
    // the source follows the update, so the next check counts the numbers of the feed it came from
    JAGE_CHECK(member(s, "source") == b::feed_location(r.feed));
    // the new Hub keeps itself and the previous version, the way back by hand
    JAGE_CHECK(waits_for_end(a.pid));
    JAGE_CHECK(p::is_directory(p::join(p::join(r.home, "hub"), "0.0.5")) && !p::exists(p::join(p::join(r.home, "hub"), "0.0.4")));
    // the way back by hand: hub use of the previous version
    b::InstalledHub x;
    JAGE_CHECK(b::use_hub(r.home, "0.0.5", x, error) && r.current() == "0.0.5");
}

JAGE_TEST(self_update, the_signature_of_a_signed_archive_takes_the_place_of_the_hash_a_setup_recorded) {
    Rig r("hub-self-update-setup");
    const auto install = [&](const std::string& version, const std::string& commit) {
        hubtest::Release bare = r.release(version, commit);
        bare.without_signature = true;
        const std::string file = r.tmp.child("setup-" + version + ".jageexport");
        std::vector<std::uint8_t> bytes;
        h::Installed x;
        std::string error;
        const bool ok = hubtest::write_release(file, bare, r.a) && p::read_file(file, bytes) &&
                        h::install_carried(r.home, bytes, [](std::string_view, std::uint64_t& n) { n = std::uint64_t{1} << 40; return true; }, x, error, true);
        if (!ok) std::printf("    %s\n", error.c_str());
        return ok && x.proof == b::kProofSetup;
    };
    const auto proof = [&](const std::string& version) {
        const j::Value s = r.hub_state();
        for (const j::Value& row : at(s, "installed").as_array())
            if (member(row, "version") == version) return member(row, "proof") + (row.find("manifest_sha256") != nullptr ? "+hash" : "");
        return std::string("no row");
    };
    JAGE_CHECK(install("2.0.0", "bbbbbbbbbbbb") && install("1.0.0", "aaaaaaaaaaaa") && r.current() == "1.0.0" && proof("1.0.0") == "setup+hash" && proof("2.0.0") == "setup+hash");
    const b::FeedSource source{"main", r.feed, {}, {}};
    b::HubListingEntry newer, same, foreign;
    h::ReadyHub ready;
    std::string error, key;
    // the first signed update beside the version the setup installed
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("1.5.0", "dddddddddddd"), r.a, 1, false, newer));
    JAGE_CHECK(h::fetch_update(r.setup, source, newer, nullptr, nullptr, ready, error) && proof("1.5.0") == "manifest" && proof("1.0.0") == "setup+hash");
    // another build under the installed version's name stays out, and that version keeps its proof
    hubtest::Release rebuilt = r.release("2.0.0", "bbbbbbbbbbbb");
    rebuilt.cfg = "another";
    JAGE_CHECK(hubtest::add_release(r.feed, rebuilt, r.a, 2, false, foreign));
    JAGE_CHECK(!h::fetch_update(r.setup, source, foreign, nullptr, nullptr, ready, error) && error.find("is another build than") != std::string::npos && proof("2.0.0") == "setup+hash");
    // the signed archive of the very build the setup brought: its signature goes into the folder and is the proof from then on
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 3, false, same));
    const bool fetched = h::fetch_update(r.setup, source, same, nullptr, nullptr, ready, error);
    if (!fetched) std::printf("    %s\n", error.c_str());
    b::InstalledHub x;
    std::vector<std::string> mismatches;
    JAGE_CHECK(fetched && proof("2.0.0") == "manifest" && b::verify_hub(r.home, "2.0.0", x, mismatches, error) && mismatches.empty() && x.key == b::hub_key_id(r.a.public_hex()));
}

JAGE_TEST(self_update, a_new_hub_that_ends_early_or_stays_silent_is_switched_back_and_not_offered_again) {
    Rig r("hub-self-update-back");
    JAGE_CHECK(r.install_running());
    const b::FeedSource source{"main", r.feed, {}, {}};
    std::string error;
    for (const char* mode : {"exit", "silent"}) {
        const bool silent = std::string_view(mode) == "silent";
        hubtest::Release next = r.release(silent ? "3.0.0" : "2.0.0", silent ? "cccccccccccc" : "bbbbbbbbbbbb");
        next.program = NEW_HUB_STANDIN;
        next.cfg = mode;
        b::HubListingEntry e;
        h::ReadyHub ready;
        JAGE_CHECK(hubtest::add_release(r.feed, next, r.a, silent ? 3 : 2, false, e) && h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error));
        r.setup.watch_ms = silent ? 1500 : 10000;
        h::ApplyResult a;
        JAGE_CHECK(h::apply_update(r.setup, h::NewHubFace::Console, false, a, error) && !a.confirmed);
        JAGE_CHECK(a.why == (silent ? "it did not confirm within 1 s" : "it ended before it confirmed") && r.current() == "1.0.0");
        const j::Value s = r.hub_state();
        JAGE_CHECK(!at(s, "failed").as_array().empty());
        if (at(s, "failed").as_array().empty()) return;
        const j::Value& failed = at(s, "failed").as_array().back();
        JAGE_CHECK(member(failed, "version") == next.version && member(failed, "why") == a.why && at(s, "pending").type() == j::Type::Null);
        if (silent) {
            // the silent new Hub is ended, so the old one takes the instance lock again at once
            p::FileLock instance;
            JAGE_CHECK(!p::process_alive(a.pid) && instance.acquire(p::join(r.state, "instance.lock")));
        } else {
            const j::Array& log = at(failed, "log").as_array();
            JAGE_CHECK(std::any_of(log.begin(), log.end(), [](const j::Value& l) { return l.as_string().find("the new JAGE Hub cannot start") != std::string::npos; }));
        }
        // the failed version is not offered again, and nothing is ready
        b::HubListing listing;
        listing.files = {e};
        std::uint64_t running = 0;
        b::HubListingEntry pick;
        std::string reason;
        h::ReadyHub waiting;
        JAGE_CHECK(!h::choose_update(listing, s, r.setup, {}, running, pick, reason) && !h::ready_update(r.setup, waiting));
        JAGE_CHECK(waits_for_end(a.pid));
    }
}

JAGE_TEST(self_update, no_update_is_applied_while_an_operation_runs_and_state_json_is_written_under_the_lock) {
    Rig r("hub-self-update-lock");
    JAGE_CHECK(r.install_running());
    b::HubListingEntry e;
    h::ReadyHub ready;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 2, false, e) &&
               h::fetch_update(r.setup, b::FeedSource{"main", r.feed, {}, {}}, e, nullptr, nullptr, ready, error));
    h::ApplyResult a;
    // an engine install of another process holds its lock
    p::FileLock engine;
    JAGE_CHECK(p::create_directories(p::join(r.home, "locks")) && engine.acquire(p::join(p::join(r.home, "locks"), "engine.lock")) && engine.write_note("engine install, process 7"));
    JAGE_CHECK(!h::apply_update(r.setup, h::NewHubFace::Console, false, a, error) && error.find("while an operation runs: engine install, process 7") != std::string::npos);
    engine.release();
    // the window's own operation
    JAGE_CHECK(!h::apply_update(r.setup, h::NewHubFace::Console, true, a, error) && error.find("while an operation runs") != std::string::npos);
    JAGE_CHECK(r.current() == "1.0.0" && at(r.hub_state(), "pending").type() == j::Type::Null);
    // a second process meets the lock of the group hub with its holder named, and writes once it is free
    p::FileLock held;
    JAGE_CHECK(h::lock_hub_group(r.home, held, "the suite's holder", error));
    p::ProcessResult pr;
    const std::string_view use[] = {"hub", "use", "2.0.0"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, use, pr) && pr.exit_code == 1 && pr.stdout_text.find("the suite's holder") != std::string::npos && r.current() == "1.0.0");
    // a confirmation waits for a holder that lets go within a second
    j::Value s = r.hub_state();
    s.set("pending", j::Value(j::Object{{"version", j::Value("2.0.0")}, {"previous", j::Value("1.0.0")}, {"token", j::Value("t1")}}));
    JAGE_CHECK(h::write_update_state(r.home, s, error));
    std::atomic<bool> released{false};
    jage::test::Thread holder([&] {
        p::sleep_ns(300'000'000);
        held.release();
        released = true;
    });
    std::vector<std::string> removed;
    JAGE_CHECK(h::confirm_update(r.home, "t1", "2.0.0", removed, error) && released.load() && member(r.hub_state(), "confirmed") == "t1");
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, use, pr) && pr.exit_code == 0 && r.current() == "2.0.0");
    // a confirmation without the update waiting for it, with another token or of another version, is refused and leaves the pending one
    JAGE_CHECK(!h::confirm_update(r.home, "t2", "2.0.0", removed, error) && error.find("switched back already") != std::string::npos);
    s = r.hub_state();
    s.set("pending", j::Value(j::Object{{"version", j::Value("2.0.0")}, {"previous", j::Value("1.0.0")}, {"token", j::Value("t3")}}));
    JAGE_CHECK(h::write_update_state(r.home, s, error));
    JAGE_CHECK(!h::confirm_update(r.home, "t4", "2.0.0", removed, error) && !h::confirm_update(r.home, "t3", "1.0.0", removed, error));
    JAGE_CHECK(member(at(r.hub_state(), "pending"), "token") == "t3" && member(r.hub_state(), "confirmed") == "t1");
}

JAGE_TEST(self_update, state_json_reads_under_its_own_tag_alone) {
    const jage::test::TempDir tmp("hub-state-tag");
    JAGE_CHECK(p::create_directories(tmp.child("hub")));
    for (const char* tag : {"jage-hub-state", "other-hub-state"}) {
        j::Value state;
        std::string error;
        JAGE_CHECK(p::write_text(tmp.child("hub/state.json"), "{\"format\": \"" + std::string(tag) + "\", \"version\": 1, \"installed\": []}"));
        JAGE_CHECK(h::read_update_state(tmp.path(), state, error) == std::string_view(tag).starts_with("jage"));
    }
}

JAGE_TEST(self_update, a_hub_in_a_build_folder_never_updates_itself) {
    Rig r("hub-self-update-build-folder");
    p::ProcessResult pr;
    const std::string_view update[] = {"hub", "update", "--json"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, update, pr) && pr.exit_code == 1 && pr.stdout_text.find("runs from a build folder") != std::string::npos);
    const std::string_view status[] = {"hub", "status", "--json"};
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, status, pr) && pr.exit_code == 0 && j::parse(pr.stdout_text, v, perror) && at(v, "build_folder").as_bool());
    h::UpdateSetup setup = r.setup;
    setup.build_folder = true;
    h::ReadyHub ready;
    h::ApplyResult a;
    std::string error;
    JAGE_CHECK(!h::fetch_update(setup, b::FeedSource{"main", r.feed, {}, {}}, b::HubListingEntry{}, nullptr, nullptr, ready, error) && error.find("build folder") != std::string::npos);
    JAGE_CHECK(!h::apply_update(setup, h::NewHubFace::Console, false, a, error) && error.find("build folder") != std::string::npos);
    // the suite's own switch lets a test build go on, and with no listing nothing is offered
    r.env.set("JAGE_HUB_TEST_SELF_UPDATE", "1");
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, update, pr) && pr.exit_code == 0 && j::parse(pr.stdout_text, v, perror) && !at(v, "updated").as_bool());
}

JAGE_TEST(self_update, hub_status_names_what_pack_reads_and_hub_settings_keeps_the_channel_and_the_source) {
    Rig r("hub-self-update-status");
    p::ProcessResult pr;
    j::Value v;
    j::ParseError perror;
    const std::string_view status[] = {"hub", "status", "--json"};
    // a switch's token stays in state.json, never in what status prints
    j::Value s = r.hub_state();
    s.set("pending", j::Value(j::Object{{"version", j::Value("2.0.0")}, {"previous", j::Value("1.0.0")}, {"token", j::Value("token-0c4f9e")}}));
    std::string error;
    JAGE_CHECK(h::write_update_state(r.home, s, error));
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, status, pr) && pr.exit_code == 0 && j::parse(pr.stdout_text, v, perror));
    JAGE_CHECK(pr.stdout_text.find("token-0c4f9e") == std::string::npos && member(at(v, "pending"), "version") == "2.0.0");
    // the version carries the commit: two builds of one SemVer are two versions
    JAGE_CHECK(member(v, "version") == std::string(h::running_hub().version) && member(v, "version").ends_with("+" + h::running_hub().commit));
    JAGE_CHECK(member(v, "version") == h::running_hub().version && member(v, "commit") == h::running_hub().commit && member(v, "system") == kSystem);
    JAGE_CHECK(at(v, "window").type() == j::Type::Bool && !member(at(v, "engine"), "commit").empty() && at(at(v, "contract"), "min").as_int() == 1);
    const j::Array& trusts = at(v, "trusts").as_array();
    JAGE_CHECK(std::any_of(trusts.begin(), trusts.end(), [&](const j::Value& t) { return member(t, "kind") == "hub" && member(t, "key") == r.a.public_hex() && !at(t, "development").as_bool(); }));
    JAGE_CHECK(std::any_of(trusts.begin(), trusts.end(), [](const j::Value& t) { return member(t, "kind") == "public"; }));
    const std::string_view nightly[] = {"hub", "settings", "channel=nightly", "source=main", "--json"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, nightly, pr) && pr.exit_code == 0 && j::parse(pr.stdout_text, v, perror) && member(v, "channel") == "nightly" && member(v, "source") == "main");
    JAGE_CHECK(h::update_setup(r.state, r.home).channel == "nightly" && h::update_setup(r.state, r.home).source == "main");
    const std::string_view unknown_feed[] = {"hub", "settings", "source=elsewhere"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, unknown_feed, pr) && pr.exit_code == 1 && pr.stdout_text.find("no configured feed") != std::string::npos);
    const std::string_view weekly[] = {"hub", "settings", "channel=weekly"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, weekly, pr) && pr.exit_code == 2);
    const std::string_view check[] = {"hub", "check", "--json"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, check, pr) && pr.exit_code == 0 && j::parse(pr.stdout_text, v, perror) && at(v, "offer").type() == j::Type::Null);
}

JAGE_TEST(self_update, the_platform_signature_is_compared_by_signer_issuer_key_team_timestamp_and_ticket) {
    namespace cs = b::codesign;
    cs::Report own;
    own.signer = "Developer ID Application: SilentFuture UG (TEAM123456)";
    own.issuer = "Developer ID Certification Authority";
    own.key = std::string(64, 'a');
    own.team = "TEAM123456";
    own.timestamped = own.notarized = true;
    std::string why;
    JAGE_CHECK(h::vendor_signed(own) && h::same_vendor(own, own, true, why));
    // the same name under another key is another signer
    cs::Report other = own;
    other.key = std::string(64, 'b');
    JAGE_CHECK(!h::same_vendor(own, other, true, why) && why.find("refused") != std::string::npos);
    other = own;
    other.issuer = "Another Authority";
    JAGE_CHECK(!h::same_vendor(own, other, false, why));
    other = own;
    other.team = "OTHERTEAM1";
    JAGE_CHECK(!h::same_vendor(own, other, true, why) && h::same_vendor(own, other, false, why));
    other = own;
    other.signer = "ad hoc";
    other.issuer.clear();
    other.key.clear();
    JAGE_CHECK(!h::vendor_signed(other) && !h::same_vendor(own, other, true, why) && why.find("no vendor signature") != std::string::npos);
    other = own;
    other.timestamped = false;
    JAGE_CHECK(!h::same_vendor(own, other, true, why) && why.find("timestamp") != std::string::npos);
    other = own;
    other.notarized = false;
    JAGE_CHECK(!h::same_vendor(own, other, true, why) && why.find("notarisation") != std::string::npos);
    // the ticket is the candidate's duty on macOS even when the running Hub's own report lacks one
    cs::Report unstapled = own;
    unstapled.notarized = false;
    JAGE_CHECK(!h::same_vendor(unstapled, other, true, why) && why.find("notarisation") != std::string::npos && h::same_vendor(unstapled, own, true, why));
}

namespace {

namespace cs = b::codesign;

cs::Report vendor_report() {
    cs::Report r;
    r.signer = "Developer ID Application: SilentFuture UG (TEAM123456)";
    r.issuer = "Developer ID Certification Authority";
    r.key = std::string(64, 'a');
    r.team = "TEAM123456";
    r.timestamped = r.notarized = true;
    return r;
}

h::OwnPlatform vendor_own() { return h::OwnPlatform{h::OwnSignature::Vendor, vendor_report(), {}}; }

// the suite's verify: the vendor's signature on the paths `signed_paths` ends with, none on any other
h::VerifyCode fixture_verify(std::vector<std::string> signed_paths, std::vector<std::string>* seen = nullptr) {
    return [signed_paths = std::move(signed_paths), seen](std::string_view path, cs::Kind, cs::Report& r, std::string& why) {
        if (seen != nullptr) seen->emplace_back(path);
        for (const std::string& end : signed_paths)
            if (path.ends_with(end)) { r = vendor_report(); return true; }
        why = std::string(path) + " carries no signature";
        return false;
    };
}

}  // namespace

JAGE_TEST(self_update, a_packaged_hub_refuses_an_update_whose_platform_signature_it_cannot_compare) {
    const jage::test::TempDir tmp("hub-self-update-closed");
    const std::string folder = tmp.child("candidate");
    JAGE_CHECK(p::create_directories(folder));
    std::string note, error;
    const h::VerifyCode never = fixture_verify({});
    // the own signature does not read: refused on both systems, with no word of a tool the machine lacks
    const h::OwnPlatform unreadable{h::OwnSignature::Unreadable, {}, "TRUST_E_NOSIGNATURE"};
    JAGE_CHECK(!h::platform_check_against(unreadable, "windows-x64", false, never)(folder, note, error) && error.find("cannot read its own platform signature") != std::string::npos &&
               error.find("packaged") != std::string::npos && error.find("signtool") == std::string::npos && error.find("JAGE-") == std::string::npos);
    JAGE_CHECK(!h::platform_check_against(unreadable, "macos-arm64", false, never)(folder, note, error) && error.find("cannot read its own platform signature") != std::string::npos);
    // signed ad hoc or not at all: no vendor to compare with, refused as well
    cs::Report adhoc;
    adhoc.signer = "ad hoc";
    const h::OwnPlatform not_vendor{h::OwnSignature::NotVendor, adhoc, "signed by ad hoc"};
    JAGE_CHECK(!h::platform_check_against(not_vendor, "macos-arm64", false, never)(folder, note, error) && error.find("no vendor signature itself") != std::string::npos);
    // a build tree without compiled Hub keys skips the comparison and says so
    note.clear();
    JAGE_CHECK(h::platform_check_against(unreadable, "windows-x64", true, never)(folder, note, error) && note.find("not compared") != std::string::npos);
    JAGE_CHECK(h::platform_check_against(not_vendor, "macos-arm64", true, never)(folder, note, error) && note.find("build tree") != std::string::npos);
    // Linux carries no platform signature: the Hub key's is the proof
    JAGE_CHECK(h::platform_check_against(unreadable, "linux-x64", false, never)(folder, note, error) && note.find("carries none") != std::string::npos);
    // a vendor-signed Hub whose candidate does not verify: refused with the cause
    JAGE_CHECK(!h::platform_check_against(vendor_own(), "macos-arm64", false, never)(folder, note, error) && error.find("holds no JAGE Hub.app") != std::string::npos);
    JAGE_CHECK(p::create_directories(p::join(folder, "JAGE Hub.app")));
    JAGE_CHECK(!h::platform_check_against(vendor_own(), "macos-arm64", false, never)(folder, note, error) && error.find("does not verify") != std::string::npos);
    // this test build: its own check reads what it is and skips the comparison, as a build tree without keys may
    const h::UpdateSetup setup = h::update_setup(tmp.child("state"), tmp.child("home"));
    note.clear();
    JAGE_CHECK(setup.platform_check(folder, note, error) && note.find("not compared") != std::string::npos);
}

JAGE_TEST(self_update, windows_every_program_and_library_carries_the_vendors_authenticode_signer) {
    Rig r("hub-self-update-windows");
    r.setup.running.system = "windows-x64";
    std::vector<std::string> seen;
    r.setup.platform_check = h::platform_check_against(vendor_own(), "windows-x64", false, fixture_verify({"JAGE Hub.exe", "jage-hub.exe", "jage-launcher.exe", "jage-hub-launcher.exe"}, &seen));
    const b::FeedSource source{"main", r.feed, {}, {}};
    hubtest::Release plain = hubtest::release_of("2.0.0", "bbbbbbbbbbbb", "windows-x64");
    plain.layout = hubtest::Layout::Windows;
    b::HubListingEntry e;
    h::ReadyHub ready;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, plain, r.a, 1, false, e));
    JAGE_CHECK(h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && ready.platform_note.find("5 programs and libraries") != std::string::npos && seen.size() == 5);
    // an unsigned library beside the programs: the window program would load it
    hubtest::Release dll = hubtest::release_of("2.0.1", "b1b1b1b1b1b1", "windows-x64");
    dll.layout = hubtest::Layout::Windows;
    dll.extra.push_back(hubtest::ExtraFile{"bin/helper.dll", "MZ a library\n", false});
    JAGE_CHECK(hubtest::add_release(r.feed, dll, r.a, 2, false, e));
    JAGE_CHECK(!h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && error.find("helper.dll") != std::string::npos && !p::exists(p::join(p::join(r.home, "hub"), "2.0.1")));
    // a program by its first bytes, whatever its name
    hubtest::Release named = hubtest::release_of("2.0.2", "b2b2b2b2b2b2", "windows-x64");
    named.layout = hubtest::Layout::Windows;
    named.extra.push_back(hubtest::ExtraFile{"share/jage-hub/tool.bin", "MZ a program\n", false});
    JAGE_CHECK(hubtest::add_release(r.feed, named, r.a, 3, false, e));
    JAGE_CHECK(!h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && error.find("tool.bin") != std::string::npos && no_partial(r.home));
}

#if !defined(_WIN32)
JAGE_TEST(self_update, macos_nothing_executable_lies_outside_the_sealed_bundle_and_the_console_program_links_into_it) {
    Rig r("hub-self-update-macos");
    r.setup.running.system = "macos-arm64";
    r.setup.platform_check = h::platform_check_against(vendor_own(), "macos-arm64", false, fixture_verify({"JAGE Hub.app"}));
    const b::FeedSource source{"main", r.feed, {}, {}};
    const auto bundle = [](std::string version, std::string commit) {
        hubtest::Release x = hubtest::release_of(std::move(version), std::move(commit), "macos-arm64");
        x.layout = hubtest::Layout::Bundle;
        return x;
    };
    b::HubListingEntry e;
    h::ReadyHub ready;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, bundle("2.0.0", "bbbbbbbbbbbb"), r.a, 1, false, e));
    JAGE_CHECK(h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && ready.platform_note.find("nothing executable outside") != std::string::npos);
    JAGE_CHECK(p::is_link(p::join(ready.folder, "bin/jage-hub")));
    // a program of the Hub key's holder beside the vendor's untouched bundle, listed as the console program
    hubtest::Release program = bundle("2.0.1", "b1b1b1b1b1b1");
    program.extra.push_back(hubtest::ExtraFile{"bin/jage-hub", "#!/bin/sh\nset -eu\n", true});
    JAGE_CHECK(hubtest::add_release(r.feed, program, r.a, 2, false, e));
    JAGE_CHECK(!h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && error.find("bin/jage-hub, code outside") != std::string::npos &&
               !p::exists(p::join(p::join(r.home, "hub"), "2.0.1")) && no_partial(r.home));
    // a library by its Mach-O header, executable or not
    hubtest::Release library = bundle("2.0.2", "b2b2b2b2b2b2");
    library.extra.push_back(hubtest::ExtraFile{"lib/helper.dylib", std::string("\xcf\xfa\xed\xfe", 4) + "a library", false});
    JAGE_CHECK(hubtest::add_release(r.feed, library, r.a, 3, false, e));
    JAGE_CHECK(!h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && error.find("lib/helper.dylib") != std::string::npos);
    // the vendor's signature on another program, on another version and on a bundle that names neither
    std::uint64_t sequence = 3;
    for (const auto& [identifier, sealed, says] : {std::array<std::string, 3>{"io.jage.other", "", "bundle is io.jage.other, not io.jage.hub"}, {"io.jage.hub", "1.9.0", "bundle is version 1.9.0, and its package names 2.1."},
                                                   {"", "", "one without an identifier"}, {"io.jage.hub</string><key>CFBundleIdentifier</key><string>io.jage.hub", "", "one without an identifier"}}) {
        ++sequence;
        hubtest::Release other = bundle("2.1." + std::to_string(sequence), "c" + std::to_string(sequence) + "c1c1c1c1c1");
        other.bundle_identifier = identifier;
        other.bundle_version = sealed;
        JAGE_CHECK(hubtest::add_release(r.feed, other, r.a, sequence, false, e));
        const bool refused = !h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && error.find(says) != std::string::npos;
        if (!refused) std::printf("    %s: %s\n", says.c_str(), error.c_str());
        JAGE_CHECK(refused && !p::exists(p::join(p::join(r.home, "hub"), other.version)) && no_partial(r.home));
    }
}

#if defined(__APPLE__)
JAGE_TEST(self_update, macos_a_package_is_installed_from_a_file_or_a_feed_only_with_the_vendors_bundle_of_its_version) {
    Rig r("hub-self-update-macos-install");
    hubtest::Release x = r.release("2.0.0", "bbbbbbbbbbbb");
    x.layout = hubtest::Layout::Bundle;
    b::HubListingEntry e;
    JAGE_CHECK(hubtest::add_release(r.feed, x, r.a, 1, false, e) && hubtest::write_listing(r.feed, {e}, 1, hubtest::unix_now() + 3600, {r.a}));
    const std::string folder = p::join(p::join(r.home, "hub"), "2.0.0"), readme = p::join(folder, "share/jage-hub/readme.txt");
    b::HubInstallOptions o;
    o.use = true;
    o.home = r.home;
    b::InstalledHub out;
    std::string error, text;
    for (const std::string& from : {p::join(p::join(r.feed, "hub"), e.file), r.feed}) {
        o.from = from;
        o.platform_check = h::platform_check_against(vendor_own(), kSystem, false, fixture_verify({}));
        JAGE_CHECK(!b::install_hub(o, out, error) && error.find("platform signature does not verify") != std::string::npos && r.current().empty() && !p::exists(folder) && no_partial(r.home));
    }
    // the vendor's bundle of the package's version: in its place, current, the console program's link beside it
    const h::PlatformCheck vendor = h::platform_check_against(vendor_own(), kSystem, false, fixture_verify({"JAGE Hub.app"}));
    std::vector<std::string> looked;
    o.platform_check = [&](const std::string& at, std::string& note, std::string& why) { looked.push_back(at); return vendor(at, note, why); };
    const bool installed = b::install_hub(o, out, error);
    if (!installed) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(installed && out.current && r.current() == "2.0.0" && p::is_link(p::join(folder, "bin/jage-hub")) && no_partial(r.home));
    JAGE_CHECK(looked.size() == 1 && looked[0].find(".partial-") != std::string::npos);
    // the same version once more, refused: the installed one stays as it is
    o.platform_check = h::platform_check_against(vendor_own(), kSystem, false, fixture_verify({}));
    JAGE_CHECK(!b::install_hub(o, out, error) && r.current() == "2.0.0" && p::read_text(readme, text) && text == "JAGE Hub 2.0.0\n" && no_partial(r.home));
}
#endif
#endif

JAGE_TEST(self_update, a_feed_service_serves_the_listing_and_the_archive_with_the_token_its_pin_and_a_resume) {
    Rig r("hub-self-update-https");
    const std::string secret = "hub-update-token-5e1f";
    const std::int64_t tomorrow = hubtest::unix_now() + 86400;
    std::string error;
#if defined(__linux__)
    // the engine has no TLS server for Linux: hub.https_source reads from one of Python's
    if (p::tls_available()) return;
#endif
    if (!p::tls_available()) {
        const std::string access = r.tmp.child("studio.jageaccess");
        b::FeedSource s;
        JAGE_CHECK(p::write_text(access, b::write_feed_access(b::FeedAccess{"https://127.0.0.1:9", secret, {}, "studio", tomorrow})));
        JAGE_CHECK(b::feed_source_from_access(access, "studio", s, error));
        h::ReadyHub ready;
        JAGE_CHECK(!h::fetch_update(r.setup, s, entry("2.0.0", "bbbbbbbbbbbb", 1, b::hub_key_id(r.a.public_hex())), nullptr, nullptr, ready, error) &&
                   error == h::kNoHttpsSentence && error.find(secret) == std::string::npos);
        // the check says the same, for the source it is set to and among others
        h::UpdateSetup named = r.setup;
        named.source = "studio";
        h::CheckResult c;
        JAGE_CHECK(b::add_feed_source(r.home, s, error) && !h::check_update(named, s, c, error) && error == h::kNoHttpsSentence);
        named.source.clear();
        JAGE_CHECK(h::check_update(named, s, c, error) && !c.listed && c.reason.find(h::kNoHttpsSentence) != std::string::npos);
        return;
    }
    b::HubListingEntry e;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 1, false, e));
    const std::string text = hubtest::listing_text({e}, 1, tomorrow), sig = hubtest::signature_line(r.a, text);
    std::vector<std::uint8_t> archive;
    std::string pin;
    JAGE_CHECK(p::read_file(p::join(p::join(r.feed, "hub"), e.file), archive) && p::read_text(p::join(HUB_TLS_FIXTURES, "localhost.sha256"), pin));
    pin = pin.substr(0, 64);
    namespace ht = jage::assets::http;
    std::mutex mutex;
    std::vector<std::string> seen, seen_plain;
    std::atomic<bool> redirect{false}, stop{false};
    ht::Server plain;
    JAGE_CHECK(p::net_init() && plain.listen("127.0.0.1", 0, nullptr, error));
    ht::TlsIdentity identity;
    JAGE_CHECK(p::read_file(p::join(HUB_TLS_FIXTURES, "localhost.p12"), identity.pkcs12));
    identity.password = "jage-test";
    // a Windows session without the user's logon credentials (ssh with a key) has no key for a server: checked as the engine's own suites do
    if (!jage::test::tls_keys_storable(identity.pkcs12)) return;
    ht::Server service;
    const bool listening = service.listen("127.0.0.1", 0, &identity, error);
    if (!listening) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(listening);
    const std::string url = "https://127.0.0.1:" + std::to_string(service.port()), elsewhere = "http://127.0.0.1:" + std::to_string(plain.port()) + "/v1/hub/" + e.file;
    ht::ServerOptions options;
    options.workers = 2;
    jage::test::Thread plain_thread([&] {
        plain.run([&](const ht::Request& req, ht::Response& res) {
            const std::lock_guard<std::mutex> hold(mutex);
            seen_plain.push_back(req.path);
            res.status = 404;
        }, {}, options, [&] { return stop.load(); });
    });
    jage::test::Thread service_thread([&] {
        service.run([&](const ht::Request& req, ht::Response& res) {
            {
                const std::lock_guard<std::mutex> hold(mutex);
                seen.push_back(req.path + " " + std::string(req.header("range")) + " " + std::string(req.header("authorization")));
            }
            if (req.path == "/v1/hub") {
                const std::string body = j::write(j::Value(j::Object{{"format", j::Value("jage-hub-view")}, {"version", j::Value(std::int64_t{1})}, {"listing", j::Value(text)},
                                                                      {"signatures", j::Value(j::Array{j::Value(sig)})}}));
                res.status = 200;
                res.body.assign(body.begin(), body.end());
                return;
            }
            if (req.path == "/v1/hub/" + e.file) {
                if (redirect.load()) {
                    res.status = 302;
                    res.headers.push_back(ht::Header{"location", elsewhere});
                    return;
                }
                const std::string range(req.header("range"));
                std::size_t from = 0;
                if (range.starts_with("bytes=")) (void)std::from_chars(range.data() + 6, range.data() + range.size(), from);
                res.status = from > 0 ? 206 : 200;
                if (from > 0) res.headers.push_back(ht::Header{"Content-Range", "bytes " + std::to_string(from) + "-" + std::to_string(archive.size() - 1) + "/" + std::to_string(archive.size())});
                res.headers.push_back(ht::Header{"ETag", "\"v1\""});
                res.body.assign(archive.begin() + static_cast<std::ptrdiff_t>(from), archive.end());
                return;
            }
            res.status = 404;
        }, {}, options, [&] { return stop.load(); });
    });
    const auto heads = [&] {
        const std::lock_guard<std::mutex> hold(mutex);
        return seen;
    };
    const std::string access = r.tmp.child("studio.jageaccess");
    JAGE_CHECK(p::write_text(access, b::write_feed_access(b::FeedAccess{url, secret, pin, "studio", tomorrow})));
    b::FeedSource studio;
    JAGE_CHECK(b::feed_source_from_access(access, "studio", studio, error) && b::add_feed_source(r.home, studio, error));
    h::UpdateSetup setup = r.setup;
    setup.source = "studio";
    b::FeedSource source;
    h::CheckResult c;
    JAGE_CHECK(h::check_update(setup, source, c, error) && c.offered && c.source_name == "studio");
    // half the archive came before: the download continues with a range, the token on every request
    const std::string partial = p::join(p::join(r.home, "downloads"), e.file + ".partial");
    JAGE_CHECK(p::create_private_directories(p::join(r.home, "downloads")) &&
               p::write_file(partial, std::span<const std::uint8_t>(archive.data(), archive.size() / 2)));
    h::ReadyHub ready;
    const bool fetched = h::fetch_update(setup, source, c.offer, nullptr, nullptr, ready, error);
    if (!fetched) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(fetched);
    std::vector<std::string> got = heads();
    JAGE_CHECK(std::any_of(got.begin(), got.end(), [&](const std::string& h) { return h.find(" bytes=" + std::to_string(archive.size() / 2) + "-") != std::string::npos; }));
    // one request for the archive: the service's 206 with the asked Content-Range continued the partial file
    JAGE_CHECK(std::count_if(got.begin(), got.end(), [&](const std::string& h) { return h.starts_with("/v1/hub/" + e.file + " "); }) == 1);
    JAGE_CHECK(!got.empty() && std::all_of(got.begin(), got.end(), [&](const std::string& h) { return h.ends_with("Bearer " + secret); }));
    JAGE_CHECK(ready.version == "2.0.0" && j::write(h::ready_json(ready)).find(secret) == std::string::npos && !p::exists(partial));
    // a redirect is refused with one request and none to where it points
    bool was_current = false;
    JAGE_CHECK(b::remove_hub(r.home, "2.0.0", was_current, error));
    redirect = true;
    const std::size_t before = heads().size();
    JAGE_CHECK(!h::fetch_update(setup, source, c.offer, nullptr, nullptr, ready, error) && error.find("redirect") != std::string::npos && error.find(secret) == std::string::npos);
    JAGE_CHECK(heads().size() == before + 1);
    {
        const std::lock_guard<std::mutex> hold(mutex);
        JAGE_CHECK(seen_plain.empty());
    }
    // another pin: the service sees no request, so no token leaves
    const std::string wrong = r.tmp.child("wrong.jageaccess");
    b::FeedSource other;
    JAGE_CHECK(p::write_text(wrong, b::write_feed_access(b::FeedAccess{url, secret, std::string(64, '0'), "wrong", tomorrow})));
    JAGE_CHECK(b::feed_source_from_access(wrong, "wrong", other, error) && b::add_feed_source(r.home, other, error));
    setup.source = "wrong";
    const std::size_t before_wrong = heads().size();
    JAGE_CHECK(!h::check_update(setup, source, c, error) && error.find("certificate that does not verify") != std::string::npos && heads().size() == before_wrong);
    stop = true;
}

JAGE_TEST(self_update, a_switch_nobody_confirmed_and_nobody_watches_goes_back_when_a_copy_outside_hands_over) {
    Rig r("hub-self-update-unwatched");
    JAGE_CHECK(r.install_running());
    b::HubListingEntry e;
    h::ReadyHub ready, waiting;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 2, false, e) && h::fetch_update(r.setup, b::FeedSource{"main", r.feed, {}, {}}, e, nullptr, nullptr, ready, error));
    const std::string standin = p::join(r.tmp.child("watcher"), "watcher");
    std::vector<std::uint8_t> program;
    JAGE_CHECK(p::create_directories(std::string(p::parent_path(standin))) && p::read_file(NEW_HUB_STANDIN, program) && p::write_file(standin, program) && p::set_executable(standin) &&
               p::write_text(standin + ".cfg", "silent"));
    const std::uint32_t living = p::launch_detached(p::ProgramClass::Engine, standin, {});
    JAGE_CHECK(living != 0);
    // the state the machine is left in: 2.0.0 selected, its switch open since `at`, watched by `pid`
    const auto leave = [&](std::uint32_t pid, std::int64_t at_s, const char* selected) {
        b::InstalledHub x;
        if (!b::use_hub(r.home, selected, x, error)) return false;
        j::Value s = r.hub_state();
        s.set("pending", j::Value(j::Object{{"version", j::Value("2.0.0")}, {"commit", j::Value("bbbbbbbbbbbb")}, {"previous", j::Value("1.0.0")}, {"token", j::Value("t1")},
                                            {"pid", j::Value(static_cast<std::uint64_t>(pid))}, {"at", j::Value(static_cast<std::uint64_t>(at_s))}}));
        return h::write_update_state(r.home, s, error);
    };
    std::string started;
    const auto hand_over = [&] {
        started.clear();
        const h::Launch launch = [&](std::string_view path, std::span<const std::string_view> args) {
            for (const std::string_view a : args) started += std::string(a) + " ";
            started += path;
            return std::uint32_t{4242};
        };
        const bool ok = h::hand_over(r.home, {}, launch, error);
        if (!ok) std::printf("    %s\n", error.c_str());
        return ok;
    };
    const auto starts = [&](std::string_view version) { return p::normalize(started).find("/hub/" + std::string(version) + "/") != std::string::npos; };
    const std::int64_t now = hubtest::unix_now(), yesterday = now - 86400;
    // the watch still runs: nothing is taken from it
    JAGE_CHECK(leave(living, now, "2.0.0") && hand_over() && starts("2.0.0") && r.current() == "2.0.0" && at(r.hub_state(), "pending").type() == j::Type::Object);
    JAGE_CHECK(h::open_switch_token(r.home, "2.0.0").empty());
    // a day later another process has the watcher's number: the version before is current again and starts, the switched one waits for its next try
    JAGE_CHECK(leave(living, yesterday, "2.0.0") && h::open_switch_token(r.home, "2.0.0") == "t1" && h::open_switch_token(r.home, "1.0.0").empty());
    JAGE_CHECK(hand_over() && starts("1.0.0") && r.current() == "1.0.0" && at(r.hub_state(), "pending").type() == j::Type::Null);
    JAGE_CHECK(h::ready_update(r.setup, waiting) && waiting.version == "2.0.0" && at(r.hub_state(), "failed").as_array().empty());
    h::end_process(living);
    JAGE_CHECK(waits_for_end(living));
    // the watcher is gone, minutes ago or a day ago
    for (const std::int64_t when : {now, yesterday}) {
        JAGE_CHECK(leave(living, when, "2.0.0") && hand_over() && starts("1.0.0") && r.current() == "1.0.0" && at(r.hub_state(), "pending").type() == j::Type::Null);
    }
    // the selection was moved by hand since: it stays, and the note of the switch goes
    JAGE_CHECK(leave(living, yesterday, "1.0.0") && hand_over() && starts("1.0.0") && r.current() == "1.0.0" && at(r.hub_state(), "pending").type() == j::Type::Null);
    // no version before it is left: the switched one starts
    std::string back;
    JAGE_CHECK(leave(living, yesterday, "2.0.0") && p::remove_directory(p::join(p::join(r.home, "hub"), "1.0.0")));
    JAGE_CHECK(!h::end_open_switch(r.home, back, error) && back.empty() && error.find("cannot be made current again") != std::string::npos && r.current() == "2.0.0");
    JAGE_CHECK(hand_over() && starts("2.0.0"));
}

JAGE_TEST(self_update_window, a_new_window_confirms_after_its_first_paint_and_refuses_a_token_nobody_waits_for) {
    Rig r("hub-self-update-window");
    const std::string version(h::running_hub().version);
    j::Value s = r.hub_state();
    s.set("pending", j::Value(j::Object{{"version", j::Value(version)}, {"previous", j::Value("1.0.0")}, {"token", j::Value("w1")}}));
    std::string error;
    JAGE_CHECK(h::write_update_state(r.home, s, error));
    h::WindowRun run;
    run.frames = 2;
    run.headless = true;
    run.after_update = "w1";
    JAGE_CHECK(h::run_window(r.state, run, false) == 0 && member(r.hub_state(), "confirmed") == "w1");
    run.after_update = "w2";
    JAGE_CHECK(h::run_window(r.state, run, false) == 1 && member(r.hub_state(), "confirmed") == "w1");
    // a switch whose watch is gone: the version it switched to confirms itself at its next start, and a refusal does not close its window
    s = r.hub_state();
    s.set("pending", j::Value(j::Object{{"version", j::Value(version)}, {"previous", j::Value("1.0.0")}, {"token", j::Value("w3")}, {"at", j::Value(hubtest::unix_now() - 86400)}}));
    JAGE_CHECK(h::write_update_state(r.home, s, error));
    run.after_update.clear();
    run.open_switch = h::open_switch_token(r.home, version);
    JAGE_CHECK(run.open_switch == "w3" && h::run_window(r.state, run, false) == 0 && member(r.hub_state(), "confirmed") == "w3" && at(r.hub_state(), "pending").type() == j::Type::Null);
    JAGE_CHECK(h::run_window(r.state, run, false) == 0 && member(r.hub_state(), "confirmed") == "w3");
}

#if defined(__APPLE__)
JAGE_TEST(self_update, macos_the_real_check_reads_a_bundle_signed_ad_hoc_on_this_mac) {
    // codesign's ad hoc signature needs no certificate and no keychain
    const jage::test::TempDir tmp("hub-self-update-adhoc");
    const std::string folder = tmp.child("2.0.0"), bundle = p::join(folder, "JAGE Hub.app"), macos = p::join(bundle, "Contents/MacOS");
    std::vector<std::uint8_t> program;
    JAGE_CHECK(p::create_directories(macos) && p::read_file(NEW_HUB_STANDIN, program) && p::write_file(p::join(macos, "JAGE Hub"), program) && p::set_executable(p::join(macos, "JAGE Hub")));
    JAGE_CHECK(p::write_text(p::join(bundle, "Contents/Info.plist"), "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>JAGE Hub</string>"
                                                                      "<key>CFBundleIdentifier</key><string>io.jage.hub</string><key>JageHubVersion</key><string>2.0.0</string></dict></plist>\n"));
    p::ProcessResult pr;
    const std::string_view sign[] = {"-s", "-", "--force", "--deep", bundle};
    JAGE_CHECK(p::run_process(p::ProgramClass::Toolchain, "/usr/bin/codesign", sign, pr) && pr.exit_code == 0);
    const h::VerifyCode real = [](std::string_view path, cs::Kind kind, cs::Report& r, std::string& why) { return cs::verify(path, kind, r, why); };
    std::string note, error;
    // the running Hub vendor-signed, the candidate's bundle verified for real: ad hoc is no vendor's signature
    JAGE_CHECK(!h::platform_check_against(vendor_own(), "macos-arm64", false, real)(folder, note, error) && error.find("no vendor signature (ad hoc)") != std::string::npos);
    // the seal read for real, a vendor's report put in its place: code beside the bundle is refused, the bundle alone passes
    const h::VerifyCode sealed = [&](std::string_view path, cs::Kind kind, cs::Report& r, std::string& why) {
        if (!cs::verify(path, kind, r, why)) return false;
        r = vendor_report();
        return true;
    };
    JAGE_CHECK(h::platform_check_against(vendor_own(), "macos-arm64", false, sealed)(folder, note, error));
    JAGE_CHECK(p::create_directories(p::join(folder, "bin")) && p::write_file(p::join(folder, "bin/tool"), program));
    JAGE_CHECK(!h::platform_check_against(vendor_own(), "macos-arm64", false, sealed)(folder, note, error) && error.find("bin/tool, code outside") != std::string::npos);
    JAGE_CHECK(p::remove_file(p::join(folder, "bin/tool")));
    // a file of the bundle changed after its signature: the strict deep check names it
    JAGE_CHECK(p::write_text(p::join(bundle, "Contents/Info.plist"), "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict></dict></plist>\n"));
    JAGE_CHECK(!h::platform_check_against(vendor_own(), "macos-arm64", false, sealed)(folder, note, error) && error.find("does not verify") != std::string::npos);
    // this program's own signature read for real: a packaged Hub with it refuses, a build tree skips
    const h::OwnPlatform own = h::own_platform_signature("macos-arm64", real);
    JAGE_CHECK(own.state == h::OwnSignature::NotVendor || own.state == h::OwnSignature::Unreadable);
    JAGE_CHECK(!h::platform_check_against(own, "macos-arm64", false, real)(folder, note, error) && error.find("packaged JAGE Hub takes no update") != std::string::npos);
}
#endif

#if defined(_WIN32)
JAGE_TEST(self_update, windows_the_real_check_reads_authenticode_through_the_system_and_compares_the_signer) {
    // the per-run dry-run certificate (docs/development.md "Packaging"), named as JAGE_WINDOWS_SIGN names one; without it the case says so
    std::string identity;
    if (!p::get_env("JAGE_HUB_TEST_WINDOWS_SIGN", identity) || identity.empty()) { std::printf("    skipped: JAGE_HUB_TEST_WINDOWS_SIGN names no dry-run certificate\n"); return; }
    const jage::test::TempDir tmp("hub-self-update-authenticode");
    const std::string own_program = p::join(tmp.child("running"), "bin/jage-hub.exe"), folder = tmp.child("candidate");
    std::vector<std::uint8_t> program;
    JAGE_CHECK(p::read_file(NEW_HUB_STANDIN, program));
    const auto place = [&](const std::string& path, bool signed_by_it) {
        if (!p::create_directories(std::string(p::parent_path(path))) || !p::write_file(path, program)) return false;
        if (!signed_by_it) return true;
        cs::Request rq;
        rq.path = path;
        rq.kind = cs::Kind::WindowsImage;
        rq.identity = identity;
        rq.windows.timestamp = false;
        cs::Report r;
        std::string why;
        if (cs::sign(rq, r, why)) return true;
        std::printf("    sign %s: %s\n", path.c_str(), why.c_str());
        return false;
    };
    JAGE_CHECK(place(own_program, true) && place(p::join(folder, "JAGE Hub.exe"), true) && place(p::join(folder, "bin/jage-hub.exe"), true));
    const h::VerifyCode real = [](std::string_view path, cs::Kind kind, cs::Report& r, std::string& why) { return cs::verify(path, kind, r, why); };
    // the running Hub's own signature read through the system: the dry-run certificate is a vendor's to this machine
    const h::OwnPlatform own = h::own_platform_signature("windows-x64", [&](std::string_view, cs::Kind kind, cs::Report& r, std::string& why) { return cs::verify(own_program, kind, r, why); });
    JAGE_CHECK(own.state == h::OwnSignature::Vendor && own.report.signer == "JAGE dry run" && own.report.key.size() == 64 && !own.report.timestamped);
    std::printf("    own: signer %s, issuer %s, key %s, revocation %s\n", own.report.signer.c_str(), own.report.issuer.c_str(), own.report.key.c_str(), std::string(cs::revocation_name(own.report.revocation)).c_str());
    // the candidate of the same signer, issuer and key passes the comparison; what it lacks is the release's timestamp
    std::string note, error;
    JAGE_CHECK(!h::platform_check_against(own, "windows-x64", false, real)(folder, note, error) && error.find("no secure timestamp") != std::string::npos);
    std::printf("    same signer: %s\n", error.c_str());
    // the comparison with a timestamp put on the verified report: both programs pass, each read for real
    std::vector<std::string> read;
    const h::VerifyCode stamped = [&](std::string_view path, cs::Kind kind, cs::Report& r, std::string& why) {
        if (!cs::verify(path, kind, r, why)) return false;
        read.emplace_back(path);
        r.timestamped = true;
        return true;
    };
    JAGE_CHECK(h::platform_check_against(own, "windows-x64", false, stamped)(folder, note, error) && read.size() == 2 && note.find("signed by JAGE dry run") != std::string::npos);
    std::printf("    passed: %s\n", note.c_str());
    // an unsigned library beside them, and a program changed after its signature: each refused by name
    JAGE_CHECK(place(p::join(folder, "bin/helper.dll"), false));
    JAGE_CHECK(!h::platform_check_against(own, "windows-x64", false, stamped)(folder, note, error) && error.find("helper.dll carries no valid Authenticode signature") != std::string::npos);
    JAGE_CHECK(p::remove_file(p::join(folder, "bin/helper.dll")));
    std::vector<std::uint8_t> bytes;
    JAGE_CHECK(p::read_file(p::join(folder, "JAGE Hub.exe"), bytes) && bytes.size() > 4096);
    bytes[bytes.size() / 2] ^= 0x5a;
    JAGE_CHECK(p::write_file(p::join(folder, "JAGE Hub.exe"), bytes));
    JAGE_CHECK(!h::platform_check_against(own, "windows-x64", false, stamped)(folder, note, error) && error.find("JAGE Hub.exe carries no valid Authenticode signature") != std::string::npos);
    std::printf("    changed: %s\n", error.c_str());
}
#endif

JAGE_TEST(self_update, two_nights_of_one_version_are_two_versions_and_the_next_one_takes_over) {
    Rig r("hub-self-update-nights");
    // this program is night N+1; night N has the same SemVer and another commit
    const std::string next = h::running_hub().version, name = next.substr(0, next.find('+')), night = name + "+aaaaaaaaaaaa";
    r.setup.running = h::RunningHub{night, "aaaaaaaaaaaa", kSystem};
    JAGE_CHECK(r.install_running("0.0.1+999999999999", "999999999999") && r.install_running(night, "aaaaaaaaaaaa") && r.current() == night);
    hubtest::Release release = r.release(next, h::running_hub().commit);
    release.program = HUB_PROGRAM;
    release.channel = "nightly";
    r.setup.channel = "nightly";
    b::HubListingEntry mine, e;
    hubtest::Release previous = r.release(night, "aaaaaaaaaaaa");
    previous.channel = "nightly";
    JAGE_CHECK(hubtest::add_release(r.feed, previous, r.a, 1, false, mine) && hubtest::add_release(r.feed, release, r.a, 2, false, e));
    JAGE_CHECK(hubtest::write_listing(r.feed, {mine, e}, 1, hubtest::unix_now() + 3600, {r.a}));
    b::FeedSource source;
    h::CheckResult c;
    std::string error;
    JAGE_CHECK(h::check_update(r.setup, source, c, error) && c.offered && c.offer.hub_version == next && c.running_sequence == 1);
    h::ReadyHub ready;
    const bool fetched = h::fetch_update(r.setup, source, c.offer, nullptr, nullptr, ready, error);
    if (!fetched) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(fetched && ready.folder == p::join(p::join(r.home, "hub"), next) && p::is_directory(p::join(p::join(r.home, "hub"), night)));
    h::ApplyResult a;
    JAGE_CHECK(h::apply_update(r.setup, h::NewHubFace::Console, false, a, error) && a.confirmed && r.current() == next);
    JAGE_CHECK(waits_for_end(a.pid));
    // the new night keeps itself and the night before as the way back
    JAGE_CHECK(p::is_directory(p::join(p::join(r.home, "hub"), night)) && !p::exists(p::join(p::join(r.home, "hub"), "0.0.1+999999999999")));
}

JAGE_TEST(self_update, a_waiting_ready_version_is_looked_at_again_before_the_switch) {
    Rig r("hub-self-update-stale");
    JAGE_CHECK(r.install_running());
    const b::FeedSource source{"main", r.feed, {}, {}};
    b::HubListingEntry e;
    h::ReadyHub ready;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 2, false, e) && h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error, {"engine x speaks contract 9"}));
    // the check's engine lines wait with it: such a version is applied by a person's click only
    h::ReadyHub waiting;
    JAGE_CHECK(h::ready_update(r.setup, waiting) && waiting.engines_outside.size() == 1);
    // a newer Hub came another way: the ready one is lower and no update
    h::UpdateSetup newer = r.setup;
    newer.running = h::RunningHub{"3.0.0", "cccccccccccc", kSystem};
    JAGE_CHECK(!h::ready_update(newer, waiting));
    // its folder changed while it waited: not applied, no longer ready, and not recorded as failed
    JAGE_CHECK(p::write_text(p::join(p::join(p::join(r.home, "hub"), "2.0.0"), "share/jage-hub/readme.txt"), "changed\n"));
    h::ApplyResult a;
    JAGE_CHECK(!h::apply_update(r.setup, h::NewHubFace::Console, false, a, error) && error.find("waited as ready and is not applied") != std::string::npos);
    const j::Value s = r.hub_state();
    const j::Value* failed = s.find("failed");
    JAGE_CHECK(r.current() == "1.0.0" && at(s, "ready").type() == j::Type::Null && (failed == nullptr || failed->as_array().empty()) && at(s, "pending").type() == j::Type::Null);
}

JAGE_TEST(self_update, a_second_switch_waits_and_a_version_left_by_hand_is_held_until_a_newer_build) {
    Rig r("hub-self-update-held");
    JAGE_CHECK(r.install_running());
    const b::FeedSource source{"main", r.feed, {}, {}};
    b::HubListingEntry e;
    h::ReadyHub ready;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 2, false, e) && h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error));
    // another process's switch whose watch still runs: no second one starts
    const std::string watcher = p::join(r.tmp.child("watcher"), "watcher");
    std::vector<std::uint8_t> program;
    JAGE_CHECK(p::create_directories(std::string(p::parent_path(watcher))) && p::read_file(NEW_HUB_STANDIN, program) && p::write_file(watcher, program) && p::set_executable(watcher) &&
               p::write_text(watcher + ".cfg", "silent"));
    const std::uint32_t pid = p::launch_detached(p::ProgramClass::Engine, watcher, {});
    JAGE_CHECK(pid != 0);
    j::Value s = r.hub_state();
    s.set("pending", j::Value(j::Object{{"version", j::Value("2.0.0")}, {"previous", j::Value("1.0.0")}, {"token", j::Value("t9")}, {"pid", j::Value(static_cast<std::uint64_t>(pid))},
                                        {"at", j::Value(hubtest::unix_now())}}));
    JAGE_CHECK(h::write_update_state(r.home, s, error));
    h::ApplyResult a;
    JAGE_CHECK(!h::apply_update(r.setup, h::NewHubFace::Console, false, a, error) && error.find("no second switch starts") != std::string::npos && r.current() == "1.0.0");
    h::end_process(pid);
    JAGE_CHECK(waits_for_end(pid));
    // the way back by hand holds the newer version, until an entry above it appears
    b::InstalledHub x;
    std::vector<std::string> held;
    JAGE_CHECK(h::use_version(r.setup, "1.0.0", x, held, error) && held.size() == 1 && held[0] == "2.0.0");
    h::ReadyHub waiting;
    JAGE_CHECK(!h::ready_update(r.setup, waiting));
    b::HubListing l;
    l.files = {e};
    std::uint64_t running = 0;
    b::HubListingEntry pick;
    std::string reason;
    JAGE_CHECK(!h::choose_update(l, r.hub_state(), r.setup, b::feed_location(r.feed), running, pick, reason) && reason.find("left with hub use") != std::string::npos);
    b::HubListingEntry above;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.1", "b1b1b1b1b1b1"), r.a, 3, false, above));
    l.files.push_back(above);
    JAGE_CHECK(h::choose_update(l, r.hub_state(), r.setup, b::feed_location(r.feed), running, pick, reason) && pick.hub_version == "2.0.1");
    // a failed row goes when the version is chosen by hand
    s = r.hub_state();
    s.set("failed", j::Value(j::Array{j::Value(j::Object{{"version", j::Value("2.0.0")}, {"commit", j::Value("bbbbbbbbbbbb")}})}));
    JAGE_CHECK(h::write_update_state(r.home, s, error));
    JAGE_CHECK(h::use_version(r.setup, "2.0.0", x, held, error) && at(r.hub_state(), "failed").as_array().empty() && at(r.hub_state(), "held").as_array().empty());
}

namespace {

// A feed service on plain http to this machine, as check_feed_url allows: `mode` says how it answers a range, `pace_ms` how slowly it sends.
struct RawService {
    p::TcpListener listener;
    std::atomic<bool> stop{false};
    std::string mode = "range";  // range: 206 with Content-Range and an ETag; ignore: 200 with the whole file; wrong: 206 from 0; refuse: 416
    int pace_ms = 0;              // > 0: 64 bytes per pace
    std::vector<std::uint8_t> body;
    std::mutex mutex;
    std::vector<std::string> heads;
    std::vector<std::string> seen() {
        const std::lock_guard<std::mutex> hold(mutex);
        return heads;
    }
    void serve() {
        while (!stop.load()) {
            p::TcpStream c;
            if (!listener.accept(c, 100)) continue;
            std::string head;
            std::uint8_t buf[4096];
            while (head.find("\r\n\r\n") == std::string::npos && c.wait_readable(2000)) {
                const std::ptrdiff_t n = c.recv_some(buf);
                if (n <= 0) break;
                head.append(reinterpret_cast<const char*>(buf), static_cast<std::size_t>(n));
            }
            std::string lower = head;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; });
            {
                const std::lock_guard<std::mutex> hold(mutex);
                heads.push_back(lower);
            }
            std::size_t from = 0;
            if (const std::size_t at = lower.find("\r\nrange: bytes="); at != std::string::npos) (void)std::from_chars(lower.data() + at + 15, lower.data() + lower.size(), from);
            std::string status = "200 OK", extra;
            std::size_t start = 0;
            if (from > 0 && mode == "refuse") {
                (void)c.send_all(std::string_view("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"));
                continue;
            }
            if (from > 0 && mode == "range") {
                status = "206 Partial Content";
                start = from;
                extra = "Content-Range: bytes " + std::to_string(from) + "-" + std::to_string(body.size() - 1) + "/" + std::to_string(body.size()) + "\r\n";
            } else if (from > 0 && mode == "wrong") {
                status = "206 Partial Content";
                extra = "Content-Range: bytes 0-" + std::to_string(body.size() - 1) + "/" + std::to_string(body.size()) + "\r\n";
            }
            const std::string reply = "HTTP/1.1 " + status + "\r\nContent-Length: " + std::to_string(body.size() - start) + "\r\nETag: \"v1\"\r\n" + extra + "Connection: close\r\n\r\n";
            if (!c.send_all(std::string_view(reply))) continue;
            for (std::size_t at = start; at < body.size() && !stop.load();) {
                const std::size_t n = pace_ms > 0 ? std::min<std::size_t>(64, body.size() - at) : body.size() - at;
                if (!c.send_all(std::span<const std::uint8_t>(body.data() + at, n))) break;
                at += n;
                if (pace_ms > 0) p::sleep_ns(static_cast<std::int64_t>(pace_ms) * 1'000'000);
            }
        }
    }
};

}  // namespace

JAGE_TEST(self_update, a_service_that_ignores_or_misanswers_a_range_starts_the_file_again_and_never_appends) {
    Rig r("hub-self-update-ranges");
    b::HubListingEntry e;
    std::string error;
    JAGE_CHECK(hubtest::add_release(r.feed, r.release("2.0.0", "bbbbbbbbbbbb"), r.a, 1, false, e));
    RawService service;
    JAGE_CHECK(p::net_init() && p::read_file(p::join(p::join(r.feed, "hub"), e.file), service.body) && service.listener.listen("127.0.0.1", 0));
    jage::test::Thread thread([&] { service.serve(); });
    const std::string access = r.tmp.child("plain.jageaccess");
    b::FeedSource source;
    JAGE_CHECK(p::write_text(access, b::write_feed_access(b::FeedAccess{"http://127.0.0.1:" + std::to_string(service.listener.port()), "plain-token", {}, "plain", hubtest::unix_now() + 3600})));
    JAGE_CHECK(b::feed_source_from_access(access, "plain", source, error));
    const std::string partial = p::join(p::join(r.home, "downloads"), e.file + ".partial");
    for (const char* mode : {"ignore", "wrong", "refuse", "range"}) {
        service.mode = mode;
        // a partial file of other bytes than the archive's start: appended to, the result would never verify
        JAGE_CHECK(p::create_private_directories(p::join(r.home, "downloads")) && p::write_text(partial, std::string(service.body.size() / 2, 'x')));
        const std::size_t before = service.seen().size();
        h::ReadyHub ready;
        const bool ok = h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error);
        if (!ok && std::string_view(mode) != "range") std::printf("    %s: %s\n", mode, error.c_str());
        const std::vector<std::string> heads = service.seen();
        JAGE_CHECK(heads.size() > before && heads[before].find("\r\nrange: bytes=" + std::to_string(service.body.size() / 2) + "-") != std::string::npos);
        // the range mode continues the partial file, whose wrong bytes then fail the listing's hash: the next call starts clean
        if (std::string_view(mode) == "range") {
            JAGE_CHECK(!ok && error.find("another size or SHA-256") != std::string::npos && !p::exists(partial));
            JAGE_CHECK(h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error));
        } else {
            JAGE_CHECK(ok && ready.version == "2.0.0" && !p::exists(partial));
        }
        bool was_current = false;
        JAGE_CHECK(b::remove_hub(r.home, "2.0.0", was_current, error));
    }
    service.stop = true;
}

JAGE_TEST(self_update, a_download_past_the_request_limit_names_it_and_keeps_only_bytes_from_the_files_start) {
    Rig r("hub-self-update-slow");
    b::HubListingEntry e;
    std::string error;
    hubtest::Release large = r.release("2.0.0", "bbbbbbbbbbbb");
    large.extra.push_back(hubtest::ExtraFile{"share/jage-hub/large.txt", std::string(4096, 'l'), false});
    JAGE_CHECK(hubtest::add_release(r.feed, large, r.a, 1, false, e));
    RawService service;
    service.pace_ms = 50;
    JAGE_CHECK(p::net_init() && p::read_file(p::join(p::join(r.feed, "hub"), e.file), service.body) && service.listener.listen("127.0.0.1", 0));
    jage::test::Thread thread([&] { service.serve(); });
    const std::string access = r.tmp.child("slow.jageaccess");
    b::FeedSource source;
    JAGE_CHECK(p::write_text(access, b::write_feed_access(b::FeedAccess{"http://127.0.0.1:" + std::to_string(service.listener.port()), "slow-token", {}, "slow", hubtest::unix_now() + 3600})));
    JAGE_CHECK(b::feed_source_from_access(access, "slow", source, error));
    // the whole file takes longer than one request may last
    r.setup.request_limit_ms = 1000;
    JAGE_CHECK(service.body.size() > 64 * 20 * 2);
    const std::string partial = p::join(p::join(r.home, "downloads"), e.file + ".partial");
    const auto from_start = [&] {
        std::vector<std::uint8_t> kept;
        return p::read_file(partial, kept) && !kept.empty() && kept.size() < service.body.size() && std::equal(kept.begin(), kept.end(), service.body.begin());
    };
    service.mode = "ignore";
    h::ReadyHub ready;
    JAGE_CHECK(!h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && error.find("within 1 s") != std::string::npos && error.find("JAGE-") == std::string::npos);
    JAGE_CHECK(from_start());
    // asked again with a range, the service sends the whole file from its start: the partial file is replaced, never appended to
    JAGE_CHECK(!h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error) && error.find("ignores ranges") != std::string::npos && from_start());
    // a service that answers ranges is asked again within the same call until the file is whole, with the validator it sent
    service.mode = "range";
    const std::size_t before = service.seen().size();
    const bool ok = h::fetch_update(r.setup, source, e, nullptr, nullptr, ready, error);
    if (!ok) std::printf("    %s\n", error.c_str());
    const std::vector<std::string> heads = service.seen();
    JAGE_CHECK(ok && ready.version == "2.0.0" && heads.size() >= before + 2 && heads.back().find("\r\nif-range: \"v1\"") != std::string::npos && !p::exists(partial));
    service.stop = true;
}
