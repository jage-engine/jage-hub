#include <algorithm>
#include <charconv>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "commands/records.hpp"
#include "engines.hpp"
#include "projects.hpp"
#include "project_file.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/core/command.hpp"
#include "jage/core/json.hpp"
#include "jage/core/progress.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kUsage =
    "list [--feeds] [--json | --progress] | install (--commit <commit> [--feed <feed>] [--platform <platform>]... | --file <archive>) [--use] [--json | --progress] | "
    "update [--keep <n>] [--json | --progress] | use <commit> [--json | --progress] | remove <commit> [--json | --progress] | verify <commit> [--json | --progress]";

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub engine %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

// The answer of a command: a record, JSON, or the text; a refusal is "<what> failed: <sentence>" with exit 1.
struct Out {
    core::Progress progress;
    bool json = false;
    explicit Out(std::span<const std::string_view> args) : progress(core::Progress::progress_requested(args)) {}
    int refuse(std::string_view what, std::string_view sentence) {
        const std::string text = std::string(what) + " failed: " + clean_line(sentence, 2000);
        if (progress.on()) return progress.refuse(text);
        std::printf("%s\n", text.c_str());
        return 1;
    }
    // true when the value was the answer (a record or JSON); else the caller prints its text
    bool answer(const j::Value& v, int& code) {
        if (progress.on()) { code = progress.succeed(v); return true; }
        if (json) { std::printf("%s", j::write(v).c_str()); code = 0; return true; }
        return false;
    }
};

// The one positional commit of use, remove and verify, and the flags they share; 0 when read.
int commit_args(std::span<const std::string_view> args, std::string_view command, Out& out, std::string& commit) {
    for (const std::string_view a : args) {
        if (a == "--json") out.json = true;
        else if (a == "--progress") continue;
        else if (!a.starts_with("-") && commit.empty()) commit = std::string(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (commit.empty()) return usage(std::string(command) + " needs a commit");
    return 0;
}

std::string contract_text(const Handshake& h) {
    const std::string line = standing_text(h);
    if (h.reading == Reading::Contract && line.empty()) return "contract " + std::to_string(h.major) + "." + std::to_string(h.minor);
    if (h.reading == Reading::BeforeHub) return line + " (" + clean_line(h.version_text, 120) + ")";
    return line;
}

std::string row_text(const EngineRow& r) {
    const build::ExportManifest& m = r.engine.manifest;
    return engine_name(r) + " " + (modules_key(r.commit()).empty() ? "" : r.commit() + " ") + clean_word(m.system) + ", class " + clean_word(m.access) + ", " + contract_text(r.handshake) +
           (r.engine.current ? ", current" : "");
}

// The full commit `word` names among the installed engines and the folders that do not read as one; a refusal for none or more than one.
bool resolve_commit(std::string_view home, std::string_view word, std::string& full, std::string& version, std::string& refusal) {
    full.clear();
    version.clear();
    if (!commit_word(word)) {
        refusal = "no engine commit (7 to 40 hex digits): " + clean_word(word);
        return false;
    }
    std::vector<build::InstalledEngine> found;
    std::vector<std::string> problems;
    if (!build::list_engines(home, found, problems, refusal)) return false;
    std::vector<std::string> hits;
    for (const build::InstalledEngine& x : found)
        if (same_commit(x.manifest.engine_commit, word)) {
            hits.push_back(x.manifest.engine_commit);
            version = x.manifest.engine_version;
        }
    // a folder that does not read is a problem row of the list, named by its folder's commit
    for (const std::string& p : problems)
        if (const std::string c = p.substr(0, p.find(": ")); commit_word(c) && same_commit(c, word) && std::find(hits.begin(), hits.end(), c) == hits.end()) hits.push_back(c);
    if (std::find(hits.begin(), hits.end(), word) != hits.end()) hits = {std::string(word)};  // a whole name beside one with modules
    if (hits.size() == 1) {
        for (const build::InstalledEngine& x : found) if (x.manifest.engine_commit == hits.front()) version = x.manifest.engine_version;
        full = hits.front();
        return true;
    }
    refusal = hits.empty() ? "the engine " + clean_word(word) + " is not installed in " + std::string(home) : ambiguous_commit(word, hits, "installed engines");
    return false;
}

bool feed_step(void* user, std::string_view feed) { return static_cast<core::Progress*>(user)->step("read feed " + std::string(feed), 0, 0); }

int cmd_list(std::span<const std::string_view> args) {
    Out out(args);
    bool feeds = false;
    for (const std::string_view a : args) {
        if (a == "--json") out.json = true;
        else if (a == "--feeds") feeds = true;
        else if (a == "--progress") continue;
        else return usage("unexpected " + clean_line(a, 200));
    }
    const std::string state = state_directory(), home = engine_home();
    std::vector<std::string> problems;
    std::string error;
    if (!out.progress.step("read installed engines", 0, 0)) return 1;
    const std::vector<EngineRow> rows = engine_rows(state, home, problems, error);
    if (!error.empty()) return out.refuse("engine list", error);
    Available available;
    if (feeds) {
        std::vector<build::InstalledEngine> installed;
        for (const EngineRow& r : rows) installed.push_back(r.engine);
        if (!read_available(home, installed, available, error, out.progress.on() ? &feed_step : nullptr, &out.progress)) return out.refuse("engine list", error);
    } else if (!configured_feeds(home, available.feeds, error)) {
        return out.refuse("engine list", error);
    }
    j::Array engines, refused;
    for (const EngineRow& r : rows) engines.push_back(engine_row_json(r));
    for (const std::string& p : problems) refused.emplace_back(p);
    j::Value feeds_and_update = available_json(available);
    j::Object o{{"home", j::Value(home)}, {"engines", j::Value(std::move(engines))}, {"refused", j::Value(std::move(refused))}};
    for (auto& member : feeds_and_update.as_object()) o.push_back(std::move(member));
    const j::Value v(std::move(o));
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const EngineRow& r : rows) std::printf("%s\n", row_text(r).c_str());
    for (const std::string& p : problems) std::printf("refused %s\n", p.c_str());
    if (rows.empty()) std::printf("no engine is installed in %s\n", home.c_str());
    for (const FeedRow& f : available.feeds) {
        std::printf("feed %s: %s%s\n", f.name.c_str(), f.location.c_str(), f.read && !f.reachable ? (", not read: " + f.error).c_str() : "");
        if (!f.note.empty()) std::printf("  %s\n", f.note.c_str());
        for (const Offer& e : f.offers)
            std::printf("  %s%s, class %s, number %llu%s%s\n", engine_name(e.version, e.commit).c_str(), modules_key(e.commit).empty() ? "" : (" " + e.commit).c_str(), e.access.c_str(), static_cast<unsigned long long>(e.sequence),
                        e.installed ? ", installed" : "", e.newer ? ", newer" : "");
    }
    if (available.has_update) std::printf("update to %s from the feed %s\n", engine_name(available.update).c_str(), available.update_feed.c_str());
    return 0;
}

int cmd_install(std::span<const std::string_view> args) {
    Out out(args);
    std::string commit, feed, file;
    std::vector<std::string> platforms;
    bool use = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "--commit") { if (!has_value) return usage("--commit needs a commit"); commit = std::string(args[++i]); }
        else if (a == "--feed") { if (!has_value) return usage("--feed needs the name of a configured feed"); feed = std::string(args[++i]); }
        else if (a == "--file") { if (!has_value) return usage("--file needs an engine archive"); file = std::string(args[++i]); }
        else if (a == "--platform") { if (!has_value) return usage("--platform needs a platform"); platforms.emplace_back(args[++i]); }
        else if (a == "--use") use = true;
        else if (a == "--json") out.json = true;
        else if (a == "--progress") continue;
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (commit.empty() == file.empty()) return usage("install needs --commit or --file");
    if (!file.empty() && (!feed.empty() || !platforms.empty())) return usage("--file takes no --feed or --platform");
    Records records(out.progress);
    InstallResult r;
    std::string error;
    const bool installed = file.empty() ? install_engine_with_platforms(state_directory(), engine_home(), feed, commit, use, platforms, out.progress.on() ? &records : nullptr, r, error)
                                        : install_engine_archive(state_directory(), engine_home(), file, use, out.progress.on() ? &records : nullptr, r, error);
    if (!installed) return out.refuse("engine install", error);
    j::Value v = engine_row_json(r.row);
    v.as_object().emplace_back("platforms", platform_steps_json(r.platforms));
    int code = 0;
    if (out.answer(v, code)) return code;
    const build::ExportManifest& m = r.row.engine.manifest;
    std::printf("installed the engine %s (%s), %s\n  in %s\n", m.engine_version.c_str(), m.engine_commit.c_str(), contract_text(r.row.handshake).c_str(), r.row.engine.folder.c_str());
    for (const PlatformStep& s : r.platforms) std::printf("  export package %s: %s%s%s\n", s.platform.c_str(), s.state.c_str(), s.detail.empty() ? "" : ", ", s.detail.c_str());
    return 0;
}

int cmd_update(std::span<const std::string_view> args) {
    Out out(args);
    std::uint32_t keep = 2;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--keep") {
            if (i + 1 >= args.size()) return usage("--keep needs a number");
            const std::string_view n = args[++i];
            const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), keep);
            if (ec != std::errc() || end != n.data() + n.size() || keep < 1) return usage("--keep is a number of 1 or more");
        } else if (a == "--json") out.json = true;
        else if (a == "--progress") continue;
        else return usage("unexpected " + clean_line(a, 200));
    }
    Records records(out.progress);
    UpdateResult r;
    std::string error;
    if (!update_current_engine(state_directory(), engine_home(), keep, out.progress.on() ? &records : nullptr, r, error)) return out.refuse("engine update", error);
    j::Array removed, warnings;
    for (const std::string& c : r.removed) removed.emplace_back(c);
    for (const std::string& w : r.warnings) warnings.emplace_back(w);
    const j::Value v(j::Object{{"updated", j::Value(r.updated)}, {"previous", j::Value(r.previous)}, {"engine", engine_row_json(r.row)}, {"feed", j::Value(r.feed)},
                               {"platforms", platform_steps_json(r.platforms)}, {"removed", j::Value(std::move(removed))}, {"warnings", j::Value(std::move(warnings))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    if (!r.updated) std::printf("the current engine %s is the newest the feeds offer\n", row_text(r.row).c_str());
    else std::printf("updated the current engine from %s to %s\n  from the feed %s\n", r.previous.c_str(), row_text(r.row).c_str(), r.feed.c_str());
    for (const PlatformStep& s : r.platforms) std::printf("  export package %s: %s, %s\n", s.platform.c_str(), s.state.c_str(), s.detail.c_str());
    for (const std::string& c : r.removed) std::printf("  removed the engine %s\n", c.c_str());
    for (const std::string& w : r.warnings) std::printf("  %s\n", w.c_str());
    return 0;
}

int cmd_use(std::span<const std::string_view> args) {
    Out out(args);
    std::string commit;
    if (const int bad = commit_args(args, "use", out, commit); bad != 0) return bad;
    const std::string state = state_directory(), home = engine_home();
    std::string full, version, error;
    if (!resolve_commit(home, commit, full, version, error)) return out.refuse("engine use", error);
    build::InstalledEngine x;
    if (!build::use_engine(home, full, x, error)) return out.refuse("engine use", error);
    std::vector<std::string> problems;
    EngineRow row;
    for (EngineRow& r : engine_rows(state, home, problems, error))
        if (r.commit() == x.manifest.engine_commit) row = std::move(r);
    if (row.commit().empty()) return out.refuse("engine use", "the engine " + clean_word(commit) + " is no longer installed");
    int code = 0;
    if (out.answer(engine_row_json(row), code)) return code;
    std::printf("the current engine is %s\n", row_text(row).c_str());
    return 0;
}

int cmd_remove(std::span<const std::string_view> args) {
    Out out(args);
    std::string commit;
    if (const int bad = commit_args(args, "remove", out, commit); bad != 0) return bad;
    const std::string state = state_directory(), home = engine_home();
    std::string full, version, error;
    if (!resolve_commit(home, commit, full, version, error)) return out.refuse("engine remove", error);
    // an editor a Hub process started from it runs: its files stay until it ends
    if (const std::vector<EditorRecord> running = running_editors(state, full); !running.empty())
        return out.refuse("engine remove", "engine " + engine_name(version, full) + " runs the editor of " + clean_line(running.front().project, 400) + " (process " +
                                               std::to_string(running.front().pid) + "): close that editor, then remove the engine");
    bool was_current = false;
    if (!out.progress.step("remove " + full.substr(0, 12), 0, 0)) return 1;
    if (!build::remove_engine(home, full, was_current, error)) return out.refuse("engine remove", error);
    (void)forget_cached_handshake(state, full);
    int code = 0;
    if (out.answer(j::Value(j::Object{{"removed", j::Value(full)}, {"was_current", j::Value(was_current)}}), code)) return code;
    std::printf("removed the engine %s%s\n", full.c_str(), was_current ? "; it was the current engine, and none is now: jage-hub engine use <commit> selects one" : "");
    return 0;
}

int cmd_verify(std::span<const std::string_view> args) {
    Out out(args);
    std::string commit;
    if (const int bad = commit_args(args, "verify", out, commit); bad != 0) return bad;
    const std::string home = engine_home();
    std::string full, version, error;
    if (!resolve_commit(home, commit, full, version, error)) return out.refuse("engine verify", error);
    if (!out.progress.step("verify " + full.substr(0, 12), 0, 0)) return 1;
    VerifyResult r;
    if (!verify_installed_engine(state_directory(), home, full, r, error)) return out.refuse("engine verify", error);
    j::Value v = engine_row_json(r.row);
    j::Array mm;
    for (const std::string& m : r.mismatches) mm.emplace_back(m);
    v.as_object().emplace_back("mismatches", j::Value(std::move(mm)));
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const std::string& m : r.mismatches) std::printf("%s\n", m.c_str());
    std::printf("the engine %s %s\n", row_text(r.row).c_str(), r.mismatches.empty() ? "verifies" : "does not verify");
    return r.mismatches.empty() ? 0 : 1;
}

int cmd_engine(std::span<const std::string_view> args) {
    if (args.empty()) return usage("engine needs list, install, update, use, remove or verify");
    const std::string_view sub = args[0];
    const std::span<const std::string_view> rest = args.subspan(1);
    if (sub == "list") return cmd_list(rest);
    if (sub == "install") return cmd_install(rest);
    if (sub == "update") return cmd_update(rest);
    if (sub == "use") return cmd_use(rest);
    if (sub == "remove") return cmd_remove(rest);
    if (sub == "verify") return cmd_verify(rest);
    return usage("unknown engine command " + clean_line(sub, 200));
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("engine", "hub",
             "the engines of this user's home: list them with their contract and, with --feeds, what the configured feeds offer; install one from a feed with the "
             "export packages of --platform; update the current one to the newest a feed offers; use, remove or verify one; with --progress as an operation of the window",
             jage::hub::kUsage, &jage::hub::cmd_engine, None);
