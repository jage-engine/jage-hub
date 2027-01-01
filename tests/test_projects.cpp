// hub.projects: the project list and its file, and the engine of a project.
#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "engines.hpp"
#include "new_project.hpp"
#include "process_identity.hpp"
#include "project_file.hpp"
#include "projects.hpp"
#include "self_update.hpp"
#include "jage/build/export_package.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/test.hpp"
#include "standin.hpp"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace p = jage::platform;
namespace h = jage::hub;

namespace {

h::ProjectEntry entry(const std::string& folder, const std::string& name, const std::string& commit = {}) {
    h::ProjectEntry e;
    e.folder = folder;
    e.name = name;
    e.commit = commit;
    return e;
}

bool make_project(const std::string& folder) { return p::create_directories(folder) && p::write_text(p::join(folder, "project.json"), "{\"name\": \"x\"}\n"); }

// Two stand-in engines installed in a home of the test: A current, B beside it, each replaying `recording`.
struct Home {
    std::string state, home, work, scratch;
    hubtest::Standin a, b;
};

bool make_home(const jage::test::TempDir& tmp, const std::string& recording, Home& out) {
    out.state = tmp.child("state");
    out.home = tmp.child("home");
    out.work = tmp.child("w");
    out.scratch = tmp.child("scratch");
    return make_project(p::join(out.work, "Fixture")) && make_project(p::join(out.work, "Created")) &&
           hubtest::install_standin(out.home, "aaaaaaaaaaaa", recording, out.work, out.scratch, true, out.a) &&
           hubtest::install_standin(out.home, "bbbbbbbbbbbb", recording, out.work, out.scratch, false, out.b);
}

std::string latest() { return hubtest::recorded(hubtest::recorded_numbers().back()); }

bool asked_info(const hubtest::Standin& s, const std::string& folder) {
    for (const std::vector<std::string>& c : hubtest::calls(s))
        if (c.size() == 4 && c[0] == "project" && c[1] == "info" && c[2] == folder) return true;
    return false;
}

}  // namespace

JAGE_TEST(projects, only_the_commit_digits_of_an_engine_name_can_be_shortened) {
    const std::string base = "abcdef012345", suffix = "-m012345abcdef";
    const std::vector<h::InstalledEngineRef> variants{{base + suffix, "0.1.0-dev", "one", false}, {base + "-m123456abcdef", "0.1.0-dev", "two", false}};
    std::string why;
    JAGE_CHECK(h::commit_word(base) && h::commit_word(base + suffix));
    for (const char* bad : {"-m012345abcdef", "abcdef0-m012345abcde", "abcdef0-m012345abcdef0", "abcdef0-m012345abcdeg", "abcdef0-m012345abcdef-m012345abcdef"})
        JAGE_CHECK(!h::commit_word(bad));
    JAGE_CHECK(h::find_engine(variants, base) == nullptr);
    JAGE_CHECK(h::find_engine(variants, "abcdef0" + suffix) == &variants.front());
    JAGE_CHECK(h::find_engine_word(variants, "abcdef0" + suffix, why) == &variants.front());
    JAGE_CHECK(h::find_engine_word(variants, base + "-m012345abcde", why) == nullptr);
    const std::vector<h::InstalledEngineRef> plain{{base, "0.1.0-dev", "plain", true}};
    JAGE_CHECK(h::find_engine(plain, base + suffix) == nullptr);
    JAGE_CHECK(h::find_engine_word(plain, base + suffix, why) == nullptr);
}

JAGE_TEST(projects, an_engine_with_modules_is_named_in_words_and_the_plain_one_without_them) {
    const std::string base = "abcdef012345", modular = base + "-m012345abcdef";
    JAGE_CHECK(h::engine_text("0.1.0", base) == "0.1.0 (abcdef012345)" && h::engine_text("0.1.0", modular) == "0.1.0 with modules (abcdef012345)");
    JAGE_CHECK(h::engine_text("0.1.0", modular, "MMO 1.2.0") == "0.1.0 with MMO 1.2.0 (abcdef012345)");
    JAGE_CHECK(h::engine_text("0.1.0", modular, "MMO 1.2.0, Weather 2.0.0, Terrain 1.0.0") == "0.1.0 with MMO 1.2.0, Weather 2.0.0 and Terrain 1.0.0 (abcdef012345)");
    JAGE_CHECK(h::engine_text("", base) == base && h::engine_text("", modular) == base + " with modules" && h::engine_text("0.1.0", "") == "0.1.0");
    // names of an identity that is not this engine's, or none at all, are no names
    const jage::test::TempDir tmp("hub-module-names");
    const std::string file = p::join(tmp.path(), std::string(jage::build::kEngineIdentity));
    const auto names = [&](const std::string& commit, const std::string& modules) {
        JAGE_CHECK(p::create_directories(std::string(p::parent_path(file))) && p::write_text(file, "{\"commit\": \"" + commit + "\", \"modules\": " + modules + "}"));
        return h::module_names(tmp.path(), modular);
    };
    JAGE_CHECK(names(modular, R"([{"name": "MMO modules", "version": "1.2.0", "commit": "0123456789ab"}, {"name": "Weather", "version": "1.3.0-dev", "commit": "0123456789ab"}, {"version": "1.0.0"}, 7])") ==
               "MMO modules 1.2.0, Weather 1.3.0-dev 0123456");
    JAGE_CHECK(names(base, R"([{"name": "MMO"}])").empty() && names(modular, "{}").empty() && h::module_names(tmp.path(), base).empty());
}

JAGE_TEST(projects, a_feed_lists_an_engine_with_modules_apart_and_offers_it_only_to_one_with_the_same_modules) {
    namespace b = jage::build;
    const std::string system = "macos-arm64", plain = "abcdef012345", modular = plain + "-m012345abcdef";
    const auto lists = [&](const std::string& platform, const std::string& commit, bool core = true) {
        b::FeedEntry e;
        e.kind = std::string(b::kKindEngine);
        e.platform = platform;
        e.engine_commit = commit;
        return h::lists_engine(e, system, core);
    };
    JAGE_CHECK(lists(system, plain) && lists(system + "-core", plain) && lists(system + "-modules", modular) && lists(system + "-modules-core", modular));
    JAGE_CHECK(!lists(system, modular) && !lists(system + "-core", modular) && !lists(system + "-modules", plain) && !lists(system + "-modules-core", plain));
    JAGE_CHECK(!lists(system + "-core", plain, false) && !lists(system + "-modules-core", modular, false) && !lists("linux-x86_64-modules", modular));
    // three newer engines in one feed: each current engine is offered the one with its own modules by name, or none
    const std::vector<std::pair<const char*, std::vector<std::string>>> offered = {{"cccccccccccc-m111111111111", {"Terrain", "Weather"}}, {"dddddddddddd", {}}, {"eeeeeeeeeeee-m222222222222", {"Weather"}}};
    const jage::test::TempDir dir("hub-modules-update");
    const auto update_of = [&](const std::string& current, const std::string& modules) {
        b::InstalledEngine x;
        x.manifest.engine_commit = current;
        x.manifest.engine_version = "0.1.0-dev";
        x.folder = dir.child("engine");
        x.current = true;
        JAGE_CHECK(p::create_directories(p::join(x.folder, "share/jage")) &&
                   p::write_text(p::join(x.folder, b::kEngineIdentity), "{\"commit\": \"" + current + "\", \"modules\": " + modules + "}"));
        h::FeedRow row;
        row.name = "nightly";
        row.read = row.reachable = true;
        std::uint64_t sequence = 9;
        for (const auto& [commit, names] : offered) {
            h::Offer o;
            o.commit = commit;
            o.version = "0.1.0-dev";
            o.access = "public";
            o.sequence = sequence--;
            o.modules = names;
            row.offers.push_back(o);
        }
        h::Available a, read;
        a.feeds.push_back(row);
        h::settle_available(a, {x});
        std::size_t newer = 0;
        for (const h::Offer& o : a.feeds[0].offers) newer += o.newer ? 1 : 0;
        JAGE_CHECK(newer == (a.has_update ? 1u : 0u));
        // the window reads what the command printed
        JAGE_CHECK(h::available_from_json(h::available_json(a), read) && read.feeds[0].offers[0].modules == row.offers[0].modules && h::engine_name(read.feeds[0].offers[0]) == "0.1.0-dev with Terrain and Weather (cccccccccccc)");
        return a.has_update ? a.update.commit : std::string();
    };
    const std::string both = R"([{"name": "Weather", "version": "1.2.0"}, {"name": "Terrain", "version": "2.0.0"}])";
    JAGE_CHECK(update_of(plain, "[]") == "dddddddddddd" && update_of(modular, both) == "cccccccccccc-m111111111111");
    JAGE_CHECK(update_of(modular, R"([{"name": "Weather", "version": "9.0.0"}])") == "eeeeeeeeeeee-m222222222222" && update_of(modular, R"([{"name": "MMO"}])").empty() && update_of(modular, "[]").empty());
}

JAGE_TEST(projects, the_list_keeps_the_newest_first_and_at_most_200_entries) {
    const jage::test::TempDir tmp("hub-projects-order");
    for (int i = 0; i < 205; ++i) JAGE_CHECK(h::record_project(tmp.path(), entry(tmp.child("p" + std::to_string(i)), "P" + std::to_string(i))));
    std::vector<h::ProjectEntry> list = h::read_projects(tmp.path());
    JAGE_CHECK(list.size() == h::kMaxProjects && list.front().name == "P204" && list.back().name == "P5");
    JAGE_CHECK(h::find_project(list, tmp.child("p4")) == nullptr);
    // writing an entry again moves it first and keeps one row of it
    JAGE_CHECK(h::record_project(tmp.path(), entry(tmp.child("p100"), "P100 again")));
    list = h::read_projects(tmp.path());
    JAGE_CHECK(list.size() == h::kMaxProjects && list.front().name == "P100 again" && list[1].name == "P204");
    JAGE_CHECK(h::forget_project(tmp.path(), tmp.child("p100")) && !h::forget_project(tmp.path(), tmp.child("p100")));
    JAGE_CHECK(h::read_projects(tmp.path()).size() == h::kMaxProjects - 1);
}

JAGE_TEST(projects, two_spellings_of_one_folder_are_one_entry) {
    const jage::test::TempDir tmp("hub-projects-spelling");
    const std::string real = tmp.child("Games/Glimmer");
    JAGE_CHECK(p::create_directories(real) && p::create_directory_link(real, tmp.child("Link")));
    // Windows lets a standard user's process follow no junction a standard user made (error 448): there a link is no spelling of the folder
    std::vector<p::FileInfo> inside;
    const bool followed = p::list_directory(tmp.child("Link"), inside);
#if !defined(_WIN32)
    JAGE_CHECK(followed);
#endif
    if (!followed) std::printf("    skipped: the spellings through a link, which this session does not follow\n");
    JAGE_CHECK(h::record_project(tmp.path(), entry(real, "Glimmer")));
    JAGE_CHECK(!followed || h::record_project(tmp.path(), entry(tmp.child("Link"), "Glimmer by its link")));
    JAGE_CHECK(h::record_project(tmp.path(), entry(tmp.child("Games/./Glimmer/../Glimmer"), "Glimmer by dots")));
    const std::vector<h::ProjectEntry> list = h::read_projects(tmp.path());
    JAGE_CHECK(list.size() == 1 && list.front().folder == p::resolved_path(real) && list.front().name == "Glimmer by dots");
    if (!followed) return;
    JAGE_CHECK(h::find_project(list, tmp.child("Link")) != nullptr);
    // once the folder is gone, a spelling through a link to its parent still finds and forgets it
    JAGE_CHECK(p::create_directory_link(tmp.child("Games"), tmp.child("GamesLink")) && p::remove_directory(real));
    JAGE_CHECK(h::find_project(h::read_projects(tmp.path()), tmp.child("GamesLink/Glimmer")) != nullptr);
    JAGE_CHECK(h::forget_project(tmp.path(), tmp.child("GamesLink/Glimmer")) && h::read_projects(tmp.path()).empty());
}

JAGE_TEST(projects, a_broken_file_is_moved_aside_and_a_newer_one_is_never_written) {
    const jage::test::TempDir tmp("hub-projects-broken");
    const std::string file = h::projects_path(tmp.path());
    JAGE_CHECK(p::write_text(file, "{ not json"));
    {
        const hubtest::LogCapture log;
        JAGE_CHECK(h::read_projects(tmp.path()).empty() && log.holds("is no project list of JAGE Hub"));
    }
    JAGE_CHECK(h::record_project(tmp.path(), entry(tmp.child("a"), "A")));
    std::string bad;
    JAGE_CHECK(p::read_text(file + ".bad", bad) && bad == "{ not json" && h::read_projects(tmp.path()).size() == 1);
    // a newer Hub's file reads as no projects and stays byte for byte
    const std::string newer = "{\"format\": \"jage-hub-projects\", \"version\": 2, \"projects\": [{\"folder\": \"/x\"}]}";
    JAGE_CHECK(p::write_text(file, newer));
    JAGE_CHECK(h::read_projects(tmp.path()).empty() && !h::record_project(tmp.path(), entry(tmp.child("b"), "B")));
    std::string after;
    JAGE_CHECK(p::read_text(file, after) && after == newer);
}

JAGE_TEST(projects, two_writers_take_turns_and_a_lock_held_past_a_second_leaves_the_file_untouched) {
    const jage::test::TempDir tmp("hub-projects-lock");
    JAGE_CHECK(h::record_project(tmp.path(), entry(tmp.child("first"), "First")));
    const std::string lock_path = h::projects_path(tmp.path()) + ".lock";
    // a writer that holds the lock for 300 ms: the next writer tries again and writes after it
    {
        p::FileLock held;
        JAGE_CHECK(held.acquire(lock_path));
        std::thread release([&held] { p::sleep_ns(300'000'000); held.release(); });
        JAGE_CHECK(h::record_project(tmp.path(), entry(tmp.child("second"), "Second")));
        release.join();
    }
    JAGE_CHECK(h::read_projects(tmp.path()).size() == 2);
    // a lock held for 1.5 s: the writer gives up after a second with one warning, the list on disk untouched
    std::string before;
    JAGE_CHECK(p::read_text(h::projects_path(tmp.path()), before));
    p::FileLock held;
    JAGE_CHECK(held.acquire(lock_path));
    std::thread release([&held] { p::sleep_ns(1'500'000'000); held.release(); });
    {
        const hubtest::LogCapture log;
        JAGE_CHECK(!h::record_project(tmp.path(), entry(tmp.child("third"), "Third")));
        JAGE_CHECK(log.holds("another JAGE Hub process holds " + lock_path));
    }
    release.join();
    std::string after;
    JAGE_CHECK(p::read_text(h::projects_path(tmp.path()), after) && after == before);
}

JAGE_TEST(projects, project_info_is_asked_of_the_recorded_engine_then_the_current_one) {
    const jage::test::TempDir tmp("hub-projects-engine");
    Home x;
    if (!make_home(tmp, latest(), x)) { JAGE_CHECK(false); return; }
    const std::vector<h::InstalledEngineRef> engines = h::installed_engines(x.home);
    JAGE_CHECK(engines.size() == 2 && h::current_engine(engines) != nullptr && h::current_engine(engines)->commit == "aaaaaaaaaaaa");
    const std::string fixture = p::join(x.work, "Fixture");
    // no record: the current engine answers, with the name the engine gave
    h::ProjectEngine pe = h::project_engine(x.state, x.home, fixture, engines, nullptr);
    JAGE_CHECK(pe.ok && pe.name == "Fixture" && pe.asked == "aaaaaaaaaaaa" && pe.commit.empty() && asked_info(x.a, fixture) && !asked_info(x.b, fixture));
    // the engine the list records for the folder is asked first, and its record decides, since the file names no engine
    const h::ProjectEntry recorded = entry(fixture, "Fixture", "bbbbbbbbbbbb");
    pe = h::project_engine(x.state, x.home, fixture, engines, &recorded);
    JAGE_CHECK(pe.ok && pe.asked == "bbbbbbbbbbbb" && pe.commit == "bbbbbbbbbbbb" && !pe.from_file && asked_info(x.b, fixture));
    // a folder that is gone is no project
    pe = h::project_engine(x.state, x.home, tmp.child("w/Gone"), engines, nullptr);
    JAGE_CHECK(!pe.ok && pe.refusal == "there is no folder " + tmp.child("w/Gone"));
}

JAGE_TEST(projects, the_engine_member_of_the_project_file_decides_and_a_refused_folder_is_not_added) {
    const jage::test::TempDir tmp("hub-projects-file");
    const std::string copy = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(latest(), copy));
    Home x;
    if (!make_home(tmp, copy, x)) { JAGE_CHECK(false); return; }
    const std::string fixture = p::join(x.work, "Fixture"), file = p::join(fixture, "project.json");
    const h::ProjectEntry recorded = entry(fixture, "Fixture", "bbbbbbbbbbbb");
    // the file is read without an engine: a commit of 40 digits names the engine, and no other engine is asked about it
    JAGE_CHECK(p::write_text(file, "{\"name\": \"Glimmer\", \"engine\": {\"version\": \"0.2.0\", \"commit\": \"cccccccccccc" + std::string(28, 'd') + "\"}}\n"));
    const h::ProjectEngine alone = h::project_engine(x.state, x.home, fixture, {}, nullptr);
    JAGE_CHECK(alone.ok && alone.name == "Glimmer" && alone.from_file && alone.commit == "cccccccccccc" + std::string(28, 'd') && alone.version == "0.2.0" && alone.asked.empty());
    const h::ProjectEngine pe = h::project_engine(x.state, x.home, fixture, h::installed_engines(x.home), &recorded);
    JAGE_CHECK(pe.ok && pe.name == "Glimmer" && pe.from_file && pe.commit == alone.commit && pe.asked.empty() && !asked_info(x.a, fixture));
    // the engine of the file is not installed: open names it and starts nothing
    const h::OpenResult opened = h::open_project(x.state, x.home, fixture, {});
    JAGE_CHECK(!opened.ok && opened.engine_missing && opened.from_file && opened.commit == alone.commit && opened.version == "0.2.0");
    // a file of a newer format, its other members of forms unknown here, still names the engine to install
    JAGE_CHECK(p::write_text(file, "{\"format\": \"jage-project\", \"version\": 99, \"name\": {\"en\": \"Glimmer\"}, \"documents\": 7, \"engine\": {\"version\": \"0.9.0\", \"commit\": \"eeeeeeeeeeee\"}}\n"));
    const h::OpenResult newer = h::open_project(x.state, x.home, fixture, {});
    JAGE_CHECK(!newer.ok && newer.engine_missing && newer.from_file && newer.commit == "eeeeeeeeeeee" && newer.version == "0.9.0" && !asked_info(x.a, fixture));
    // the file names engine B: an open with A ("Open with") starts A's editor and the entry keeps the file's engine
    JAGE_CHECK(p::remove_file(file) && p::write_text(file, "{\"engine\": {\"version\": \"0.1.0-dev\", \"commit\": \"bbbbbbbbbbbb\"}}\n"));
    const std::size_t a_before = hubtest::calls(x.a).size();
    const h::OpenResult with_a = h::open_project(x.state, x.home, fixture, "aaaaaaaaaaaa");
    JAGE_CHECK(with_a.ok && with_a.commit == "aaaaaaaaaaaa" && hubtest::wait_for_calls(x.a, a_before + 3) && hubtest::calls(x.a).back().front() == "editor");
    JAGE_CHECK(!h::read_projects(x.state).empty() && h::read_projects(x.state).front().commit == "bbbbbbbbbbbb");
    JAGE_CHECK(h::forget_project(x.state, fixture));
    // the engine refuses the folder: it is not added, with the engine's sentence
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "project.info", "{work}/Fixture is no JAGE project: its project.json does not parse\n", 1));
    const h::OpenResult added = h::add_project(x.state, x.home, fixture, {}, false);
    JAGE_CHECK(!added.ok && added.refusal == fixture + " is no JAGE project: its project.json does not parse" && h::read_projects(x.state).empty());
}

// tests/contract/engine_pin_cases.json is the engine's case file, copied: both sides read, refuse and match alike.
JAGE_TEST(projects, the_engine_member_follows_the_cases_the_engine_tests_itself_with) {
    namespace j = jage::core::json;
    const jage::test::TempDir tmp("hub-projects-member");
    const std::string folder = tmp.child("Game"), file = p::join(folder, "project.json");
    std::string text;
    j::Value cases;
    j::ParseError error;
    JAGE_CHECK(p::create_directories(folder) && p::read_text(p::join(p::parent_path(HUB_RECORDED), "engine_pin_cases.json"), text) && j::parse(text, cases, error));
    JAGE_CHECK(cases.type() == j::Type::Array && cases.as_array().size() == 30);
    for (const j::Value& c : cases.as_array()) {
        const std::string name = c.find("case")->as_string(), reads = c.find("reads")->as_string();
        // a write over a newer format's file is refused, so each case has a file of its own
        (void)p::remove_file(file);
        JAGE_CHECK(p::write_text(file, "\xEF\xBB\xBF" + j::write(*c.find("project"))));
        const h::ProjectFile f = h::read_project_file(folder);
        bool good = f.name == "Game" && f.names_engine() == (reads == "pinned") && f.refusal.empty() == (reads != "refused");
        if (const j::Value* m = c.find("member")) good = good && f.refusal.find("member '" + m->as_string() + "'") != std::string::npos;
        if (const j::Value* i = c.find("install")) {
            const j::Value* commit = i->find("commit");
            good = good && (commit != nullptr ? f.commit == commit->as_string() : f.commit.empty() && f.version == i->find("version")->as_string());
        }
        if (const j::Value* engines = c.find("engines"))
            for (const j::Value& e : engines->as_array()) {
                const h::PinAnswer a = h::pin_answer(f, e.find("version")->as_string(), e.find("commit")->as_string(), static_cast<std::uint64_t>(e.find("revision")->as_int()));
                good = good && e.find("answer")->as_string() == (a == h::PinAnswer::Named ? "named" : a == h::PinAnswer::Compatible ? "compatible" : "another");
            }
        if (!good) std::printf("    %s: %s %s %s\n", name.c_str(), f.version.c_str(), f.commit.c_str(), f.refusal.c_str());
        JAGE_CHECK(good);
    }
}

JAGE_TEST(projects, a_member_that_breaks_a_rule_or_names_several_engines_leaves_the_choice_to_the_person) {
    const jage::test::TempDir tmp("hub-projects-choice");
    Home x;
    if (!make_home(tmp, latest(), x)) { JAGE_CHECK(false); return; }
    const std::string fixture = p::join(x.work, "Fixture"), file = p::join(fixture, "project.json");
    // refused with the member named, in the list all the same, and an installed engine a person picks opens it
    JAGE_CHECK(p::write_text(file, "{\"engine\": {\"version\": \"0.1.0-dev\"}}\n"));
    const h::OpenResult added = h::add_project(x.state, x.home, fixture, {}, false);
    JAGE_CHECK(added.ok && added.commit.empty() && added.version.empty());
    h::OpenResult r = h::open_project(x.state, x.home, fixture, {});
    JAGE_CHECK(!r.ok && !r.engine_missing && r.refusal.find("member 'engine.commit' is missing") != std::string::npos && r.refusal.find("--engine <commit>") != std::string::npos);
    r = h::open_project(x.state, x.home, fixture, "bbbbbbbbbbbb");
    JAGE_CHECK(r.ok && r.commit == "bbbbbbbbbbbb");
    std::string text;
    JAGE_CHECK(p::read_text(file, text) && text == "{\"engine\": {\"version\": \"0.1.0-dev\"}}\n");
    // two installed engines of one short commit: none is picked, both are named
    std::vector<h::InstalledEngineRef> engines = h::installed_engines(x.home);
    engines[0].commit = "7a8b9c0d1e2f";
    engines[1].commit = "7a8b9c0aaaaa";
    JAGE_CHECK(p::write_text(file, "{\"engine\": {\"version\": \"0.1.0-dev\", \"commit\": \"7a8b9c0\"}}\n"));
    const h::ProjectEngine pe = h::project_engine(x.state, x.home, fixture, engines, nullptr);
    JAGE_CHECK(pe.ok && pe.pin_refusal.find("7a8b9c0d1e2f") != std::string::npos && pe.pin_refusal.find("7a8b9c0aaaaa") != std::string::npos);
    // the named engine is missing and the range holds an installed one that is not older: that one may open it
    JAGE_CHECK(p::write_text(file, "{\"engine\": {\"version\": \"0.1.0-dev\", \"commit\": \"cccccccccccc\", \"compatible\": {\"from\": \"0.1.0-dev\", \"below\": \"0.2.0\"}}}\n"));
    r = h::open_project(x.state, x.home, fixture, {});
    JAGE_CHECK(!r.ok && r.engine_missing && r.commit == "cccccccccccc" && r.compatible == "aaaaaaaaaaaa");
}

JAGE_TEST(projects, without_an_engine_that_answers_project_info_the_folder_name_and_the_record_decide) {
    const jage::test::TempDir tmp("hub-projects-before");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch");
    const std::string folder = p::join(work, "Old Game");
    JAGE_CHECK(make_project(folder) && p::create_directories(p::join(work, "Plain")));
    // no engine installed at all
    h::ProjectEngine pe = h::project_engine(state, home, folder, {}, nullptr);
    JAGE_CHECK(pe.ok && pe.name == "x" && pe.asked.empty());
    // an engine built before the contract answers no project.info; the record names its engine
    hubtest::Standin before;
    if (!hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, scratch, true, before)) { JAGE_CHECK(false); return; }
    const h::ProjectEntry recorded = entry(folder, "Old Game", "dddddddddddd");
    pe = h::project_engine(state, home, folder, h::installed_engines(home), &recorded);
    JAGE_CHECK(pe.ok && pe.name == "x" && pe.asked.empty() && pe.commit == "dddddddddddd");
    // a folder without a file named project.json is no project, its content never read
    pe = h::project_engine(state, home, p::join(work, "Plain"), h::installed_engines(home), nullptr);
    JAGE_CHECK(!pe.ok && pe.refusal == p::join(work, "Plain") + " holds no project.json: it is no JAGE project");
    // added with the name its file gives; opened, its engine's editor starts on it through the floor
    const h::OpenResult added = h::add_project(state, home, folder, "dddddddddddd", true);
    JAGE_CHECK(added.ok && added.name == "x" && added.commit == "dddddddddddd");
    const std::vector<h::ProjectEntry> list = h::read_projects(state);
    JAGE_CHECK(list.size() == 1 && list.front().opened > 0);
    const std::size_t started = hubtest::calls(before).size();
    const h::OpenResult opened = h::open_project(state, home, folder, {});
    JAGE_CHECK(opened.ok && opened.pid != 0 && opened.commit == "dddddddddddd");
    JAGE_CHECK(hubtest::wait_for_calls(before, started + 1));
    const std::vector<std::vector<std::string>> c = hubtest::calls(before);
    JAGE_CHECK(!c.empty() && c.back() == std::vector<std::string>({"editor", p::resolved_path(folder)}));
}

JAGE_TEST(projects, a_broken_engine_is_named_with_its_path_and_never_refuses_for_the_engine_chosen) {
    const jage::test::TempDir tmp("hub-projects-broken-engine");
    const std::string copy = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(latest(), copy));
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "project.info", "this is no json\n", 0));
    // A, the current engine, answers project.info with no JSON; B is healthy
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch");
    const std::string fixture = p::join(work, "Fixture");
    hubtest::Standin a, b, d;
    JAGE_CHECK(make_project(fixture));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", latest(), work, scratch, false, b) ||
        !hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, scratch, false, d)) {
        JAGE_CHECK(false);
        return;
    }
    const std::string a_named = "engine 0.1.0-dev (aaaaaaaaaaaa) at " + h::EngineClient::program_of(home, "aaaaaaaaaaaa");
    {
        // the add goes on to B and names A with its path in hub.log
        const hubtest::LogCapture log;
        const h::OpenResult added = h::add_project(state, home, fixture, {}, false);
        JAGE_CHECK(added.ok && added.name == "Fixture" && asked_info(b, fixture) && h::read_projects(state).size() == 1);
        JAGE_CHECK(log.holds(a_named + " gave no usable answer to project.info for " + fixture));
    }
    // Open with B asks B and starts B's editor
    const std::size_t b_before = hubtest::calls(b).size();
    const h::OpenResult with_b = h::open_project(state, home, fixture, "bbbbbbbbbbbb");
    JAGE_CHECK(with_b.ok && with_b.commit == "bbbbbbbbbbbb" && hubtest::wait_for_calls(b, b_before + 2) && hubtest::calls(b).back().front() == "editor");
    // Open with A: the error is A's, named with its path, and nothing starts
    const h::OpenResult with_a = h::open_project(state, home, fixture, "aaaaaaaaaaaa");
    JAGE_CHECK(!with_a.ok && with_a.refusal.starts_with(a_named + " gave no usable answer to project.info"));
    // A refuses the folder (a project file of a newer engine): Open with B is B's answer, not A's refusal
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "project.info", "{work}/Fixture needs a newer engine\n", 1));
    const std::size_t b_again = hubtest::calls(b).size();
    JAGE_CHECK(h::open_project(state, home, fixture, "bbbbbbb").ok && hubtest::wait_for_calls(b, b_again + 2));
    JAGE_CHECK(h::forget_project(state, fixture));
    // with no entry, Open with D, an engine before the contract: A's refusal is not D's, B names the project, D's editor starts
    const h::OpenResult with_d = h::open_project(state, home, fixture, "dddddddddddd");
    const std::size_t d_calls = hubtest::calls(d).size();
    const bool d_editor = (d_calls > 0 && hubtest::calls(d).back().front() == "editor") || (hubtest::wait_for_calls(d, d_calls + 1) && hubtest::calls(d).back().front() == "editor");
    JAGE_CHECK(with_d.ok && with_d.commit == "dddddddddddd" && d_editor);
    JAGE_CHECK(h::forget_project(state, fixture));
    const h::OpenResult plain = h::add_project(state, home, fixture, {}, false);
    JAGE_CHECK(!plain.ok && plain.refusal == fixture + " needs a newer engine");
}

JAGE_TEST(projects, text_from_a_project_or_an_editor_is_cleaned_and_a_commit_is_7_to_40_hex_digits) {
    const jage::test::TempDir tmp("hub-projects-clean");
    const std::string copy = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(latest(), copy));
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "project.info", "{\"project\": \"{work}/Fixture\", \"name\": \"A\\u001b[31mRED\\u0007\\nsecond\\u202eline\", \"engine\": null}\n", 0));
    Home x;
    if (!make_home(tmp, copy, x)) { JAGE_CHECK(false); return; }
    const std::string fixture = p::join(x.work, "Fixture");
    // a word of --engine that is no commit is refused on one line
    h::OpenResult added = h::add_project(x.state, x.home, fixture, "../../evil\nforged line", false);
    JAGE_CHECK(!added.ok && added.refusal.starts_with("--engine names no engine commit") && added.refusal.find('\n') == std::string::npos);
    added = h::add_project(x.state, x.home, fixture, {}, false);
    const std::vector<h::ProjectEntry> list = h::read_projects(x.state);
    JAGE_CHECK(added.ok && list.size() == 1 && list.front().name == "A\xEF\xBF\xBD[31mRED\xEF\xBF\xBD second\xEF\xBF\xBDline");
    // a list written by hand: a relative folder is dropped, a name and a commit are cleaned on reading
    const std::string hand = "{\"format\": \"jage-hub-projects\", \"version\": 1, \"projects\": [{\"folder\": \"relative/x\", \"name\": \"R\"}, {\"folder\": \"" +
                             p::normalize(fixture) + "\", \"name\": \"B\\u001b]0;title\\u0007\", \"commit\": \"not a commit\"}]}";
    JAGE_CHECK(p::write_text(h::projects_path(x.state), hand));
    const std::vector<h::ProjectEntry> read = h::read_projects(x.state);
    JAGE_CHECK(read.size() == 1 && read.front().name == "B\xEF\xBF\xBD]0;title\xEF\xBF\xBD" && read.front().commit.empty());
}

JAGE_TEST(projects, a_template_list_is_read_cleaned_and_each_picture_must_lie_inside_its_engine) {
    namespace j = jage::core::json;
    const jage::test::TempDir tmp("hub-projects-templates");
    // a title with an escape sequence, a direction override and an invisible mark; an id that is no template id; an id twice
    const std::string answer = "{\"templates\": [{\"id\": \"game\", \"title\": \"3D\\u001b[2J\\u202egame\\u200b\", \"description\": \"line\\nbreak\", \"order\": 10,"
                               " \"tags\": [\"3D\"], \"platforms\": [\"android\"], \"thumbnail\": \"\", \"builtin\": false}, {\"id\": \"../up\", \"title\": \"x\"},"
                               " {\"id\": \"game\", \"title\": \"again\"}, {\"id\": \"empty\", \"title\": \"\", \"builtin\": true}]}";
    j::Value v;
    j::ParseError error;
    JAGE_CHECK(j::parse(answer, v, error));
    const std::vector<h::TemplateCard> cards = h::read_templates(v);
    JAGE_CHECK(cards.size() == 2 && cards[0].id == "game" && cards[1].id == "empty" && cards[1].title == "empty" && cards[1].builtin);
    JAGE_CHECK(cards[0].title == "3D\xEF\xBF\xBD[2J\xEF\xBF\xBDgame\xEF\xBF\xBD" && cards[0].description == "line break" && cards[0].platforms == std::vector<std::string>{"android"});
    JAGE_CHECK(!h::template_word("-x") && !h::template_word("A") && !h::template_word("") && h::template_word("top-down"));
    // an answer of 70 templates: the first 64 kept, the rest counted
    std::string many = "{\"templates\": [";
    for (int i = 0; i < 70; ++i) many += std::string(i == 0 ? "" : ", ") + "{\"id\": \"t" + std::to_string(i) + "\", \"title\": \"T\"}";
    JAGE_CHECK(j::parse(many + "]}", v, error));
    std::size_t more = 0;
    const std::vector<h::TemplateCard> kept = h::read_templates(v, h::kPageTemplates, &more);
    JAGE_CHECK(kept.size() == 64 && more == 6 && kept.back().id == "t63" && h::read_templates(v).size() == 70);
    // the picture: an absolute PNG inside the engine's folder once links are resolved, else a sentence and no file
    const std::string engine = tmp.child("home/aaaa/engine"), inside = p::join(engine, "share/jage/templates/game/template.png"), outside = tmp.child("elsewhere/x.png");
    JAGE_CHECK(p::create_directories(p::parent_path(inside)) && p::write_text(inside, "png") && p::create_directories(p::parent_path(outside)) && p::write_text(outside, "png"));
    std::string refusal;
    JAGE_CHECK(h::checked_thumbnail(inside, engine, refusal) == p::resolved_path(inside) && refusal.empty());
    JAGE_CHECK(h::checked_thumbnail(outside, engine, refusal).empty() && refusal.find("lies outside that engine's folder") != std::string::npos);
    JAGE_CHECK(h::checked_thumbnail(p::join(engine, "../../../elsewhere/x.png"), engine, refusal).empty() && refusal.find("lies outside") != std::string::npos);
    JAGE_CHECK(h::checked_thumbnail("share/x.png", engine, refusal).empty() && refusal.find("no PNG file by its absolute path") != std::string::npos);
    JAGE_CHECK(h::checked_thumbnail(p::join(engine, "x.jpg"), engine, refusal).empty() && refusal.find("no PNG file") != std::string::npos);
    JAGE_CHECK(h::checked_thumbnail(p::join(engine, "gone.png"), engine, refusal).empty() && refusal.find("is not there") != std::string::npos);
    // a link inside the engine's folder that leads out of it is outside
    const std::string link = p::join(engine, "share/jage/templates/game/link.png");
    if (p::create_symlink(outside, link)) JAGE_CHECK(h::checked_thumbnail(link, engine, refusal).empty() && refusal.find("lies outside") != std::string::npos);
#if !defined(_WIN32)
    // a FIFO would block the loader that opens it
    const std::string fifo = p::join(engine, "share/jage/templates/game/fifo.png");
    JAGE_CHECK(::mkfifo(fifo.c_str(), 0600) == 0 && h::checked_thumbnail(fifo, engine, refusal).empty() && refusal.ends_with(" is no file"));
#endif
}

JAGE_TEST(projects, a_location_is_one_full_path_and_every_other_form_is_refused_by_its_name) {
    using F = h::LocationForm;
    const p::PathForm posix = p::PathForm::Posix, windows = p::PathForm::Windows;
    // the forms on both systems' rules, on every system
    struct Case {
        const char* text;
        F on_posix, on_windows;
    };
    const Case cases[] = {{"", F::Empty, F::Empty},
                          {"/Users/a/Games", F::Full, F::RootRelative},
                          {"C:/Games", F::Relative, F::Full},
                          {"C:\\Games", F::Relative, F::Full},
                          {"c:Games", F::Relative, F::DriveRelative},
                          {"C:", F::Relative, F::DriveRelative},
                          {"\\Games", F::Relative, F::RootRelative},
                          {"//srv/share/x", F::Full, F::Full},
                          {"\\\\srv\\share\\x", F::Relative, F::Full},
                          {"~", F::Home, F::Home},
                          {"~/Games", F::Home, F::Home},
                          {"~\\Games", F::Relative, F::Home},
                          {"~bob/Games", F::Relative, F::Relative},
                          {"Games", F::Relative, F::Relative},
                          {"./Games", F::Relative, F::Relative}};
    for (const Case& c : cases) {
        const bool right = h::location_form(c.text, posix) == c.on_posix && h::location_form(c.text, windows) == c.on_windows;
        if (!right) std::printf("    %s\n", c.text);
        JAGE_CHECK(right);
    }
    // the refusal names the form and resolves nothing
    std::string out, refusal;
    JAGE_CHECK(!h::resolve_location("C:Games", "C:/Users/a", out, refusal, windows) && out.empty());
    JAGE_CHECK(refusal == "C:Games is relative to the current folder of drive C: choose the folder by its full path, such as C:/Games");
    JAGE_CHECK(!h::resolve_location("\\Games", "C:/Users/a", out, refusal, windows) && refusal == "\\Games names no drive: choose the folder by its full path with its drive, such as C:\\Games");
    JAGE_CHECK(!h::resolve_location("Games", "/Users/a", out, refusal, posix) && refusal == "Games is a relative path: choose the folder by its full path");
    JAGE_CHECK(!h::resolve_location("~/Games", "", out, refusal, posix) && refusal.starts_with("~/Games names the home folder, which this system does not name"));
    JAGE_CHECK(!h::resolve_location("", "/Users/a", out, refusal, posix) && out.empty() && refusal.empty());
    // on this system's rule: a full path and the home taken, normalised
    const jage::test::TempDir tmp("hub-projects-location");
    const std::string home = p::resolved_path(tmp.path());
    JAGE_CHECK(h::resolve_location("~/Meine Spiele \xC3\x9C/", home, out, refusal) && out == p::normalize(p::join(home, "Meine Spiele \xC3\x9C")) && refusal.empty());
    JAGE_CHECK(h::resolve_location("~", home, out, refusal) && out == p::normalize(home));
    JAGE_CHECK(h::resolve_location(home + "/a/../b", home, out, refusal) && out == p::normalize(home + "/b"));
    const bool on_windows = p::host_path_form() == windows;
    JAGE_CHECK(!h::resolve_location(on_windows ? "C:Games" : "Games", home, out, refusal) && out.empty() && !refusal.empty());
}

JAGE_TEST(projects, create_makes_a_project_through_its_engine_and_never_makes_or_removes_a_folder_itself) {
    const jage::test::TempDir tmp("hub-projects-create");
    // the location holds a space and a character outside ASCII, as the engine's recording does
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.path()) + "/w \xC3\xA4", scratch = tmp.child("scratch");
    const std::string location = work + "/Meine Spiele \xC3\x9C", pocket = location + "/Pocket";
    hubtest::Standin a, d;
    JAGE_CHECK(p::create_directories(work));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", latest(), work, scratch, true, a) ||
        !hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, scratch, false, d)) {
        JAGE_CHECK(false);
        return;
    }
    h::CreateRequest r;
    r.name = "Pocket";
    r.folder = pocket;
    r.template_id = "2d";
    r.open = true;
    r.started_at_ms = 1234;
    // a word that is no template id and a relative folder are refused before an engine runs
    h::CreateRequest bad = r;
    bad.template_id = "../game";
    JAGE_CHECK(!h::create_project(state, home, bad).ok && hubtest::calls(a).empty());
    bad = r;
    bad.folder = "Pocket";
    JAGE_CHECK(!h::create_project(state, home, bad).ok && hubtest::calls(a).empty());
    // a drive-relative folder on Windows is never resolved against the Hub's run folder
    bad.folder = p::host_path_form() == p::PathForm::Windows ? "C:Games/Pocket" : "Games/Pocket";
    const h::CreateResult drive = h::create_project(state, home, bad);
    JAGE_CHECK(!drive.ok && !drive.incomplete && drive.refusal.starts_with(bad.folder + " is ") && hubtest::calls(a).empty());
    // an engine before the contract has no jage new the Hub asks
    bad = r;
    bad.engine = "ddddddd";
    const h::CreateResult before = h::create_project(state, home, bad);
    JAGE_CHECK(!before.ok && before.refusal == "engine 0.1.0-dev (dddddddddddd) " + h::needs_engine("contract") && !p::exists(location));
    // the engine makes the project; the entry names it and the engine; the editor starts with the template and the click's time
    const h::CreateResult made = h::create_project(state, home, r);
    JAGE_CHECK(made.ok && made.name == "Pocket" && made.commit == "aaaaaaaaaaaa" && made.project == p::resolved_path(pocket) && made.pid != 0);
    JAGE_CHECK(p::exists(p::join(pocket, "project.json")));
    const std::vector<h::ProjectEntry> list = h::read_projects(state);
    JAGE_CHECK(list.size() == 1 && list.front().name == "Pocket" && list.front().commit == "aaaaaaaaaaaa" && list.front().opened > 0);
    JAGE_CHECK(hubtest::wait_for_calls(a, 3));
    const std::vector<std::vector<std::string>> calls = hubtest::calls(a);
    JAGE_CHECK(std::find(calls.begin(), calls.end(), std::vector<std::string>{"new", "Pocket", "--folder", pocket, "--template", "2d"}) != calls.end());
    JAGE_CHECK(!calls.empty() && calls.back() == (std::vector<std::string>{"editor", p::resolved_path(pocket), "--created-from", "2d", "--started-at", "1234"}));
    JAGE_CHECK(h::running_editors(state, "aaaaaaaaaaaa").size() <= 1);
    // the engine refuses a name: its sentence, no entry, and a file a person kept in that folder stays as it was
    const std::string refused = p::join(work, "Refused");
    JAGE_CHECK(p::create_directories(refused) && p::write_text(p::join(refused, "keep.txt"), "mine"));
    h::CreateRequest odd = r;
    odd.name = "2 fast";
    odd.folder = refused;
    odd.template_id = "game";
    odd.open = false;
    const h::CreateResult no = h::create_project(state, home, odd);
    std::string kept;
    JAGE_CHECK(!no.ok && !no.incomplete && no.refusal.starts_with("a project name is letters, digits and underscores") && h::read_projects(state).size() == 1);
    JAGE_CHECK(p::read_text(p::join(refused, "keep.txt"), kept) && kept == "mine");
}

JAGE_TEST(projects, a_create_that_ends_without_the_engines_answer_names_its_folder_and_removes_nothing) {
    const jage::test::TempDir tmp("hub-projects-incomplete");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.path()) + "/w \xC3\xA4", copy = tmp.child("recording");
    const std::string pocket = work + "/Meine Spiele \xC3\x9C/Pocket";
    JAGE_CHECK(p::create_directories(work) && hubtest::copy_recording(latest(), copy));
    // the engine writes its files and then ends with a code outside the contract, as a crash in the middle does
    jage::core::json::Value doc;
    JAGE_CHECK(hubtest::read_json(p::join(copy, "new.json"), doc) && doc.find("runs") != nullptr);
    std::size_t run = 0;
    if (doc.find("runs") != nullptr)
        for (std::size_t i = 0; i < doc.find("runs")->as_array().size(); ++i)
            if (doc.find("runs")->as_array()[i].find("files") != nullptr) run = i;
    JAGE_CHECK(hubtest::set_run_member(copy, "new", run, "exit", jage::core::json::Value(std::int64_t{3})));
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, tmp.child("scratch"), true, a)) { JAGE_CHECK(false); return; }
    h::CreateRequest r;
    r.name = "Pocket";
    r.folder = pocket;
    r.template_id = "2d";
    const h::CreateResult c = h::create_project(state, home, r);
    JAGE_CHECK(!c.ok && c.incomplete && c.folder == p::normalize(pocket) && c.refusal == "engine 0.1.0-dev ended new with exit code 3");
    JAGE_CHECK(h::incomplete_text(c.folder) == c.folder + " may hold an incomplete project: JAGE Hub removed nothing, look at the folder before you use it again");
    // what the engine wrote stays, and no entry names it
    JAGE_CHECK(p::exists(p::join(pocket, "project.json")) && h::read_projects(state).empty());
}

// Bug: the Hub took any living process with an ended editor's id for that editor.
JAGE_TEST(projects, an_editor_record_counts_only_while_its_id_names_the_process_that_was_started) {
    const jage::test::TempDir tmp("hub-projects-editor-ids");
    const std::string state = tmp.child("state"), file = p::join(state, "editors.json"), commit = "aaaaaaaaaaaa";
    const std::uint32_t me = p::current_process_id();
    const std::string head = R"({"format":"jage-hub-editors","version":1,"editors":[{"commit":"aaaaaaaaaaaa","project":"/old","pid":)";
    std::string text;
    JAGE_CHECK(p::create_directories(state) && !h::process_started(me).empty() && h::process_started(me) == h::process_started(me));
    JAGE_CHECK(!h::process_program(me).empty() && h::process_program(me).find('\\') == std::string::npos);
    JAGE_CHECK(h::process_started(0).empty() && h::process_program(0).empty());
    // another start time, and a record of an older Hub whose id a program outside the engine has: neither runs, and the next write drops it
    for (const char* rest : {R"(,"started":"1"}]})", "}]}"}) {
        JAGE_CHECK(p::write_text(file, head + std::to_string(me) + rest));
        JAGE_CHECK(h::running_editors(state).empty());
        JAGE_CHECK(h::record_editor(state, h::EditorRecord{"bbbbbbbbbbbb", "/new", me, {}}));
        JAGE_CHECK(p::read_text(file, text) && text.find("/old") == std::string::npos && text.find("\"started\"") != std::string::npos);
        JAGE_CHECK(h::running_editors(state).size() == 1 && h::running_editors(state, commit).empty());
    }
    // an older Hub's record of an editor that runs from the engine's folder still counts
    std::vector<std::uint8_t> program;
    const std::string bin = p::join(tmp.child("home"), commit + "/engine/bin"), editor = p::join(bin, "jage.exe");
    JAGE_CHECK(p::create_directories(bin) && p::read_file(NEW_HUB_STANDIN, program) && p::write_file(editor, program) && p::set_executable(editor));
    JAGE_CHECK(p::write_text(p::join(bin, "jage.cfg"), "silent"));
    const std::uint32_t pid = p::launch_detached(p::ProgramClass::Engine, editor, {});
    JAGE_CHECK(pid != 0 && p::write_text(file, head + std::to_string(pid) + "}]}") && h::running_editors(state, commit).size() == 1);
    h::end_process(pid);
}
