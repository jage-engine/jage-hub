#include "self_update.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <span>
#include <utility>

#include "code_files.hpp"
#include "engine_client.hpp"
#include "identity.hpp"
#include "packaging.hpp"
#include "public_source.hpp"
#include "release_source.hpp"
#include "settings.hpp"
#include "jage/assets/http.hpp"
#include "jage/build/archive_names.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/zip.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/sha256.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/platform/tls.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;
namespace cs = build::codesign;
using build::HubListingEntry;

constexpr std::string_view kStateFormat = "jage-hub-state";
constexpr std::uint64_t kMaxStateBytes = std::uint64_t{4} << 20;
constexpr std::uint64_t kMaxLogTail = std::uint64_t{1} << 20;
constexpr std::size_t kLogLines = 20;
constexpr int kLockTries = 50;       // 20 ms each: a writer of state.json holds the lock for one read and one write
constexpr int kBackLockTries = 500;  // the way back waits up to 10 s, so it never leaves current at a version that did not confirm
constexpr std::size_t kMaxRows = 16; // failed and held keep their newest rows
constexpr int kServiceTries = 100;   // download requests in one call while each continues the last
constexpr std::int64_t kPendingSlackS = 60;

std::string hubs_folder(std::string_view home) { return platform::join(home, std::string(build::kHubFolder)); }
std::string state_file(std::string_view home) { return platform::join(hubs_folder(home), std::string(build::kHubState)); }

std::string str(const j::Value& v, const char* key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

std::uint64_t u64(const j::Value& v, const char* key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Int && m->as_int() > 0 ? static_cast<std::uint64_t>(m->as_int()) : 0;
}

const j::Value* object_member(const j::Value& v, const char* key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Object ? m : nullptr;
}

j::Array* array_member(j::Value& v, const char* key) {
    j::Value* m = v.find(key);
    if (m == nullptr || m->type() != j::Type::Array) {
        v.set(key, j::Value(j::Array{}));
        m = v.find(key);
    }
    return &m->as_array();
}

j::Value empty_state() {
    return j::Value(j::Object{{"format", j::Value(kStateFormat)}, {"version", j::Value(std::int64_t{1})}, {"source", j::Value("")}, {"installed", j::Value(j::Array{})},
                              {"pending", j::Value(nullptr)}, {"confirmed", j::Value(nullptr)}, {"failed", j::Value(j::Array{})}});
}

bool trusted(const std::vector<build::HubKey>& keys, std::string_view id) {
    return std::any_of(keys.begin(), keys.end(), [&](const build::HubKey& k) { return k.id == id; });
}

bool in_rows(const j::Value& state, const char* list, std::string_view version, std::string_view commit) {
    const j::Value* f = state.type() == j::Type::Object ? state.find(list) : nullptr;
    if (f == nullptr || f->type() != j::Type::Array) return false;
    return std::any_of(f->as_array().begin(), f->as_array().end(), [&](const j::Value& r) { return str(r, "version") == version && str(r, "commit") == commit; });
}

bool failed_entry(const j::Value& state, const HubListingEntry& e) { return in_rows(state, "failed", e.hub_version, e.hub_commit); }

// the newest rows of a list, so state.json stays far below its read limit
void keep_newest(j::Array& rows) {
    if (rows.size() > kMaxRows) rows.erase(rows.begin(), rows.end() - static_cast<std::ptrdiff_t>(kMaxRows));
}

// a Hub version names its folder: SemVer with build metadata, nothing a path could misread
bool version_word(std::string_view v) {
    bool valid = false;
    (void)build::compare_engine_versions(v, v, valid);
    return valid && !v.empty() && v.size() <= 96 && v != build::kHubCurrent &&
           std::all_of(v.begin(), v.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+'; });
}

// the number the running Hub had at its source: its row's, when the row (or state.json for a row without one) names that source
std::uint64_t recorded_sequence(const j::Value& state, const RunningHub& running, std::string_view source_location) {
    const j::Value* rows = state.type() == j::Type::Object ? state.find("installed") : nullptr;
    if (source_location.empty() || rows == nullptr || rows->type() != j::Type::Array) return 0;
    for (const j::Value& r : rows->as_array()) {
        if (str(r, "version") != running.version || str(r, "commit") != running.commit) continue;
        const std::string from = str(r, "source");
        if (from == source_location || (from.empty() && str(state, "source") == source_location)) return u64(r, "sequence");
    }
    return 0;
}

// the highest number of a version left by hand at this source: nothing at or below it is offered
std::uint64_t held_floor(const j::Value& state, std::string_view source_location) {
    const j::Value* rows = state.type() == j::Type::Object ? state.find("held") : nullptr;
    std::uint64_t floor = 0;
    if (rows != nullptr && rows->type() == j::Type::Array)
        for (const j::Value& r : rows->as_array())
            if (str(r, "source") == source_location) floor = std::max(floor, u64(r, "sequence"));
    return floor;
}

bool held_entry(const j::Value& state, const HubListingEntry& e, std::string_view source_location) {
    const std::uint64_t floor = held_floor(state, source_location);
    return in_rows(state, "held", e.hub_version, e.hub_commit) || (floor > 0 && e.sequence <= floor);
}

std::string hex_of(const std::vector<std::uint8_t>& bytes) { return core::sha256(std::span<const std::uint8_t>(bytes)).hex(); }

// the lock of the group hub, waited for as long as one write of another process takes
bool lock_waiting(std::string_view home, platform::FileLock& lock, std::string_view what, std::string& error, int tries = kLockTries) {
    for (int i = 0; i < tries; ++i) {
        bool busy = false;
        if (lock_hub_group(home, lock, what, error, &busy)) return true;
        if (!busy) return false;
        platform::sleep_ns(20'000'000);
    }
    return false;
}

std::uint64_t file_size(std::string_view path) {
    platform::FileInfo info;
    return platform::stat(path, info) && !info.directory ? info.size : 0;
}

// the last lines hub.log gained after `offset`, cleaned
std::vector<std::string> log_since(std::string_view state, std::uint64_t offset) {
    std::vector<std::uint8_t> bytes;
    const std::string file = log_path(state);
    // a window's start moves hub.log aside, so a log shorter than before is read from its start
    if (file_size(file) < offset) offset = 0;
    if (!platform::read_file_bounded(file, offset + kMaxLogTail, bytes) || bytes.size() <= offset) return {};
    const std::string text(bytes.begin() + static_cast<std::ptrdiff_t>(offset), bytes.end());
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        if (end > start) lines.push_back(clean_line(std::string_view(text).substr(start, end - start), 400));
        start = end + 1;
    }
    if (lines.size() > kLogLines) lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(kLogLines));
    return lines;
}

bool report(StepSink* sink, std::string_view step, std::uint64_t done, std::uint64_t total, std::string& error) {
    if (sink == nullptr || sink->step(step, done, total)) return true;
    error = std::string(build::kProgressStopped);
    return false;
}

bool cancelled(const std::atomic<bool>* cancel) { return cancel != nullptr && cancel->load(); }

// a download's reports as steps of the update
class StepReports final : public build::ProgressSink {
public:
    explicit StepReports(StepSink* sink) : sink_(sink) {}
    bool report(std::string_view step, std::uint64_t done, std::uint64_t total) override { return sink_ == nullptr || sink_->step(step, done, total); }
private:
    StepSink* sink_;
};

// a folder feed's archive: read with the size its listing names
bool fetch_from_folder(const build::FeedSource& source, const HubListingEntry& e, std::vector<std::uint8_t>& bytes, std::string& error) {
    const std::string file = platform::join(platform::join(source.location, std::string(build::kHubFolder)), e.file);
    if (!platform::read_file_bounded(file, e.size, bytes)) {
        error = "the JAGE Hub listing names " + file + (platform::exists(file) ? ", which is larger than the listing says" : ", which does not read");
        return false;
    }
    return true;
}

std::string header_of(const assets::http::Response& res, std::string_view name) {
    for (const assets::http::Header& h : res.headers)
        if (h.name == name) return h.value;
    return {};
}

// a strong validator the service sent, which If-Range may carry back
std::string strong_etag(std::string_view tag) {
    const bool clean = tag.size() >= 2 && tag.size() <= 200 && tag.front() == '"' && tag.back() == '"' &&
                       std::all_of(tag.begin(), tag.end(), [](char c) { return c > 0x20 && c < 0x7f; });
    return clean ? std::string(tag) : std::string();
}

void drop_partial(const std::string& partial, std::vector<std::uint8_t>& have, std::string& etag) {
    have.clear();
    etag.clear();
    (void)platform::remove_file(partial);
    (void)platform::remove_file(partial + ".etag");
}

// a feed service's archive with the token and pin of its feed, continued from the partial file where the service answers ranges, never through a redirect
bool fetch_from_service(const UpdateSetup& setup, const build::FeedSource& source, const HubListingEntry& e, const std::string& partial, StepSink* sink,
                        const std::atomic<bool>* cancel, std::vector<std::uint8_t>& bytes, std::string& error) {
    if (!build::check_feed_url(source.location, error)) return false;
    if (source.location.starts_with("https://") && !platform::tls_available()) {
        error = std::string(kNoHttpsSentence);
        return false;
    }
    std::string token, access_pin;
    if (!build::read_feed_token(source, platform::wall_ns() / 1'000'000'000, token, access_pin, nullptr, error)) return false;
    if (!source.pin.empty() && !access_pin.empty() && source.pin != access_pin) {
        error = "the pin of feed " + source.name + " differs from the pin of its access file " + source.token_file;
        return false;
    }
    std::vector<std::uint8_t> have;
    std::string etag;
    if (platform::exists(partial) && (!platform::read_file_bounded(partial, e.size, have) || have.size() >= e.size)) drop_partial(partial, have, etag);
    if (!have.empty()) {
        (void)platform::read_text(partial + ".etag", etag);
        etag = strong_etag(etag);
    }
    namespace http = assets::http;
    const std::string path = "/v1/hub/" + e.file, step = "download JAGE Hub " + e.hub_version;
    const std::int64_t limit_ns = setup.request_limit_ms * 1'000'000;
    const std::string limit_text = std::to_string(setup.request_limit_ms / 1000) + " s";
    bool retried = false;
    for (int attempt = 0; attempt < kServiceTries; ++attempt) {
        http::Options o;
        o.bearer = token;
        o.tls_pin = source.pin.empty() ? access_pin : source.pin;
        o.timeout_ms = static_cast<int>(std::min<std::int64_t>(setup.request_limit_ms, kRequestLimitMs));
        o.connect_timeout_ms = 10000;
        // a service that ignores the range answers 200 with the whole file, which then replaces the partial one
        o.max_response_bytes = e.size;
        const bool ranged = !have.empty();
        if (ranged) {
            o.headers.push_back(http::Header{"Range", "bytes=" + std::to_string(have.size()) + "-"});
            if (!etag.empty()) o.headers.push_back(http::Header{"If-Range", etag});
        }
        bool stopped = false, over = false;
        const std::uint64_t base = have.size();
        const std::int64_t started = platform::monotonic_ns();
        o.on_body = [&](std::uint64_t received, std::uint64_t) {
            if (cancelled(cancel) || (sink != nullptr && !sink->step(step, std::min(e.size, (ranged ? base : 0) + received), e.size))) stopped = true;
            else if (platform::monotonic_ns() - started >= limit_ns) over = true;
            return !stopped && !over;
        };
        http::Response res;
        const bool ok = http::request("GET", source.location + path, {}, res, o);
        const bool timed_out = over || (!ok && !stopped && !res.tls_failed && platform::monotonic_ns() - started >= limit_ns);
        const std::string range = header_of(res, "content-range");
        if (res.status == 206 && ranged && range != "bytes " + std::to_string(base) + "-" + std::to_string(e.size - 1) + "/" + std::to_string(e.size)) {
            // another piece than the one asked for: nothing of it is kept, and the file is asked for whole once
            drop_partial(partial, have, etag);
            if (!retried) { retried = true; continue; }
            error = "the feed service " + source.location + " answers a range of " + path + " with " + (range.empty() ? std::string("no Content-Range") : "Content-Range " + clean_line(range, 80)) + ": refused";
            return false;
        }
        if (res.status == 206 && !ranged) { error = "the feed service " + source.location + " answers " + path + " with a piece (206) to a request for the whole file: refused"; return false; }
        if (ranged && res.status >= 400 && res.status < 500 && res.status != 401) {
            // a range the service cannot serve (416, or the file changed): the partial file goes, and the file is asked for whole once
            drop_partial(partial, have, etag);
            if (!retried) { retried = true; continue; }
        }
        if (res.status == 200 || res.status == 206) {
            if (res.status == 200) have.clear();
            if (have.size() + res.body.size() > e.size) { drop_partial(partial, have, etag); error = "the feed service " + source.location + " sends more than the listing's " + std::to_string(e.size) + " bytes for " + path + ": refused"; return false; }
            have.insert(have.end(), res.body.begin(), res.body.end());
            etag = strong_etag(header_of(res, "etag"));
            if (!have.empty() && have.size() < e.size) {
                (void)platform::write_file(partial, have);
                if (etag.empty()) (void)platform::remove_file(partial + ".etag");
                else (void)platform::write_text(partial + ".etag", etag);
            }
        }
        if (stopped) { error = cancelled(cancel) ? std::string("cancelled") : std::string(build::kProgressStopped); return false; }
        if (!ok) {
            if (res.tls_failed) { error = "the feed service " + source.location + " answers with a certificate that does not verify (untrusted, or not the pinned one): refused"; return false; }
            // a service that continues where the last request ended is asked again at once
            if (timed_out && res.status == 206 && have.size() > base) continue;
            const std::string kept = std::to_string(have.size()) + " of " + std::to_string(e.size) + " bytes stay in " + partial;
            if (timed_out)
                error = "the feed service " + source.location + " did not send " + path + " within " + limit_text + ", the time this JAGE Hub's HTTP client gives one request: " + kept +
                        (res.status == 200 && ranged ? std::string(", and the service ignores ranges, so the next update starts again from the start")
                                                     : std::string(", and the next update asks the service to continue there"));
            else
                error = "the feed service " + source.location + " does not answer " + path + " in full: " + kept + ", and the next update asks the service to continue there";
            return false;
        }
        if (res.status >= 300 && res.status < 400) { error = "the feed service " + source.location + " answers " + path + " with a redirect (" + std::to_string(res.status) + "): a JAGE Hub download follows none"; return false; }
        if (res.status == 401) { error = "the feed service " + source.location + " refused the access token of " + source.token_file + ": it is unknown or expired, ask for a new one"; return false; }
        if (res.status != 200 && res.status != 206) { error = "the feed service " + source.location + " answered " + std::to_string(res.status) + " for " + path; return false; }
        bytes = std::move(have);
        (void)platform::remove_file(partial);
        (void)platform::remove_file(partial + ".etag");
        return true;
    }
    error = "the feed service " + source.location + " sent " + path + " in more than " + std::to_string(kServiceTries) + " pieces of " + limit_text + " each: " + std::to_string(have.size()) +
            " of " + std::to_string(e.size) + " bytes stay in " + partial + " for the next update";
    return false;
}

// the package's files below `folder`: only paths of the signed manifest, each checked again, nothing else of the archive
bool unpack(const std::vector<std::uint8_t>& bytes, const build::HubManifest& m, const std::string& folder, std::string& error) {
    auto tree = std::make_shared<build::ZipTree>();
    if (!tree->open_bytes(bytes, "", error)) return false;
    const std::string prefix = std::string(build::kHubFolder) + "/";
    for (const std::string_view meta : {build::kArchiveNames.manifest, build::kArchiveNames.signature}) {
        std::vector<std::uint8_t> data;
        if (!tree->read(meta, data) || !platform::write_file(platform::join(folder, std::string(meta)), data)) { error = "cannot write " + platform::join(folder, std::string(meta)); return false; }
    }
    for (const build::ExportFile& f : m.files) {
        std::string rel, why;
        if (!f.path.starts_with(prefix) || !platform::fold_relative(std::string_view(f.path).substr(prefix.size()), rel, why)) { error = "the manifest names " + f.path + ", which is no path below the Hub's folder"; return false; }
        if (build::kArchiveNames.meta(rel)) { error = "the manifest names " + f.path + ", the name of its own signed manifest: refused"; return false; }
        platform::FileInfo info;
        std::vector<std::uint8_t> data;
        if (!tree->stat(f.path, info) || info.size != f.size || !tree->read(f.path, data) || data.size() != f.size || hex_of(data) != f.sha256) {
            error = f.path + " is not the file its signed manifest names";
            return false;
        }
        const std::string to = platform::join(folder, rel);
        if (!platform::create_directories(std::string(platform::parent_path(to))) || !platform::write_file(to, data) || (f.executable && !platform::set_executable(to))) {
            error = "cannot write " + to;
            return false;
        }
    }
    // the console program of a macOS Hub is a link into its bundle, which no manifest lists
    const std::string bundle_program = prefix + std::string(build::kHubBundleProgram), program = prefix + build::hub_program_name();
    const auto listed = [&](const std::string& p) { return std::any_of(m.files.begin(), m.files.end(), [&](const build::ExportFile& f) { return f.path == p; }); };
    if (m.system.starts_with("macos") && listed(bundle_program) && !listed(program)) {
        const std::string link = platform::join(folder, build::hub_program_name());
        if (!platform::create_directories(std::string(platform::parent_path(link))) || !platform::create_symlink("../" + std::string(build::kHubBundleProgram), link)) {
            error = "cannot make the link " + link;
            return false;
        }
    }
    return true;
}

std::string signer_text(const cs::Report& r) {
    return r.signer + " (issued by " + (r.issuer.empty() ? std::string("no one named") : r.issuer) + ", key " + r.key.substr(0, 16) + (r.team.empty() ? std::string() : ", team " + r.team) + ")";
}


// what the signed manifest of `folder` says: its version and its executable files by relative path below the Hub's folder. A version the vendor's
// bundle installed holds no manifest: its folder names the version.
bool manifest_facts(const std::string& folder, std::string& version, std::vector<std::string>& executables, std::string& error) {
    std::string text, why;
    build::HubManifest m;
    const std::string file = platform::join(folder, std::string(build::kArchiveNames.manifest));
    if (!platform::exists(file)) { version = std::string(platform::file_name(folder)); return true; }
    if (!platform::read_text(file, text) || !build::read_hub_manifest(text, m, why)) { error = "the new JAGE Hub's manifest does not read" + (why.empty() ? std::string() : ": " + why); return false; }
    version = m.hub_version;
    const std::string prefix = std::string(build::kHubFolder) + "/";
    for (const build::ExportFile& f : m.files)
        if (f.executable && f.path.starts_with(prefix)) executables.push_back(f.path.substr(prefix.size()));
    return true;
}

// the string of `key` in a bundle's Info.plist in its XML form; empty when the key stands there never or twice
std::string plist_string(std::string_view text, std::string_view key) {
    const std::string name = "<key>" + std::string(key) + "</key>";
    constexpr std::string_view kOpen = "<string>", kClose = "</string>";
    std::size_t at = text.find(name);
    if (at == std::string_view::npos || text.find(name, at + 1) != std::string_view::npos) return {};
    at = text.find_first_not_of(" \t\r\n", at + name.size());
    if (at == std::string_view::npos || !text.substr(at).starts_with(kOpen)) return {};
    at += kOpen.size();
    const std::size_t end = text.find(kClose, at);
    return end == std::string_view::npos ? std::string() : std::string(text.substr(at, end - at));
}

// macOS: the bundle verified strict and deep with the vendor's signer; no code beside it, and the console program a link into it
bool check_macos(const std::string& folder, const OwnPlatform& own, const VerifyCode& verify, std::string& note, std::string& error) {
    const std::string bundle = platform::join(folder, std::string(build::kHubBundle));
    if (!platform::is_directory(bundle)) { error = "the new JAGE Hub holds no " + std::string(build::kHubBundle) + ", while this one is vendor-signed: refused"; return false; }
    cs::Report r;
    std::string why;
    if (!verify(bundle, cs::Kind::AppleBundle, r, why)) { error = "the new JAGE Hub's platform signature does not verify: " + why; return false; }
    if (!same_vendor(own.report, r, true, why)) { error = why; return false; }
    // the sealed bundle is JAGE Hub, and the version its package names
    std::string plist, version;
    std::vector<std::string> executables;
    if (!manifest_facts(folder, version, executables, error)) return false;
    (void)platform::read_text(platform::join(bundle, "Contents/Info.plist"), plist);
    const std::string identifier = plist_string(plist, "CFBundleIdentifier"), sealed_version = plist_string(plist, "JageHubVersion");
    if (identifier != kBundleIdentifier) {
        error = "the new JAGE Hub's bundle is " + (identifier.empty() ? std::string("one without an identifier") : clean_word(identifier)) + ", not " + std::string(kBundleIdentifier) + ": refused";
        return false;
    }
    if (sealed_version.empty() || sealed_version != version) {
        error = "the new JAGE Hub's bundle is version " + (sealed_version.empty() ? std::string("unknown") : clean_word(sealed_version)) + ", and its package names " + clean_word(version) + ": refused";
        return false;
    }
    std::vector<TreeEntry> entries;
    if (!walk(folder, {}, entries)) { error = "cannot list " + folder; return false; }
    const std::string sealed = std::string(build::kHubBundle) + "/", program = platform::resolved_path(platform::join(folder, std::string(build::kHubBundleProgram)));
    for (const TreeEntry& e : entries) {
        if (e.rel.starts_with(sealed)) continue;
        const std::string path = platform::join(folder, e.rel);
        if (e.link) {
            if (e.rel == build::hub_program_name() && !program.empty() && platform::resolved_path(path) == program) continue;
            error = "the new JAGE Hub carries the link " + e.rel + " outside " + std::string(build::kHubBundle) + ", which is not its console program's link into the bundle: refused";
            return false;
        }
        if (std::find(executables.begin(), executables.end(), e.rel) != executables.end() || mach_o(head_of(path))) {
            error = "the new JAGE Hub carries " + e.rel + ", code outside its sealed " + std::string(build::kHubBundle) + ": refused";
            return false;
        }
    }
    note = "signed by " + signer_text(r) + ", nothing executable outside " + std::string(build::kHubBundle);
    return true;
}

// Windows: every program and library of the folder with the vendor's Authenticode signer
bool check_windows(const std::string& folder, const OwnPlatform& own, const VerifyCode& verify, std::string& note, std::string& error) {
    for (const std::string_view needed : {build::kHubWindowProgram, std::string_view("bin/jage-hub.exe")})
        if (!platform::exists(platform::join(folder, needed))) { error = "the new JAGE Hub holds no " + std::string(needed) + ", while this one is vendor-signed: refused"; return false; }
    std::vector<TreeEntry> entries;
    if (!walk(folder, {}, entries)) { error = "cannot list " + folder; return false; }
    std::size_t checked = 0;
    std::string signer, unknown;
    for (const TreeEntry& e : entries) {
        const std::string path = platform::join(folder, e.rel);
        if (e.link) { error = "the new JAGE Hub carries the link " + e.rel + ": refused"; return false; }
        const std::array<std::uint8_t, 4> h = head_of(path);
        if (!pe_name(e.rel) && !pe_head(h)) continue;
        cs::Report r;
        std::string why;
        if (!verify(path, cs::Kind::WindowsImage, r, why)) { error = "the new JAGE Hub's " + e.rel + " carries no valid Authenticode signature: " + why; return false; }
        if (!same_vendor(own.report, r, false, why)) { error = e.rel + ": " + why; return false; }
        signer = signer_text(r);
        if (r.revocation != cs::Revocation::Good && unknown.empty()) unknown = e.rel + ": " + (r.revocation_reason.empty() ? std::string(cs::revocation_name(r.revocation)) : r.revocation_reason);
        ++checked;
    }
    note = "signed by " + signer + ", " + std::to_string(checked) + " programs and libraries checked, revocation " + (unknown.empty() ? std::string("good") : "unknown (" + unknown + ")");
    return true;
}

}  // namespace

RunningHub running_hub() { return RunningHub{std::string(hub_version()), std::string(hub_build_commit()), std::string(core::build_platform())}; }

UpdateSetup update_setup(std::string_view state, std::string_view home) {
    UpdateSetup s;
    s.home = std::string(home);
    s.state = std::string(state);
    s.running = running_hub();
    s.keys = build::trusted_hub_keys();
    const j::Value settings = read_settings(state);
    s.channel = str(settings, "channel") == "nightly" ? "nightly" : "stable";
    s.source = str(settings, "source");
    std::string seam;
    const bool test_update = !build::hub_keys_compiled() && build::engine_in_build_tree() && platform::get_env("JAGE_HUB_TEST_SELF_UPDATE", seam) && seam == "1";
    s.build_folder = hub_from_build_folder() && !test_update;
    s.platform_check = own_platform_check();
    return s;
}

PlatformCheck own_platform_check() {
    return [](const std::string& folder, std::string& note, std::string& error) {
        const std::string system(core::build_platform());
        const VerifyCode verify = [](std::string_view path, cs::Kind kind, cs::Report& r, std::string& why) { return cs::verify(path, kind, r, why); };
        return platform_check_against(own_platform_signature(system, verify), system, !build::hub_keys_compiled() && build::engine_in_build_tree(), verify)(folder, note, error);
    };
}

OwnPlatform own_platform_signature(std::string_view system, const VerifyCode& verify) {
    OwnPlatform own;
    std::string path = platform::executable_path();
    cs::Kind kind = cs::Kind::WindowsImage;
    if (system.starts_with("macos")) {
        const std::size_t at = path.find(".app/Contents/MacOS/");
        if (at != std::string::npos) path.resize(at + 4);
        kind = at == std::string::npos ? cs::Kind::AppleCode : cs::Kind::AppleBundle;
    } else if (!system.starts_with("windows")) {
        own.why = std::string(system) + " carries no platform signature";
        return own;
    }
    if (!verify(path, kind, own.report, own.why)) {
        own.state = OwnSignature::Unreadable;
        own.why = path + ": " + own.why;
        return own;
    }
    own.state = vendor_signed(own.report) ? OwnSignature::Vendor : OwnSignature::NotVendor;
    if (own.state == OwnSignature::NotVendor) own.why = path + " is signed by " + (own.report.signer.empty() ? std::string("no vendor") : own.report.signer);
    return own;
}

bool read_update_state(std::string_view home, j::Value& out, std::string& error) {
    out = empty_state();
    const std::string file = state_file(home);
    if (!platform::exists(file)) return true;
    std::vector<std::uint8_t> bytes;
    j::Value v;
    j::ParseError perror;
    if (!platform::read_file_bounded(file, kMaxStateBytes, bytes) || !j::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), v, perror)) {
        error = file + " does not read as JSON";
        return false;
    }
    const j::Value* installed = v.type() == j::Type::Object ? v.find("installed") : nullptr;
    if (str(v, "format") != kStateFormat || installed == nullptr || installed->type() != j::Type::Array) { error = file + " is no " + std::string(kStateFormat); return false; }
    const j::Value* version = v.find("version");
    if (version == nullptr || version->type() != j::Type::Int || version->as_int() != 1) { error = file + " is of a version this JAGE Hub does not know: update JAGE Hub"; return false; }
    out = std::move(v);
    return true;
}

bool write_update_state(std::string_view home, const j::Value& state, std::string& error) {
    const std::string file = state_file(home), temp = platform::temp_sibling(file);
    if (!platform::create_directories(hubs_folder(home)) || !platform::write_text(temp, j::write(state)) || !platform::replace_file(temp, file)) {
        (void)platform::remove_file(temp);
        error = "cannot write " + file;
        return false;
    }
    return true;
}

bool lock_hub_group(std::string_view home, platform::FileLock& lock, std::string_view what, std::string& error, bool* held) {
    const std::string locks = platform::join(home, "locks"), file = platform::join(locks, "hub.lock");
    bool busy = false;
    if (held != nullptr) *held = false;
    if (!platform::create_directories(locks) || !lock.acquire(file, &busy)) {
        if (held != nullptr) *held = busy;
        std::string note;
        (void)platform::FileLock::read_note(file, note);
        error = busy ? "another JAGE Hub operation runs in " + std::string(home) + (note.empty() ? std::string() : ": " + clean_line(note, 200)) : "cannot lock " + file;
        return false;
    }
    (void)lock.write_note(std::string(what) + ", process " + std::to_string(platform::current_process_id()));
    return true;
}

bool choose_update(const build::HubListing& listing, const j::Value& state, const UpdateSetup& setup, std::string_view source_location, std::uint64_t& running_sequence,
                   HubListingEntry& out, std::string& reason) {
    running_sequence = 0;
    bool listed_self = false;
    for (const HubListingEntry& e : listing.files)
        if (e.hub_commit == setup.running.commit && e.system == setup.running.system) {
            running_sequence = std::max(running_sequence, e.sequence);
            listed_self = true;
        }
    // pruned from the listing: the number this home recorded when it installed the running Hub from this source
    if (!listed_self) running_sequence = recorded_sequence(state, setup.running, source_location);
    const HubListingEntry* best = nullptr;
    bool untrusted = false, failed = false, held = false;
    for (const HubListingEntry& e : listing.files) {
        if (e.system != setup.running.system || (setup.channel != "nightly" && e.channel != "stable")) continue;
        if (!trusted(setup.keys, e.key)) { untrusted = true; continue; }
        if (failed_entry(state, e)) { failed = true; continue; }
        if (held_entry(state, e, source_location)) { held = true; continue; }
        if (best == nullptr || e.sequence > best->sequence) best = &e;
    }
    if (best == nullptr) {
        reason = "the listing offers no JAGE Hub for " + setup.running.system + " on the " + setup.channel + " channel" +
                 (untrusted ? std::string(" signed with a Hub key this JAGE Hub trusts") : std::string()) + (failed ? std::string(" that did not fail to start here") : std::string()) +
                 (held ? std::string(" above the version left with hub use") : std::string());
        return false;
    }
    bool valid = false;
    const int order = build::compare_engine_versions(best->hub_version, setup.running.version, valid);
    if (best->sequence <= running_sequence || best->hub_commit == setup.running.commit) {
        reason = "JAGE Hub " + setup.running.version + " is the newest the listing offers";
        return false;
    }
    if (!valid || order < 0) {
        reason = "the listing's newest JAGE Hub " + best->hub_version + (valid ? " is lower than " + setup.running.version + ": no update goes down" : std::string(" is no SemVer: refused"));
        return false;
    }
    out = *best;
    return true;
}

bool check_update(const UpdateSetup& setup, build::FeedSource& source, CheckResult& out, std::string& error) {
    out = CheckResult{};
    j::Value state;
    if (!read_update_state(setup.home, state, error)) return false;
    std::vector<build::FeedSource> feeds;
    if (!build::read_feed_sources(setup.home, feeds, error)) return false;
    std::vector<build::FeedSource> tries;
    const std::string recorded = str(state, "source");
    if (!setup.source.empty()) {
        const auto it = std::find_if(feeds.begin(), feeds.end(), [&](const build::FeedSource& f) { return f.name == setup.source; });
        if (it == feeds.end()) { error = "hub settings names the source " + clean_word(setup.source) + ", which is no configured feed: feed list names them"; return false; }
        tries.push_back(*it);
    } else if (!recorded.empty()) {
        const auto it = std::find_if(feeds.begin(), feeds.end(), [&](const build::FeedSource& f) { return build::feed_location(f.location) == recorded; });
        if (it != feeds.end()) tries.push_back(*it);
        else { error = "JAGE Hub was installed from " + clean_line(recorded, 200) + ", which is no configured feed now: feed add names it again, or hub settings source=<feed> names another"; return false; }
    } else {
        tries = feeds;
    }
    if (tries.empty()) { out.reason = "no feed is configured: nothing is read"; return true; }
    std::string unread;
    build::HubListing listing;
    for (const build::FeedSource& f : tries) {
        bool none = false;
        std::string why;
        const PublicSource ours = public_source();
        const bool released = ours.there() && is_public_source(setup.home, f.location);
        if ((released && !refresh_hub_list(setup.home, ours.location, none, why)) || (!none && !build::read_hub_listing(setup.home, f, true, listing, none, why))) {
            // a named or recorded source answers for itself; of the configured feeds, the next one is asked
            if (tries.size() == 1 || why.find("older JAGE Hub listing") != std::string::npos) { error = library_sentence(why); return false; }
            unread += (unread.empty() ? "" : "; ") + clean_line(library_sentence(why), 400);
            continue;
        }
        if (none) continue;
        source = f;
        out.source_name = f.name;
        out.source_location = build::feed_location(f.location);
        out.listed = true;
        break;
    }
    if (!out.listed) {
        out.reason = (tries.size() == 1 ? "the feed " + clean_line(tries.front().location, 200) + " holds no JAGE Hub listing" : std::string("no configured feed lists a JAGE Hub")) +
                     (unread.empty() ? std::string() : " (" + unread + ")");
        return true;
    }
    out.generation = listing.generation;
    out.expires = listing.expires;
    if (!build::hub_listing_current(listing, out.source_location, error)) return false;
    out.offered = choose_update(listing, state, setup, out.source_location, out.running_sequence, out.offer, out.reason);
    if (!out.offered) return true;
    std::vector<std::string> problems;
    std::string why;
    for (const EngineRow& r : engine_rows(setup.state, setup.home, problems, why)) {
        const Handshake& h = r.handshake;
        if (h.reading != Reading::Contract || (h.major >= out.offer.contract_min && h.major <= out.offer.contract_max)) continue;
        out.engines_outside.push_back(engine_name(r) + " speaks contract " + std::to_string(h.major) + ", which JAGE Hub " +
                                      clean_word(out.offer.hub_version) + " does not: its editor still opens, and Use, Verify and Remove stay");
    }
    return true;
}

bool fetch_update(const UpdateSetup& setup, const build::FeedSource& source, const HubListingEntry& entry, StepSink* sink, const std::atomic<bool>* cancel, ReadyHub& out,
                  std::string& error, const std::vector<std::string>& engines_outside) {
    out = ReadyHub{};
    if (setup.build_folder) { error = std::string(kBuildFolderSentence); return false; }
    if (entry.system != setup.running.system) { error = "the listing entry " + entry.file + " is for " + entry.system + ", this JAGE Hub runs on " + setup.running.system; return false; }
    if (!trusted(setup.keys, entry.key)) { error = "the listing entry " + entry.file + " is signed with the Hub key " + entry.key + ", which this JAGE Hub does not trust"; return false; }
    if (!build::feed_file_name_valid(entry.file)) { error = "the JAGE Hub listing names the file " + clean_word(entry.file) + ", which is not in its folder"; return false; }
    const std::string downloads = platform::join(setup.home, "downloads");
    if (!platform::create_private_directories(downloads)) { error = "cannot make " + downloads + " a folder of its owner alone"; return false; }
    const std::string file = platform::join(downloads, entry.file);
    const std::string step = "download JAGE Hub " + entry.hub_version;
    std::vector<std::uint8_t> bytes;
    if (!report(sink, step, 0, entry.size, error)) return false;
    const PublicSource ours = public_source();
    const bool released = ours.there() && is_public_source(setup.home, source.location);
    if (released) {
        StepReports reports(sink);
        if (!bring_hub_file(setup.home, ours.location, entry, &reports, cancel, error)) return false;
    }
    const auto taken = [&] { if (released) drop_hub_file(setup.home, entry); };
    if (build::is_feed_url(source.location) ? !fetch_from_service(setup, source, entry, file + ".partial", sink, cancel, bytes, error) : !fetch_from_folder(source, entry, bytes, error)) { taken(); return false; }
    taken();
    if (cancelled(cancel)) { error = "cancelled"; return false; }
    if (!report(sink, step, entry.size, entry.size, error)) return false;
    if (bytes.size() != entry.size || hex_of(bytes) != entry.sha256) { error = "the feed " + clean_line(source.location, 200) + " holds " + entry.file + " with another size or SHA-256 than its JAGE Hub listing names"; return false; }
    if (!platform::write_file(file, bytes)) { error = "cannot write " + file; return false; }
    const auto discard = [&] { (void)platform::remove_file(file); };
    // the archive's own signature with a trusted Hub key, its kind, then every file against its manifest
    if (!report(sink, "verify JAGE Hub " + entry.hub_version, 0, 0, error)) { discard(); return false; }
    build::HubManifest m;
    std::string key;
    std::vector<std::string> mismatches;
    if (!build::verify_hub_archive(file, m, key, mismatches, error)) { discard(); return false; }
    if (!mismatches.empty()) { error = entry.file + " does not match its signed manifest: " + clean_line(mismatches.front(), 400) + (mismatches.size() > 1 ? " and " + std::to_string(mismatches.size() - 1) + " more" : std::string()); discard(); return false; }
    if (key != entry.key || !trusted(setup.keys, key)) { error = entry.file + " is signed with the Hub key " + key + ", not with " + entry.key + " its listing entry names: refused"; discard(); return false; }
    if (m.system != setup.running.system) { error = "the JAGE Hub package is for " + m.system + ", this JAGE Hub runs on " + setup.running.system; discard(); return false; }
    if (m.hub_version != entry.hub_version || m.hub_commit != entry.hub_commit || m.channel != entry.channel) { error = entry.file + " is another release than its listing entry names: refused"; discard(); return false; }
    if (!version_word(m.hub_version)) { error = entry.file + " names the version " + clean_word(m.hub_version) + ", which is no folder name of a JAGE Hub: refused"; discard(); return false; }
    // the bytes unpacked are the ones the signed listing names
    if (!platform::read_file_bounded(file, entry.size, bytes) || bytes.size() != entry.size || hex_of(bytes) != entry.sha256) { error = file + " changed while it was checked: refused"; discard(); return false; }
    discard();
    std::string proof(build::kProofManifest);
    const std::string dest = platform::join(hubs_folder(setup.home), m.hub_version);
    const std::string partial = platform::join(hubs_folder(setup.home), "." + m.hub_version + ".partial-" + std::to_string(platform::current_process_id()));
    if (!report(sink, "unpack JAGE Hub " + entry.hub_version, 0, 0, error)) return false;
    if (platform::exists(dest)) {
        build::InstalledHub x;
        std::string why;
        std::vector<std::string> differ;
        if (!build::verify_hub(setup.home, m.hub_version, x, differ, why) || x.manifest.hub_commit != m.hub_commit || !differ.empty()) {
            error = "JAGE Hub " + m.hub_version + " is installed in " + dest + " already, " + (why.empty() ? (differ.empty() ? "of another commit" : "with files that differ from its manifest") : why) +
                    ": jage-hub-package remove " + m.hub_version + " takes it away";
            return false;
        }
        // the signature takes the place of the hash its setup recorded; a vendor's bundle stays its own proof
        if (x.proof == build::kProofSetup && !build::take_signature(x, bytes, entry.file, error)) return false;
        if (x.proof == build::kProofBundle) proof = x.proof;
    } else {
        (void)platform::remove_directory(partial);
        if (!platform::create_directories(partial)) { error = "cannot make " + partial; return false; }
        if (!unpack(bytes, m, partial, error)) { (void)platform::remove_directory(partial); return false; }
    }
    // the platform's own signature of the unpacked programs, before anything is in place
    const std::string checked = platform::exists(dest) ? dest : partial;
    if (!report(sink, "check the platform signature of JAGE Hub " + entry.hub_version, 0, 0, error)) { (void)platform::remove_directory(partial); return false; }
    if (setup.platform_check && !setup.platform_check(checked, out.platform_note, error)) { (void)platform::remove_directory(partial); return false; }
    // the rename and its record under the lock of the group hub, which every writer of the home's Hub takes
    platform::FileLock lock;
    if (!lock_waiting(setup.home, lock, "hub update", error)) { (void)platform::remove_directory(partial); return false; }
    if (platform::exists(partial)) {
        std::string why;
        const bool placed = !platform::exists(dest) && platform::rename(partial, dest, &why);
        (void)platform::remove_directory(partial);
        if (!placed) { error = "cannot put JAGE Hub " + m.hub_version + " in place" + (why.empty() ? std::string(": " + dest + " came meanwhile") : ": " + why); return false; }
    }
    j::Value state;
    if (!read_update_state(setup.home, state, error)) return false;
    j::Array& installed = *array_member(state, "installed");
    std::erase_if(installed, [&](const j::Value& r) { return str(r, "version") == m.hub_version; });
    installed.emplace_back(j::Object{{"version", j::Value(m.hub_version)}, {"commit", j::Value(m.hub_commit)}, {"sequence", j::Value(entry.sequence)}, {"window", j::Value(m.window)},
                                     {"proof", j::Value(proof)}, {"source", j::Value(build::feed_location(source.location))}});
    std::sort(installed.begin(), installed.end(), [](const j::Value& a, const j::Value& b) { return str(a, "version") < str(b, "version"); });
    out.version = m.hub_version;
    out.commit = m.hub_commit;
    out.key = key;
    out.folder = dest;
    out.sequence = entry.sequence;
    out.source = build::feed_location(source.location);
    out.engines_outside = engines_outside;
    state.set("ready", ready_json(out));
    return write_update_state(setup.home, state, error);
}

namespace {

// why a ready version would not be an update now: lower, not above the running Hub's number from its source, held, failed, damaged
bool ready_order_holds(const UpdateSetup& setup, const j::Value& state, const ReadyHub& r, std::string& why) {
    bool valid = false;
    const int order = build::compare_engine_versions(r.version, setup.running.version, valid);
    if (!version_word(r.version) || !valid || order < 0) { why = "it is lower than the running " + setup.running.version; return false; }
    const std::uint64_t running = recorded_sequence(state, setup.running, r.source);
    if (r.sequence == 0 || r.sequence <= running) { why = "its number " + std::to_string(r.sequence) + " is not above the running one's " + std::to_string(running); return false; }
    if (in_rows(state, "failed", r.version, r.commit)) { why = "it failed to start here"; return false; }
    if (in_rows(state, "held", r.version, r.commit) || r.sequence <= held_floor(state, r.source)) { why = "it was left with hub use"; return false; }
    return true;
}

ReadyHub ready_of(const UpdateSetup& setup, const j::Value& r) {
    ReadyHub out;
    out.version = str(r, "version");
    out.commit = str(r, "commit");
    out.key = str(r, "key");
    out.source = str(r, "source");
    out.sequence = u64(r, "sequence");
    out.platform_note = str(r, "platform");
    if (const j::Value* lines = r.find("engines_outside"); lines != nullptr && lines->type() == j::Type::Array)
        for (const j::Value& l : lines->as_array())
            if (l.type() == j::Type::String) out.engines_outside.push_back(clean_line(l.as_string(), 400));
    out.folder = version_word(out.version) ? platform::join(hubs_folder(setup.home), out.version) : std::string();
    return out;
}

// a switch of another process: its watch still runs while its process lives and its time has not passed
bool switch_runs(const j::Value& state, std::int64_t watch_ms, std::string& who) {
    const j::Value* p = object_member(state, "pending");
    if (p == nullptr) return false;
    const std::uint64_t pid = u64(*p, "pid");
    const std::int64_t at = static_cast<std::int64_t>(u64(*p, "at")), now = platform::wall_ns() / 1'000'000'000;
    if (pid == 0 || pid == platform::current_process_id() || !platform::process_alive(static_cast<std::uint32_t>(pid))) return false;
    if (now > at + watch_ms / 1000 + kPendingSlackS) return false;
    who = "a switch to JAGE Hub " + clean_word(str(*p, "version")) + " runs (process " + std::to_string(pid) + ")";
    return true;
}

std::string launched_program(const ReadyHub& ready, const std::string& system, NewHubFace face) {
    // a macOS Hub starts the program inside its sealed bundle, the one its platform check verified
    if (system.starts_with("macos")) {
        const std::string bundled = platform::join(ready.folder, std::string(build::kHubBundleProgram));
        if (platform::exists(bundled)) return bundled;
    }
#if defined(_WIN32)
    // the console twin would hand over to the window program and end at once, which the watch would read as a failed start
    if (const std::string window = platform::join(ready.folder, std::string(build::kHubWindowProgram)); face == NewHubFace::Window && platform::exists(window)) return window;
#else
    (void)face;
#endif
    return build::hub_program_in(ready.folder);
}

}  // namespace

bool ready_update(const UpdateSetup& setup, ReadyHub& out) {
    out = ReadyHub{};
    j::Value state;
    std::string error;
    if (!read_update_state(setup.home, state, error)) return false;
    const j::Value* r = object_member(state, "ready");
    if (r == nullptr) return false;
    out = ready_of(setup, *r);
    if (out.version.empty() || out.folder.empty() || (out.version == setup.running.version && out.commit == setup.running.commit)) return false;
    std::string why;
    if (!ready_order_holds(setup, state, out, why)) return false;
    return platform::is_directory(out.folder) && platform::exists(launched_program(out, setup.running.system, NewHubFace::Console));
}

bool ready_still_good(const UpdateSetup& setup, const ReadyHub& ready, std::string& why) {
    j::Value state;
    if (!read_update_state(setup.home, state, why)) return false;
    if (!ready_order_holds(setup, state, ready, why)) return false;
    build::InstalledHub x;
    std::vector<std::string> differ;
    std::string error;
    if (!build::verify_hub(setup.home, ready.version, x, differ, error)) { why = "it does not verify: " + error; return false; }
    if (x.manifest.hub_commit != ready.commit) { why = "its folder holds commit " + clean_word(x.manifest.hub_commit) + ", not " + clean_word(ready.commit); return false; }
    if (!differ.empty()) { why = "it differs from its signed manifest: " + clean_line(differ.front(), 400); return false; }
    std::string note;
    if (setup.platform_check && !setup.platform_check(ready.folder, note, error)) { why = error; return false; }
    return true;
}

bool apply_update(const UpdateSetup& setup, NewHubFace face, bool busy, ApplyResult& out, std::string& error) {
    out = ApplyResult{};
    if (setup.build_folder) { error = std::string(kBuildFolderSentence); return false; }
    // an install, a module or another Hub operation of this home: their locks are held while they write
    for (const char* group : {"engine", "module"}) {
        const std::string file = platform::join(platform::join(setup.home, "locks"), std::string(group) + ".lock");
        platform::FileLock probe;
        bool held = false;
        if (platform::exists(file) && !probe.acquire(file, &held) && held) {
            std::string note;
            (void)platform::FileLock::read_note(file, note);
            error = "no update is applied while an operation runs: " + (note.empty() ? std::string(group) + " operation" : clean_line(note, 200));
            return false;
        }
    }
    if (busy) { error = "no update is applied while an operation runs: let it end, then Restart to update"; return false; }
    ReadyHub ready;
    if (!ready_update(setup, ready)) { error = "no JAGE Hub version is ready: jage-hub hub update downloads one"; return false; }
    const std::string previous_folder = platform::join(hubs_folder(setup.home), setup.running.version);
    if (!platform::is_directory(previous_folder)) {
        error = "JAGE Hub " + setup.running.version + " is not installed in " + setup.home + ", so there would be no way back: install it with jage-hub-package install first";
        return false;
    }
    // the waiting version is looked at again: it may have waited for days
    std::string stale;
    const bool good = ready_still_good(setup, ready, stale);
    std::array<std::uint8_t, 16> random{};
    if (!platform::secure_random(random)) { error = "the system gave no random bytes for the update's token"; return false; }
    out.token.clear();
    for (const std::uint8_t b : random) {
        constexpr char kHex[] = "0123456789abcdef";
        out.token += kHex[b >> 4];
        out.token += kHex[b & 15];
    }
    out.version = ready.version;
    out.previous = setup.running.version;
    const std::uint64_t log_offset = file_size(log_path(setup.state));
    {
        platform::FileLock lock;
        if (!lock_waiting(setup.home, lock, "hub update: switch to " + ready.version, error)) return false;
        j::Value state;
        if (!read_update_state(setup.home, state, error)) return false;
        std::string who;
        if (switch_runs(state, setup.watch_ms, who)) { error = "no second switch starts while " + who + ": let it end"; return false; }
        const j::Value* now_ready = object_member(state, "ready");
        if (now_ready == nullptr || str(*now_ready, "version") != ready.version || str(*now_ready, "commit") != ready.commit) {
            error = "the ready JAGE Hub changed while it was checked: Restart to update again";
            return false;
        }
        if (!good) {
            state.set("ready", j::Value(nullptr));
            (void)write_update_state(setup.home, state, error);
            core::emit(core::Severity::Warning, "hub", "update: JAGE Hub " + ready.version + " waited as ready and is not applied: " + stale);
            error = "JAGE Hub " + ready.version + " waited as ready and is not applied, " + stale + ": the next check takes what the source offers";
            return false;
        }
        state.set("pending", j::Value(j::Object{{"version", j::Value(ready.version)}, {"commit", j::Value(ready.commit)}, {"previous", j::Value(out.previous)},
                                                {"token", j::Value(out.token)}, {"source", j::Value(ready.source)}, {"sequence", j::Value(ready.sequence)},
                                                {"pid", j::Value(static_cast<std::uint64_t>(platform::current_process_id()))},
                                                {"at", j::Value(static_cast<std::uint64_t>(platform::wall_ns() / 1'000'000'000))}}));
        state.set("confirmed", j::Value(nullptr));
        if (!write_update_state(setup.home, state, error)) return false;
        build::InstalledHub used;
        std::string why;
        if (!build::use_hub_locked(setup.home, ready.version, used, why)) {
            // the selection still names the running Hub; state.json is read again, as the switch may have written the version's row
            if (read_update_state(setup.home, state, error)) {
                state.set("pending", j::Value(nullptr));
                (void)write_update_state(setup.home, state, error);
            }
            error = "cannot make JAGE Hub " + ready.version + " current: " + why;
            return false;
        }
    }
    const std::string program = launched_program(ready, setup.running.system, face);
    const std::vector<std::string_view> args = face == NewHubFace::Window ? std::vector<std::string_view>{"open", "--after-update", out.token}
                                                                           : std::vector<std::string_view>{"hub", "status", "--after-update", out.token};
    out.pid = platform::launch_detached(platform::ProgramClass::Engine, program, args);
    const std::int64_t until = platform::monotonic_ns() + setup.watch_ms * 1'000'000;
    bool ended = out.pid == 0;
    while (!ended) {
        j::Value state;
        std::string why;
        if (read_update_state(setup.home, state, why) && str(state, "confirmed") == out.token) { out.confirmed = true; break; }
        if (!platform::process_alive(out.pid)) ended = true;
        else if (platform::monotonic_ns() >= until) break;
        else platform::sleep_ns(50'000'000);
    }
    if (out.confirmed) return true;
    out.why = out.pid == 0 ? "it could not be started" : ended ? "it ended before it confirmed" : "it did not confirm within " + std::to_string(setup.watch_ms / 1000) + " s";
    // the way back under the lock, so a late confirmation is refused: the silent new Hub ended, current back, the version recorded as failed
    platform::FileLock lock;
    if (!lock_waiting(setup.home, lock, "hub update: back to " + out.previous, error, kBackLockTries)) return false;
    j::Value state;
    if (!read_update_state(setup.home, state, error)) return false;
    if (str(state, "confirmed") == out.token) { out.confirmed = true; out.why.clear(); return true; }
    if (!ended && out.pid != 0) {
        end_process(out.pid);
        for (int i = 0; i < 100 && platform::process_alive(out.pid); ++i) platform::sleep_ns(50'000'000);
    }
    out.log = log_since(setup.state, log_offset);
    build::InstalledHub used;
    std::string why;
    if (!build::use_hub_locked(setup.home, out.previous, used, why)) { error = "cannot make JAGE Hub " + out.previous + " current again: " + why; return false; }
    if (!read_update_state(setup.home, state, error)) return false;
    // a program that could not be started says nothing about the version: it stays ready for the next try
    if (out.pid != 0) {
        j::Array log;
        for (const std::string& l : out.log) log.emplace_back(l);
        j::Array& failed = *array_member(state, "failed");
        failed.emplace_back(j::Object{{"version", j::Value(ready.version)}, {"commit", j::Value(ready.commit)}, {"sequence", j::Value(ready.sequence)},
                                      {"at", j::Value(platform::wall_ns() / 1'000'000'000)}, {"why", j::Value(out.why)}, {"log", j::Value(std::move(log))}});
        keep_newest(failed);
        state.set("ready", j::Value(nullptr));
    }
    state.set("pending", j::Value(nullptr));
    return write_update_state(setup.home, state, error);
}

bool confirm_update(std::string_view home, std::string_view token, std::string_view version, std::vector<std::string>& removed, std::string& error) {
    removed.clear();
    std::string previous;
    {
        platform::FileLock lock;
        if (!lock_waiting(home, lock, "hub update: confirm " + std::string(version), error)) return false;
        j::Value state;
        if (!read_update_state(home, state, error)) return false;
        const j::Value* pending = object_member(state, "pending");
        if (pending == nullptr || str(*pending, "token") != token || str(*pending, "version") != version) {
            error = "no update to JAGE Hub " + std::string(version) + " waits for its confirmation: its watch switched back already";
            return false;
        }
        previous = str(*pending, "previous");
        const std::string source = str(*pending, "source");
        const std::uint64_t sequence = u64(*pending, "sequence");
        state.set("confirmed", j::Value(std::string(token)));
        state.set("pending", j::Value(nullptr));
        if (const j::Value* r = object_member(state, "ready"); r != nullptr && str(*r, "version") == version) state.set("ready", j::Value(nullptr));
        // the source the running Hub came from follows the update, and a version of it that failed before or was held no longer counts
        if (!source.empty()) state.set("source", j::Value(source));
        for (const char* list : {"failed", "held"})
            std::erase_if(*array_member(state, list), [&](const j::Value& r) {
                return str(r, "version") == version || (sequence > 0 && u64(r, "sequence") > 0 && u64(r, "sequence") <= sequence && (str(r, "source").empty() || str(r, "source") == source));
            });
        if (!write_update_state(home, state, error)) return false;
    }
    std::vector<platform::FileInfo> entries;
    if (!platform::list_directory(hubs_folder(home), entries)) return true;
    for (const platform::FileInfo& e : entries) {
        if (!e.directory || e.link || e.name.starts_with(".") || e.name == build::kHubCurrent || e.name == version || e.name == previous) continue;
        bool was_current = false;
        std::string why;
        if (build::remove_hub(home, e.name, was_current, why)) removed.push_back(e.name);
        else core::emit(core::Severity::Warning, "hub", "after the update, JAGE Hub " + e.name + " stays: " + why);
    }
    return true;
}

bool end_open_switch(std::string_view home, std::string& back, std::string& error) {
    back.clear();
    j::Value state;
    std::string who;
    if (!read_update_state(home, state, error)) return false;
    if (object_member(state, "pending") == nullptr || switch_runs(state, kWatchMs, who)) return true;
    platform::FileLock lock;
    if (!lock_waiting(home, lock, "hub open: back from an open switch", error)) return false;
    if (!read_update_state(home, state, error)) return false;
    const j::Value* pending = object_member(state, "pending");
    if (pending == nullptr || switch_runs(state, kWatchMs, who)) return true;
    const std::string version = str(*pending, "version"), previous = str(*pending, "previous");
    std::string selected;
    if (!build::current_hub(home, selected, error)) return false;
    // the selection moved on by hand, or the switch ended before it was written: only its note is left
    if (selected == version && !version.empty()) {
        build::InstalledHub used;
        if (previous.empty() || !build::use_hub_locked(home, previous, used, error)) {
            error = "JAGE Hub " + clean_word(version) + " did not confirm its start, and " + (previous.empty() ? std::string("no version before it is named") : "JAGE Hub " + clean_word(previous) + " cannot be made current again: " + error);
            return false;
        }
        back = previous;
        if (!read_update_state(home, state, error)) return false;
    }
    state.set("pending", j::Value(nullptr));
    return write_update_state(home, state, error);
}

std::string open_switch_token(std::string_view home, std::string_view version) {
    j::Value state;
    std::string who, error;
    if (!read_update_state(home, state, error)) return {};
    const j::Value* pending = object_member(state, "pending");
    return pending != nullptr && str(*pending, "version") == version && !switch_runs(state, kWatchMs, who) ? str(*pending, "token") : std::string();
}

bool use_version(const UpdateSetup& setup, std::string_view version, build::InstalledHub& out, std::vector<std::string>& held, std::string& error) {
    held.clear();
    if (!build::use_hub(setup.home, version, out, error)) return false;
    std::vector<build::InstalledHub> hubs;
    std::vector<std::string> problems;
    std::string why;
    (void)build::list_hubs(setup.home, hubs, problems, why);
    platform::FileLock lock;
    if (!lock_waiting(setup.home, lock, "hub use " + std::string(version), error)) return false;
    j::Value state;
    if (!read_update_state(setup.home, state, error)) return false;
    // the version chosen by hand is offered again; every newer one stays back until an entry above it appears
    for (const char* list : {"failed", "held"})
        std::erase_if(*array_member(state, list), [&](const j::Value& r) { return str(r, "version") == out.manifest.hub_version && str(r, "commit") == out.manifest.hub_commit; });
    j::Array& rows = *array_member(state, "held");
    const auto row_source = [&](std::string_view v) {
        if (const j::Value* list = state.find("installed"); list != nullptr && list->type() == j::Type::Array)
            for (const j::Value& r : list->as_array())
                if (str(r, "version") == v && !str(r, "source").empty()) return str(r, "source");
        return str(state, "source");
    };
    const auto hold = [&](const std::string& v, const std::string& commit, std::uint64_t sequence, const std::string& source) {
        if (in_rows(state, "held", v, commit)) return;
        rows.emplace_back(j::Object{{"version", j::Value(v)}, {"commit", j::Value(commit)}, {"sequence", j::Value(sequence)}, {"source", j::Value(source)}});
        held.push_back(v);
    };
    for (const build::InstalledHub& x : hubs) {
        if (x.manifest.hub_version == out.manifest.hub_version) continue;
        bool valid = false;
        const int order = build::compare_engine_versions(x.manifest.hub_version, out.manifest.hub_version, valid);
        if (valid && (order > 0 || (order == 0 && x.sequence > out.sequence))) hold(x.manifest.hub_version, x.manifest.hub_commit, x.sequence, row_source(x.manifest.hub_version));
    }
    if (const j::Value* r = object_member(state, "ready"); r != nullptr) {
        if (str(*r, "version") != out.manifest.hub_version) hold(str(*r, "version"), str(*r, "commit"), u64(*r, "sequence"), str(*r, "source"));
        state.set("ready", j::Value(nullptr));
    }
    keep_newest(rows);
    return write_update_state(setup.home, state, error);
}

bool self_check(std::string_view home, std::string& error) {
    std::vector<build::InstalledEngine> engines;
    std::vector<std::string> problems;
    if (build::list_engines(home, engines, problems, error)) return true;
    error = "its home tier does not answer engine list: " + error;
    return false;
}

bool vendor_signed(const cs::Report& r) noexcept { return r.mode == cs::Mode::Release && !r.signer.empty() && r.signer != "ad hoc" && !r.issuer.empty() && !r.key.empty(); }

bool same_vendor(const cs::Report& running, const cs::Report& candidate, bool macos, std::string& why) {
    if (!vendor_signed(candidate)) {
        why = "the new JAGE Hub carries no vendor signature (" + (candidate.signer.empty() ? std::string("none") : candidate.signer) + "), this one is signed by " + signer_text(running);
        return false;
    }
    if (candidate.signer != running.signer || candidate.issuer != running.issuer || candidate.key != running.key || (macos && candidate.team != running.team)) {
        why = "the new JAGE Hub is signed by " + signer_text(candidate) + ", this one by " + signer_text(running) + ": refused";
        return false;
    }
    if (!candidate.timestamped) { why = "the new JAGE Hub's signature carries no secure timestamp: refused"; return false; }
    if (macos && !candidate.notarized) { why = "the new JAGE Hub carries no notarisation ticket: refused"; return false; }
    return true;
}

PlatformCheck platform_check_against(OwnPlatform own, std::string system, bool skip_allowed, VerifyCode verify) {
    return [own = std::move(own), system = std::move(system), skip_allowed, verify = std::move(verify)](const std::string& folder, std::string& note, std::string& error) {
        const bool macos = system.starts_with("macos"), windows = system.starts_with("windows");
        if (!macos && !windows) {
            note = "the platform signature is not compared: " + system + " carries none, the Hub key's signature is the proof";
            return true;
        }
        if (own.state != OwnSignature::Vendor) {
            const std::string what = own.state == OwnSignature::NotVendor ? "carries no vendor signature itself" : "cannot read its own platform signature";
            if (skip_allowed) {
                note = "the platform signature is not compared: this JAGE Hub " + what + " and runs from a build tree without compiled Hub keys (" + own.why + ")";
                core::emit(core::Severity::Info, "hub", "update: " + note);
                return true;
            }
            error = "this JAGE Hub " + what + " (" + own.why + "), so it cannot compare the new version's platform signature with its own: a packaged JAGE Hub takes no update it cannot compare";
            return false;
        }
        return macos ? check_macos(folder, own, verify, note, error) : check_windows(folder, own, verify, note, error);
    };
}

j::Value entry_json(const HubListingEntry& e) {
    return j::Value(j::Object{{"file", j::Value(clean_word(e.file))}, {"version", j::Value(clean_word(e.hub_version))}, {"commit", j::Value(clean_word(e.hub_commit))},
                              {"system", j::Value(clean_word(e.system))}, {"channel", j::Value(e.channel)}, {"sequence", j::Value(e.sequence)}, {"key", j::Value(e.key)},
                              {"bridge", j::Value(e.bridge)}, {"window", j::Value(e.window)}, {"size", j::Value(e.size)},
                              {"contract", j::Value(j::Object{{"min", j::Value(e.contract_min)}, {"max", j::Value(e.contract_max)}})}});
}

j::Value check_json(const CheckResult& r) {
    j::Array outside;
    for (const std::string& s : r.engines_outside) outside.emplace_back(s);
    return j::Value(j::Object{{"source", r.listed ? j::Value(j::Object{{"name", j::Value(r.source_name)}, {"location", j::Value(clean_line(r.source_location, 400))}}) : j::Value(nullptr)},
                              {"generation", j::Value(r.generation)}, {"expires", j::Value(r.expires)}, {"running_sequence", j::Value(r.running_sequence)},
                              {"offer", r.offered ? entry_json(r.offer) : j::Value(nullptr)}, {"engines_outside", j::Value(std::move(outside))},
                              {"reason", r.offered ? j::Value(nullptr) : j::Value(r.reason)}});
}

j::Value ready_json(const ReadyHub& r) {
    j::Array outside;
    for (const std::string& l : r.engines_outside) outside.emplace_back(l);
    return j::Value(j::Object{{"version", j::Value(r.version)}, {"commit", j::Value(r.commit)}, {"sequence", j::Value(r.sequence)}, {"key", j::Value(r.key)},
                              {"source", j::Value(r.source)}, {"platform", j::Value(r.platform_note)}, {"engines_outside", j::Value(std::move(outside))}});
}

}  // namespace jage::hub
