#include <algorithm>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "commands/passthrough.hpp"
#include "manual.hpp"
#include "packages.hpp"
#include "jage/core/command.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kUsage =
    "(list | add <name or folder> | remove <name> | update [<name>...] | resolve | restore | outdated | search [<text>] | info <name> | cache list | "
    "cache remove <name>[@<version>]) [--project <folder>] [the options of jage package] [--json | --progress]";

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub package %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

int refuse(std::string_view sentence) { return refuse_line(sentence); }

// The feature id of a subcommand; empty for one the Hub does not pass on. info of a folder or an archive is package.info.
std::string feature_of(std::string_view sub, std::string_view first) {
    for (const std::string_view s : {"list", "add", "remove", "update", "resolve", "restore", "outdated", "search", "cache"})
        if (sub == s) return "package." + std::string(s);
    if (sub == "info") return first.find_first_of("/\\") != std::string_view::npos || first.ends_with(".jagepackage") || first == "." || first == ".." ? "package.info" : "package.info.name";
    return {};
}

// add, update, resolve and restore change the project and may download: they run without a limit, as operations do.
bool long_running(std::string_view sub) { return sub == "add" || sub == "update" || sub == "resolve" || sub == "restore"; }

int cmd_package(std::span<const std::string_view> args) {
    if (args.empty()) return usage("package needs list, add, remove, update, resolve, restore, outdated, search, info or cache");
    const std::string_view sub = args[0];
    std::string_view first;
    for (std::size_t i = 1; i < args.size() && first.empty(); ++i)
        if (!args[i].starts_with('-')) first = args[i];
        else if (args[i] == "--project" || args[i] == "--from" || args[i] == "--key-file" || args[i] == "--to" || args[i] == "--prefix") ++i;
    const std::string feature = feature_of(sub, first);
    if (feature.empty()) return usage("unknown package command " + clean_line(sub, 200));
    if (sub == "cache" && (args.size() < 2 || (args[1] != "list" && args[1] != "remove"))) return usage("cache takes list, or remove <name>[@<version>]");
    std::string project;
    bool json = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--json") json = true;
        if (args[i] == "--project") {
            if (i + 1 >= args.size()) return usage("--project needs a folder");
            project = std::string(args[++i]);
        }
    }
    // the engine reads the project from --project, else from its working folder, which is this one
    project = project.empty() ? platform::current_directory() : project;
    if (!platform::is_absolute(project)) project = platform::join(platform::current_directory(), project);
    project = platform::normalize(project);
    const std::string state = state_directory(), home = engine_home();
    PackageEngine pe;
    // search, info and cache read no project: outside one the current engine answers
    if ((sub == "search" || sub == "info" || sub == "cache") && !platform::exists(platform::join(project, "project.json"))) {
        const std::vector<InstalledEngineRef> engines = installed_engines(home);
        std::string refusal;
        const InstalledEngineRef* e = chosen_engine(engines, {}, refusal);
        if (e == nullptr) return refuse(refusal);
        pe.engine = *e;
        pe.client = std::make_shared<EngineClient>(engine_client(state, home, *e));
    } else {
        pe = package_engine(state, home, project);
        if (!pe.ok) return refuse(pe.refusal);
    }
    const std::string engine = "engine " + engine_text(pe.engine);
    // info of a folder or an archive is passed on as written: the window never reads one, so the adapter has no line of its own for it
    const std::string closed = feature == "package.info" ? (pe.client->known().lists(feature) ? std::string() : needs_engine(feature)) : package_gate(*pe.client, feature);
    if (!closed.empty()) return refuse(engine + " " + closed);
    std::vector<std::string> words = {"package"};
    for (const std::string_view a : args) words.emplace_back(a);
    const std::string& program = pe.client->program();
    if (long_running(sub)) return stream_engine(program, words, engine, "package " + std::string(sub), json);
    // a removal writes and a feed read waits on the feeds: each has its own limit, as in the window
    Params limit_of;
    if (sub == "cache" && args[1] == "remove") limit_of.name = "a";
    const Limits limits;
    const int limit = query_limit(limits, feature == "package.info" ? std::string_view("package.info.name") : std::string_view(feature), limit_of);
    const QueryRun r = run_with_limit(program, words, limit, platform::current_directory(), limits);
    log_child_stderr(r.err, kPassedLine);
    if (!r.started) return refuse("cannot start " + program);
    if (r.overflow) return refuse(engine + " printed more than " + std::to_string(limits.output_bytes) + " bytes for package " + std::string(sub));
    if (r.timed_out) return refuse(engine + " gave no answer to package " + std::string(sub) + " within " + std::to_string(limit / 1000) + " s");
    if (json && r.exit_code == 0 && r.signal == 0) return print_engine_value(r.out, engine, "package " + std::string(sub));
    print_engine_lines(r.out);
    return passed_code(r.exit_code, r.signal, engine, "package " + std::string(sub));
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("package", "hub", "the packages of a project: passed to the project's engine's jage package with the arguments unchanged", jage::hub::kUsage,
             &jage::hub::cmd_package, None);
