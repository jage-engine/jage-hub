#include "engines.hpp"

#include <algorithm>
#include <span>
#include <string>
#include <utility>

#include "projects.hpp"
#include "project_file.hpp"
#include "public_source.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/operations.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/secret.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::size_t kSentenceChars = 2000;

std::string feed_label(const build::FeedSource& s) { return clean_word(s.name.empty() ? s.location : s.name); }

FeedRow row_of(std::string_view home, const build::FeedSource& s) {
    FeedRow r;
    r.open_source = is_public_source(home, s.location);
    r.name = clean_word(s.name);
    r.location = clean_line(r.open_source && public_source().there() ? public_source().location : s.location, kSentenceChars);
    r.token_file = clean_line(s.token_file, kSentenceChars);
    r.pin = clean_word(s.pin);
    return r;
}

EngineRow make_row(std::string_view state, std::string_view home, const build::InstalledEngine& x) {
    EngineRow row;
    row.engine = x;
    row.modules = module_names(x.folder, x.manifest.engine_commit);
    row.engine.manifest.engine_version = clean_word(x.manifest.engine_version);
    const InstalledEngineRef ref{x.manifest.engine_commit, row.engine.manifest.engine_version, x.folder, x.current, row.modules};
    row.handshake = engine_client(state, home, ref).known();
    return row;
}

bool find_row(std::string_view state, std::string_view home, std::string_view commit, EngineRow& out, std::string& error) {
    std::vector<std::string> problems;
    for (EngineRow& r : engine_rows(state, home, problems, error)) {
        if (r.commit() != commit) continue;
        out = std::move(r);
        return true;
    }
    if (error.empty()) error = "the engine " + clean_word(commit) + " is not installed in " + std::string(home);
    return false;
}

bool report(StepSink* sink, std::string_view step, std::uint64_t done, std::uint64_t total, std::string& error) {
    if (sink == nullptr || sink->step(step, done, total)) return true;
    error = std::string(build::kProgressStopped);
    return false;
}

// The library's progress reports passed on as steps of the Hub's command.
class LibrarySink final : public build::ProgressSink {
public:
    explicit LibrarySink(StepSink* sink) : sink_(sink) {}
    bool report(std::string_view step, std::uint64_t done, std::uint64_t total) override { return sink_ == nullptr || sink_->step(step, done, total); }
private:
    StepSink* sink_;
};

// The export package of `platform` for the new engine, installed by that engine's own jage from whichever configured feed offers it.
PlatformStep install_platform(std::string_view state, std::string_view home, const EngineRow& next, std::string_view name, StepSink* sink, std::string& stop) {
    PlatformStep s{clean_word(name), "failed", {}};
    EngineClient client(EngineClient::program_of(home, next.commit()), Limits{}, run_directory(state));
    client.use_handshake(next.handshake);
    Params p;
    p.platform = std::string(name);
    const std::string step = "export " + s.platform;
    if (standing(next.handshake) == Standing::BeforeHub) {
        // an engine before the contract has no --progress: its own line under the client's limits, shown as a step without a bar
        if (!report(sink, step, 0, 0, stop)) return s;
        std::int64_t last_ns = platform::monotonic_ns();
        const Answer a = client.install_export_before_contract(name, [&] {
            const std::int64_t now = platform::monotonic_ns();
            if (now - last_ns < 500'000'000) return true;
            last_ns = now;
            return report(sink, step, 0, 0, stop);
        });
        if (a.failure == Failure::Cancelled) {
            if (stop.empty()) stop = a.sentence;
            return s;
        }
        if (!a.ok()) {
            s.detail = a.sentence;
            return s;
        }
        s.state = "installed";
        if (const j::Value* line = a.value.find("line"); line != nullptr && line->type() == j::Type::String) s.detail = line->as_string();
        return s;
    }
    const Gate g = client.gate("export.install.progress");
    if (!g.offered) {
        s.state = "skipped";
        s.detail = "engine " + engine_name(next) + " " + g.sentence;
        return s;
    }
    if (!report(sink, step, 0, 0, stop)) return s;
    platform::Operations ops;
    std::string why;
    const std::uint64_t id = client.start(ops, "export.install.progress", p, "Install " + s.platform, why);
    if (id == 0) {
        s.detail = why;
        return s;
    }
    platform::OperationState st;
    // until the process ended: an exit code after its result still turns the result into a failure
    while (!ops.wait(id, 100, st)) {
        if (!report(sink, step + (st.step.empty() ? std::string() : ": " + clean_line(st.step, 200)), st.done, st.total, stop)) {
            (void)ops.cancel(id);
            (void)ops.wait(id, 5000, st);
            return s;
        }
    }
    const Answer a = client.finished("export.install.progress", st);
    if (!a.ok()) {
        s.detail = a.sentence;
        return s;
    }
    s.state = "installed";
    if (const j::Value* r = a.value.find("result"); r != nullptr)
        if (const j::Value* f = r->find("folder"); f != nullptr && f->type() == j::Type::String) s.detail = clean_line(f->as_string(), kSentenceChars);
    return s;
}

}  // namespace

j::Value platform_steps_json(const std::vector<PlatformStep>& steps) {
    j::Array out;
    for (const PlatformStep& s : steps) out.emplace_back(j::Object{{"platform", j::Value(s.platform)}, {"state", j::Value(s.state)}, {"detail", j::Value(s.detail)}});
    return j::Value(std::move(out));
}

std::string engine_name(std::string_view version, std::string_view commit, std::string_view modules) {
    if (version.empty() || commit.empty() || !modules_key(commit).empty()) return engine_text(version, commit, modules);
    return clean_word(version) + " " + clean_word(commit.substr(0, 12));
}

std::string engine_name(const EngineRow& row) { return engine_name(row.engine.manifest.engine_version, row.commit(), row.modules); }
std::string engine_name(const Offer& offer) {
    std::string modules;
    for (const std::string& name : offer.modules) modules += (modules.empty() ? "" : ", ") + name;
    return engine_name(offer.version, offer.commit, modules);
}

std::vector<EngineRow> engine_rows(std::string_view state, std::string_view home, std::vector<std::string>& problems, std::string& error) {
    std::vector<build::InstalledEngine> found;
    std::vector<EngineRow> out;
    problems.clear();
    if (!build::list_engines(home, found, problems, error)) {
        error = library_sentence(error);
        return out;
    }
    for (std::string& p : problems) p = library_sentence(p);
    for (const build::InstalledEngine& x : found) out.push_back(make_row(state, home, x));
    std::stable_sort(out.begin(), out.end(), [](const EngineRow& a, const EngineRow& b) {
        bool valid = true;
        const int c = build::compare_engine_versions(a.engine.manifest.engine_version, b.engine.manifest.engine_version, valid);
        if (valid && c != 0) return c > 0;
        return a.commit() < b.commit();
    });
    return out;
}

j::Value handshake_summary(const Handshake& h) {
    j::Object o;
    o.emplace_back("reading", j::Value(std::string(reading_name(h.reading))));
    o.emplace_back("line", j::Value(standing_text(h)));
    o.emplace_back("major", j::Value(h.major));
    o.emplace_back("minor", j::Value(h.minor));
    if (h.reading == Reading::BeforeHub) o.emplace_back("version_text", j::Value(clean_line(h.version_text, 200)));
    if (h.reading == Reading::DoesNotStart) o.emplace_back("output", j::Value(clean_tail(h.output, kSentenceChars)));
    return j::Value(std::move(o));
}

j::Value engine_row_json(const EngineRow& row) {
    j::Value v = build::engine_json(row.engine);
    v.as_object().emplace_back("contract", handshake_summary(row.handshake));
    return v;
}

bool configured_feeds(std::string_view home, std::vector<FeedRow>& out, std::string& error) {
    out.clear();
    std::vector<build::FeedSource> sources;
    if (!build::read_feed_sources(home, sources, error)) {
        error = library_sentence(error);
        return false;
    }
    for (const build::FeedSource& s : sources) out.push_back(row_of(home, s));
    return true;
}

namespace {
// `modules` of an index entry, sorted by the engine; none while the pinned engine library has no such member.
const auto entry_modules = [](const auto& e) {
    std::vector<std::string> names;
    if constexpr (requires { e.modules; })
        for (const std::string& name : e.modules) names.push_back(clean_line(name, 64));
    return names;
};
}  // namespace

void mark_newer(std::vector<Offer>& offers, const build::InstalledEngine* current) {
    if (current == nullptr) return;
    const std::string& commit = current->manifest.engine_commit;
    const bool modular = !modules_key(commit).empty();
    const std::vector<std::string> modules = module_set(current->folder, commit);
    if (modular && modules.empty()) return;  // which modules it has is not known: nothing is offered in its place
    bool holds_current = false;
    std::uint64_t current_sequence = 0;
    for (const Offer& o : offers)
        if (o.commit == commit) { holds_current = true; current_sequence = o.sequence; }
    for (Offer& o : offers) {
        // an engine with modules is replaced by one with the same modules at any version, and one without by none that has some
        if (o.commit == commit || modules_key(o.commit).empty() == modular || o.modules != modules) continue;
        bool valid = false;
        const bool not_lower = build::compare_engine_versions(o.version, current->manifest.engine_version, valid) >= 0 && valid;
        // the build::update_engine rule: never a lower version; a later sequence where the feed still holds the current engine
        o.newer = not_lower && (!holds_current || o.sequence > current_sequence);
    }
}

void settle_available(Available& a, const std::vector<build::InstalledEngine>& installed) {
    a.has_update = false;
    a.update = Offer{};
    a.update_feed.clear();
    const auto current = std::find_if(installed.begin(), installed.end(), [](const build::InstalledEngine& x) { return x.current; });
    for (FeedRow& row : a.feeds) {
        for (Offer& o : row.offers) {
            o.installed = std::any_of(installed.begin(), installed.end(), [&](const build::InstalledEngine& x) { return x.manifest.engine_commit == o.commit; });
            o.newer = false;
        }
        // the sequence counts within one class of a feed
        std::vector<std::string> classes;
        for (const Offer& o : row.offers)
            if (std::find(classes.begin(), classes.end(), o.access) == classes.end()) classes.push_back(o.access);
        for (const std::string& c : classes) {
            std::vector<Offer> one;
            for (const Offer& o : row.offers)
                if (o.access == c) one.push_back(o);
            mark_newer(one, current == installed.end() ? nullptr : &*current);
            for (Offer& o : row.offers)
                for (const Offer& m : one)
                    if (o.access == c && o.commit == m.commit && o.sequence == m.sequence) o.newer = m.newer;
        }
        // "Update to": by version precedence over the feeds, by sequence within one, as build::update_engine chooses
        for (const Offer& o : row.offers) {
            if (!o.newer) continue;
            bool valid = false;
            const int c = a.has_update ? build::compare_engine_versions(o.version, a.update.version, valid) : 1;
            const bool same_feed = a.has_update && a.update_feed == row.name;
            if (a.has_update && !(valid && (c > 0 || (c == 0 && same_feed && o.sequence > a.update.sequence)))) continue;
            a.update = o;
            a.update_feed = row.name;
            a.has_update = true;
        }
    }
}

bool read_available(std::string_view home, const std::vector<build::InstalledEngine>& installed, Available& out, std::string& error, FeedReport report_feed, void* user) {
    out = Available{};
    std::vector<build::FeedSource> sources;
    if (!build::read_feed_sources(home, sources, error)) {
        error = library_sentence(error);
        return false;
    }
    const std::string system(core::build_platform());
    for (const build::FeedSource& s : sources) {
        FeedRow row = row_of(home, s);
        if (report_feed != nullptr && !report_feed(user, row.name)) {
            error = std::string(build::kProgressStopped);
            return false;
        }
        build::FeedView view;
        std::string why;
        bool unreachable = false;
        row.read = true;
        if (!read_source_view(home, s, view, why, &unreachable, &row.note)) {
            row.error = library_sentence(why);
            out.feeds.push_back(std::move(row));
            continue;
        }
        row.reachable = true;
        for (const build::FeedIndex& c : view.classes)
            for (const build::FeedEntry& e : c.packages) {
                if (!lists_engine(e, system, true)) continue;
                // an engine stands there as its core, which an install takes, as its full package or as both
                const auto its_core = [&](const build::FeedEntry& x) { return x.part == build::kEngineCore && x.engine_commit == e.engine_commit && lists_engine(x, system, true); };
                if (e.part != build::kEngineCore && std::any_of(c.packages.begin(), c.packages.end(), its_core)) continue;
                Offer o;
                o.commit = clean_word(e.engine_commit);
                o.version = clean_word(e.engine_version);
                o.access = clean_word(e.access);
                o.file = clean_word(e.file);
                o.sequence = e.sequence;
                o.size = e.size;
                o.modules = entry_modules(e);
                row.offers.push_back(std::move(o));
            }
        std::stable_sort(row.offers.begin(), row.offers.end(), [](const Offer& a, const Offer& b) { return a.sequence > b.sequence; });
        out.feeds.push_back(std::move(row));
    }
    settle_available(out, installed);
    return true;
}

bool available_from_json(const j::Value& v, Available& out) {
    out = Available{};
    const j::Value* feeds = v.type() == j::Type::Object ? v.find("feeds") : nullptr;
    if (feeds == nullptr || feeds->type() != j::Type::Array) return false;
    const auto text = [](const j::Value& o, std::string_view key) {
        const j::Value* m = o.type() == j::Type::Object ? o.find(key) : nullptr;
        return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
    };
    const auto flag = [](const j::Value& o, std::string_view key) {
        const j::Value* m = o.find(key);
        return m != nullptr && m->type() == j::Type::Bool && m->as_bool();
    };
    const auto number = [](const j::Value& o, std::string_view key) {
        const j::Value* m = o.find(key);
        return m != nullptr && m->type() == j::Type::Int && m->as_int() > 0 ? static_cast<std::uint64_t>(m->as_int()) : std::uint64_t{0};
    };
    for (const j::Value& f : feeds->as_array()) {
        if (f.type() != j::Type::Object) continue;
        FeedRow row;
        row.name = clean_word(text(f, "name"));
        row.location = clean_line(text(f, "location"), kSentenceChars);
        row.token_file = clean_line(text(f, "token_file"), kSentenceChars);
        row.pin = clean_word(text(f, "pin"));
        row.read = f.find("reachable") != nullptr;
        row.reachable = flag(f, "reachable");
        row.open_source = flag(f, "public");
        row.error = library_sentence(text(f, "error"));
        row.note = clean_line(text(f, "note"), kSentenceChars);
        if (const j::Value* engines = f.find("engines"); engines != nullptr && engines->type() == j::Type::Array)
            for (const j::Value& e : engines->as_array()) {
                if (e.type() != j::Type::Object) continue;
                Offer o{clean_word(text(e, "commit")), clean_word(text(e, "version")), clean_word(text(e, "class")), clean_word(text(e, "file")), number(e, "sequence"),
                        number(e, "size"), flag(e, "installed"), flag(e, "newer")};
                if (const j::Value* names = e.find("modules"); names != nullptr && names->type() == j::Type::Array)
                    for (const j::Value& name : names->as_array())
                        if (name.type() == j::Type::String) o.modules.push_back(clean_line(name.as_string(), 64));
                if (commit_word(o.commit)) row.offers.push_back(std::move(o));
            }
        out.feeds.push_back(std::move(row));
    }
    return true;
}

j::Value feed_json(const FeedRow& f) {
    j::Object o;
    o.emplace_back("name", j::Value(f.name));
    o.emplace_back("location", j::Value(f.location));
    o.emplace_back("token_file", j::Value(f.token_file));
    o.emplace_back("pin", j::Value(f.pin));
    if (f.open_source) o.emplace_back("public", j::Value(true));
    if (f.read) {
        o.emplace_back("reachable", j::Value(f.reachable));
        o.emplace_back("error", j::Value(f.error));
        if (!f.note.empty()) o.emplace_back("note", j::Value(f.note));
        j::Array engines;
        for (const Offer& e : f.offers) {
            engines.emplace_back(j::Object{{"commit", j::Value(e.commit)}, {"version", j::Value(e.version)}, {"class", j::Value(e.access)}, {"file", j::Value(e.file)},
                                           {"sequence", j::Value(static_cast<std::int64_t>(e.sequence))}, {"size", j::Value(static_cast<std::int64_t>(e.size))},
                                           {"installed", j::Value(e.installed)}, {"newer", j::Value(e.newer)}});
            if (e.modules.empty()) continue;
            j::Array names;
            for (const std::string& name : e.modules) names.emplace_back(name);
            engines.back().set("modules", j::Value(std::move(names)));
        }
        o.emplace_back("engines", j::Value(std::move(engines)));
    }
    return j::Value(std::move(o));
}

j::Value available_json(const Available& a) {
    j::Array feeds;
    for (const FeedRow& f : a.feeds) feeds.push_back(feed_json(f));
    j::Value update;
    if (a.has_update) update = j::Value(j::Object{{"commit", j::Value(a.update.commit)}, {"version", j::Value(a.update.version)}, {"feed", j::Value(a.update_feed)},
                                                  {"sequence", j::Value(static_cast<std::int64_t>(a.update.sequence))}});
    return j::Value(j::Object{{"feeds", j::Value(std::move(feeds))}, {"update", std::move(update)}});
}

bool installed_platforms(std::string_view state, std::string_view home, const EngineRow& engine, std::vector<std::string>& out, std::string& why) {
    out.clear();
    why.clear();
    EngineClient client(EngineClient::program_of(home, engine.commit()), Limits{}, run_directory(state));
    client.use_handshake(engine.handshake);
    if (!client.gate("export.available").offered) return true;
    const Answer a = client.query("export.available", Params{});
    if (!a.ok()) {
        why = a.sentence;
        return false;
    }
    const j::Value* rows = a.value.find("platforms");
    if (rows == nullptr || rows->type() != j::Type::Array) return true;
    for (const j::Value& r : rows->as_array()) {
        const j::Value* name = r.find("platform");
        const j::Value* st = r.find("state");
        if (name == nullptr || st == nullptr || name->type() != j::Type::String || st->type() != j::Type::String || st->as_string() != "installed") continue;
        const std::string word = clean_word(name->as_string());
        if (!word.empty() && word.find('?') == std::string::npos && !word.starts_with('-')) out.push_back(word);
    }
    return true;
}

bool install_engine_with_platforms(std::string_view state, std::string_view home, std::string_view feed, std::string_view commit, bool use,
                                   const std::vector<std::string>& platforms, StepSink* sink, InstallResult& out, std::string& error) {
    out = InstallResult{};
    for (const std::string& p : platforms)
        if (p.empty() || p.starts_with('-') || clean_word(p) != p) {
            error = "--platform names no platform: " + clean_word(p);
            return false;
        }
    LibrarySink library(sink);
    build::InstalledEngine x;
    if (!install_offered_engine(home, feed, commit, use, sink != nullptr ? &library : nullptr, x, error)) {
        error = library_sentence(error);
        return false;
    }
    // the start check: a reinstall forgets the record of the commit, so the new files are asked
    (void)forget_cached_handshake(state, x.manifest.engine_commit);
    if (!report(sink, "start check", 0, 0, error)) return false;
    out.row = make_row(state, home, x);
    for (const std::string& p : platforms) {
        if (standing(out.row.handshake) == Standing::DoesNotStart) {
            out.platforms.push_back(PlatformStep{p, "skipped", "engine " + engine_name(out.row) + " does not start on this system"});
            continue;
        }
        std::string stop;
        out.platforms.push_back(install_platform(state, home, out.row, p, sink, stop));
        if (!stop.empty()) {
            error = stop;
            return false;
        }
    }
    return true;
}

bool install_engine_archive(std::string_view state, std::string_view home, std::string_view archive, bool use, StepSink* sink, InstallResult& out,
                            std::string& error) {
    out = InstallResult{};
    if (!platform::is_regular_file(archive)) {
        error = "there is no engine archive " + clean_line(archive, kSentenceChars);
        return false;
    }
    if (!report(sink, "install " + std::string(platform::file_name(archive)), 0, 0, error)) return false;
    build::EngineInstallOptions o;
    o.from = std::string(archive);
    o.home = std::string(home);
    o.use = use;
    build::InstalledEngine x;
    if (!build::install_engine(o, x, error)) {
        error = library_sentence(error);
        return false;
    }
    // what the new engine needs of the tool home, as an install from a feed writes it
    std::vector<build::ToolNeed> needs;
    std::string unanswered;
    if (build::ask_engine_needs(home, x, nullptr, needs, unanswered)) (void)build::write_tool_needs(home, x.manifest.engine_commit, needs, unanswered);
    (void)forget_cached_handshake(state, x.manifest.engine_commit);
    if (!report(sink, "start check", 0, 0, error)) return false;
    out.row = make_row(state, home, x);
    return true;
}

bool update_current_engine(std::string_view state, std::string_view home, std::uint32_t keep, StepSink* sink, UpdateResult& out, std::string& error) {
    out = UpdateResult{};
    std::vector<build::InstalledEngine> installed;
    std::vector<std::string> problems;
    if (!build::list_engines(home, installed, problems, error)) {
        error = library_sentence(error);
        return false;
    }
    const auto current = std::find_if(installed.begin(), installed.end(), [](const build::InstalledEngine& x) { return x.current; });
    if (current == installed.end()) {
        error = "no engine is current: install one and use it, then update";
        return false;
    }
    out.previous = current->manifest.engine_commit;
    if (!report(sink, "read feeds", 0, 0, error)) return false;
    Available a;
    if (!read_available(home, installed, a, error)) return false;
    for (const FeedRow& f : a.feeds)
        if (!f.reachable) out.warnings.push_back("feed " + f.name + ": " + f.error);
    if (!a.has_update) {
        if (!a.feeds.empty() && out.warnings.size() == a.feeds.size()) {
            error = out.warnings.front();
            return false;
        }
        if (a.feeds.empty()) {
            error = "no feed is configured: add one with jage-hub feed add";
            return false;
        }
        return find_row(state, home, out.previous, out.row, error);
    }
    std::vector<build::FeedSource> sources;
    if (!build::read_feed_sources(home, sources, error)) return false;
    const auto source = std::find_if(sources.begin(), sources.end(), [&](const build::FeedSource& s) { return clean_word(s.name) == a.update_feed; });
    if (source == sources.end()) {
        error = "the feed " + a.update_feed + " is gone from the configured feeds";
        return false;
    }
    out.feed = feed_label(*source);
    // the download first, with its progress: build::update_engine takes an install of that commit that still verifies as it is
    const bool fresh = !a.update.installed;
    if (fresh) {
        LibrarySink library(sink);
        build::EngineInstallOptions o;
        o.commit = a.update.commit;
        o.home = std::string(home);
        build::InstalledEngine x;
        if (!install_from_source(home, *source, o, x, error, sink != nullptr ? &library : nullptr)) {
            error = library_sentence(error);
            return false;
        }
    }
    if (!report(sink, "start check", 0, 0, error)) return false;
    EngineRow next;
    (void)forget_cached_handshake(state, a.update.commit);
    if (!find_row(state, home, a.update.commit, next, error)) return false;
    if (standing(next.handshake) != Standing::Speaks) {
        // an engine this Hub cannot ask is no update: the current engine stays, and a fresh download goes again
        error = "engine " + engine_name(next) + " " + standing_text(next.handshake) + ": " +
                engine_name(current->manifest.engine_version, current->manifest.engine_commit, module_names(current->folder, current->manifest.engine_commit)) + " stays current";
        if (fresh) {
            bool was_current = false;
            std::string ignored;
            (void)build::remove_engine(home, next.commit(), was_current, ignored);
            (void)forget_cached_handshake(state, next.commit());
        }
        return false;
    }
    if (!report(sink, "export packages and switch", 0, 0, error)) return false;
    build::EngineUpdateOptions o;
    o.home = std::string(home);
    // every configured feed, the chosen one first: an export package may be in another feed than its engine (a vendor class carries no engine)
    o.sources.push_back(*source);
    for (const build::FeedSource& s : sources)
        if (s.name != source->name) o.sources.push_back(s);
    o.keep = keep;
    // never an engine a project of the list records, nor one whose editor runs
    for (const ProjectEntry& p : read_projects(state))
        if (!p.commit.empty()) o.keep_commits.push_back(p.commit);
    for (const EditorRecord& e : running_editors(state)) o.keep_commits.push_back(e.commit);
    const auto pins = o.keep_commits;
    for (const build::InstalledEngine& x : installed)
        for (const std::string& pin : pins)
            if (pin != x.manifest.engine_commit && same_commit(x.manifest.engine_commit, pin)) {
                o.keep_commits.push_back(x.manifest.engine_commit);
                break;
            }
    build::EngineUpdateResult r;
    if (!build::update_engine(o, r, error)) {
        error = library_sentence(error);
        if (!r.output.empty()) core::emit(core::Severity::Warning, "hub", "engine update: the new engine printed " + clean_tail(r.output, kSentenceChars));
        return false;
    }
    // a feed that changed between the two reads: the library took another engine, so the Hub's own download goes again
    if (fresh && r.engine.manifest.engine_commit != a.update.commit) {
        bool was_current = false;
        std::string ignored;
        if (build::remove_engine(home, a.update.commit, was_current, ignored)) (void)forget_cached_handshake(state, a.update.commit);
    }
    // the library read every feed again: its warnings stand for the Hub's
    out.warnings.clear();
    out.updated = r.updated;
    if (!r.feed.empty()) out.feed = clean_word(r.feed);
    for (const build::EngineUpdateStep& s : r.platforms) out.platforms.push_back(PlatformStep{clean_word(s.platform), clean_word(s.state), library_sentence(s.detail)});
    for (const std::string& c : r.removed) {
        out.removed.push_back(clean_word(c));
        (void)forget_cached_handshake(state, c);
    }
    for (const std::string& w : r.warnings) out.warnings.push_back(library_sentence(w));
    return find_row(state, home, r.engine.manifest.engine_commit, out.row, error);
}

bool verify_installed_engine(std::string_view state, std::string_view home, std::string_view commit, VerifyResult& out, std::string& error) {
    out = VerifyResult{};
    if (!commit_word(commit)) {
        error = "no engine commit (7 to 40 hex digits): " + clean_word(commit);
        return false;
    }
    build::InstalledEngine x;
    if (!build::verify_engine(home, commit, x, out.mismatches, error)) {
        error = library_sentence(error);
        return false;
    }
    for (std::string& m : out.mismatches) m = library_sentence(m);
    // Verify asks the engine again: its record is forgotten first
    (void)forget_cached_handshake(state, x.manifest.engine_commit);
    out.row = make_row(state, home, x);
    return true;
}

std::string library_sentence(std::string_view text) {
    return text.find("has no platform TLS") != std::string_view::npos ? std::string(kNoHttpsSentence) : clean_line(text, kSentenceChars);
}

bool add_feed(std::string_view home, std::string_view name, std::string_view location, std::string_view token_file, std::string_view pin, FeedRow& out, std::string& error) {
    build::FeedSource s{std::string(name), std::string(location), std::string(token_file), std::string(pin)};
    if (!build::add_feed_source(home, s, error)) {
        error = library_sentence(error);
        return false;
    }
    std::vector<FeedRow> rows;
    if (!configured_feeds(home, rows, error)) return false;
    for (FeedRow& r : rows)
        if (r.name == name) out = std::move(r);
    return true;
}

namespace {

// the rule of a feed's name, asked before it names a file
bool feed_word(std::string_view name) {
    return !name.empty() && name.size() <= 64 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string_view::npos;
}

std::string access_copy(std::string_view home, std::string_view name) {
    const std::string real = platform::canonical_path(home);
    return platform::join(platform::join(real.empty() ? platform::normalize(home) : platform::normalize(real), kFeedAccessFolder), std::string(name) + std::string(build::kAccessExtension));
}

bool write_access_copy(const std::string& from, const std::string& copy, std::string& error) {
    std::vector<std::uint8_t> bytes;
    const platform::WipeOnExit wiped(bytes);
    const std::string folder(platform::parent_path(copy)), next = platform::temp_sibling(copy);
    if (platform::read_owner_only_bounded(from, build::kMaxAccessBytes, bytes) && platform::create_private_directories(folder) && platform::create_private(next, bytes) &&
        platform::rename(next, copy))  // replace_file would open it to others
        return true;
    (void)platform::remove_file(next);
    error = "cannot keep a copy of the access file " + from + " in " + folder;
    return false;
}

bool add_from_copy(std::string_view home, build::FeedSource& s, std::string& error) {
    std::vector<build::FeedSource> there;
    if (!platform::create_directories(home)) { error = "cannot make the folder " + std::string(home); return false; }
    if (!build::read_feed_sources(home, there, error)) return false;
    const std::string copy = access_copy(home, s.name);
    const auto known = std::find_if(there.begin(), there.end(), [&](const build::FeedSource& x) { return x.name == s.name; });
    const bool renewed = known != there.end() && known->location == s.location && known->token_file == copy;
    if (!feed_word(s.name) || (known != there.end() && !renewed)) return build::add_feed_source(home, s, error);  // which refuses either
    // asked of the chosen file, so a refusal names the one the person knows and an expired one replaces nothing
    std::string token, pin;
    const platform::WipeOnExit wiped(token);
    if (!build::read_feed_token(s, platform::wall_ns() / 1'000'000'000, token, pin, nullptr, error) || !write_access_copy(s.token_file, copy, error)) return false;
    s.token_file = copy;
    if (renewed || build::add_feed_source(home, s, error)) return true;
    (void)platform::remove_file(copy);
    return false;
}

}  // namespace

bool add_feed_from_access(std::string_view home, std::string_view access_file, std::string_view name, FeedRow& out, std::string& error) {
    build::FeedSource s;
    if (!build::feed_source_from_access(access_file, name, s, error) || !add_from_copy(home, s, error)) {
        error = library_sentence(error);
        return false;
    }
    std::vector<FeedRow> rows;
    if (!configured_feeds(home, rows, error)) return false;
    for (FeedRow& r : rows)
        if (r.name == s.name) out = std::move(r);
    return true;
}

bool remove_feed(std::string_view home, std::string_view name, std::string& error) {
    std::vector<build::FeedSource> there;
    if (!build::read_feed_sources(home, there, error) || !build::remove_feed_source(home, name, error)) {
        error = library_sentence(error);
        return false;
    }
    const std::string copy = access_copy(home, name);
    if (std::none_of(there.begin(), there.end(), [&](const build::FeedSource& s) { return s.name == name && s.token_file == copy; })) return true;
    if (!platform::remove_file(copy)) {
        error = "the feed is removed, but its access file " + copy + " is not: delete it";
        return false;
    }
    (void)platform::remove_empty_directory(platform::parent_path(copy));
    return true;
}

}  // namespace jage::hub
