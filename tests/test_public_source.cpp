// hub.public_source: the public source among the feeds, an engine from fixed files, a broken download that goes on, and each refusal in plain words.
#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engines.hpp"
#include "file_server.hpp"
#include "hub_fixture.hpp"
#include "plain_words.hpp"
#include "public_source.hpp"
#include "release_source.hpp"
#include "self_update.hpp"
#include "settings.hpp"
#include "jage/build/feed.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/test/test.hpp"
#include "standin.hpp"

namespace h = jage::hub;
namespace b = jage::build;
namespace p = jage::platform;
namespace j = jage::core::json;

namespace {

std::vector<b::FeedSource> feeds_of(const std::string& home) {
    std::vector<b::FeedSource> out;
    std::string error;
    JAGE_CHECK(b::read_feed_sources(home, out, error));
    return out;
}

// one engine of the stand-in per commit in a folder feed, laid out as the public source
struct Site {
    explicit Site(const jage::test::TempDir& tmp) : work(p::join(p::resolved_path(tmp.path()), "w")), scratch(tmp.child("scratch")), feed(tmp.child("feed")), home(tmp.child("home")), state(tmp.child("state")) {
        JAGE_CHECK(p::create_directories(work) && p::create_directories(home) && p::create_directories(state));
    }
    bool add(const std::string& commit, const std::string& out) {
        hubtest::Standin s;
        std::string archive;
        return hubtest::add_ballast(scratch, commit, 2) && hubtest::pack_standin(home, commit, hubtest::recorded(hubtest::recorded_numbers().back()), work, scratch, feed, s, archive) && hubtest::lay_out_source(feed, out);
    }
    std::string work, scratch, feed, home, state;
};

// the one sentence or two a person reads: no word of the trade, an end, and what to do next
void check_plain(h::Trouble t, const std::string& library, std::string_view what) {
    const std::string text = h::plain_words(t, "The JAGE download server");
    if (t == h::Trouble::None || text.empty()) std::printf("    %s stays in the library's words: %s\n", std::string(what).c_str(), library.c_str());
    JAGE_CHECK(!text.empty() && text.ends_with('.'));
    for (const char* word : {"SHA", "index", "generation", "http", "token", "manifest", "feed service", "127.0.0.1", "error"}) JAGE_CHECK(text.find(word) == std::string::npos);
    JAGE_CHECK(text.find("ry again") != std::string::npos || text.find("Go on") != std::string::npos || text.find("nstall from") != std::string::npos);
}

}  // namespace

JAGE_TEST(public_source, a_fresh_home_holds_it_once_and_a_removal_keeps_it_away_until_it_is_added_again) {
    const jage::test::TempDir tmp("hub-public-source");
    const std::string home = tmp.child("home"), state = tmp.child("state");
    std::string error;
    hubtest::Env env;
    env.set("JAGE_BATCH", "");
    env.set("JAGE_HUB_TEST_SOURCE", "off");
    JAGE_CHECK(h::keep_public_source(state, home, error) && feeds_of(home).empty() && !h::add_public_source(state, home, error) && !error.empty());
    env.set("JAGE_HUB_TEST_SOURCE", "https://downloads.example.invalid");
    // a script names its feeds itself
    env.set("JAGE_BATCH", "1");
    JAGE_CHECK(h::keep_public_source(state, home, error) && feeds_of(home).empty());
    env.set("JAGE_BATCH", "");
    JAGE_CHECK(h::keep_public_source(state, home, error) && h::keep_public_source(state, home, error));
    std::vector<b::FeedSource> feeds = feeds_of(home);
    JAGE_CHECK(feeds.size() == 1 && feeds[0].name == "jage" && feeds[0].token_file.empty() && feeds[0].pin.empty() && h::is_public_source(home, feeds[0].location));
    std::vector<h::FeedRow> rows;
    JAGE_CHECK(h::configured_feeds(home, rows, error) && rows.size() == 1 && rows[0].open_source && rows[0].location == "https://downloads.example.invalid" && h::feed_json(rows[0]).find("public") != nullptr);
    // a Hub built with another address keeps the entry and nothing of the lists of the other one
    const std::string list = p::join(h::release_folder(home), "index.json");
    JAGE_CHECK(p::write_text(list, "{}"));
    env.set("JAGE_HUB_TEST_SOURCE", "https://elsewhere.example.invalid");
    JAGE_CHECK(h::keep_public_source(state, home, error) && !p::exists(list));
    JAGE_CHECK(h::configured_feeds(home, rows, error) && rows.size() == 1 && rows[0].name == "jage" && rows[0].location == "https://elsewhere.example.invalid");
    // the entry of an earlier Hub, whose source was a server, goes with its word file
    const std::string access = p::join(home, "feed-access"), word = p::join(p::normalize(p::canonical_path(home)), "feed-access/public.token"), text = "public";
    JAGE_CHECK(b::remove_feed_source(home, "jage", error) && p::create_private_directories(access) && p::create_private(word, std::vector<std::uint8_t>(text.begin(), text.end())));
    JAGE_CHECK(b::add_feed_source(home, b::FeedSource{"jage", "https://earlier.example.invalid", word, {}}, error) && h::keep_public_source(state, home, error));
    feeds = feeds_of(home);
    JAGE_CHECK(feeds.size() == 1 && feeds[0].name == "jage" && h::is_public_source(home, feeds[0].location) && !p::exists(word));
    // removed, it stays away over every start until the person takes it back
    JAGE_CHECK(h::remove_configured_feed(state, home, "jage", error) && feeds_of(home).empty() && !h::public_source_kept(h::read_settings(state)));
    JAGE_CHECK(h::keep_public_source(state, home, error) && feeds_of(home).empty());
    JAGE_CHECK(h::add_public_source(state, home, error) && h::public_source_kept(h::read_settings(state)) && feeds_of(home).size() == 1);
    // a person's own feed keeps its name and its place
    JAGE_CHECK(h::remove_configured_feed(state, home, "jage", error) && p::create_directories(tmp.child("own")));
    JAGE_CHECK(b::add_feed_source(home, b::FeedSource{"jage", tmp.child("own"), {}, {}}, error) && h::add_public_source(state, home, error));
    feeds = feeds_of(home);
    JAGE_CHECK(feeds.size() == 2 && feeds[0].name == "jage" && feeds[1].name == "jage-2" && h::is_public_source(home, feeds[1].location));
    JAGE_CHECK(h::remove_configured_feed(state, home, "jage", error) && h::public_source_kept(h::read_settings(state)) && feeds_of(home).size() == 1);
}

JAGE_TEST(public_source, an_engine_comes_from_fixed_files_and_a_broken_download_goes_on_where_it_ended) {
    const jage::test::TempDir tmp("hub-public-install");
    Site site(tmp);
    hubtest::FileServer server;
    std::string error;
    if (!site.add("aaaaaaaaaaaa", tmp.child("site")) || !server.start()) { JAGE_CHECK(false); return; }
    server.serve(tmp.child("site"));
    hubtest::Env env;
    env.set("JAGE_BATCH", "");
    env.set("JAGE_HUB_TEST_SOURCE", server.address());
    h::Available a;
    JAGE_CHECK(h::keep_public_source(site.state, site.home, error) && h::read_available(site.home, {}, a, error));
    if (a.feeds.size() != 1 || !a.feeds[0].reachable || a.feeds[0].offers.size() != 1) {
        std::printf("    %s\n", a.feeds.empty() ? "no feed" : a.feeds[0].error.c_str());
        JAGE_CHECK(false);
        return;
    }
    const h::Offer offer = a.feeds[0].offers[0];
    // the connection breaks in the middle and stays away: what came is kept
    const std::uint64_t half = offer.size / 2;
    server.cut_after(half);
    h::InstallResult r;
    JAGE_CHECK(!h::install_engine_with_platforms(site.state, site.home, "jage", offer.commit, true, {}, nullptr, r, error));
    const h::Trouble broken = h::trouble_of(error);
    if (broken != h::Trouble::Cut && broken != h::Trouble::NoAnswer) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(broken == h::Trouble::Cut || broken == h::Trouble::NoAnswer);
    std::vector<p::FileInfo> kept;
    JAGE_CHECK(p::list_directory(h::release_folder(site.home), kept));
    for (const p::FileInfo& f : kept) std::printf("    %s, %llu of %llu bytes of %s\n", f.name.c_str(), static_cast<unsigned long long>(f.size), static_cast<unsigned long long>(offer.size), offer.file.c_str());
    JAGE_CHECK(std::ranges::any_of(kept, [&](const p::FileInfo& f) { return f.name.ends_with(offer.file + ".partial") && f.size == half; }));
    // it answers again: only the rest is asked for, and the engine starts
    server.heal();
    const std::size_t before = server.seen().size();
    const bool ok = h::install_engine_with_platforms(site.state, site.home, "jage", offer.commit, true, {}, nullptr, r, error);
    if (!ok) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(ok && r.row.engine.current && r.row.commit() == offer.commit);
    const std::vector<std::string> heads = server.seen();
    JAGE_CHECK(std::any_of(heads.begin() + static_cast<std::ptrdiff_t>(before), heads.end(), [&](const std::string& head) { return head.find("\r\nrange: bytes=" + std::to_string(half) + "-") != std::string::npos; }));
}

JAGE_TEST(public_source, a_silent_server_an_old_list_and_a_wrong_signature_read_as_one_plain_sentence_each) {
    const jage::test::TempDir tmp("hub-public-refusals");
    Site site(tmp);
    hubtest::FileServer server;
    std::string error;
    const std::string first = tmp.child("site-1"), second = tmp.child("site-2");
    if (!site.add("aaaaaaaaaaaa", first) || !site.add("bbbbbbbbbbbb", second) || !server.start()) { JAGE_CHECK(false); return; }
    server.serve(second);
    hubtest::Env env;
    env.set("JAGE_BATCH", "");
    env.set("JAGE_HUB_TEST_SOURCE", server.address());
    JAGE_CHECK(h::keep_public_source(site.state, site.home, error));
    const auto refused = [&] {
        h::Available a;
        std::string why;
        JAGE_CHECK(h::read_available(site.home, {}, a, why) && a.feeds.size() == 1 && !a.feeds[0].reachable);
        return a.feeds.empty() ? std::string() : a.feeds[0].error;
    };
    const auto install = [&] {
        h::InstallResult r;
        std::string why;
        JAGE_CHECK(!h::install_engine_with_platforms(site.state, site.home, "jage", "bbbbbbbbbbbb", true, {}, nullptr, r, why));
        return why;
    };
    const auto expect = [&](h::Trouble want, const std::string& library, std::string_view what) {
        if (h::trouble_of(library) != want) std::printf("    %s: %s\n", std::string(what).c_str(), library.c_str());
        JAGE_CHECK(h::trouble_of(library) == want);
        check_plain(h::trouble_of(library), library, what);
    };
    server.silence();
    expect(h::Trouble::NoAnswer, refused(), "no answer");
    server.heal();
    server.answer(503);
    expect(h::Trouble::Busy, refused(), "busy");
    server.answer(500);
    expect(h::Trouble::Busy, refused(), "a fault of the server");
    server.answer(404);
    expect(h::Trouble::NoList, refused(), "no list");
    server.heal();
    h::Available offers;
    JAGE_CHECK(h::read_available(site.home, {}, offers, error) && offers.feeds.size() == 1 && offers.feeds[0].offers.size() == 2);
    if (offers.feeds.size() != 1 || offers.feeds[0].offers.size() != 2) return;
    const h::Offer offered = offers.feeds[0].offers[0];
    JAGE_CHECK(h::trouble_of("the feed service https://a.example has no /v1/packages/public/x.jageexport for this account") == h::Trouble::NoFile);
    // a file of the same length with other bytes: nothing is installed and nothing of it stays
    std::vector<p::FileInfo> files;
    const std::string packages = p::join(second, "jage-hub/releases/download/engine-" + offered.version + "-bbbbbbbbbbbb");
    JAGE_CHECK(p::list_directory(packages, files));
    std::string changed;
    std::vector<std::uint8_t> good;
    for (const p::FileInfo& f : files)
        if (f.name.find("bbbbbbbbbbbb") != std::string::npos) changed = p::join(packages, f.name);
    JAGE_CHECK(!changed.empty() && p::read_file(changed, good) && good.size() > 1000);
    std::vector<std::uint8_t> bad = good;
    if (!bad.empty()) bad[bad.size() / 2] ^= 0x20;
    JAGE_CHECK(p::write_file(changed, bad));
    expect(h::Trouble::BadPackage, install(), "a changed package");
    files.clear();
    (void)p::list_directory(h::release_folder(site.home), files);
    JAGE_CHECK(std::ranges::none_of(files, [](const p::FileInfo& f) { return f.name.ends_with(".jageexport") || f.name.ends_with(".partial"); }));
    // the same archive chosen by hand
    h::InstallResult by_hand;
    JAGE_CHECK(!h::install_engine_archive(site.state, site.home, changed, true, nullptr, by_hand, error));
    if (h::plain_words_of_file(h::trouble_of(error)).empty()) std::printf("    a changed archive: %s\n", error.c_str());
    JAGE_CHECK(!h::plain_words_of_file(h::trouble_of(error)).empty());
    // a list with a changed signature
    const std::string index = hubtest::list_file(second);
    std::string text;
    JAGE_CHECK(p::read_text(index, text));
    j::Value view;
    j::ParseError perr;
    JAGE_CHECK(j::parse(text, view, perr));
    const j::Value good_list = view;
    std::string signature = view.find("signatures")->as_array()[0].as_string();
    signature[4] = signature[4] == 'a' ? 'b' : 'a';
    view.find("signatures")->as_array()[0] = j::Value(signature);
    JAGE_CHECK(p::write_text(index, j::write(view)));
    expect(h::Trouble::BadList, refused(), "a list with a wrong signature");
    // a list that sends a download to another repository or host
    for (const char* place : {"someone/releases/download/engine-1/", "jage-hub/releases/download/../../../someone/", "https://elsewhere.example.invalid/"}) {
        j::Value moved = good_list;
        for (auto& [name, where] : moved.find("files")->as_object()) where = j::Value(place + name);
        JAGE_CHECK(p::write_text(index, j::write(moved)));
        expect(h::Trouble::NoFile, install(), "a place outside our releases");
    }
    // the good second list is read by an install, then the server hands out the first one again
    JAGE_CHECK(p::write_text(index, text) && p::write_file(changed, good));
    h::InstallResult r;
    const bool ok = h::install_engine_with_platforms(site.state, site.home, "jage", "bbbbbbbbbbbb", true, {}, nullptr, r, error);
    if (!ok) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(ok);
    server.serve(first);
    expect(h::Trouble::OldList, refused(), "an old list");
    // the words of the systems and the disk, as the library writes them
    JAGE_CHECK(h::trouble_of("this jage has no platform TLS (Linux): it reaches a feed service through a TLS terminator on this machine") == h::Trouble::NoSecureLine);
    JAGE_CHECK(h::trouble_of("the feed service https://a.example answers with a certificate that does not verify (untrusted, or not the pinned one): refused") == h::Trouble::OtherServer);
    JAGE_CHECK(h::trouble_of("cannot write /home/a/engine to the disk") == h::Trouble::Disk && h::trouble_of("the engine package is for linux-x64, this machine runs macos-arm64") == h::Trouble::None);
    for (const h::Trouble t : {h::Trouble::Cut, h::Trouble::NoFile, h::Trouble::OtherServer, h::Trouble::NoSecureLine, h::Trouble::Disk}) check_plain(t, {}, "a sentence of the table");
}

JAGE_TEST(public_source, of_two_lists_the_newer_one_counts_and_an_older_one_is_no_answer_while_the_other_address_is_away) {
    const jage::test::TempDir tmp("hub-public-two-lists");
    Site site(tmp);
    hubtest::FileServer server;
    std::string error;
    const std::string out = tmp.child("site"), earlier = tmp.child("earlier");
    // the Hub's release lists one engine, a later release of the engine lists two
    if (!site.add("aaaaaaaaaaaa", earlier) || !site.add("bbbbbbbbbbbb", out) || !hubtest::lay_out_source(site.feed, out + "-2", "jage-engine") || !server.start()) { JAGE_CHECK(false); return; }
    const std::string hub_list = hubtest::list_file(out), engine_list = hubtest::list_file(out, "jage-engine");
    std::string older, newer;
    JAGE_CHECK(p::read_text(hubtest::list_file(earlier), older) && p::read_text(hubtest::list_file(out + "-2", "jage-engine"), newer) && p::write_text(hub_list, older));
    server.serve(out);
    hubtest::Env env;
    env.set("JAGE_BATCH", "");
    env.set("JAGE_HUB_TEST_SOURCE", server.address());
    std::string note;
    const auto offers = [&] {
        h::Available a;
        JAGE_CHECK(h::read_available(site.home, {}, a, error) && a.feeds.size() == 1);
        if (a.feeds.size() != 1) return std::pair{std::size_t{0}, h::Trouble::None};
        note = a.feeds[0].note;
        return std::pair{a.feeds[0].offers.size(), h::trouble_of(a.feeds[0].error)};
    };
    // an address without a list is named, and so is one whose answer is none; the other one's list counts
    JAGE_CHECK(h::keep_public_source(site.state, site.home, error) && offers() == std::pair(std::size_t{1}, h::Trouble::None));
    JAGE_CHECK(note.find("/jage-engine/releases/latest/download/engines.json") != std::string::npos);
    JAGE_CHECK(p::create_directories(std::string(p::parent_path(engine_list))) && p::write_text(engine_list, "no list"));
    JAGE_CHECK(offers() == std::pair(std::size_t{1}, h::Trouble::None) && note.find("is no list of versions") != std::string::npos);
    JAGE_CHECK(p::write_text(engine_list, newer));
    JAGE_CHECK(offers() == std::pair(std::size_t{2}, h::Trouble::None) && note.empty());
    h::InstallResult r;
    const bool ok = h::install_engine_with_platforms(site.state, site.home, "jage", "bbbbbbbbbbbb", true, {}, nullptr, r, error);
    if (!ok) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(ok);
    JAGE_CHECK(p::write_text(engine_list, "no list"));
    JAGE_CHECK(offers() == std::pair(std::size_t{0}, h::Trouble::NoList));
}

JAGE_TEST(public_source, the_hubs_own_update_comes_the_same_way_and_no_changed_file_or_older_list_is_taken) {
    const jage::test::TempDir tmp("hub-public-update");
    const std::string feed = tmp.child("feed"), home = tmp.child("home"), state = tmp.child("state"), site = tmp.child("site"), system = h::running_hub().system;
    const b::SigningKey key = hubtest::test_key('1');
    hubtest::FileServer server;
    std::string error;
    JAGE_CHECK(p::create_directories(home) && p::create_directories(state) && server.start());
    hubtest::Env env;
    env.set("JAGE_BATCH", "");
    env.set("JAGE_HUB_TEST_KEYS", key.public_hex());
    env.set("JAGE_HUB_TEST_SOURCE", server.address());
    server.serve(site);
    b::HubListingEntry first, second;
    const std::int64_t later = hubtest::unix_now() + 86400;
    const auto list = [&](const std::vector<b::HubListingEntry>& entries, std::uint64_t generation) {
        return hubtest::write_listing(feed, entries, generation, later, {key}) && hubtest::lay_out_hubs(feed, site);
    };
    JAGE_CHECK(hubtest::add_release(feed, hubtest::release_of("2.0.0", "bbbbbbbbbbbb", system), key, 2, false, first) && list({first}, 2));
    h::UpdateSetup setup;
    setup.home = home;
    setup.state = state;
    setup.running = h::RunningHub{"1.0.0", "aaaaaaaaaaaa", system};
    setup.keys = b::trusted_hub_keys();
    setup.platform_check = [](const std::string&, std::string& note, std::string&) { note = "checked by the suite"; return true; };
    JAGE_CHECK(h::keep_public_source(state, home, error));
    b::FeedSource source;
    h::CheckResult c;
    const bool checked = h::check_update(setup, source, c, error);
    if (!checked || !c.offered) std::printf("    %s; %s\n", error.c_str(), c.reason.c_str());
    JAGE_CHECK(checked && c.listed && c.offered && c.offer.hub_version == "2.0.0" && h::is_public_source(home, source.location));
    // a file with other bytes than the signed list names
    const std::string place = p::join(site, "jage-hub/releases/download/v1/" + first.file), copy = p::join(p::join(h::release_folder(home), "hub"), first.file);
    std::vector<std::uint8_t> right, wrong;
    JAGE_CHECK(p::read_file(place, right) && right.size() > 100);
    wrong = right;
    wrong[wrong.size() / 2] ^= 1;
    h::ReadyHub ready;
    JAGE_CHECK(p::write_file(place, wrong) && !h::fetch_update(setup, source, c.offer, nullptr, nullptr, ready, error) && !p::exists(copy));
    std::printf("    a changed file: %s\n", error.c_str());
    JAGE_CHECK(h::trouble_of(error) == h::Trouble::BadPackage);
    JAGE_CHECK(p::write_file(place, right));
    const bool fetched = h::fetch_update(setup, source, c.offer, nullptr, nullptr, ready, error);
    if (!fetched) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(fetched && ready.version == "2.0.0" && p::is_directory(ready.folder) && !p::exists(copy));
    for (const std::string& head : server.seen()) JAGE_CHECK(head.find("authorization:") == std::string::npos);
    // a newer list counts, and the older one after it does not
    JAGE_CHECK(hubtest::add_release(feed, hubtest::release_of("2.1.0", "cccccccccccc", system), key, 3, false, second) && list({first, second}, 3));
    JAGE_CHECK(h::check_update(setup, source, c, error) && c.offer.hub_version == "2.1.0");
    JAGE_CHECK(list({first}, 2));
    const bool older = h::check_update(setup, source, c, error);
    std::printf("    an older list: %s %s\n", error.c_str(), c.reason.c_str());
    JAGE_CHECK(!older || !c.offered);
}
