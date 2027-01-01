#include "engine_client.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/instance.hpp"
#include "jage/build/archive_names.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/sha256.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "state.hpp"

namespace jage::hub {

namespace j = core::json;

namespace {

constexpr std::string_view kEnginesFormat = "jage-hub-engines";
constexpr std::int64_t kEnginesVersion = 1;
#if defined(_WIN32)
constexpr std::string_view kProgram = "jage.exe";
#else
constexpr std::string_view kProgram = "jage";
#endif

const FirstVersion kFirstVersions[] = {
#include "first_versions.inc"
};

std::string trimmed(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    while (!s.empty() && (s.front() == '\n' || s.front() == '\r' || s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    return std::string(s);
}

std::string last_line(std::string_view text) {
    std::string last;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string line = trimmed(text.substr(start, end - start));
        if (!line.empty()) last = std::move(line);
        start = end + 1;
    }
    return last;
}

std::string first_line(std::string_view text) {
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string line = trimmed(text.substr(start, end - start));
        if (!line.empty()) return line;
        start = end + 1;
    }
    return {};
}

std::size_t count(int chars) { return chars < 0 ? 0 : static_cast<std::size_t>(chars); }

// The code points of `text`, an invalid byte read as U+FFFD.
std::vector<char32_t> code_points(std::string_view text) {
    std::vector<char32_t> out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const auto b = static_cast<unsigned char>(text[i]);
        const std::size_t n = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : (b >> 3) == 0x1E ? 4 : 0;
        char32_t c = n == 1 ? b : n == 2 ? (b & 0x1Fu) : n == 3 ? (b & 0x0Fu) : (b & 0x07u);
        bool ok = n != 0 && i + n <= text.size();
        for (std::size_t k = 1; ok && k < n; ++k) {
            const auto t = static_cast<unsigned char>(text[i + k]);
            ok = (t & 0xC0) == 0x80;
            c = (c << 6) | (t & 0x3Fu);
        }
        const char32_t lowest[] = {0, 0, 0x80, 0x800, 0x10000};
        ok = ok && c >= lowest[n] && c <= 0x10FFFF && !(c >= 0xD800 && c <= 0xDFFF);
        out.push_back(ok ? c : char32_t{0xFFFD});
        i += ok ? n : 1;
    }
    return out;
}

void append_utf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// A code point as the window and the log get it: a tab as a space, a line break only where lines are, controls, bidi and invisible marks U+FFFD.
char32_t shown(char32_t c, bool lines) {
    if (c == '\t') return ' ';
    if (c == '\n') return lines ? c : ' ';
    if (c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0x2028 || c == 0x2029 || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)) return 0xFFFD;
    if ((c >= 0x200B && c <= 0x200F) || c == 0x061C || (c >= 0x2060 && c <= 0x2064) || c == 0xFEFF) return 0xFFFD;
    return c;
}

std::string utf8_of(const std::vector<char32_t>& cps, std::size_t from, std::size_t to, bool lines) {
    std::string out;
    for (std::size_t i = from; i < to; ++i)
        if (cps[i] != '\r') append_utf8(out, shown(cps[i], lines));
    return out;
}

// The engine's version, commit, system and profile as the handshake keeps them.
void clean_identity(Handshake& h) {
    h.version = clean_word(h.version);
    h.commit = clean_word(h.commit);
    h.system = clean_word(h.system);
    h.profile = clean_word(h.profile);
    for (std::string& f : h.features) f = clean_word(f);
}

// A stderr line of an engine: "<subsystem>: <message>" (the CLI's sink) under that subsystem, as platform::Operations logs it.
bool split_subsystem(std::string_view line, std::string_view& subsystem, std::string_view& message);

// What an engine wrote on stderr, each line into the log under its subsystem at Warning.
void log_stderr(const std::string& err, std::size_t tail_chars) {
    std::size_t start = 0;
    while (start < err.size()) {
        const std::size_t end = std::min(err.find('\n', start), err.size());
        const std::string line_text = clean_line(trimmed(std::string_view(err).substr(start, end - start)), tail_chars);
        std::string_view subsystem, message;
        if (!line_text.empty() && split_subsystem(line_text, subsystem, message)) core::emit(core::Severity::Warning, subsystem, message);
        else if (!line_text.empty()) core::emit(core::Severity::Warning, "hub", line_text);
        start = end + 1;
    }
}

bool split_subsystem(std::string_view line, std::string_view& subsystem, std::string_view& message) {
    const std::size_t colon = line.find(": ");
    if (colon == 0 || colon == std::string_view::npos || colon > 32) return false;
    for (const char c : line.substr(0, colon))
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    subsystem = line.substr(0, colon);
    message = line.substr(colon + 2);
    return true;
}

std::string type_of(const j::Value& v) {
    switch (v.type()) {
        case j::Type::Null: return "null";
        case j::Type::Bool: return "boolean";
        case j::Type::Int: return "integer";
        case j::Type::Double: return "number";
        case j::Type::String: return "string";
        case j::Type::Array: return "array";
        case j::Type::Object: return "object";
    }
    return "null";
}

// "platforms[].state" as its steps: platforms, [], state
std::vector<std::string> path_steps(std::string_view path) {
    std::vector<std::string> steps;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = std::min(path.find('.', start), path.size());
        std::string_view word = path.substr(start, end - start);
        std::size_t arrays = 0;
        while (word.ends_with("[]")) {
            word.remove_suffix(2);
            ++arrays;
        }
        if (!word.empty()) steps.emplace_back(word);
        for (std::size_t i = 0; i < arrays; ++i) steps.emplace_back("[]");
        start = end + 1;
    }
    return steps;
}

// Every value at a path, an array step fanning out; `missing` counts the objects that lack a step's member.
void values_at(const j::Value& root, const std::vector<std::string>& steps, std::vector<const j::Value*>& out, std::size_t& missing) {
    std::vector<const j::Value*> found = {&root};
    for (const std::string& step : steps) {
        std::vector<const j::Value*> next;
        for (const j::Value* v : found) {
            if (step == "[]") {
                if (v->type() == j::Type::Array)
                    for (const j::Value& e : v->as_array()) next.push_back(&e);
            } else if (v->type() == j::Type::Object) {
                const j::Value* m = v->find(step);
                if (m != nullptr) next.push_back(m);
                else ++missing;
            }
        }
        found = std::move(next);
    }
    out = std::move(found);
}

std::string word_quoted(std::string_view w) {
    if (!w.empty() && w.find_first_of(" \t\"'") == std::string_view::npos) return std::string(w);
    std::string q = "\"";
    for (const char c : w) {
        if (c == '"' || c == '\\') q += '\\';
        q += c;
    }
    return q + "\"";
}

j::Value handshake_json(const Handshake& h) {
    j::Array features;
    for (const std::string& f : h.features) features.emplace_back(f);
    j::Object o;
    o.emplace_back("reading", j::Value(reading_name(h.reading)));
    o.emplace_back("major", j::Value(h.major));
    o.emplace_back("minor", j::Value(h.minor));
    o.emplace_back("version", j::Value(h.version));
    o.emplace_back("commit", j::Value(h.commit));
    o.emplace_back("system", j::Value(h.system));
    o.emplace_back("profile", j::Value(h.profile));
    o.emplace_back("features", j::Value(std::move(features)));
    o.emplace_back("version_text", j::Value(h.version_text));
    return j::Value(std::move(o));
}

std::string string_member(const j::Value& o, std::string_view key) {
    const j::Value* v = o.find(key);
    return v != nullptr && v->type() == j::Type::String ? v->as_string() : std::string();
}

bool handshake_from_json(const j::Value& v, Handshake& h) {
    if (v.type() != j::Type::Object) return false;
    const std::string reading = string_member(v, "reading");
    if (reading == reading_name(Reading::Contract)) h.reading = Reading::Contract;
    else if (reading == reading_name(Reading::BeforeHub)) h.reading = Reading::BeforeHub;
    else return false;
    const j::Value* major = v.find("major");
    const j::Value* minor = v.find("minor");
    if (major == nullptr || minor == nullptr || major->type() != j::Type::Int || minor->type() != j::Type::Int) return false;
    h.major = major->as_int();
    h.minor = minor->as_int();
    h.version = string_member(v, "version");
    h.commit = string_member(v, "commit");
    h.system = string_member(v, "system");
    h.profile = string_member(v, "profile");
    h.version_text = string_member(v, "version_text");
    h.features.clear();
    if (const j::Value* f = v.find("features"); f != nullptr && f->type() == j::Type::Array)
        for (const j::Value& e : f->as_array())
            if (e.type() == j::Type::String) h.features.push_back(e.as_string());
    return true;
}

j::Value read_engines(std::string_view state) {
    std::string text;
    j::Value v;
    j::ParseError error;
    if (!platform::read_text(engines_path(state), text) || !j::parse(text, v, error) || v.type() != j::Type::Object ||
        string_member(v, "format") != kEnginesFormat) {
        j::Object o;
        o.emplace_back("format", j::Value(kEnginesFormat));
        o.emplace_back("version", j::Value(kEnginesVersion));
        o.emplace_back("engines", j::Value(j::Array{}));
        return j::Value(std::move(o));
    }
    if (const j::Value* list = v.find("engines"); list == nullptr || list->type() != j::Type::Array) v.set("engines", j::Value(j::Array{}));
    return v;
}

bool newer_engines_file(const j::Value& v) {
    const j::Value* version = v.find("version");
    return version != nullptr && version->type() == j::Type::Int && version->as_int() > kEnginesVersion;
}

// Rewrites engines.json under its lock, owner-only through a synced private sibling and a rename: `edit` changes the list of records.
template <typename Edit>
bool edit_engines(std::string_view state, Edit edit) {
    std::string error;
    if (!make_state_directory(state, error)) {
        core::emit(core::Severity::Warning, "hub", error);
        return false;
    }
    const std::string file = engines_path(state);
    platform::FileLock lock;
    if (!lock_state_file(file, lock)) return false;
    j::Value doc = read_engines(state);
    if (newer_engines_file(doc)) {
        core::emit(core::Severity::Warning, "hub", file + " was written by a newer JAGE Hub: this JAGE Hub leaves it as it is");
        return false;
    }
    j::Array& list = doc.find("engines")->as_array();
    edit(list);
    const std::string text = j::write(doc);
    const std::string temp = platform::temp_sibling(file);
    (void)platform::remove_file(temp);
    if (!platform::create_private(temp, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())) ||
        !platform::rename(temp, file)) {
        (void)platform::remove_file(temp);
        core::emit(core::Severity::Warning, "hub", "cannot write " + file);
        return false;
    }
    return true;
}

// A positional word the engine would read as an option.
bool dashed(std::string_view word) { return word.starts_with('-'); }

}  // namespace

std::string clean_line(std::string_view text, std::size_t max_chars) {
    const std::vector<char32_t> cps = code_points(text);
    return utf8_of(cps, 0, std::min(cps.size(), max_chars), false);
}

std::string clean_tail(std::string_view text, std::size_t max_chars) {
    const std::vector<char32_t> cps = code_points(text);
    return utf8_of(cps, cps.size() > max_chars ? cps.size() - max_chars : 0, cps.size(), true);
}

std::string clean_word(std::string_view text) {
    std::string out;
    for (const char c : text.substr(0, std::min<std::size_t>(text.size(), 64))) out += c > ' ' && c < 0x7F ? c : '?';
    return out;
}

std::string_view reading_name(Reading r) noexcept {
    switch (r) {
        case Reading::Contract: return "contract";
        case Reading::BeforeHub: return "before-hub";
        case Reading::DoesNotStart: return "does-not-start";
    }
    return "does-not-start";
}

bool Handshake::lists(std::string_view feature) const {
    return std::find(features.begin(), features.end(), feature) != features.end();
}

Standing standing(const Handshake& h) noexcept {
    switch (h.reading) {
        case Reading::DoesNotStart: return Standing::DoesNotStart;
        case Reading::BeforeHub: return Standing::BeforeHub;
        case Reading::Contract: break;
    }
    if (h.major < kContractMin) return Standing::OlderMajor;
    if (h.major > kContractMax) return Standing::NewerMajor;
    return Standing::Speaks;
}

std::string standing_text(const Handshake& h) {
    switch (standing(h)) {
        case Standing::Speaks: return {};
        case Standing::BeforeHub: return "built before JAGE Hub";
        case Standing::OlderMajor: return "this JAGE Hub no longer speaks contract " + std::to_string(h.major);
        case Standing::NewerMajor: return "needs a newer JAGE Hub";
        case Standing::DoesNotStart: return "does not start on this system";
    }
    return {};
}

std::span<const FirstVersion> first_versions() noexcept { return kFirstVersions; }

std::string_view first_version(std::string_view feature) noexcept {
    for (const FirstVersion& f : kFirstVersions)
        if (f.feature == feature) return f.version;
    return {};
}

std::string needs_engine(std::string_view feature) {
    for (const FirstVersion& f : kFirstVersions)
        if (f.feature == feature) return "needs engine " + std::string(f.version) + " or newer (contract " + std::string(f.contract) + ")";
    return "needs a newer engine";
}

Gate gate(const Handshake& h, std::string_view feature) {
    // the floor holds in every major and needs no list: any Hub starts any engine's editor
    const bool floor = feature == "editor";
    switch (standing(h)) {
        case Standing::Speaks: {
            if (floor) return {true, {}};
            const ContractAdapter* a = adapter_for(h.major);
            if (a == nullptr || a->find(feature) == nullptr) return {false, "this JAGE Hub does not use " + std::string(feature)};
            if (feature == "contract" || h.lists(feature)) return {true, {}};
            return {false, needs_engine(feature)};
        }
        case Standing::BeforeHub:
            if (floor) return {true, {}};
            return {false, needs_engine("contract")};
        case Standing::OlderMajor:
            if (floor) return {true, {}};
            return {false, "this JAGE Hub no longer speaks contract " + std::to_string(h.major)};
        case Standing::NewerMajor:
            if (floor) return {true, {}};
            return {false, "needs a newer JAGE Hub"};
        case Standing::DoesNotStart: return {false, "does not start on this system"};
    }
    return {false, "does not start on this system"};
}

std::string check_members(const FeatureSpec& spec, const j::Value& value) {
    for (const Member& m : spec.members) {
        const std::size_t comma = m.type.find(',');
        const std::string base = m.type.substr(0, comma);
        const bool nullable = m.type.find("or null") != std::string::npos;
        std::vector<const j::Value*> found;
        std::size_t missing = 0;
        values_at(value, path_steps(m.path), found, missing);
        if (missing != 0 && !m.added) return "no member " + m.path;
        for (const j::Value* v : found) {
            if (v->is_null() && nullable) continue;
            const std::string got = type_of(*v);
            if (got != base && !(base == "number" && got == "integer")) return m.path + " is " + got + ", not " + m.type;
        }
    }
    return {};
}

std::string engines_path(std::string_view state) { return platform::join(state, "engines.json"); }

bool read_cached_handshake(std::string_view state, std::string_view commit, std::string_view manifest_sha256, Handshake& out) {
    if (commit.empty() || manifest_sha256.empty()) return false;
    const j::Value doc = read_engines(state);
    // a newer Hub's file reads as empty: its records may mean something else
    if (newer_engines_file(doc)) return false;
    for (const j::Value& e : doc.find("engines")->as_array()) {
        if (e.type() != j::Type::Object || string_member(e, "commit") != commit) continue;
        if (string_member(e, "manifest_sha256") != manifest_sha256) return false;
        const j::Value* h = e.find("handshake");
        if (h == nullptr || !handshake_from_json(*h, out)) return false;
        clean_identity(out);
        return true;
    }
    return false;
}

bool write_cached_handshake(std::string_view state, std::string_view commit, std::string_view manifest_sha256, const Handshake& h) {
    if (h.reading == Reading::DoesNotStart || commit.empty() || manifest_sha256.empty()) return false;
    return edit_engines(state, [&](j::Array& list) {
        std::erase_if(list, [&](const j::Value& e) { return e.type() != j::Type::Object || string_member(e, "commit") == commit; });
        j::Object o;
        o.emplace_back("commit", j::Value(commit));
        o.emplace_back("manifest_sha256", j::Value(manifest_sha256));
        o.emplace_back("handshake", handshake_json(h));
        list.emplace_back(std::move(o));
    });
}

bool forget_cached_handshake(std::string_view state, std::string_view commit) {
    return edit_engines(state, [&](j::Array& list) {
        std::erase_if(list, [&](const j::Value& e) { return e.type() != j::Type::Object || string_member(e, "commit") == commit; });
    });
}

std::string command_text(std::string_view program, std::span<const std::string> args) {
    std::string text = word_quoted(program);
    for (const std::string& a : args) text += " " + word_quoted(a);
    return text;
}

void log_child_stderr(std::string_view text, std::size_t max_chars) {
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        const std::string line_text = clean_line(trimmed(text.substr(start, end - start)), max_chars);
        std::string_view subsystem, message;
        if (!line_text.empty() && split_subsystem(line_text, subsystem, message)) core::emit(core::Severity::Warning, subsystem, message);
        else if (!line_text.empty()) core::emit(core::Severity::Warning, "hub", line_text);
        start = end + 1;
    }
}

int query_limit(const Limits& limits, std::string_view feature, const Params& p) {
    if ((feature == "doctor" && !p.finding.empty()) || feature == "new" || feature == "package.remove" || (feature == "package.cache" && !p.name.empty()) ||
        feature == "module.remove" || (feature == "module.prune" && !p.dry_run))
        return limits.fix_ms;
    if (feature == "package.search" || feature == "package.outdated" || feature == "package.info.name" || feature == "module.licence" || (feature == "doctor" && !p.offline))
        return limits.feed_ms;
    return limits.query_ms;
}

namespace {
// Windows reads a variable's name without regard to case.
bool android_serial(std::string_view name) {
#if defined(_WIN32)
    constexpr std::string_view kName = "ANDROID_SERIAL";
    return name.size() == kName.size() && std::equal(name.begin(), name.end(), kName.begin(), [](char a, char b) { return (a >= 'a' && a <= 'z' ? static_cast<char>(a - 'a' + 'A') : a) == b; });
#else
    return name == "ANDROID_SERIAL";
#endif
}
}  // namespace

QueryRun run_with_limit(std::string_view program, std::span<const std::string> args, int limit_ms, std::string_view working_directory, const Limits& limits,
                        const std::function<bool()>& keep, bool without_android_serial) {
    QueryRun r;
    std::vector<std::string_view> words(args.begin(), args.end());
    platform::Process p;
    // a device list asks the device ANDROID_SERIAL names, so the child's environment is without it
    std::vector<std::pair<std::string, std::string>> own;
    if (without_android_serial)
        for (const std::string& name : platform::environment_names())
            if (std::string value; !android_serial(name) && platform::get_env(name, value)) own.emplace_back(name, std::move(value));
    // a missing program fails at exec in the child on POSIX, which reads as exit 127: it is no start
    if (!platform::is_absolute(program) || !platform::exists(program) || !p.start(platform::ProgramClass::Engine, program, words, working_directory, true, own, platform::ProcessTree::Whole, without_android_serial)) return r;
    r.started = true;
    p.close_stdin();
    const std::int64_t deadline = platform::monotonic_ns() + std::int64_t{limit_ms} * 1'000'000;
    const std::int64_t drain_ns = std::int64_t{limits.drain_ms} * 1'000'000;
    std::int64_t ended_ns = 0;
    bool out_open = true, err_open = true;
    while (out_open || err_open) {
        const std::int64_t now = platform::monotonic_ns();
        if (now >= deadline) break;
        // a process the child started may hold a pipe after the child ended: read it for the drain only
        if (ended_ns == 0 && !p.running()) ended_ns = now;
        if (ended_ns != 0 && now - ended_ns >= drain_ns) break;
        if (out_open && !p.read(r.out, 10)) out_open = false;
        if (err_open && !p.read_stderr(r.err, out_open ? 0 : 10)) err_open = false;
        if (r.out.size() > limits.output_bytes || r.err.size() > limits.output_bytes) {
            r.overflow = true;
            p.kill();
            (void)p.wait(5000);
            return r;
        }
        if (keep && !keep()) {
            r.cancelled = true;
            p.kill();
            (void)p.wait(5000);
            return r;
        }
    }
    if (p.running()) {
        const std::int64_t left_ms = std::max<std::int64_t>(0, (deadline - platform::monotonic_ns()) / 1'000'000);
        (void)p.wait(static_cast<int>(left_ms));
    }
    if (p.running()) {
        r.timed_out = true;
        p.kill();
        (void)p.wait(5000);
        return r;
    }
    const int code = p.wait(0);
    r.signal = p.term_signal();
    r.exit_code = r.signal != 0 ? -1 : code;
    return r;
}

std::string run_directory(std::string_view state) {
    const std::string dir = platform::join(state, "run");
    std::vector<platform::FileInfo> left;
    if (platform::list_directory(dir, left))
        for (const platform::FileInfo& e : left) (void)(e.directory && !e.link ? platform::remove_directory(platform::join(dir, e.name)) : platform::remove_file(platform::join(dir, e.name)));
    return platform::create_private_directories(dir) ? dir : std::string();
}

EngineClient::EngineClient(std::string program, Limits limits, std::string working_directory)
    : program_(std::move(program)), limits_(limits), working_directory_(std::move(working_directory)) {}

std::string EngineClient::program_of(std::string_view home, std::string_view commit) {
    return platform::join(platform::join(platform::join(platform::join(home, commit), "engine"), "bin"), kProgram);
}

std::string EngineClient::manifest_sha256(std::string_view home, std::string_view commit) {
    std::vector<std::uint8_t> bytes;
    const std::string engine = platform::join(platform::join(home, commit), "engine");
    const std::string manifest = platform::join(engine, build::kArchiveNames.manifest);
    if (!platform::read_file(manifest, bytes)) return {};
    return core::sha256(std::span<const std::uint8_t>(bytes)).hex();
}

void EngineClient::note(std::string line) const {
    if (ran_.size() >= kRanKept) ran_.erase(ran_.begin(), ran_.begin() + static_cast<std::ptrdiff_t>(ran_.size() - kRanKept + 1));
    ran_.push_back(std::move(line));
}

const Handshake& EngineClient::handshake(const std::atomic<bool>* stop) {
    Handshake h;
    const std::function<bool()> keep = stop == nullptr ? std::function<bool()>() : [stop] { return !stop->load(); };
    const std::vector<std::string> contract_line = {"contract", "--json"};
    const QueryRun r = run_with_limit(program_, contract_line, limits_.query_ms, working_directory_, limits_, keep);
    note(command_text(program_, contract_line));
    const std::size_t tail_chars = count(limits_.tail_chars);
    h.output = clean_tail(r.out + r.err, tail_chars);
    const std::string seconds = std::to_string(limits_.query_ms / 1000);
    if (!r.started) {
        h.why = "cannot start " + program_;
    } else if (r.cancelled) {
        h.why = "jage contract was cancelled";
    } else if (r.overflow) {
        h.why = "jage contract printed more than " + std::to_string(limits_.output_bytes) + " bytes";
    } else if (r.timed_out) {
        h.why = "jage contract gave no answer within " + seconds + " s";
    } else if (r.signal != 0) {
        h.why = "jage contract ended by signal " + std::to_string(r.signal);
    } else if (r.exit_code == 0) {
        j::Value v;
        j::ParseError error;
        const j::Value* contract = nullptr;
        const j::Value* engine = nullptr;
        if (j::parse(r.out, v, error) && v.type() == j::Type::Object) {
            contract = v.find("contract");
            engine = v.find("engine");
        }
        const j::Value* major = contract != nullptr && contract->type() == j::Type::Object ? contract->find("major") : nullptr;
        const j::Value* minor = contract != nullptr && contract->type() == j::Type::Object ? contract->find("minor") : nullptr;
        const bool floor = major != nullptr && minor != nullptr && major->type() == j::Type::Int && minor->type() == j::Type::Int &&
                           engine != nullptr && engine->type() == j::Type::Object && engine->find("version") != nullptr &&
                           engine->find("version")->type() == j::Type::String && engine->find("commit") != nullptr &&
                           engine->find("commit")->type() == j::Type::String;
        if (floor) {
            h.reading = Reading::Contract;
            h.major = major->as_int();
            h.minor = minor->as_int();
            h.version = string_member(*engine, "version");
            h.commit = string_member(*engine, "commit");
            h.system = string_member(*engine, "system");
            h.profile = string_member(*engine, "profile");
            if (const j::Value* f = v.find("features"); f != nullptr && f->type() == j::Type::Array)
                for (const j::Value& e : f->as_array())
                    if (e.type() == j::Type::String) h.features.push_back(e.as_string());
            clean_identity(h);
            h.output.clear();
        } else {
            h.why = "jage contract answered without the members every engine with the contract prints";
        }
    } else if (r.exit_code == 2) {
        const std::vector<std::string> version_line = {"version"};
        const QueryRun v = run_with_limit(program_, version_line, limits_.query_ms, working_directory_, limits_, keep);
        note(command_text(program_, version_line));
        if (v.started && !v.overflow && !v.timed_out && v.signal == 0 && v.exit_code == 0) {
            h.reading = Reading::BeforeHub;
            h.version_text = clean_line(first_line(v.out), tail_chars);
            h.output.clear();
        } else {
            h.output = clean_tail(r.out + r.err + v.out + v.err, tail_chars);
            h.why = v.cancelled  ? "jage version was cancelled"
                    : v.overflow ? "jage version printed more than " + std::to_string(limits_.output_bytes) + " bytes"
                    : v.timed_out ? "jage version gave no answer within " + seconds + " s"
                    : v.signal != 0 ? "jage version ended by signal " + std::to_string(v.signal)
                                    : "jage contract exits 2 and jage version exits " + std::to_string(v.exit_code);
        }
    } else {
        h.why = "jage contract exits " + std::to_string(r.exit_code);
    }
    if (h.reading == Reading::DoesNotStart && !r.cancelled) core::emit(core::Severity::Warning, "hub", program_ + " does not start on this system: " + h.why);
    handshake_ = std::move(h);
    return handshake_;
}

const Handshake& EngineClient::handshake_cached(std::string_view state, std::string_view commit, std::string_view manifest_sha256, const std::atomic<bool>* stop) {
    Handshake cached;
    if (read_cached_handshake(state, commit, manifest_sha256, cached)) {
        handshake_ = std::move(cached);
        return handshake_;
    }
    (void)handshake(stop);
    (void)write_cached_handshake(state, commit, manifest_sha256, handshake_);
    return handshake_;
}

void EngineClient::use_handshake(Handshake h) { handshake_ = std::move(h); }

Failure EngineClient::build(std::string_view feature, const Params& p, std::vector<std::string>& args, std::string& why) const {
    args.clear();
    const Gate g = hub::gate(handshake_, feature);
    if (!g.offered) {
        why = g.sentence;
        return Failure::Closed;
    }
    if (standing(handshake_) != Standing::Speaks) {
        if (dashed(p.folder)) {
            why = "a project folder cannot begin with -: " + clean_line(p.folder, count(limits_.tail_chars));
            return Failure::Refused;
        }
        args = {"editor", p.folder};
        return Failure::None;
    }
    const ContractAdapter* a = adapter_for(handshake_.major);
    std::string refusal;
    if (a == nullptr || !a->line(feature, p, args, refusal)) {
        args.clear();
        if (!refusal.empty()) {
            why = clean_line(refusal, count(limits_.tail_chars));
            return Failure::Refused;
        }
        why = "this JAGE Hub does not use " + std::string(feature);
        return Failure::Closed;
    }
    return Failure::None;
}

std::vector<std::string> EngineClient::line(std::string_view feature, const Params& p, std::string& why) const {
    std::vector<std::string> args;
    if (build(feature, p, args, why) != Failure::None) args.clear();
    return args;
}

Answer EngineClient::defect(std::string_view feature, const std::string& command_line) const {
    Answer a;
    a.failure = Failure::Defect;
    a.command_line = command_line;
    a.sentence = "engine " + handshake_.version + " did not accept " + std::string(feature) + " (contract " + std::to_string(handshake_.major) + "." +
                 std::to_string(handshake_.minor) + ")";
    core::emit(core::Severity::Error, "hub", a.sentence + ": " + command_line);
    return a;
}

Answer EngineClient::query(std::string_view feature, const Params& p, const std::atomic<bool>* stop) const {
    Answer a;
    const ContractAdapter* adapter = adapter_for(handshake_.major);
    const FeatureSpec* spec = adapter != nullptr ? adapter->find(feature) : nullptr;
    std::vector<std::string> args;
    std::string why;
    if (const Failure f = build(feature, p, args, why); f != Failure::None) {
        a.failure = f;
        a.sentence = why;
        return a;
    }
    if (spec == nullptr || spec->kind != CallKind::Query) {
        a.failure = Failure::Broken;
        a.sentence = std::string(feature) + " is no query of contract " + std::to_string(handshake_.major);
        return a;
    }
    a.command_line = command_text(program_, args);
    note(a.command_line);
    const int limit = query_limit(limits_, feature, p);
    const QueryRun r = run_with_limit(program_, args, limit, working_directory_, limits_, stop == nullptr ? std::function<bool()>() : [stop] { return !stop->load(); }, feature == "devices");
    const std::size_t tail_chars = count(limits_.tail_chars);
    log_stderr(r.err, tail_chars);
    const std::string engine = "engine " + handshake_.version;
    a.started = r.started;
    if (!r.started) {
        a.failure = Failure::Broken;
        a.sentence = "cannot start " + program_;
    } else if (r.cancelled) {
        a.failure = Failure::Cancelled;
        a.sentence = std::string(feature) + " was cancelled";
        return a;
    } else if (r.overflow) {
        a.failure = Failure::Broken;
        a.sentence = engine + " printed more than " + std::to_string(limits_.output_bytes) + " bytes for " + std::string(feature);
    } else if (r.timed_out) {
        a.failure = Failure::Broken;
        a.sentence = engine + " gave no answer to " + std::string(feature) + " within " + std::to_string(limit / 1000) + " s";
    } else if (r.signal != 0) {
        a.failure = Failure::Broken;
        a.sentence = engine + " ended " + std::string(feature) + " by signal " + std::to_string(r.signal);
    } else if (r.exit_code == 1) {
        a.failure = Failure::Refused;
        a.sentence = clean_line(last_line(r.out), tail_chars);
        if (a.sentence.empty()) a.sentence = engine + " refused " + std::string(feature) + " without a sentence";
    } else if (r.exit_code == 2) {
        return defect(feature, a.command_line);
    } else if (r.exit_code != 0) {
        a.failure = Failure::Broken;
        a.sentence = engine + " ended " + std::string(feature) + " with exit code " + std::to_string(r.exit_code);
    } else {
        j::ParseError error;
        if (!j::parse(r.out, a.value, error)) {
            a.failure = Failure::Broken;
            a.sentence = engine + " printed no JSON for " + std::string(feature) + ": " + clean_line(error.message, tail_chars);
        } else if (const std::string bad = check_members(*spec, a.value); !bad.empty()) {
            a.failure = Failure::Broken;
            a.sentence = engine + " answered " + std::string(feature) + " outside contract " + std::to_string(handshake_.major) + "." +
                         std::to_string(handshake_.minor) + ": " + bad;
        }
    }
    if (!a.ok() && a.failure != Failure::Refused) core::emit(core::Severity::Warning, "hub", a.sentence + ": " + a.command_line);
    return a;
}

bool EngineClient::operation(std::string_view feature, const Params& p, std::string title, platform::OperationDesc& out, std::string& why) const {
    const ContractAdapter* adapter = adapter_for(handshake_.major);
    const FeatureSpec* spec = adapter != nullptr ? adapter->find(feature) : nullptr;
    std::vector<std::string> args;
    if (build(feature, p, args, why) != Failure::None) return false;
    if (spec == nullptr || spec->kind != CallKind::Operation) {
        why = std::string(feature) + " is no operation of contract " + std::to_string(handshake_.major);
        return false;
    }
    if (!platform::is_absolute(program_)) {
        why = "cannot start " + program_;
        return false;
    }
    out.title = std::move(title);
    out.program_class = platform::ProgramClass::Engine;
    out.program = program_;
    out.args = std::move(args);
    out.group = spec->group;
    return true;
}

std::uint64_t EngineClient::start(platform::Operations& ops, std::string_view feature, const Params& p, std::string title, std::string& why) const {
    platform::OperationDesc desc;
    if (!operation(feature, p, std::move(title), desc, why)) return 0;
    std::vector<std::string> words = desc.args;
    words.emplace_back("--progress");
    std::string text = command_text(program_, words);
    note(text);
    const std::uint64_t id = ops.start(desc, why);
    if (id != 0) {
        if (started_.size() >= kRanKept) started_.erase(started_.begin());
        started_.emplace_back(id, std::move(text));
    }
    return id;
}

Answer EngineClient::finished(std::string_view feature, const platform::OperationState& state) const {
    Answer a;
    const ContractAdapter* adapter = adapter_for(handshake_.major);
    const FeatureSpec* spec = adapter != nullptr ? adapter->find(feature) : nullptr;
    const std::size_t tail_chars = count(limits_.tail_chars);
    for (const auto& [id, text] : started_)
        if (id == state.id) a.command_line = text;
    if (a.command_line.empty()) a.command_line = clean_line(state.title, tail_chars);
    switch (state.stage) {
        case platform::OperationState::Stage::Running:
            a.failure = Failure::Broken;
            a.sentence = "\"" + clean_line(state.title, tail_chars) + "\" is still running";
            return a;
        case platform::OperationState::Stage::Cancelled:
            a.failure = Failure::Cancelled;
            a.sentence = clean_line(state.error, tail_chars);
            return a;
        case platform::OperationState::Stage::Failed:
            if (state.exit_code == 2) return defect(feature, a.command_line);
            a.failure = state.exit_code == 1 ? Failure::Refused : Failure::Broken;
            a.sentence = clean_line(state.error, tail_chars);
            if (a.failure == Failure::Broken) core::emit(core::Severity::Warning, "hub", a.sentence + ": " + a.command_line);
            return a;
        case platform::OperationState::Stage::Succeeded: break;
    }
    j::Object record;
    record.emplace_back("ok", j::Value(true));
    record.emplace_back("result", state.result);
    record.emplace_back("seconds", j::Value(state.seconds));
    a.value = j::Value(std::move(record));
    if (spec == nullptr) {
        a.failure = Failure::Broken;
        a.sentence = std::string(feature) + " is no operation of contract " + std::to_string(handshake_.major);
    } else if (const std::string bad = check_members(*spec, a.value); !bad.empty()) {
        a.failure = Failure::Broken;
        a.sentence = "engine " + handshake_.version + " answered " + std::string(feature) + " outside contract " + std::to_string(handshake_.major) + "." +
                     std::to_string(handshake_.minor) + ": " + bad;
        core::emit(core::Severity::Warning, "hub", a.sentence + ": " + a.command_line);
    }
    return a;
}

Answer EngineClient::install_export_before_contract(std::string_view platform, const std::function<bool()>& keep) const {
    Answer a;
    const std::size_t tail_chars = count(limits_.tail_chars);
    if (standing(handshake_) != Standing::BeforeHub) {
        a.failure = Failure::Closed;
        a.sentence = "engine " + handshake_.version + " speaks the contract: its export install is the operation export.install.progress";
        return a;
    }
    if (platform.empty() || dashed(platform)) {
        a.failure = Failure::Refused;
        a.sentence = "a platform cannot begin with -: " + clean_line(platform, tail_chars);
        return a;
    }
    const std::vector<std::string> args = {"export", "install", std::string(platform)};
    a.command_line = command_text(program_, args);
    note(a.command_line);
    const QueryRun r = run_with_limit(program_, args, limits_.fix_ms, working_directory_, limits_, keep);
    log_stderr(r.err, tail_chars);
    const std::string engine = "engine " + clean_line(handshake_.version_text, 200);
    const std::string what = "export install " + clean_word(platform);
    if (!r.started) {
        a.failure = Failure::Broken;
        a.sentence = "cannot start " + program_;
    } else if (r.cancelled) {
        a.failure = Failure::Cancelled;
        a.sentence = std::string(build::kProgressStopped);
    } else if (r.overflow) {
        a.failure = Failure::Broken;
        a.sentence = engine + " printed more than " + std::to_string(limits_.output_bytes) + " bytes for " + what;
    } else if (r.timed_out) {
        a.failure = Failure::Broken;
        a.sentence = engine + " did not end " + what + " within " + std::to_string(limits_.fix_ms / 1000) + " s";
    } else if (r.signal != 0) {
        a.failure = Failure::Broken;
        a.sentence = engine + " ended " + what + " by signal " + std::to_string(r.signal);
    } else if (r.exit_code != 0) {
        a.failure = r.exit_code == 1 ? Failure::Refused : Failure::Broken;
        a.sentence = clean_line(last_line(r.out), tail_chars);
        if (a.sentence.empty()) a.sentence = engine + " ended " + what + " with exit code " + std::to_string(r.exit_code);
    } else {
        a.value = j::Value(j::Object{{"line", j::Value(clean_line(last_line(r.out), tail_chars))}});
    }
    if (!a.ok() && a.failure != Failure::Refused && a.failure != Failure::Cancelled) core::emit(core::Severity::Warning, "hub", a.sentence + ": " + a.command_line);
    return a;
}

std::uint32_t EngineClient::open_editor(std::string_view folder, std::string_view created_from, std::int64_t started_at_ms, std::string& why) const {
    Params p;
    p.folder = std::string(folder);
    p.created_from = std::string(created_from);
    p.started_at_ms = started_at_ms;
    std::vector<std::string> args;
    if (build("editor", p, args, why) != Failure::None) return 0;
    const ContractAdapter* a = standing(handshake_) == Standing::Speaks ? adapter_for(handshake_.major) : nullptr;
    for (const std::string_view flag : {std::string_view("editor.created-from"), std::string_view("editor.started-at")}) {
        const bool wanted = flag == "editor.created-from" ? !created_from.empty() : started_at_ms >= 0;
        std::vector<std::string> extra;
        std::string refusal;
        if (wanted && a != nullptr && handshake_.lists(flag) && a->line(flag, p, extra, refusal)) args.insert(args.end(), extra.begin(), extra.end());
    }
    if (!platform::is_absolute(program_)) {
        why = "cannot start " + program_;
        return 0;
    }
    std::vector<std::string_view> words(args.begin(), args.end());
    note(command_text(program_, args));
    const std::uint32_t pid = platform::launch_detached(platform::ProgramClass::Engine, program_, words);
    if (pid == 0) why = "cannot start " + program_;
    return pid;
}

}  // namespace jage::hub
