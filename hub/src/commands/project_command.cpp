#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "commands/records.hpp"
#include "engines.hpp"
#include "new_project.hpp"
#include "projects.hpp"
#include "jage/core/command.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kUsage =
    "list [--json] | add <folder> [--engine <commit>] [--opened] [--json] | forget <folder> [--json] | open <folder> [--engine <commit>] [--json | --progress] | "
    "new <name> --folder <dir> --template <id> [--engine <commit>] [--open] [--json]";

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub project %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

int refuse(std::string_view sentence) {
    const std::string shown = clean_line(sentence, 4000);
    std::printf("%s\n", shown.c_str());
    return 1;
}

void print_json(j::Value v) { std::printf("%s", j::write(v).c_str()); }

std::string absolute(std::string_view folder) {
    if (platform::is_absolute(folder)) return platform::normalize(folder);
    return platform::normalize(platform::join(platform::current_directory(), folder));
}

struct Words {
    std::string folder, engine;
    bool json = false, opened = false;
};

// `lenient`: an option this Hub does not know is ignored with a log line (the Hub's side of the contract, project add); else a usage error.
int parse(std::span<const std::string_view> args, bool wants_folder, bool takes_engine, bool takes_opened, bool lenient, Words& w) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "--json") w.json = true;
        else if (a == "--engine" && takes_engine) { if (!has_value) return usage("--engine needs a commit"); w.engine = std::string(args[++i]); }
        else if (a == "--opened" && takes_opened) w.opened = true;
        else if (a.starts_with("-") && a != "-") {
            if (!lenient) return usage("unknown option " + std::string(a));
            std::string ignored(a);
            if (a.starts_with("--") && has_value && !args[i + 1].starts_with("--")) ignored += " " + std::string(args[++i]);
            core::emit(core::Severity::Info, "hub", "project add: ignored " + ignored + ", which this JAGE Hub does not know");
        } else if (wants_folder && w.folder.empty()) w.folder = std::string(a);
        else return usage("unexpected " + std::string(a));
    }
    if (wants_folder && w.folder.empty()) return usage("a project folder is needed");
    return 0;
}

j::Value entry_json(const ProjectEntry& p, bool missing, bool installed) {
    j::Object o;
    o.emplace_back("folder", j::Value(p.folder));
    o.emplace_back("name", j::Value(p.name));
    o.emplace_back("engine", j::Value(p.engine));
    o.emplace_back("commit", j::Value(p.commit));
    o.emplace_back("opened", j::Value(p.opened));
    o.emplace_back("missing", j::Value(missing));
    o.emplace_back("engine_installed", j::Value(installed));
    return j::Value(std::move(o));
}

int cmd_list(std::span<const std::string_view> args) {
    Words w;
    if (const int code = parse(args, false, false, false, false, w); code != 0) return code;
    const std::vector<ProjectEntry> list = read_projects(state_directory());
    const std::vector<InstalledEngineRef> engines = installed_engines(engine_home());
    j::Array rows;
    std::string text;
    for (const ProjectEntry& p : list) {
        const bool missing = !platform::is_directory(p.folder);
        const bool installed = find_engine(engines, p.commit, p.engine) != nullptr;
        rows.push_back(entry_json(p, missing, installed));
        text += clean_line(p.name, 200) + "  " + clean_line(p.folder, 2000) + "  " + (p.engine.empty() ? (p.commit.empty() ? std::string("no engine recorded") : p.commit) : p.engine);
        if (missing) text += "  missing";
        else if (!(p.commit.empty() && p.engine.empty()) && !installed) text += "  engine not installed";
        text += "\n";
    }
    if (w.json) {
        j::Object o;
        o.emplace_back("projects", j::Value(std::move(rows)));
        print_json(j::Value(std::move(o)));
    } else {
        std::printf("%s", list.empty() ? "no projects in the list\n" : text.c_str());
    }
    return 0;
}

int cmd_add(std::span<const std::string_view> args) {
    Words w;
    if (const int code = parse(args, true, true, true, true, w); code != 0) return code;
    const std::string state = state_directory();
    const OpenResult r = add_project(state, engine_home(), absolute(w.folder), w.engine, w.opened);
    if (!r.ok) return refuse(r.refusal);
    const std::vector<ProjectEntry> list = read_projects(state);
    const ProjectEntry* p = find_project(list, r.project);
    if (w.json && p != nullptr) print_json(entry_json(*p, false, find_engine(installed_engines(engine_home()), p->commit, p->engine) != nullptr));
    else std::printf("added %s (%s) to the project list\n", clean_line(r.name, 200).c_str(), clean_line(r.project, 2000).c_str());
    return 0;
}

int cmd_forget(std::span<const std::string_view> args) {
    Words w;
    if (const int code = parse(args, true, false, false, false, w); code != 0) return code;
    const std::string folder = absolute(w.folder);
    if (find_project(read_projects(state_directory()), folder) == nullptr) return refuse(folder + " is not in the project list");
    if (!forget_project(state_directory(), folder)) return refuse("the project list stays as it is: hub.log says why");
    if (w.json) {
        j::Object o;
        o.emplace_back("forgotten", j::Value(project_key(folder)));
        print_json(j::Value(std::move(o)));
    } else {
        std::printf("removed %s from the project list; its files stay\n", clean_line(folder, 2000).c_str());
    }
    return 0;
}

int cmd_open_project(std::span<const std::string_view> args) {
    core::Progress progress(core::Progress::progress_requested(args));
    std::vector<std::string_view> own(args.begin(), args.end());
    std::erase(own, std::string_view("--progress"));
    Words w;
    if (const int code = parse(own, true, true, false, false, w); code != 0) return code;
    const auto stop = [&](std::string_view sentence) { return progress.on() ? progress.refuse(clean_line(sentence, 4000)) : refuse(sentence); };
    const std::string state = state_directory(), home = engine_home(), folder = absolute(w.folder);
    OpenResult r = open_project(state, home, folder, w.engine);
    const bool install = !r.ok && r.engine_missing && r.from_file;
    if (install) {
        const std::string which = r.commit.empty() ? r.version : engine_name(r.version, r.commit);
        const EngineOffer offer = engine_offer(home, r.commit, r.version);
        if (offer.feed.empty())
            return stop(folder + " needs the engine " + which + ", which is not installed: " + offer.refusal +
                        (r.compatible.empty() ? "" : "; its range allows the installed engine " + r.compatible + ", which opens it only by choice: --engine " + r.compatible));
        if (!progress.on() && !w.json) {
            std::printf("installing the engine %s from the feed %s, which the project names\n", engine_name(offer.version, offer.commit).c_str(), clean_word(offer.feed).c_str());
            std::fflush(stdout);
        }
        Records records(progress);
        InstallResult installed;
        std::string error;
        if (!install_engine_with_platforms(state, home, offer.feed, offer.commit, false, {}, progress.on() ? &records : nullptr, installed, error))
            return stop(folder + " needs the engine " + which + ", whose install failed: " + error);
        r = open_project(state, home, folder, {});
    }
    if (!r.ok) return stop(r.refusal);
    if (w.json || progress.on()) {
        j::Object o;
        o.emplace_back("pid", j::Value(static_cast<std::int64_t>(r.pid)));
        o.emplace_back("engine", j::Value(r.commit));
        o.emplace_back("project", j::Value(r.project));
        o.emplace_back("installed", j::Value(install));
        o.emplace_back("named", r.named.empty() ? j::Value(nullptr) : j::Value(r.named));
        if (progress.on()) return progress.succeed(j::Value(std::move(o)));
        print_json(j::Value(std::move(o)));
    } else {
        std::printf("opened %s in the editor of engine %s (%s)%s\n", clean_line(r.project, 2000).c_str(), r.version.c_str(), r.commit.c_str(),
                    r.named.empty() ? "" : (", though its project.json names the engine " + r.named).c_str());
    }
    return 0;
}

int cmd_new(std::span<const std::string_view> args) {
    CreateRequest r;
    bool json = false, named = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "--json") json = true;
        else if (a == "--open") r.open = true;
        else if (a == "--folder") { if (!has_value) return usage("--folder needs a folder"); r.folder = std::string(args[++i]); }
        else if (a == "--template") { if (!has_value) return usage("--template needs a template id"); r.template_id = std::string(args[++i]); }
        else if (a == "--engine") { if (!has_value) return usage("--engine needs a commit"); r.engine = std::string(args[++i]); }
        else if (a.starts_with("-") && a != "-") return usage("unknown option " + std::string(a));
        else if (!named) { r.name = std::string(a); named = true; }
        else return usage("unexpected " + std::string(a));
    }
    if (!named) return usage("new needs the project's name");
    if (r.folder.empty()) return usage("new needs --folder, the project's folder");
    if (r.template_id.empty()) return usage("new needs --template, a template id of the engine (jage-hub template list)");
    r.started_at_ms = platform::wall_ns() / 1'000'000;
    const CreateResult c = create_project(state_directory(), engine_home(), r);
    if (!c.ok && c.incomplete) {
        // the engine ran and gave no answer: what it wrote stays, and the person learns where
        std::printf("%s\n", clean_line(c.refusal, 4000).c_str());
        return refuse(incomplete_text(c.folder));
    }
    if (!c.ok) return refuse(c.refusal);
    // the project is made: a failed open is a line of its own beside it, exit 0
    const bool unopened = r.open && c.pid == 0;
    if (json) {
        j::Object o;
        o.emplace_back("project", j::Value(c.project));
        o.emplace_back("name", j::Value(c.name));
        o.emplace_back("template", j::Value(c.template_id));
        o.emplace_back("engine", j::Value(c.commit));
        if (r.open) o.emplace_back("pid", j::Value(static_cast<std::int64_t>(c.pid)));
        if (unopened) o.emplace_back("open_refusal", j::Value(clean_line(c.open_refusal, 2000)));
        print_json(j::Value(std::move(o)));
    } else {
        std::printf("created %s in %s from the template %s with engine %s (%s)%s\n", c.name.c_str(), clean_line(c.project, 2000).c_str(), c.template_id.c_str(),
                    c.version.c_str(), c.commit.c_str(), r.open && !unopened ? " and opened it in the editor" : "");
        if (unopened) std::printf("its editor did not start: %s\n", clean_line(c.open_refusal, 2000).c_str());
    }
    return 0;
}

int cmd_project(std::span<const std::string_view> args) {
    if (args.empty()) return usage("project needs list, add, forget, open or new");
    const std::string_view sub = args[0];
    const std::span<const std::string_view> rest = args.subspan(1);
    if (sub == "list") return cmd_list(rest);
    if (sub == "add") return cmd_add(rest);
    if (sub == "forget") return cmd_forget(rest);
    if (sub == "open") return cmd_open_project(rest);
    if (sub == "new") return cmd_new(rest);
    return usage("unknown project command " + std::string(sub));
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("project", "hub", "the project list: list, add and forget entries, open a project in its engine's editor, make one from a template", jage::hub::kUsage, &jage::hub::cmd_project, Runs);
