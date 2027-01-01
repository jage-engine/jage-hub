// hub.engine_client: the command lines per feature, the limits, exit 2 as a defect, the three readings and the cached handshake.
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <system_error>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include "engine_client.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/operations.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/test.hpp"
#include "jage/test/timing.hpp"
#include "standin.hpp"

namespace p = jage::platform;
namespace j = jage::core::json;
namespace h = jage::hub;

namespace {

using Words = std::vector<std::string>;

h::Handshake speaking(std::vector<std::string> features) {
    h::Handshake hs;
    hs.reading = h::Reading::Contract;
    hs.major = 1;
    hs.minor = 8;
    hs.version = "0.4.0";
    hs.commit = "4d3e21267c72212e0b4cd1caaa5cd051b4399a73";
    hs.features = std::move(features);
    return hs;
}

std::vector<std::string> every_feature() {
    std::vector<std::string> ids;
    for (const h::FeatureSpec& s : h::adapter_for(1)->features()) ids.push_back(s.id);
    return ids;
}

// `path` written relative to this process's working directory: a name the system would resolve there.
std::string relative_from_here(const std::string& path) {
    const auto parts = [](const std::string& text) {
        std::vector<std::string> out;
        const std::string n = p::normalize(text);
        std::size_t start = 0;
        while (start <= n.size()) {
            const std::size_t end = std::min(n.find('/', start), n.size());
            if (end > start) out.push_back(n.substr(start, end - start));
            start = end + 1;
        }
        return out;
    };
    const std::vector<std::string> from = parts(p::canonical_path(p::current_directory())), to = parts(p::canonical_path(path));
    std::size_t common = 0;
    while (common < from.size() && common < to.size() && from[common] == to[common]) ++common;
    // another drive has no relative form
    if (common == 0 && !from.empty() && from.front().ends_with(':')) return {};
    std::string rel;
    for (std::size_t i = common; i < from.size(); ++i) rel += "../";
    for (std::size_t i = common; i < to.size(); ++i) rel += to[i] + (i + 1 < to.size() ? "/" : "");
    return rel;
}

std::string newest_recording() {
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    return numbers.empty() ? std::string() : hubtest::recorded(numbers.back());
}

// A copy of the newest recording whose first run of `feature` hangs, exits with `code` or prints `text`.
bool rewritten(const std::string& folder, std::string_view feature, std::string_view text, int code, std::int64_t hang_ms = 0) {
    if (!hubtest::copy_recording(newest_recording(), folder) || !hubtest::rewrite_stdout(folder, feature, text, code)) return false;
    if (hang_ms == 0) return true;
    j::Value doc;
    const std::string file = p::join(folder, std::string(feature) + ".json");
    if (!hubtest::read_json(file, doc)) return false;
    doc.find("runs")->as_array().front().set("hang_ms", j::Value(hang_ms));
    return hubtest::write_json(file, doc);
}

}  // namespace

JAGE_TEST(engine_client, the_command_line_of_each_feature_is_the_one_of_contract_1) {
    const std::string program = p::join(p::current_directory(), "jage");
    h::EngineClient c(program, {}, {});
    c.use_handshake(speaking(every_feature()));
    h::Params q;
    q.folder = "/games/Glimmer";
    q.project = "/games/Glimmer";
    q.platform = "android";
    q.name = "Glimmer";
    q.template_id = "2d";
    q.feeds = {"/feeds/a", "/feeds/b"};
    std::string why;
    const auto line = [&](std::string_view f, const h::Params& params) { return c.line(f, params, why); };
    JAGE_CHECK(line("contract", q) == (Words{"contract", "--json"}));
    JAGE_CHECK(line("editor", q) == (Words{"editor", "/games/Glimmer"}));
    JAGE_CHECK(line("project.info", q) == (Words{"project", "info", "/games/Glimmer", "--json"}));
    JAGE_CHECK(line("export.available", q) == (Words{"export", "available", "--from", "/feeds/a", "--json"}));
    JAGE_CHECK(line("export.available", h::Params{}) == (Words{"export", "available", "--json"}));
    JAGE_CHECK(line("export.install.progress", q) == (Words{"export", "install", "android", "--from", "/feeds/a"}));
    JAGE_CHECK(line("export.verify", q) == (Words{"export", "verify", "android", "--json"}));
    JAGE_CHECK(line("export.remove", q) == (Words{"export", "remove", "android", "--json"}));
    JAGE_CHECK(line("templates", q) == (Words{"project", "templates", "--json"}));
    JAGE_CHECK(line("new", q) == (Words{"new", "Glimmer", "--folder", "/games/Glimmer", "--template", "2d"}));
    // the check takes the name after --, so a name that begins with -- is checked, not read as an option
    h::Params dashed = q;
    dashed.name = "--help";
    JAGE_CHECK(line("new.check", dashed) == (Words{"new", "--folder", "/games/Glimmer", "--template", "2d", "--check", "--", "--help"}));
    h::Params doctor;
    doctor.platforms = {"android", "ios"};
    doctor.project = "/games/Glimmer";
    doctor.offline = true;
    JAGE_CHECK(line("doctor", doctor) == (Words{"doctor", "--platform", "android", "--platform", "ios", "--project", "/games/Glimmer", "--offline", "--json"}));
    doctor.finding = "android.sdk";
    JAGE_CHECK(line("doctor", doctor) == (Words{"doctor", "--fix", "android.sdk", "--platform", "android", "--platform", "ios", "--project", "/games/Glimmer", "--json"}));
    JAGE_CHECK(line("package.list", q) == (Words{"package", "list", "--project", "/games/Glimmer", "--json"}));
    h::Params add = q;
    add.folder = "/packages/kit";
    // the engine takes the package folder relative to the project, with forward slashes, and a word without a slash as a package name
    JAGE_CHECK(line("package.add", add) == (Words{"package", "add", "../../packages/kit", "--project", "/games/Glimmer"}));
    add.folder = "/games/Glimmer/Packages/kit/";
    JAGE_CHECK(line("package.add", add) == (Words{"package", "add", "./Packages/kit", "--project", "/games/Glimmer"}));
    add.folder = "/games/Glimmer/kit";
    JAGE_CHECK(line("package.add", add) == (Words{"package", "add", "./kit", "--project", "/games/Glimmer"}));
    add.folder = "/games/Glimmer/-kit";
    JAGE_CHECK(line("package.add", add) == (Words{"package", "add", "./-kit", "--project", "/games/Glimmer"}));
#if defined(_WIN32)
    // another drive or another share has no relative form: the engine names the folder in its refusal
    add.project = "C:/games/Glimmer";
    add.folder = "D:/kit";
    JAGE_CHECK(line("package.add", add) == (Words{"package", "add", "D:/kit", "--project", "C:/games/Glimmer"}));
    add.project = "//build/games/Glimmer";
    add.folder = "//store/games/kit";
    JAGE_CHECK(line("package.add", add) == (Words{"package", "add", "//store/games/kit", "--project", "//build/games/Glimmer"}));
    add.folder = "//build/packs/kit";
    JAGE_CHECK(line("package.add", add) == (Words{"package", "add", "//build/packs/kit", "--project", "//build/games/Glimmer"}));
#endif
    // without a folder the package comes by its name from the feeds, a version after @; key files follow the feeds
    h::Params named = q;
    named.folder.clear();
    named.name = "tone";
    named.key_files = {"/keys/acme.key"};
    JAGE_CHECK(line("package.add", named) == (Words{"package", "add", "tone", "--from", "/feeds/a", "--from", "/feeds/b", "--key-file", "/keys/acme.key", "--project", "/games/Glimmer"}));
    named.version = "1.0.0";
    JAGE_CHECK(line("package.add", named) == (Words{"package", "add", "tone@1.0.0", "--from", "/feeds/a", "--from", "/feeds/b", "--key-file", "/keys/acme.key", "--project", "/games/Glimmer"}));
    JAGE_CHECK(line("package.cache", h::Params{}) == (Words{"package", "cache", "list", "--json"}));
    JAGE_CHECK(line("package.cache", named) == (Words{"package", "cache", "remove", "tone@1.0.0", "--json"}));
    named.name = "-tone";
    JAGE_CHECK(line("package.add", named).empty() && line("package.cache", named).empty());
    JAGE_CHECK(line("package.remove", q) == (Words{"package", "remove", "Glimmer", "--project", "/games/Glimmer", "--json"}));
    h::Params update = q;
    update.names = {"kit", "tone"};
    update.to = "1.2.0";
    // update and restore take one feed, as their usage writes
    JAGE_CHECK(line("package.update", update) == (Words{"package", "update", "kit", "tone", "--to", "1.2.0", "--project", "/games/Glimmer", "--from", "/feeds/a"}));
    h::Params resolve = q;
    resolve.key_files = {"/keys/acme.key"};
    JAGE_CHECK(line("package.resolve", resolve) ==
               (Words{"package", "resolve", "--project", "/games/Glimmer", "--from", "/feeds/a", "--from", "/feeds/b", "--key-file", "/keys/acme.key"}));
    h::Params restore = q;
    restore.offline = true;
    JAGE_CHECK(line("package.restore", restore) == (Words{"package", "restore", "--project", "/games/Glimmer", "--from", "/feeds/a", "--offline"}));
    JAGE_CHECK(line("package.outdated", q) == (Words{"package", "outdated", "--from", "/feeds/a", "--from", "/feeds/b", "--project", "/games/Glimmer", "--json"}));
    h::Params search = q;
    search.text = "audio";
    JAGE_CHECK(line("package.search", search) == (Words{"package", "search", "audio", "--from", "/feeds/a", "--from", "/feeds/b", "--project", "/games/Glimmer", "--json"}));
    h::Params info = q;
    info.name = "kit";
    info.version = "1.4.0";
    info.feeds.clear();
    JAGE_CHECK(line("package.info.name", info) == (Words{"package", "info", "kit@1.4.0", "--project", "/games/Glimmer", "--json"}));
    JAGE_CHECK(line("manual", q) == (Words{"manual", "list", "--json"}));
    // an operation's line gets --progress from platform::Operations, and its group from the feature
    p::OperationDesc desc;
    JAGE_CHECK(c.operation("package.resolve", q, "Resolve", desc, why) && desc.group == "package" && desc.program == program);
    JAGE_CHECK(c.operation("export.install.progress", q, "Install", desc, why) && desc.group == "engine");
    JAGE_CHECK(desc.program_class == p::ProgramClass::Engine);
    JAGE_CHECK(!c.operation("templates", q, "Templates", desc, why));
    // every feature of the adapter has its line
    for (const h::FeatureSpec& s : h::adapter_for(1)->features()) {
        h::Params all = q;
        all.created_from = "game";
        all.started_at_ms = 1;
        JAGE_CHECK(!line(s.id, all).empty());
    }
    // a positional that begins with - would be an option to the engine: no line, and the query is the adapter's refusal
    h::Params dash = q;
    dash.text = "-audio";
    JAGE_CHECK(line("package.search", dash).empty() && why == "a package search text cannot begin with -: -audio");
    const h::Answer refused = c.query("package.search", dash);
    JAGE_CHECK(refused.failure == h::Failure::Refused && refused.sentence == why && c.ran().empty());
    dash.name = "-kit";
    JAGE_CHECK(line("package.remove", dash).empty() && why == "a package name cannot begin with -: -kit");
    JAGE_CHECK(line("package.info.name", dash).empty() && line("new", dash).empty());
    dash.names = {"kit", "-tone"};
    JAGE_CHECK(line("package.update", dash).empty() && why == "a package name cannot begin with -: -tone");
    // a feature the engine does not list has no line, and the reason is the gate's, with the first engine version and contract number
    c.use_handshake(speaking({"contract", "editor"}));
    JAGE_CHECK(line("templates", q).empty() && why == h::needs_engine("templates"));
    JAGE_CHECK(why == "needs engine " + std::string(h::first_version("templates")) + " or newer (contract " + std::string(h::first_versions().front().contract) + ")");
    // a program that is no absolute path is never looked up in PATH
    h::EngineClient relative("jage", {}, {});
    relative.use_handshake(speaking(every_feature()));
    JAGE_CHECK(!relative.operation("package.resolve", q, "Resolve", desc, why) && why == "cannot start jage");
    JAGE_CHECK(relative.open_editor("/games/Glimmer", {}, -1, why) == 0 && why == "cannot start jage");
    JAGE_CHECK(relative.query("templates", {}).sentence == "cannot start jage");
    JAGE_CHECK(relative.handshake().reading == h::Reading::DoesNotStart && relative.known().why == "cannot start jage");
}

JAGE_TEST(engine_client, a_query_has_its_limit_and_an_engine_that_does_not_answer_is_ended) {
    const jage::test::TempDir tmp("hub-client-limit");
    const std::string folder = tmp.child("recording");
    JAGE_CHECK(rewritten(folder, "templates", "{}", 0, 120'000));
    JAGE_CHECK(hubtest::set_run_member(folder, "templates", 0, "linger_ms", j::Value(std::int64_t{120'000})));
    // a first start slower than the query limit, as on a loaded machine
    JAGE_CHECK(hubtest::set_run_member(folder, "contract", 0, "hang_ms", j::Value(std::int64_t{1500})));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::Limits limits;
    limits.query_ms = 1000;
    // the handshake under the default limit, so a loaded machine's slow start is no timeout of the 1 s query
    h::EngineClient warm(standin.program, h::Limits{}, standin.run);
    JAGE_CHECK(warm.handshake().reading == h::Reading::Contract);
    h::EngineClient client(standin.program, limits, standin.run);
    client.use_handshake(warm.known());
    const std::int64_t started = p::monotonic_ns();
    const h::Answer a = client.query("templates", {});
    const std::int64_t took_ms = (p::monotonic_ns() - started) / 1'000'000;
    JAGE_CHECK(a.failure == h::Failure::Broken && a.sentence.ends_with("gave no answer to templates within 1 s"));
    // the child is ended at the limit, not waited for: its recorded answer would come after 120 s
    JAGE_CHECK(jage::test::hang_guard("a query past its limit", static_cast<double>(took_ms), 60'000.0, "ms"));
    // with everything it started: the process it left behind is gone too
    std::string left;
    std::uint32_t left_pid = 0;
    JAGE_CHECK(p::read_text(standin.linger, left) && std::from_chars(left.data(), left.data() + left.size(), left_pid).ec == std::errc());
    const jage::test::HangDeadline gone(30.0);
    while (left_pid != 0 && p::process_alive(left_pid) && gone.open()) p::sleep_ns(20'000'000);
    JAGE_CHECK(left_pid != 0 && !p::process_alive(left_pid));
    // the first run has the same limit: an engine that does not answer does not start on this system
    const std::string hung = tmp.child("hung");
    JAGE_CHECK(rewritten(hung, "contract", "{}", 0, 120'000));
    hubtest::Standin slow;
    JAGE_CHECK(hubtest::make_standin(tmp.child("slow-root"), hung, tmp.path(), slow));
    h::EngineClient slow_client(slow.program, limits, slow.run);
    JAGE_CHECK(slow_client.handshake().reading == h::Reading::DoesNotStart && slow_client.known().why == "jage contract gave no answer within 1 s");
}

JAGE_TEST(engine_client, a_stopped_handshake_ends_its_child_at_once_and_is_never_recorded) {
    const jage::test::TempDir tmp("hub-client-handshake-stop");
    const std::string folder = tmp.child("recording"), state = tmp.child("state");
    JAGE_CHECK(hubtest::copy_recording(newest_recording(), folder));
    JAGE_CHECK(hubtest::set_run_member(folder, "contract", 0, "hang_ms", j::Value(std::int64_t{120'000})));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    std::atomic<bool> stop{false};
    std::thread stopper([&stop] {
        p::sleep_ns(300'000'000);
        stop.store(true);
    });
    h::EngineClient client(standin.program, h::Limits{}, standin.run);
    const std::int64_t started = p::monotonic_ns();
    const h::Handshake& hs = client.handshake_cached(state, "4d3e21267c72212e0b4cd1caaa5cd051b4399a73", std::string(64, 'a'), &stop);
    const std::int64_t took_ms = (p::monotonic_ns() - started) / 1'000'000;
    stopper.join();
    JAGE_CHECK(hs.reading == h::Reading::DoesNotStart && hs.why == "jage contract was cancelled");
    // ended by the stop, not by the limit of 30 s or the recorded answer after 120 s
    JAGE_CHECK(jage::test::hang_guard("a stopped handshake", static_cast<double>(took_ms), 20'000.0, "ms"));
    h::Handshake none;
    JAGE_CHECK(!h::read_cached_handshake(state, "4d3e21267c72212e0b4cd1caaa5cd051b4399a73", std::string(64, 'a'), none));
}

JAGE_TEST(engine_client, a_query_ends_when_its_child_ends_while_a_process_it_started_holds_its_pipe) {
    const jage::test::TempDir tmp("hub-client-drain");
    const std::string folder = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(newest_recording(), folder));
    // the process it leaves is out of the child's tree, so ending the tree does not close the pipe
    JAGE_CHECK(hubtest::set_run_member(folder, "templates", 0, "linger_ms", j::Value(std::int64_t{40'000})));
    JAGE_CHECK(hubtest::set_run_member(folder, "templates", 0, "linger_apart", j::Value(true)));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::Limits limits;
    limits.query_ms = 30'000;
    h::EngineClient client(standin.program, limits, standin.run);
    JAGE_CHECK(client.handshake().reading == h::Reading::Contract);
    const std::int64_t started = p::monotonic_ns();
    const h::Answer a = client.query("templates", {});
    const std::int64_t took_ms = (p::monotonic_ns() - started) / 1'000'000;
    // the answer is read and the exit code taken within the drain after the child ended, never at the limit
    JAGE_CHECK(a.ok());
    if (!a.ok()) std::printf("    %s\n", a.sentence.c_str());
    JAGE_CHECK(jage::test::hang_guard("a query whose child ended", static_cast<double>(took_ms), 20'000.0, "ms"));
}

JAGE_TEST(engine_client, a_doctor_fix_has_the_fix_limit_and_other_queries_the_query_limit) {
    const jage::test::TempDir tmp("hub-client-fix");
    const std::string folder = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(newest_recording(), folder));
    j::Value doctor;
    JAGE_CHECK(hubtest::read_json(p::join(folder, "doctor.json"), doctor));
    const j::Array& runs = doctor.find("runs")->as_array();
    std::size_t fix = runs.size(), plain = runs.size();
    for (std::size_t i = 0; i < runs.size(); ++i) {
        if (hubtest::params_of(runs[i], tmp.path()).finding.empty()) plain = plain == runs.size() ? i : plain;
        else fix = i;
    }
    JAGE_CHECK(fix < runs.size() && plain < runs.size());
    if (fix == runs.size() || plain == runs.size()) return;
    const h::Params fix_params = hubtest::params_of(runs[fix], tmp.path()), plain_params = hubtest::params_of(runs[plain], tmp.path());
    for (const std::size_t i : {fix, plain}) JAGE_CHECK(hubtest::set_run_member(folder, "doctor", i, "hang_ms", j::Value(std::int64_t{3000})));
    JAGE_CHECK(hubtest::set_run_member(folder, "contract", 0, "hang_ms", j::Value(std::int64_t{1500})));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::Limits limits;
    limits.query_ms = 1000;
    limits.feed_ms = 1000;
    limits.fix_ms = 60'000;
    // doctor reads the feeds unless --offline: the feed limit, which Cancel or the quit ends sooner
    h::Params offline = plain_params;
    offline.offline = true;
    offline.finding.clear();
    h::Params online = offline;
    online.offline = false;
    JAGE_CHECK(h::query_limit(limits, "doctor", fix_params) == limits.fix_ms && h::query_limit(h::Limits{}, "doctor", online) == h::Limits{}.feed_ms &&
               h::query_limit(h::Limits{}, "doctor", offline) == h::Limits{}.query_ms);
    // the handshake under the default limit, so a loaded machine's slow start is no timeout of the 1 s query
    h::EngineClient warm(standin.program, h::Limits{}, standin.run);
    JAGE_CHECK(warm.handshake().reading == h::Reading::Contract);
    h::EngineClient client(standin.program, limits, standin.run);
    client.use_handshake(warm.known());
    JAGE_CHECK(client.query("doctor", fix_params).ok());
    JAGE_CHECK(client.query("doctor", plain_params).sentence.ends_with("gave no answer to doctor within 1 s"));
}

JAGE_TEST(engine_client, a_package_removal_has_the_fix_limit_a_feed_read_the_feed_limit_and_a_stopped_read_ends_as_cancelled) {
    const jage::test::TempDir tmp("hub-client-package-limits");
    const std::string folder = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(newest_recording(), folder));
    j::Value doc;
    JAGE_CHECK(hubtest::read_json(p::join(folder, "package.remove.json"), doc) && hubtest::read_json(p::join(folder, "package.search.json"), doc));
    for (const char* feature : {"package.remove", "package.list", "package.search"}) JAGE_CHECK(hubtest::set_run_member(folder, feature, 0, "hang_ms", j::Value(std::int64_t{3000})));
    j::Value runs;
    JAGE_CHECK(hubtest::read_json(p::join(folder, "package.remove.json"), runs));
    const h::Params remove = hubtest::params_of(runs.find("runs")->as_array().front(), tmp.path());
    JAGE_CHECK(hubtest::read_json(p::join(folder, "package.list.json"), runs));
    const h::Params list = hubtest::params_of(runs.find("runs")->as_array().front(), tmp.path());
    JAGE_CHECK(hubtest::read_json(p::join(folder, "package.search.json"), runs));
    const h::Params search = hubtest::params_of(runs.find("runs")->as_array().front(), tmp.path());
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::Limits limits;
    limits.query_ms = 1000;
    limits.fix_ms = 60'000;
    limits.feed_ms = 60'000;
    h::EngineClient warm(standin.program, h::Limits{}, standin.run);
    JAGE_CHECK(warm.handshake().reading == h::Reading::Contract);
    h::EngineClient client(standin.program, limits, standin.run);
    client.use_handshake(warm.handshake());
    JAGE_CHECK(client.query("package.remove", remove).ok());
    JAGE_CHECK(client.query("package.search", search).ok());
    JAGE_CHECK(client.query("package.list", list).sentence.ends_with("gave no answer to package.list within 1 s"));
    h::Params store;
    store.name = "tone";
    JAGE_CHECK(h::query_limit(limits, "package.cache", store) == limits.fix_ms && h::query_limit(limits, "package.cache", h::Params{}) == limits.query_ms);
    JAGE_CHECK(h::query_limit(limits, "package.info.name", store) == limits.feed_ms && h::query_limit(limits, "package.outdated", store) == limits.feed_ms);
    // a read a person cancels ends at once, as Cancelled, long before its limit
    JAGE_CHECK(hubtest::set_run_member(folder, "package.search", 0, "hang_ms", j::Value(std::int64_t{20'000})));
    std::atomic<bool> stop{false};
    std::thread canceller([&stop] {
        p::sleep_ns(300'000'000);
        stop = true;
    });
    const std::int64_t started = p::monotonic_ns();
    const h::Answer cancelled = client.query("package.search", search, &stop);
    canceller.join();
    JAGE_CHECK(cancelled.failure == h::Failure::Cancelled && cancelled.sentence == "package.search was cancelled");
    JAGE_CHECK(jage::test::hang_guard("a stopped feed read", static_cast<double>((p::monotonic_ns() - started) / 1'000'000), 15'000.0, "ms"));
}

JAGE_TEST(engine_client, what_the_engine_prints_is_bounded_and_cleaned_before_the_window_and_the_log) {
    const jage::test::TempDir tmp("hub-client-clean");
    const std::string folder = tmp.child("recording");
    // a refusal of 3000 characters with an escape sequence and a byte that is no UTF-8, its sentence on the last line
    const std::string refusal = "first line\nxxx\x1b[31m" + std::string(2990, 'x') + "\xff";
    JAGE_CHECK(rewritten(folder, "templates", refusal, 1));
    JAGE_CHECK(hubtest::set_run_member(folder, "templates", 0, "stderr", j::Value("packages: a warning\nplain words\x1b]0;\n")));
    j::Value answer;
    j::Value doc;
    j::ParseError error;
    JAGE_CHECK(hubtest::read_json(p::join(folder, "contract.json"), doc) && j::parse(doc.find("runs")->as_array().front().find("stdout")->as_string(), answer, error));
    answer.find("engine")->set("version", j::Value("0.1.0\nhub: forged line"));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", j::write(answer), 0));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    const hubtest::LogCapture log;
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    JAGE_CHECK(hs.reading == h::Reading::Contract && hs.version == "0.1.0?hub:?forged?line");
    const h::Answer a = client.query("templates", {});
    // the last line, its control bytes replaced, cut to 2000 code points
    JAGE_CHECK(a.failure == h::Failure::Refused && a.sentence == "xxx\xEF\xBF\xBD[31m" + std::string(2000 - 8, 'x'));
    // stderr reaches the log line by line: a subsystem's line under that subsystem, any other under hub, nothing a line break could forge
    JAGE_CHECK(log.holds("packages: a warning") && log.holds("hub: plain words"));
    for (const std::string& l : log.lines) JAGE_CHECK(l.find('\n') == std::string::npos && l.find('\x1b') == std::string::npos);
    // an engine that prints past the bound is ended and its answer is broken
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "templates", std::string(100'000, 'x'), 0));
    h::Limits small;
    small.output_bytes = 4096;
    h::EngineClient bounded(standin.program, small, standin.run);
    bounded.use_handshake(client.known());
    const h::Answer big = bounded.query("templates", {});
    JAGE_CHECK(big.failure == h::Failure::Broken && big.sentence.ends_with("printed more than 4096 bytes for templates"));
    // an engine that does not start keeps the last 2000 characters it wrote
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", std::string(1000, 'a') + std::string(2000, 'b'), 3));
    h::EngineClient broken(standin.program, {}, standin.run);
    JAGE_CHECK(broken.handshake().reading == h::Reading::DoesNotStart && broken.known().output == std::string(2000, 'b'));
}

JAGE_TEST(engine_client, exit_2_on_a_listed_feature_is_a_defect_named_with_the_engine_and_its_contract) {
    const jage::test::TempDir tmp("hub-client-defect");
    const std::string folder = tmp.child("recording");
    JAGE_CHECK(rewritten(folder, "templates", "usage: jage project templates [--json]\n", 2));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "export.install.progress", "usage: jage export install <platform>\n", 2));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    const std::string contract = "(contract " + std::to_string(hs.major) + "." + std::to_string(hs.minor) + ")";
    const hubtest::LogCapture log;
    const h::Answer a = client.query("templates", {});
    JAGE_CHECK(a.failure == h::Failure::Defect && a.sentence == "engine " + hs.version + " did not accept templates " + contract);
    // the log keeps the command line
    JAGE_CHECK(log.holds(a.sentence + ": " + standin.program + " project templates --json"));
    // an operation that exits 2 without a record is the same defect
    j::Value install;
    JAGE_CHECK(hubtest::read_json(p::join(folder, "export.install.progress.json"), install));
    p::Operations ops;
    std::string why;
    const std::uint64_t id = client.start(ops, "export.install.progress", hubtest::params_of(install.find("runs")->as_array().front(), tmp.path()), "Install", why);
    p::OperationState state;
    JAGE_CHECK(id != 0 && ops.wait(id, 60'000, state));
    const h::Answer op = client.finished("export.install.progress", state);
    JAGE_CHECK(op.failure == h::Failure::Defect && op.sentence == "engine " + hs.version + " did not accept export.install.progress " + contract);
    // and it logs the line the operation ran, not its title
    JAGE_CHECK(op.command_line.starts_with(standin.program + " export install ") && op.command_line.ends_with(" --progress") && log.holds(op.sentence + ": " + op.command_line));
    const h::Params install_params = hubtest::params_of(install.find("runs")->as_array().front(), tmp.path());
    const auto ended = [&](std::string_view out, int code) {
        p::OperationState s;
        std::string reason;
        if (!hubtest::rewrite_stdout(folder, "export.install.progress", out, code)) return h::Answer{};
        const std::uint64_t run = client.start(ops, "export.install.progress", install_params, "Install", reason);
        if (run == 0 || !ops.wait(run, 60'000, s)) return h::Answer{};
        return client.finished("export.install.progress", s);
    };
    // a last record without a member the Hub reads is broken
    const h::Answer short_record = ended("{\"ok\":true,\"result\":{\"platform\":\"linux\"},\"seconds\":0}\n", 0);
    JAGE_CHECK(short_record.failure == h::Failure::Broken && short_record.sentence.ends_with(": no member result.display_name"));
    // an operation that crashed is broken, as a query that crashed is; a refusal is the record's error
    JAGE_CHECK(ended("", 3).failure == h::Failure::Broken);
    const h::Answer no = ended("{\"ok\":false,\"error\":\"no room\",\"seconds\":0}\n", 1);
    JAGE_CHECK(no.failure == h::Failure::Refused && no.sentence == "no room");
    // one a person cancelled is cancelled
    JAGE_CHECK(hubtest::set_run_member(folder, "export.install.progress", 0, "hang_ms", j::Value(std::int64_t{120'000})));
    const std::uint64_t long_run = client.start(ops, "export.install.progress", install_params, "Install", why);
    p::OperationState cancelled;
    JAGE_CHECK(long_run != 0 && ops.cancel(long_run) && ops.wait(long_run, 60'000, cancelled));
    JAGE_CHECK(client.finished("export.install.progress", cancelled).failure == h::Failure::Cancelled);
    // an answer without a member the Hub reads is broken, not read
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "templates", "{\"templates\": [{\"id\": \"game\"}]}", 0));
    const h::Answer missing = client.query("templates", {});
    JAGE_CHECK(missing.failure == h::Failure::Broken && missing.sentence.ends_with("outside contract 1." + std::to_string(hs.minor) + ": no member templates[].title"));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "templates", "{\"templates\": [{\"id\": 7, \"title\": \"\"}]}", 0));
    JAGE_CHECK(client.query("templates", {}).sentence.ends_with(": templates[].id is integer, not string"));
    // a refusal's sentence is the last line of stdout that is not empty
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "templates", "the engine looked\nno templates folder\n\n", 1));
    const h::Answer refused = client.query("templates", {});
    JAGE_CHECK(refused.failure == h::Failure::Refused && refused.sentence == "no templates folder");
}

JAGE_TEST(engine_client, the_three_readings_of_the_first_run) {
    const jage::test::TempDir tmp("hub-client-readings");
    // exit 0 with the floor's members: the engine carries the contract
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("contract-root"), newest_recording(), tmp.path(), standin));
    h::EngineClient carries(standin.program, {}, standin.run);
    JAGE_CHECK(carries.handshake().reading == h::Reading::Contract && !carries.known().features.empty() && carries.known().output.empty());
    // a program named by a relative path is not started, even where that path names it from the working directory
    const std::string relative = relative_from_here(standin.program);
    if (relative.empty()) std::printf("    the temporary folder lies on another drive than the working directory: no relative name to try\n");
    if (!relative.empty()) {
        JAGE_CHECK(p::exists(relative) && !p::is_absolute(relative));
        const std::size_t before_calls = hubtest::calls(standin).size();
        h::EngineClient by_name(relative, {}, standin.run);
        JAGE_CHECK(by_name.handshake().reading == h::Reading::DoesNotStart && by_name.known().why == "cannot start " + relative);
        JAGE_CHECK(hubtest::calls(standin).size() == before_calls);
    }
    // exit 2, then jage version exits 0: built before JAGE Hub
    hubtest::Standin before;
    JAGE_CHECK(hubtest::make_standin(tmp.child("before-root"), hubtest::recorded("before"), tmp.path(), before));
    h::EngineClient old(before.program, {}, before.run);
    JAGE_CHECK(old.handshake().reading == h::Reading::BeforeHub && old.ran().size() == 2 && old.ran()[1].ends_with(" version"));
    // anything else: exit 0 without the floor's members, another exit code
    for (const auto& [text, code, why] : {std::tuple<const char*, int, const char*>{"{\"contract\": {\"major\": 1}}", 0, "jage contract answered without the members every engine with the contract prints"},
                                          std::tuple<const char*, int, const char*>{"not json", 0, "jage contract answered without the members every engine with the contract prints"},
                                          std::tuple<const char*, int, const char*>{"", 3, "jage contract exits 3"}}) {
        const std::string folder = tmp.child("broken-" + std::to_string(code) + "-" + std::to_string(std::string_view(text).size()));
        JAGE_CHECK(rewritten(folder, "contract", text, code));
        hubtest::Standin broken;
        JAGE_CHECK(hubtest::make_standin(folder + "-root", folder, tmp.path(), broken));
        h::EngineClient c(broken.program, {}, broken.run);
        JAGE_CHECK(c.handshake().reading == h::Reading::DoesNotStart && c.known().why == why);
    }
}

JAGE_TEST(engine_client, the_handshake_is_cached_by_commit_and_manifest_hash_until_it_is_forgotten) {
    const jage::test::TempDir tmp("hub-client-cache");
    const std::string home = tmp.child("home"), state = tmp.child("state");
    const std::string commit = "4d3e21267c72212e0b4cd1caaa5cd051b4399a73";
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(p::join(home, commit), newest_recording(), tmp.path(), standin));
    JAGE_CHECK(standin.program == h::EngineClient::program_of(home, commit));
    const std::string manifest = p::join(standin.engine, "jage-export.json");
    JAGE_CHECK(p::write_text(manifest, "{\"format\": \"jage-export\", \"commit\": \"" + commit + "\"}\n"));
    const std::string sha = h::EngineClient::manifest_sha256(home, commit);
    JAGE_CHECK(sha.size() == 64);
    h::EngineClient first(standin.program, {}, standin.run);
    const h::Handshake hs = first.handshake_cached(state, commit, sha);
    JAGE_CHECK(hs.reading == h::Reading::Contract && hubtest::calls(standin).size() == 1 && p::exists(h::engines_path(state)));
    JAGE_CHECK(p::is_owner_only(h::engines_path(state)));
    // a second client of the same engine reads the record and starts nothing
    h::EngineClient second(standin.program, {}, standin.run);
    const h::Handshake& again = second.handshake_cached(state, commit, sha);
    JAGE_CHECK(again.reading == hs.reading && again.major == hs.major && again.minor == hs.minor && again.version == hs.version && again.features == hs.features);
    JAGE_CHECK(hubtest::calls(standin).size() == 1 && second.ran().empty());
    // a reinstall changes the manifest: the record no longer holds
    JAGE_CHECK(p::write_text(manifest, "{\"format\": \"jage-export\", \"commit\": \"" + commit + "\", \"files\": []}\n"));
    const std::string sha2 = h::EngineClient::manifest_sha256(home, commit);
    JAGE_CHECK(sha2 != sha);
    h::EngineClient third(standin.program, {}, standin.run);
    (void)third.handshake_cached(state, commit, sha2);
    JAGE_CHECK(hubtest::calls(standin).size() == 2);
    // Verify forgets it
    JAGE_CHECK(h::forget_cached_handshake(state, commit));
    h::Handshake none;
    JAGE_CHECK(!h::read_cached_handshake(state, commit, sha2, none));
    h::EngineClient fourth(standin.program, {}, standin.run);
    (void)fourth.handshake_cached(state, commit, sha2);
    JAGE_CHECK(hubtest::calls(standin).size() == 3);
    // an engine that does not start is asked again at the next start, never recorded
    const std::string gone = "0000000000000000000000000000000000000000";
    h::EngineClient missing(h::EngineClient::program_of(home, gone), {}, standin.run);
    JAGE_CHECK(missing.handshake_cached(state, gone, sha).reading == h::Reading::DoesNotStart);
    JAGE_CHECK(!h::read_cached_handshake(state, gone, sha, none));
    // a file a newer JAGE Hub wrote reads as empty and is never written
    j::Value doc;
    JAGE_CHECK(hubtest::read_json(h::engines_path(state), doc));
    doc.set("version", j::Value(std::int64_t{2}));
    const std::string newer = j::write(doc);
    JAGE_CHECK(p::write_text(h::engines_path(state), newer));
    JAGE_CHECK(!h::read_cached_handshake(state, commit, sha2, none));
    JAGE_CHECK(!h::write_cached_handshake(state, commit, sha2, hs) && !h::forget_cached_handshake(state, commit));
    std::string after;
    JAGE_CHECK(p::read_text(h::engines_path(state), after) && after == newer);
}

JAGE_TEST(engine_client, queries_run_in_the_empty_run_folder_so_a_bare_name_never_names_a_folder_there) {
    const jage::test::TempDir tmp("hub-client-cwd");
    const std::string state = tmp.child("state");
    JAGE_CHECK(p::create_directories(p::join(p::join(state, "run"), "tone")) && p::write_text(p::join(p::join(state, "run"), "left.txt"), "x"));
    const std::string run = h::run_directory(state);
    std::vector<p::FileInfo> left;
    JAGE_CHECK(run == p::join(state, "run") && p::list_directory(run, left) && left.empty());
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), newest_recording(), tmp.path(), standin));
    h::EngineClient client(standin.program, {}, run);
    JAGE_CHECK(client.handshake().reading == h::Reading::Contract);
    JAGE_CHECK(p::normalize(p::canonical_path(hubtest::last_cwd(standin))) == p::normalize(p::canonical_path(run)));
    JAGE_CHECK(client.query("templates", {}).ok() && p::normalize(p::canonical_path(hubtest::last_cwd(standin))) == p::normalize(p::canonical_path(run)));
}
