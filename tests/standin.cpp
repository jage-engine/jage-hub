#include "standin.hpp"

#include <algorithm>
#include <cstdio>
#include <charconv>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "jage/build/export_package.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/timing.hpp"

namespace hubtest {

namespace j = jage::core::json;
namespace p = jage::platform;

namespace {

#if defined(_WIN32)
constexpr std::string_view kProgram = "jage.exe";
#else
constexpr std::string_view kProgram = "jage";
#endif

std::mutex g_capture_mutex;

void capture(const jage::core::Diagnostic& d, void* user, void*) {
    const std::lock_guard<std::mutex> hold(g_capture_mutex);
    static_cast<LogCapture*>(user)->lines.push_back(std::string(d.subsystem) + ": " + std::string(d.message));
}

std::string member(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

std::vector<std::string> strings(const j::Value& v, std::string_view key, const std::string& work) {
    std::vector<std::string> out;
    const j::Value* m = v.find(key);
    if (m != nullptr && m->type() == j::Type::Array)
        for (const j::Value& e : m->as_array())
            if (e.type() == j::Type::String) out.push_back(with_work(e.as_string(), work));
    return out;
}

}  // namespace

bool make_standin(const std::string& root, const std::string& recording, const std::string& work, Standin& out) {
    out.root = root;
    out.engine = p::join(root, "engine");
    out.program = p::join(p::join(out.engine, "bin"), kProgram);
    out.calls = p::join(root, "calls.jsonl");
    out.work = work;
    out.run = p::join(root, "run");
    out.linger = p::join(root, "linger.pid");
    std::vector<std::uint8_t> bytes;
    if (!p::create_directories(p::join(out.engine, "bin")) || !p::create_directories(out.run) || !p::read_file(STANDIN_PROGRAM, bytes) ||
        !p::write_file(out.program, bytes) || !p::set_executable(out.program))
        return false;
    j::Object config;
    config.emplace_back("recording", j::Value(recording));
    config.emplace_back("work", j::Value(work));
    config.emplace_back("engine", j::Value(out.engine));
    config.emplace_back("user", j::Value(p::join(root, "user")));
    config.emplace_back("calls", j::Value(out.calls));
    config.emplace_back("linger", j::Value(out.linger));
    return write_json(p::join(p::join(out.engine, "bin"), "standin.json"), j::Value(std::move(config)));
}

// The feed's index as the engine lists one with modules: under "<system>-modules", signed again with the development key.
static bool list_modules_apart(const std::string& feed, const std::string& system) {
    namespace b = jage::build;
    const std::string file = p::join(feed, std::string(b::kExportIndex));
    j::Value index;
    if (!read_json(file, index) || index.find("packages") == nullptr) return false;
    for (j::Value& e : index.find("packages")->as_array()) {
        const std::string platform = e.find("platform")->as_string();
        if (e.find("commit")->as_string().find("-m") == std::string::npos || platform.starts_with(system + "-modules")) continue;
        e.set("platform", j::Value(system + "-modules" + platform.substr(system.size())));
    }
    const std::string text = j::write(index), access = index.find("class")->as_string();
    const std::vector<std::uint8_t> bytes(text.begin(), text.end());
    return p::write_text(file, text) && p::write_text(p::join(feed, std::string(b::kExportIndexSignature)), b::export_development_key(b::kKindEngine, access).sign_hex(bytes) + " " + access + "\n");
}

bool pack_standin(const std::string& home, const std::string& commit, const std::string& recording, const std::string& work, const std::string& scratch,
                  const std::string& feed, Standin& out, std::string& archive, bool launcher, const std::string& version) {
    namespace b = jage::build;
    const std::string root = p::join(scratch, commit + "-root");
    const std::string system(jage::core::build_platform());
    out.root = root;
    out.engine = p::join(p::join(home, commit), "engine");
    out.program = p::join(p::join(out.engine, "bin"), kProgram);
    out.calls = p::join(scratch, commit + "-calls.jsonl");
    out.work = work;
    out.run = p::join(scratch, commit + "-run");
    out.linger = p::join(scratch, commit + "-linger.pid");
    std::vector<std::uint8_t> bytes;
    const std::string bin = p::join(root, "bin");
    if (!p::create_directories(bin) || !p::create_directories(p::join(root, "share/jage")) || !p::create_directories(out.run) || !p::read_file(STANDIN_PROGRAM, bytes) ||
        !p::write_file(p::join(bin, kProgram), bytes) || !p::set_executable(p::join(bin, kProgram)))
        return false;
    const std::string launcher_file = p::join(bin, std::string(p::file_name(LAUNCHER_PROGRAM)));
    if (launcher && (!p::read_file(LAUNCHER_PROGRAM, bytes) || !p::write_file(launcher_file, bytes) || !p::set_executable(launcher_file))) return false;
    j::Object config;
    config.emplace_back("recording", j::Value(recording));
    config.emplace_back("work", j::Value(work));
    config.emplace_back("engine", j::Value(out.engine));
    config.emplace_back("user", j::Value(p::join(scratch, "user")));
    config.emplace_back("calls", j::Value(out.calls));
    config.emplace_back("linger", j::Value(out.linger));
    const std::string identity = R"({"format": "jage-engine", "version": ")" + (version.empty() ? std::string(kStandinVersion) : version) + R"(", "commit": ")" + commit + R"(", "platform": ")" +
                                 system.substr(0, system.find('-')) + R"(", "system": ")" + system + R"(", "profile": "editor")" +
                                 (commit.find("-m") == std::string::npos ? "" : R"(, "modules":[{"name":"Weather","version":"1.2.0","commit":"4d3e2126"},{"name":"MMO-Terrain","version":"2.0.0-dev","commit":"0123456789ab"}])") + "}" + "\n";
    if (!write_json(p::join(bin, "standin.json"), j::Value(std::move(config))) || !p::write_text(p::join(root, std::string(b::kEngineIdentity)), identity)) return false;
    b::EnginePackOptions o;
    o.root = root;
    archive = p::join(scratch, commit + ".jageexport");
    if (feed.empty()) o.out = archive;
    else o.feed = feed;
    b::ExportPackResult r;
    std::string error;
    if (!b::pack_engine(o, r, error)) { std::printf("    pack_engine: %s\n", error.c_str()); return false; }
    if (!feed.empty()) archive = r.archive;
    if (!feed.empty() && commit.find("-m") != std::string::npos && !list_modules_apart(feed, system)) { std::printf("    cannot list %s apart\n", commit.c_str()); return false; }
    return true;
}

bool install_standin(const std::string& home, const std::string& commit, const std::string& recording, const std::string& work, const std::string& scratch,
                     bool use, Standin& out, bool launcher) {
    namespace b = jage::build;
    std::string archive;
    if (!pack_standin(home, commit, recording, work, scratch, {}, out, archive, launcher)) return false;
    b::EngineInstallOptions o;
    o.from = archive;
    o.home = home;
    o.use = use;
    b::InstalledEngine x;
    std::string error;
    if (!b::install_engine(o, x, error)) { std::printf("    install_engine: %s\n", error.c_str()); return false; }
    return true;
}

std::vector<std::vector<std::string>> calls(const Standin& s) {
    std::vector<std::vector<std::string>> out;
    std::string text;
    if (!p::read_text(s.calls, text)) return out;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        j::Value v;
        j::ParseError error;
        if (j::parse(std::string_view(text).substr(start, end - start), v, error)) {
            std::vector<std::string> words;
            if (const j::Value* args = v.find("args"); args != nullptr && args->type() == j::Type::Array)
                for (const j::Value& w : args->as_array()) words.push_back(w.as_string());
            out.push_back(std::move(words));
        }
        start = end + 1;
    }
    return out;
}

std::string last_cwd(const Standin& s) {
    std::string text, cwd;
    if (!p::read_text(s.calls, text)) return cwd;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        j::Value v;
        j::ParseError error;
        if (j::parse(std::string_view(text).substr(start, end - start), v, error)) cwd = member(v, "cwd");
        start = end + 1;
    }
    return cwd;
}

bool wait_for_calls(const Standin& s, std::size_t count) {
    const jage::test::HangDeadline deadline(30.0);
    while (calls(s).size() < count) {
        if (!deadline.open()) return false;
        p::sleep_ns(20'000'000);
    }
    return true;
}

std::vector<std::string> recorded_numbers() {
    std::vector<p::FileInfo> entries;
    std::vector<std::string> out;
    if (!p::list_directory(HUB_RECORDED, entries)) return out;
    for (const p::FileInfo& e : entries)
        if (e.directory && e.name != "before") out.push_back(e.name);
    const auto key = [](const std::string& n) {
        long major = 0, minor = 0;
        const std::size_t dot = n.find('.');
        (void)std::from_chars(n.data(), n.data() + std::min(dot, n.size()), major);
        if (dot != std::string::npos) (void)std::from_chars(n.data() + dot + 1, n.data() + n.size(), minor);
        return std::pair<long, long>(major, minor);
    };
    std::sort(out.begin(), out.end(), [&](const std::string& a, const std::string& b) { return key(a) < key(b); });
    return out;
}

std::string recorded(std::string_view folder) { return p::join(HUB_RECORDED, folder); }

bool copy_recording(std::string_view from, const std::string& to) {
    std::vector<p::FileInfo> entries;
    if (!p::list_directory(from, entries) || !p::create_directories(to)) return false;
    for (const p::FileInfo& e : entries) {
        std::vector<std::uint8_t> bytes;
        if (e.directory) continue;
        if (!p::read_file(p::join(from, e.name), bytes) || !p::write_file(p::join(to, e.name), bytes)) return false;
    }
    return true;
}

bool read_json(const std::string& file, j::Value& out) {
    std::string text;
    j::ParseError error;
    return p::read_text(file, text) && j::parse(text, out, error);
}

bool write_json(const std::string& file, const j::Value& v) { return p::write_text(file, j::write(v)); }

bool add_run(const std::string& folder, std::string_view feature, const std::vector<std::string>& args, std::string_view stdout_text, int exit_code,
             std::string_view hang_key, std::int64_t hang) {
    j::Array words;
    for (const std::string& a : args) words.emplace_back(a);
    j::Object run;
    run.emplace_back("params", j::Value(j::Object{}));
    run.emplace_back("args", j::Value(std::move(words)));
    run.emplace_back("ran", j::Value(j::Array{}));
    run.emplace_back("exit", j::Value(static_cast<std::int64_t>(exit_code)));
    run.emplace_back("stdout", j::Value(std::string(stdout_text)));
    run.emplace_back("stderr", j::Value(std::string()));
    if (!hang_key.empty()) run.emplace_back(std::string(hang_key), j::Value(hang));
    j::Array runs;
    runs.emplace_back(std::move(run));
    j::Object doc;
    doc.emplace_back("format", j::Value("jage-contract-recording"));
    doc.emplace_back("version", j::Value(std::int64_t{1}));
    doc.emplace_back("feature", j::Value(std::string(feature)));
    doc.emplace_back("runs", j::Value(std::move(runs)));
    return write_json(p::join(folder, std::string(feature) + ".json"), j::Value(std::move(doc)));
}

std::string run_stdout(const std::string& folder, std::string_view feature, std::size_t index) {
    j::Value doc;
    if (!read_json(p::join(folder, std::string(feature) + ".json"), doc)) return {};
    const j::Value* runs = doc.find("runs");
    if (runs == nullptr || runs->type() != j::Type::Array || runs->as_array().size() <= index) return {};
    const j::Value* out = runs->as_array()[index].find("stdout");
    return out != nullptr && out->type() == j::Type::String ? out->as_string() : std::string();
}

bool answer_as(const std::string& folder, std::string_view commit) {
    j::Value about;
    if (!read_json(p::join(folder, "recording.json"), about) || about.find("engine") == nullptr || about.find("engine")->find("commit") == nullptr) return false;
    const std::string was = about.find("engine")->find("commit")->as_string();
    std::string text = run_stdout(folder, "contract", 0);
    if (was.empty() || text.find(was) == std::string::npos) return false;
    for (std::size_t at = text.find(was); at != std::string::npos; at = text.find(was, at + commit.size())) text.replace(at, was.size(), commit);
    return rewrite_stdout(folder, "contract", text, 0);
}

bool rewrite_stdout(const std::string& folder, std::string_view feature, std::string_view stdout_text, int exit_code) {
    const std::string file = p::join(folder, std::string(feature) + ".json");
    j::Value doc;
    if (!read_json(file, doc)) return false;
    j::Value* runs = doc.find("runs");
    if (runs == nullptr || runs->type() != j::Type::Array || runs->as_array().empty()) return false;
    j::Value& first = runs->as_array().front();
    first.set("stdout", j::Value(stdout_text));
    first.set("exit", j::Value(exit_code));
    return write_json(file, doc);
}

bool set_run_member(const std::string& folder, std::string_view feature, std::size_t index, std::string_view key, j::Value value) {
    const std::string file = p::join(folder, std::string(feature) + ".json");
    j::Value doc;
    if (!read_json(file, doc)) return false;
    j::Value* runs = doc.find("runs");
    if (runs == nullptr || runs->type() != j::Type::Array || runs->as_array().size() <= index) return false;
    runs->as_array()[index].set(key, std::move(value));
    return write_json(file, doc);
}

std::string with_work(std::string_view text, const std::string& work) {
    std::string out(text);
    for (std::size_t at = out.find("{work}"); at != std::string::npos; at = out.find("{work}", at + work.size())) out.replace(at, 6, work);
    return out;
}

jage::hub::Params params_of(const j::Value& run, const std::string& work) {
    jage::hub::Params out;
    const j::Value* pv = run.find("params");
    if (pv == nullptr || pv->type() != j::Type::Object) return out;
    const j::Value& v = *pv;
    out.folder = with_work(member(v, "folder"), work);
    out.project = with_work(member(v, "project"), work);
    out.platform = member(v, "platform");
    out.name = member(v, "name");
    out.template_id = member(v, "template_id");
    out.text = member(v, "text");
    out.version = member(v, "version");
    out.to = member(v, "to");
    out.finding = member(v, "finding");
    out.device = member(v, "device");
    out.created_from = member(v, "created_from");
    out.feeds = strings(v, "feeds", work);
    out.names = strings(v, "names", work);
    out.platforms = strings(v, "platforms", work);
    out.key_files = strings(v, "key_files", work);
    out.archives = with_work(member(v, "archives"), work);
    out.parts = strings(v, "parts", work);
    out.accept = strings(v, "accept", work);
    if (const j::Value* o = v.find("offline"); o != nullptr && o->type() == j::Type::Bool) out.offline = o->as_bool();
    if (const j::Value* d = v.find("dry_run"); d != nullptr && d->type() == j::Type::Bool) out.dry_run = d->as_bool();
    if (const j::Value* s = v.find("started_at_ms"); s != nullptr && s->type() == j::Type::Int) out.started_at_ms = s->as_int();
    return out;
}

LogCapture::LogCapture() { jage::core::set_diagnostic_listener(&capture, this, nullptr); }
LogCapture::~LogCapture() { jage::core::set_diagnostic_listener(nullptr, nullptr, nullptr); }

bool LogCapture::holds(std::string_view text) const {
    const std::lock_guard<std::mutex> hold(g_capture_mutex);
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; });
}

}  // namespace hubtest
