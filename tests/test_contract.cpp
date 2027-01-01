// hub.contract_recorded, hub.contract_older, hub.contract_newer: EngineClient against recorded engines.
#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "engine_client.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/operations.hpp"
#include "jage/test/test.hpp"
#include "standin.hpp"

namespace p = jage::platform;
namespace j = jage::core::json;
namespace h = jage::hub;

namespace {

std::string member(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

std::int64_t int_member(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Int ? m->as_int() : -1;
}

std::string last_line(std::string_view text) {
    std::string last;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string_view l = text.substr(start, end - start);
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.remove_suffix(1);
        if (!l.empty()) last = std::string(l);
        start = end + 1;
    }
    return last;
}

std::string joined(const std::vector<std::string>& words) {
    std::string s;
    for (const std::string& w : words) s += (s.empty() ? "" : " ") + w;
    return s;
}

// The use the Hub makes of one recorded run through EngineClient, and whether its answer is the recorded one.
bool replay(const h::EngineClient& client, const hubtest::Standin& standin, std::string_view feature, const j::Value& run) {
    const h::Params params = hubtest::params_of(run, standin.work);
    const h::ContractAdapter* adapter = h::adapter_for(client.known().major);
    const h::FeatureSpec* spec = adapter != nullptr ? adapter->find(feature) : nullptr;
    if (spec == nullptr) {
        std::printf("    %.*s: no feature of the Hub's adapter\n", static_cast<int>(feature.size()), feature.data());
        return false;
    }
    const std::int64_t code = int_member(run, "exit");
    const std::string out = hubtest::with_work(member(run, "stdout"), standin.work);
    std::vector<std::string> want;
    if (const j::Value* args = run.find("args"); args != nullptr && args->type() == j::Type::Array)
        for (const j::Value& w : args->as_array()) want.push_back(hubtest::with_work(w.as_string(), standin.work));
    h::Answer a;
    if (spec->kind == h::CallKind::Launch) {
        const std::size_t before = hubtest::calls(standin).size();
        std::string why;
        if (client.open_editor(params.folder, params.created_from, params.started_at_ms, why) == 0 || !hubtest::wait_for_calls(standin, before + 1)) {
            std::printf("    %.*s: the editor did not start: %s\n", static_cast<int>(feature.size()), feature.data(), why.c_str());
            return false;
        }
        const std::vector<std::string> got = hubtest::calls(standin)[before];
        if (got != want) std::printf("    %.*s: started `%s`, recorded `%s`\n", static_cast<int>(feature.size()), feature.data(), joined(got).c_str(), joined(want).c_str());
        return got == want;
    }
    std::string sentence;
    if (spec->kind == h::CallKind::Query) {
        a = client.query(feature, params);
        sentence = code == 1 ? last_line(out) : std::string();
    } else {
        p::Operations ops;
        std::string why;
        const std::uint64_t id = client.start(ops, feature, params, "replay", why);
        p::OperationState state;
        if (id == 0 || !ops.wait(id, 60'000, state)) {
            std::printf("    %.*s: the operation did not run: %s\n", static_cast<int>(feature.size()), feature.data(), why.c_str());
            return false;
        }
        a = client.finished(feature, state);
        j::Value record;
        j::ParseError error;
        if (code == 1 && j::parse(last_line(out), record, error)) sentence = member(record, "error");
    }
    const bool ok = code == 0 ? a.ok() : a.failure == h::Failure::Refused && a.sentence == sentence;
    if (!ok)
        std::printf("    %.*s: recorded exit %lld, the Hub read failure %d: %s (%s)\n", static_cast<int>(feature.size()), feature.data(), static_cast<long long>(code),
                    static_cast<int>(a.failure), a.sentence.c_str(), joined(want).c_str());
    return ok;
}

// The engine's answer to contract --json in a copied recording, read for rewriting.
bool contract_answer(const std::string& folder, j::Value& answer) {
    j::Value doc;
    j::ParseError error;
    return hubtest::read_json(p::join(folder, "contract.json"), doc) && j::parse(member(doc.find("runs")->as_array().front(), "stdout"), answer, error);
}

}  // namespace

JAGE_TEST(contract_recorded, every_use_of_every_feature_through_the_engine_client_for_each_recorded_contract_number) {
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    JAGE_CHECK(!numbers.empty());
    for (const std::string& number : numbers) {
        std::printf("    contract %s\n", number.c_str());
        const jage::test::TempDir tmp("hub-recorded");
        const std::string work = tmp.child("w");
        hubtest::Standin standin;
        JAGE_CHECK(p::create_directories(work) && hubtest::make_standin(tmp.child("engine-root"), hubtest::recorded(number), work, standin));
        j::Value recording;
        JAGE_CHECK(hubtest::read_json(p::join(hubtest::recorded(number), "recording.json"), recording));
        h::EngineClient client(standin.program, {}, standin.run);
        const h::Handshake& hs = client.handshake();
        JAGE_CHECK(hs.reading == h::Reading::Contract && h::standing(hs) == h::Standing::Speaks);
        JAGE_CHECK(std::to_string(hs.major) + "." + std::to_string(hs.minor) == number);
        JAGE_CHECK(hs.version == member(*recording.find("engine"), "version") && hs.commit == member(*recording.find("engine"), "commit"));
        const h::ContractAdapter* adapter = h::adapter_for(hs.major);
        JAGE_CHECK(adapter != nullptr);
        if (adapter == nullptr) continue;
        // every feature the Hub uses that this engine lists has its recording, and each recorded run reads as recorded
        for (const h::FeatureSpec& spec : adapter->features()) {
            if (!hs.lists(spec.id)) continue;
            j::Value doc;
            const bool has = hubtest::read_json(p::join(hubtest::recorded(number), spec.id + ".json"), doc);
            if (!has) std::printf("    no recording of %s for contract %s: run tools/record_contract.py\n", spec.id.c_str(), number.c_str());
            JAGE_CHECK(has);
            if (!has || spec.id == "contract") continue;
            JAGE_CHECK(h::gate(hs, spec.id).offered);
            for (const j::Value& run : doc.find("runs")->as_array()) JAGE_CHECK(replay(client, standin, spec.id, run));
        }
    }
}

JAGE_TEST(contract_recorded, the_first_engine_version_of_each_feature_is_the_one_the_recordings_name) {
    struct First {
        std::string id, version, number;
    };
    std::vector<First> want;
    for (const std::string& number : hubtest::recorded_numbers()) {
        j::Value recording;
        JAGE_CHECK(hubtest::read_json(p::join(hubtest::recorded(number), "recording.json"), recording));
        const std::string version = member(*recording.find("engine"), "version");
        for (const j::Value& f : recording.find("features")->as_array()) {
            if (!p::exists(p::join(hubtest::recorded(number), f.as_string() + ".json"))) continue;
            if (std::none_of(want.begin(), want.end(), [&](const First& w) { return w.id == f.as_string(); })) want.push_back({f.as_string(), version, number});
        }
    }
    std::size_t compiled = 0;
    for (const h::FirstVersion& f : h::first_versions()) {
        ++compiled;
        const bool same = std::any_of(want.begin(), want.end(), [&](const First& w) { return w.id == f.feature && w.version == f.version && w.number == f.contract; });
        if (!same) std::printf("    first_versions.inc: %.*s %.*s %.*s is not what the recordings say\n", static_cast<int>(f.feature.size()), f.feature.data(),
                               static_cast<int>(f.version.size()), f.version.data(), static_cast<int>(f.contract.size()), f.contract.data());
        JAGE_CHECK(same);
    }
    JAGE_CHECK(compiled == want.size());
}

JAGE_TEST(contract_older, the_engine_of_before_the_contract_reads_built_before_jage_hub_and_its_editor_opens) {
    const jage::test::TempDir tmp("hub-older-before");
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), hubtest::recorded("before"), tmp.path(), standin));
    j::Value version_doc;
    JAGE_CHECK(hubtest::read_json(p::join(hubtest::recorded("before"), "version.json"), version_doc));
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    // the first run's second reading: exit 2 on contract, then jage version exits 0 and its text is the row's
    JAGE_CHECK(hs.reading == h::Reading::BeforeHub && h::standing(hs) == h::Standing::BeforeHub);
    const std::string printed = member(version_doc.find("runs")->as_array().front(), "stdout");
    JAGE_CHECK(!hs.version_text.empty() && printed.starts_with(hs.version_text + "\n"));
    JAGE_CHECK(h::standing_text(hs) == "built before JAGE Hub");
    // the floor works: Open starts its editor, without the flags of later engines
    std::string why;
    JAGE_CHECK(client.open_editor(tmp.child("Game"), "game", 1, why) != 0 && hubtest::wait_for_calls(standin, 3));
    JAGE_CHECK(hubtest::calls(standin).back() == (std::vector<std::string>{"editor", tmp.child("Game")}));
    // everything else names the first engine version with the contract, and asks the engine nothing
    const std::string needs = h::needs_engine("contract");
    for (const char* feature : {"templates", "new", "export.available", "package.list", "doctor", "project.info"}) {
        const h::Gate g = client.gate(feature);
        JAGE_CHECK(!g.offered && g.sentence == needs);
    }
    const h::Answer a = client.query("templates", {});
    JAGE_CHECK(a.failure == h::Failure::Closed && a.sentence == needs && hubtest::calls(standin).size() == 3);
}

JAGE_TEST(contract_older, a_major_below_the_hubs_range_keeps_the_floor_and_names_the_contract_it_no_longer_speaks) {
    const jage::test::TempDir tmp("hub-older-major");
    const std::string folder = tmp.child("recording");
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    JAGE_CHECK(!numbers.empty() && hubtest::copy_recording(hubtest::recorded(numbers.back()), folder));
    j::Value answer;
    JAGE_CHECK(contract_answer(folder, answer));
    answer.find("contract")->set("major", j::Value(h::kContractMin - 1));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", j::write(answer), 0));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    const std::string sentence = "this JAGE Hub no longer speaks contract " + std::to_string(h::kContractMin - 1);
    JAGE_CHECK(hs.reading == h::Reading::Contract && h::standing(hs) == h::Standing::OlderMajor && h::standing_text(hs) == sentence);
    JAGE_CHECK(client.gate("editor").offered);
    for (const char* feature : {"templates", "editor.created-from", "project.info"}) JAGE_CHECK(!client.gate(feature).offered && client.gate(feature).sentence == sentence);
    std::string why;
    JAGE_CHECK(client.open_editor(tmp.child("Game"), "game", 1, why) != 0 && hubtest::wait_for_calls(standin, 2));
    JAGE_CHECK(hubtest::calls(standin).back() == (std::vector<std::string>{"editor", tmp.child("Game")}));
}

JAGE_TEST(contract_older, an_engine_with_the_contract_whose_features_are_missing_or_damaged_keeps_the_floor) {
    const jage::test::TempDir tmp("hub-older-floor");
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    JAGE_CHECK(!numbers.empty());
    if (numbers.empty()) return;
    // no features, a string in their place, a list of numbers
    for (int variant = 0; variant < 3; ++variant) {
        const std::string folder = tmp.child("recording-" + std::to_string(variant));
        JAGE_CHECK(hubtest::copy_recording(hubtest::recorded(numbers.back()), folder));
        j::Value answer;
        JAGE_CHECK(contract_answer(folder, answer));
        (void)answer.erase("features");
        if (variant == 1) answer.set("features", j::Value("editor"));
        if (variant == 2) answer.set("features", j::Value(j::Array{j::Value(std::int64_t{7})}));
        JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", j::write(answer), 0));
        hubtest::Standin standin;
        JAGE_CHECK(hubtest::make_standin(folder + "-root", folder, tmp.path(), standin));
        h::EngineClient client(standin.program, {}, standin.run);
        const h::Handshake& hs = client.handshake();
        JAGE_CHECK(h::standing(hs) == h::Standing::Speaks && hs.features.empty());
        // the floor needs no list: Open starts its editor
        std::string why;
        JAGE_CHECK(client.gate("editor").offered && client.open_editor(tmp.child("Game"), "game", 1, why) != 0 && hubtest::wait_for_calls(standin, 2));
        JAGE_CHECK(hubtest::calls(standin).back() == (std::vector<std::string>{"editor", tmp.child("Game")}));
        JAGE_CHECK(!client.gate("templates").offered);
    }
}

JAGE_TEST(contract_older, a_lower_minor_disables_the_controls_of_the_features_it_does_not_list_with_their_first_version) {
    const jage::test::TempDir tmp("hub-older-minor");
    const std::string folder = tmp.child("recording");
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    JAGE_CHECK(!numbers.empty() && hubtest::copy_recording(hubtest::recorded(numbers.back()), folder));
    j::Value answer;
    JAGE_CHECK(contract_answer(folder, answer));
    // half the features, the floor kept
    j::Array half;
    std::vector<std::string> left_out;
    std::size_t i = 0;
    for (const j::Value& f : answer.find("features")->as_array()) {
        if (f.as_string() == "editor" || f.as_string() == "contract" || i++ % 2 == 0) half.push_back(f);
        else left_out.push_back(f.as_string());
    }
    answer.set("features", j::Value(std::move(half)));
    answer.find("contract")->set("minor", j::Value(std::int64_t{1}));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", j::write(answer), 0));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    JAGE_CHECK(h::standing(hs) == h::Standing::Speaks && h::standing_text(hs).empty() && hs.minor == 1);
    const h::ContractAdapter* adapter = h::adapter_for(hs.major);
    std::size_t disabled = 0, offered = 0;
    for (const h::FeatureSpec& spec : adapter->features()) {
        const h::Gate g = client.gate(spec.id);
        const bool listed = hs.lists(spec.id);
        JAGE_CHECK(g.offered == listed);
        if (!listed) {
            ++disabled;
            JAGE_CHECK(g.sentence == h::needs_engine(spec.id));
        } else {
            ++offered;
        }
    }
    JAGE_CHECK(disabled > 0 && offered > 2);
    // a disabled control asks the engine nothing; a listed one works
    for (const std::string& f : left_out) {
        const h::FeatureSpec* spec = adapter->find(f);
        if (spec == nullptr || spec->kind != h::CallKind::Query) continue;
        const h::Answer a = client.query(f, {});
        JAGE_CHECK(a.failure == h::Failure::Closed);
    }
    JAGE_CHECK(hubtest::calls(standin).size() == 1);
    // an editor whose engine does not list the flags is started without them
    std::string why;
    JAGE_CHECK(client.open_editor(tmp.child("Game"), "game", 7, why) != 0 && hubtest::wait_for_calls(standin, 2));
    std::vector<std::string> want = {"editor", tmp.child("Game")};
    if (hs.lists("editor.created-from")) want.insert(want.end(), {"--created-from", "game"});
    if (hs.lists("editor.started-at")) want.insert(want.end(), {"--started-at", "7"});
    JAGE_CHECK(hubtest::calls(standin).back() == want);
}

JAGE_TEST(contract_older, a_lower_minor_without_a_member_a_later_minor_added_reads_and_a_retyped_one_does_not) {
    const jage::test::TempDir tmp("hub-older-added");
    const std::string folder = tmp.child("recording");
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    JAGE_CHECK(!numbers.empty() && hubtest::copy_recording(hubtest::recorded(numbers.back()), folder));
    const h::FeatureSpec* spec = h::adapter_for(h::kContractMax)->find("package.list");
    const h::Member* added = nullptr;
    for (const h::Member& m : spec->members)
        if (m.added) added = &m;
    // package.list gained packages[].linked_version with a minor after its first; the feature id stayed
    JAGE_CHECK(added != nullptr && added->path == "packages[].linked_version");
    if (added == nullptr) return;
    // the recorded run of a project with packages, made the copy's only run, so each start answers with it
    j::Value list;
    JAGE_CHECK(hubtest::read_json(p::join(folder, "package.list.json"), list));
    j::Value run, out;
    for (const j::Value& r : list.find("runs")->as_array()) {
        j::Value parsed;
        j::ParseError error;
        const j::Value* packages = j::parse(member(r, "stdout"), parsed, error) ? parsed.find("packages") : nullptr;
        if (run.is_null() && packages != nullptr && packages->type() == j::Type::Array && !packages->as_array().empty()) {
            run = r;
            out = std::move(parsed);
        }
    }
    JAGE_CHECK(!run.is_null());
    if (run.is_null()) return;
    list.set("runs", j::Value(j::Array{run}));
    JAGE_CHECK(hubtest::write_json(p::join(folder, "package.list.json"), list));
    j::Value answer;
    JAGE_CHECK(contract_answer(folder, answer));
    answer.find("contract")->set("minor", j::Value(std::int64_t{1}));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", j::write(answer), 0));
    for (j::Value& package : out.find("packages")->as_array()) (void)package.erase("linked_version");
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "package.list", j::write(out), 0));
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.child("w"), standin));
    h::EngineClient client(standin.program, {}, standin.run);
    JAGE_CHECK(client.handshake().minor == 1 && client.known().lists("package.list"));
    const h::Params params = hubtest::params_of(run, tmp.child("w"));
    const h::Answer a = client.query("package.list", params);
    JAGE_CHECK(a.ok());
    if (!a.ok()) std::printf("    %s\n", a.sentence.c_str());
    // where it is there, its type is checked
    out.find("packages")->as_array().front().set("linked_version", j::Value(std::int64_t{3}));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "package.list", j::write(out), 0));
    JAGE_CHECK(client.query("package.list", params).sentence.ends_with(": packages[].linked_version is integer, not string"));
}

JAGE_TEST(contract_older, an_engine_that_exits_2_on_contract_and_1_on_version_or_does_not_launch_does_not_start_on_this_system) {
    const jage::test::TempDir tmp("hub-older-broken");
    const std::string folder = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded("before"), folder));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "version", "jage: a damaged install\n", 1));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    JAGE_CHECK(hs.reading == h::Reading::DoesNotStart && h::standing_text(hs) == "does not start on this system");
    JAGE_CHECK(hs.why == "jage contract exits 2 and jage version exits 1" && hs.output.find("a damaged install") != std::string::npos && hs.output.size() <= 2000);
    // nothing is offered of an engine that does not start, the floor neither
    for (const char* feature : {"editor", "templates"}) JAGE_CHECK(!client.gate(feature).offered && client.gate(feature).sentence == "does not start on this system");
    std::string why;
    JAGE_CHECK(client.open_editor(tmp.child("Game"), {}, -1, why) == 0 && why == "does not start on this system");
    // a program that cannot be launched: a file that is no program
    const std::string not_a_program = tmp.child("bad/jage");
    JAGE_CHECK(p::create_directories(tmp.child("bad")) && p::write_text(not_a_program, "this is no program\n") && p::set_executable(not_a_program));
    h::EngineClient bad(not_a_program, {}, standin.run);
    JAGE_CHECK(bad.handshake().reading == h::Reading::DoesNotStart && !bad.known().why.empty());
    h::EngineClient gone(tmp.child("gone/jage"), {}, standin.run);
    JAGE_CHECK(gone.handshake().reading == h::Reading::DoesNotStart && gone.known().why == "cannot start " + tmp.child("gone/jage"));
}

JAGE_TEST(contract_newer, a_higher_minor_with_unknown_members_features_and_values_is_read_for_what_the_hub_knows) {
    const jage::test::TempDir tmp("hub-newer-minor");
    const std::string folder = tmp.child("recording");
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    JAGE_CHECK(!numbers.empty() && hubtest::copy_recording(hubtest::recorded(numbers.back()), folder));
    j::Value answer;
    JAGE_CHECK(contract_answer(folder, answer));
    answer.find("contract")->set("minor", j::Value(std::int64_t{99}));
    answer.find("features")->as_array().emplace_back("telepathy");
    answer.find("engine")->set("flavour", j::Value("vanilla"));
    answer.set("served_by", j::Value(j::Object{}));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", j::write(answer), 0));
    // export.available with an unknown member and an unknown value of the open set state
    j::Value available;
    JAGE_CHECK(hubtest::read_json(p::join(folder, "export.available.json"), available));
    j::Value& run = available.find("runs")->as_array().front();
    j::Value out;
    j::ParseError error;
    JAGE_CHECK(j::parse(member(run, "stdout"), out, error) && !out.find("platforms")->as_array().empty());
    j::Value& row = out.find("platforms")->as_array().front();
    row.set("state", j::Value("orbiting"));
    row.set("orbit", j::Value(std::int64_t{3}));
    out.set("weather", j::Value("fine"));
    run.set("stdout", j::Value(j::write(out)));
    JAGE_CHECK(hubtest::write_json(p::join(folder, "export.available.json"), available));
    hubtest::Standin standin;
    JAGE_CHECK(p::create_directories(tmp.child("w")) && hubtest::make_standin(tmp.child("engine-root"), folder, tmp.child("w"), standin));
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    JAGE_CHECK(h::standing(hs) == h::Standing::Speaks && hs.minor == 99 && hs.lists("telepathy"));
    // a feature the Hub does not know stays invisible: no control asks for it
    JAGE_CHECK(!client.gate("telepathy").offered);
    const h::Answer a = client.query("export.available", hubtest::params_of(run, tmp.child("w")));
    JAGE_CHECK(a.ok());
    if (!a.ok()) std::printf("    %s\n", a.sentence.c_str());
    if (a.ok()) JAGE_CHECK(member(a.value.find("platforms")->as_array().front(), "state") == "orbiting");
}

JAGE_TEST(contract_newer, a_major_above_the_hubs_range_needs_a_newer_hub_and_keeps_the_floor) {
    const jage::test::TempDir tmp("hub-newer-major");
    const std::string folder = tmp.child("recording");
    const std::vector<std::string> numbers = hubtest::recorded_numbers();
    JAGE_CHECK(!numbers.empty() && hubtest::copy_recording(hubtest::recorded(numbers.back()), folder));
    j::Value answer;
    JAGE_CHECK(contract_answer(folder, answer));
    answer.find("contract")->set("major", j::Value(h::kContractMax + 1));
    answer.find("contract")->set("minor", j::Value(std::int64_t{0}));
    JAGE_CHECK(hubtest::rewrite_stdout(folder, "contract", j::write(answer), 0));
    hubtest::Standin standin;
    JAGE_CHECK(hubtest::make_standin(tmp.child("engine-root"), folder, tmp.path(), standin));
    h::EngineClient client(standin.program, {}, standin.run);
    const h::Handshake& hs = client.handshake();
    JAGE_CHECK(h::standing(hs) == h::Standing::NewerMajor && h::standing_text(hs) == "needs a newer JAGE Hub");
    JAGE_CHECK(client.gate("editor").offered);
    for (const char* feature : {"templates", "editor.started-at", "project.info", "package.list"})
        JAGE_CHECK(!client.gate(feature).offered && client.gate(feature).sentence == "needs a newer JAGE Hub");
    // Open starts its editor with the floor's line only, and nothing else is asked of it
    std::string why;
    JAGE_CHECK(client.open_editor(tmp.child("Game"), "game", 1, why) != 0 && hubtest::wait_for_calls(standin, 2));
    JAGE_CHECK(hubtest::calls(standin).back() == (std::vector<std::string>{"editor", tmp.child("Game")}));
    JAGE_CHECK(client.query("project.info", {}).failure == h::Failure::Closed && hubtest::calls(standin).size() == 2);
}
