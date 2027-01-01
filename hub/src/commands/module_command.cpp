// jage-hub module, device and doctor: passed to an installed engine's jage engine module, jage engine devices and jage doctor.
#include <algorithm>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "commands/passthrough.hpp"
#include "engine_client.hpp"
#include "manual.hpp"
#include "platforms.hpp"
#include "projects.hpp"
#include "jage/core/command.hpp"
#include "jage/platform/file.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

constexpr std::string_view kModuleUsage =
    "(list [--project <dir>] | plan <platform> | licence <platform> [--archives <dir>] | install <platform> [--part <id>]... [--archives <dir>] "
    "[--accept-licence <id>=<sha256 prefix>]... | verify <platform> | remove <platform> [--part <id>]... | prune [--dry-run] | fix <platform> --finding <id> "
    "[--project <dir>] [--archives <dir>]) [--engine <commit>] [--json | --progress]";
constexpr std::string_view kDeviceUsage = "list [--platform <p>] [--project <dir>] [--device <serial|name>] [--engine <commit>] [--json]";
constexpr std::string_view kDoctorUsage = "[--platform <p>]... [--project <dir>] [--offline] [--engine <commit>] [--json]";

int usage(std::string_view command, std::string_view text, std::string_view why) {
    std::printf("%.*s\nusage: jage-hub %.*s %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(command.size()), command.data(), static_cast<int>(text.size()),
                text.data());
    return 2;
}

int refuse(std::string_view sentence) { return refuse_line(sentence); }

// The engine `--engine` names, else the current one, else the newest; the arguments without --engine and its commit.
struct Passed {
    InstalledEngineRef engine;
    std::vector<std::string> args;
    bool json = false;
};
int pass_args(std::span<const std::string_view> args, std::string_view command, std::string_view text, Passed& out, bool& ok) {
    ok = false;
    std::string commit;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--engine") {
            if (i + 1 >= args.size()) return usage(command, text, "--engine needs a commit");
            commit = std::string(args[++i]);
            continue;
        }
        if (args[i] == "--json") out.json = true;
        out.args.emplace_back(args[i]);
    }
    const std::vector<InstalledEngineRef> engines = installed_engines(engine_home());
    std::string refusal;
    const InstalledEngineRef* e = chosen_engine(engines, commit, refusal);
    if (e == nullptr) return refuse(refusal);
    out.engine = *e;
    ok = true;
    return 0;
}

// Runs `words` with the engine of `passed` after the gate of `feature`: a long run streams, a query has the limit of its feature.
int run_passed(const Passed& passed, std::string_view feature, const Params& limit_of, bool long_running, const std::vector<std::string>& words, std::string_view what) {
    const EngineClient client = engine_client(state_directory(), engine_home(), passed.engine);
    const std::string engine = "engine " + engine_text(passed.engine);
    if (const Gate g = client.gate(feature); !g.offered) return refuse(engine + " " + g.sentence);
    const bool devices = feature == "devices";
    if (const std::string gate = devices ? device_list_gate(client.known()) : std::string(); !gate.empty()) return refuse(engine + " " + gate);
    const std::string& program = client.program();
    if (long_running) return stream_engine(program, words, engine, what, passed.json);
    const Limits limits;
    const int limit = query_limit(limits, feature, limit_of);
    const QueryRun r = run_with_limit(program, words, limit, platform::current_directory(), limits, nullptr, devices);
    log_child_stderr(r.err, kPassedLine);
    if (!r.started) return refuse("cannot start " + program);
    if (r.overflow) return refuse(engine + " printed more than " + std::to_string(limits.output_bytes) + " bytes for " + std::string(what));
    if (r.timed_out) return refuse(engine + " gave no answer to " + std::string(what) + " within " + std::to_string(limit / 1000) + " s");
    if (passed.json && r.exit_code == 0 && r.signal == 0) return print_engine_value(r.out, engine, what);
    print_engine_lines(r.out);
    return passed_code(r.exit_code, r.signal, engine, what);
}

int cmd_module(std::span<const std::string_view> args) {
    if (args.empty()) return usage("module", kModuleUsage, "module needs list, plan, licence, install, verify, remove, prune or fix");
    const std::string_view sub = args[0];
    if (sub != "list" && sub != "plan" && sub != "licence" && sub != "install" && sub != "verify" && sub != "remove" && sub != "prune" && sub != "fix")
        return usage("module", kModuleUsage, "unknown module command " + clean_line(sub, 200));
    Passed passed;
    bool ok = false;
    if (const int code = pass_args(args, "module", kModuleUsage, passed, ok); !ok) return code;
    Params limit_of;
    limit_of.dry_run = std::find(passed.args.begin(), passed.args.end(), "--dry-run") != passed.args.end();
    std::vector<std::string> words = {"engine", "module"};
    words.insert(words.end(), passed.args.begin(), passed.args.end());
    // the Hub accepts no licence: an --accept-licence reaches the engine only as the person typed it
    return run_passed(passed, "module." + std::string(sub), limit_of, sub == "install" || sub == "fix", words, "module " + std::string(sub));
}

int cmd_device(std::span<const std::string_view> args) {
    if (args.empty() || args[0] != "list") return usage("device", kDeviceUsage, "device needs list");
    Passed passed;
    bool ok = false;
    if (const int code = pass_args(args.subspan(1), "device", kDeviceUsage, passed, ok); !ok) return code;
    std::vector<std::string> words = {"engine", "devices"};
    words.insert(words.end(), passed.args.begin(), passed.args.end());
    return run_passed(passed, "devices", Params{}, false, words, "engine devices");
}

int cmd_doctor(std::span<const std::string_view> args) {
    Passed passed;
    bool ok = false;
    if (const int code = pass_args(args, "doctor", kDoctorUsage, passed, ok); !ok) return code;
    // a fix installs for minutes: it runs as its own command that streams, never as a query with a limit
    if (std::any_of(passed.args.begin(), passed.args.end(), [](const std::string& a) { return a == "--fix" || a.starts_with("--fix="); }))
        return refuse("jage-hub doctor runs no fix: a module's finding with jage-hub module fix <platform> --finding <id>, a runtime's (exports.<platform>) "
                      "on the Platforms page or with jage export install <platform>");
    Params limit_of;
    limit_of.offline = std::find(passed.args.begin(), passed.args.end(), "--offline") != passed.args.end();
    std::vector<std::string> words = {"doctor"};
    words.insert(words.end(), passed.args.begin(), passed.args.end());
    return run_passed(passed, "doctor", limit_of, false, words, "doctor");
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("module", "hub", "an engine's platform modules: passed to that engine's jage engine module with the arguments unchanged", jage::hub::kModuleUsage,
             &jage::hub::cmd_module, Runs);
JAGE_COMMAND("device", "hub", "the devices an engine sees for a platform: passed to that engine's jage engine devices", jage::hub::kDeviceUsage, &jage::hub::cmd_device, None);
JAGE_COMMAND("doctor", "hub", "an engine's checks of this machine: passed to that engine's jage doctor", jage::hub::kDoctorUsage, &jage::hub::cmd_doctor, None);
