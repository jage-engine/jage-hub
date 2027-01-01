// JAGE Hub packages (docs/development.md, "Packaging"): the kind hub of format version 2, its reader beside
// read_export_manifest, its signature with the Hub keys, the listing hub.json in a feed, the Hub's versions in the home and find_hub.
#include "jage/build/hub_package.hpp"

#include <algorithm>
#include <memory>
#include <set>

#include "json_members.hpp"
#include "hub_internal.hpp"
#include "jage/assets/http.hpp"
#include "jage/build/hub_selection.hpp"
#include "hub_names.hpp"
#include "jage/build/zip.hpp"
#include "jage/core/json.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/secret.hpp"
#include "jage/platform/time.hpp"

namespace jage::build {
namespace {

using core::json::Array;
using core::json::Object;
using core::json::Type;
using core::json::Value;

constexpr std::string_view kManifestFormat = kArchiveNames.format, kListingFormat = "jage-hub-listing";
constexpr std::string_view kViewFormat = "jage-hub-view";
constexpr std::string_view kStateFormat = "jage-hub-state";
constexpr std::string_view kSeenFormat = "jage-hub-feeds-seen";
constexpr std::string_view kNextSignature = "hub.sig.next";
constexpr std::uint64_t kMaxManifestBytes = std::uint64_t{32} << 20;
constexpr std::uint64_t kMaxSignatureBytes = 1024;
constexpr std::uint64_t kMaxListingBytes = std::uint64_t{16} << 20;
constexpr std::uint64_t kMaxArchiveBytes = 0xFFFFFFFFu;
constexpr int kQueryLimitMs = 30000;

std::string hub_prefix() { return std::string(kHubFolder) + "/"; }
std::string hubs_folder(const std::string& home) { return platform::join(home, std::string(kHubFolder)); }
std::string current_folder(const std::string& home) { return platform::join(hubs_folder(home), std::string(kHubCurrent)); }
std::string selection_file(const std::string& home) { return platform::join(current_folder(home), std::string(kHubSelection)); }
std::string state_path(const std::string& home) { return platform::join(hubs_folder(home), std::string(kHubState)); }
std::string seen_path(const std::string& home) { return platform::join(home, std::string(kHubFeedsSeen)); }
bool macos_system(std::string_view system) { return system.starts_with("macos"); }
std::string bundle_link_target() { return "../" + std::string(kHubBundleProgram); }

bool same_folder(const std::string& a, const std::string& b) {
    const std::string ra = platform::resolved_path(a), rb = platform::resolved_path(b);
    return !ra.empty() && ra == rb;
}

std::string_view as_text(std::span<const std::uint8_t> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }
std::span<const std::uint8_t> as_bytes(std::string_view s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }

// a Hub version names its folder: SemVer, build metadata allowed, nothing a path could misread
bool version_name(std::string_view v) {
    bool valid = false;
    (void)compare_engine_versions(v, v, valid);
    const bool chars = std::all_of(v.begin(), v.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+'; });
    return valid && chars && hub_version_folder_name(v);
}

bool channel_name(std::string_view c) { return c == "stable" || c == "nightly"; }

// <home>/hub/<version> for a selection's version: a folder of the home's hub folder, no link on the way; `error` says why not
bool selected_hub_folder(const std::string& home, std::string_view version, std::string& folder, std::string& error) {
    const std::string v(version), hubs = hubs_folder(home), at = platform::join(hubs, v);
    if (!platform::is_directory(at)) { error = "it names " + v + ", which is no folder of " + hubs; return false; }
    const std::string base = platform::resolved_path(hubs);
    if (platform::is_link(at) || base.empty() || platform::resolved_path(at) != platform::join(base, v)) { error = "it names " + v + ", which leads out of " + hubs + " through a link"; return false; }
    folder = at;
    return true;
}

// the version a current link of an earlier Hub points at, read without following the link; `error` when it names none of the home
bool linked_hub(const std::string& home, std::string& version, std::string& error) {
    const std::string link = current_folder(home), hubs = hubs_folder(home);
    std::string target, folder;
    if (!platform::read_directory_link(link, target)) { error = "cannot read the link " + link; return false; }
    const std::string at = platform::normalize_as_used(platform::is_absolute(target) ? target : platform::join(hubs, target));
    version = std::string(platform::file_name(at));
    if (!version_name(version) || !same_folder(std::string(platform::parent_path(at)), hubs) || !selected_hub_folder(home, version, folder, error)) {
        error = "the link " + link + " of an earlier JAGE Hub points at " + target + ", no installed JAGE Hub of " + hubs + ": jage-hub-package use <version> replaces it";
        version.clear();
        return false;
    }
    return true;
}

// the folder a writer builds the new current in, renamed into place; one a dead process left is finished or removed by the next writer
constexpr std::string_view kCurrentNext = ".current.next-";

// .current.next-<pid> holding a selection, when no current is there: a process died between removing a link of an earlier Hub and the rename
std::string interrupted_current(const std::string& home, const std::vector<platform::FileInfo>& entries) {
    if (platform::exists(current_folder(home)) || platform::is_link(current_folder(home))) return {};
    for (const platform::FileInfo& e : entries)
        if (e.name.starts_with(kCurrentNext) && !e.link && e.directory && platform::is_regular_file(platform::join(platform::join(hubs_folder(home), e.name), std::string(kHubSelection))))
            return e.name;
    return {};
}
std::string interrupted_current(const std::string& home) {
    std::vector<platform::FileInfo> entries;
    return platform::list_directory(hubs_folder(home), entries) ? interrupted_current(home, entries) : std::string();
}

// the selection read without following a link and checked; a link of an earlier Hub read as it is, and the folder a dead migration left; nothing written
bool read_selection(const std::string& home, std::string& version, std::string& error) {
    version.clear();
    error.clear();
    if (platform::is_link(current_folder(home))) return linked_hub(home, version, error);
    std::string holder(kHubCurrent);
    if (!platform::exists(current_folder(home)) && (holder = interrupted_current(home)).empty()) return true;
    const std::string hubs = hubs_folder(home), relative = holder + "/" + std::string(kHubSelection), file = platform::join(hubs, relative);
    std::vector<std::uint8_t> bytes;
    if (!platform::read_file_below(hubs, relative, kHubSelectionLimit, bytes)) {
        if (!platform::exists(file) && !platform::is_link(file)) return true;
        error = file + " is refused: no file of one name and at most " + std::to_string(kHubSelectionLimit) + " bytes that reads without following a link";
        return false;
    }
    const std::string text(bytes.begin(), bytes.end());
    const std::string_view v = hub_selection_version(text);
    if (v.empty() || !version_name(v)) { error = file + " is refused: it holds " + detail::shown_selection(text) + ", not one line <version>"; return false; }
    std::string folder;
    if (!selected_hub_folder(home, v, folder, error)) { error = file + " is refused: " + error; return false; }
    version = std::string(v);
    return true;
}

std::string selected_version(const std::string& home) {
    std::string v, ignored;
    (void)read_selection(home, v, ignored);
    return v;
}

#if defined(_WIN32)
// the Hub launcher's sources: the selected version's own, else the one beside this program
std::vector<std::string> launcher_sources(const std::string& home, std::string_view version) {
    const std::string name = std::string(kHubLauncher) + ".exe";
    std::vector<std::string> out;
    if (!version.empty()) {
        const std::string folder = platform::join(hubs_folder(home), std::string(version));
        out.push_back(platform::join(platform::join(folder, "bin"), name));
        out.push_back(platform::join(folder, name));
    }
    out.push_back(platform::join(platform::executable_directory(), name));
    return out;
}
#endif

// a folder made as current is: `selected` naming the version and, on Windows, the launcher JAGE Hub.exe where one is found (place_hub_launcher requires it)
bool write_current(const std::string& home, const std::string& dir, std::string_view version, std::string& error) {
    const std::string file = platform::join(dir, std::string(kHubSelection));
    if (!platform::create_directories(dir)) { error = "cannot make " + dir; return false; }
#if defined(_WIN32)
    std::vector<std::uint8_t> bytes;
    if (!detail::launcher_source(launcher_sources(home, version), bytes).empty() && !detail::replace_launcher(platform::join(dir, std::string(kHubWindowProgram)), bytes, error)) return false;
#else
    (void)home;
#endif
    if (!platform::write_text(file, std::string(version) + "\n")) { error = "cannot write " + file + " naming " + std::string(version); return false; }
    return true;
}

// Under hub.lock, for every writer: a current link of an earlier Hub replaced by the folder it stands for, built as .current.next-<pid> and renamed
// into place, and such a folder a dead process left finished; `replacing` drops a link to no installed Hub, which the caller selects anew.
bool settle_current(const std::string& home, bool replacing, std::string& error) {
    const std::string hubs = hubs_folder(home), current = current_folder(home);
    const bool link = platform::is_link(current);
    std::vector<platform::FileInfo> entries;
    if (platform::list_directory(hubs, entries))
        for (const platform::FileInfo& e : entries) {
            if (!e.name.starts_with(kCurrentNext)) continue;
            const std::string path = platform::join(hubs, e.name);
            // the only selection of the home: renamed, or left as it is for readers and the next writer
            if (!link && !e.link && e.name == interrupted_current(home, entries)) {
                if (detail::rename_folder(path, current)) continue;
                error = "cannot rename " + path + " to " + current;
                return false;
            }
            (void)(e.link ? platform::remove_link(path) : platform::remove_directory(path));
        }
    if (!link) return true;
    std::string version, why;
    const bool named = linked_hub(home, version, why);
    if (!named && !replacing) { error = why; return false; }
    const std::string next = platform::join(hubs, std::string(kCurrentNext) + std::to_string(platform::current_process_id()));
    if (named && !write_current(home, next, version, error)) { (void)platform::remove_directory(next); return false; }
    // before the link goes, so a process that ends in between leaves a link, whose next writer comes here again
    if (!platform::remove_link(current)) { (void)platform::remove_directory(next); error = "cannot remove the link " + current + " of an earlier JAGE Hub"; return false; }
    // a failed rename leaves the folder, which readers take and the next writer renames
    if (named && !detail::rename_folder(next, current)) { error = "cannot rename " + next + " to " + current; return false; }
    return true;
}

bool key_id(std::string_view s) { return s.size() == 16 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }); }

std::string ids(const std::vector<HubKey>& keys) {
    std::string s;
    for (const HubKey& k : keys) s += (s.empty() ? "" : ", ") + k.id + (k.development ? " (development)" : "");
    return s.empty() ? std::string("no Hub key: it was built without JAGE_HUB_PUBLIC_KEY and without JAGE_BUILD_TREE") : s;
}

std::int64_t now_seconds() { return platform::wall_ns() / 1000000000; }

const HubKey* trusted_by_id(const std::vector<HubKey>& keys, std::string_view id) {
    for (const HubKey& k : keys)
        if (k.id == id) return &k;
    return nullptr;
}

// hub/<path>: no empty, `.` or `..` part, no backslash, a name Windows can hold
bool hub_path(std::string_view path) {
    if (!path.starts_with(hub_prefix()) || path.size() == hub_prefix().size() || path.find('\\') != std::string_view::npos || path.find('\0') != std::string_view::npos) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = std::min(path.find('/', start), path.size());
        const std::string_view part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    std::string folded, error;
    return platform::fold_relative(path, folded, error, platform::FolderItself::Refused, platform::PathForm::Windows);
}

std::string signature_lines(std::span<const SigningKey> keys, std::span<const std::uint8_t> bytes) {
    std::string out;
    for (const SigningKey& k : keys) out += k.sign_hex(bytes) + " hub:" + hub_key_id(k.public_hex()) + "\n";
    return out;
}

// one of the signature lines verified with a trusted Hub key before a byte is parsed; `key` the id that verified
bool verify_hub_signature(std::span<const std::uint8_t> bytes, std::span<const std::string> signatures, std::string_view what, std::string& key, std::string& error) {
    const std::vector<HubKey> trusted = trusted_hub_keys();
    std::string named;
    for (const std::string& text : signatures) {
        std::size_t start = 0;
        while (start < text.size()) {
            const std::size_t end = std::min(text.find('\n', start), text.size());
            const detail::SignatureLine line = detail::signature_line(std::string_view(text).substr(start, end - start));
            start = end + 1;
            if (line.hex.empty()) continue;
            if (!line.access.starts_with("hub:")) {
                error = std::string(what) + " is signed with the key of the " + (line.access.empty() ? std::string("export package") : line.access) +
                        " class, not with a JAGE Hub key: a JAGE Hub package and listing are signed with the Hub key";
                return false;
            }
            const std::string id = line.access.substr(4);
            if (named.empty()) named = id;
            const HubKey* k = trusted_by_id(trusted, id);
            if (k != nullptr && verify_signature(k->public_key, bytes, line.hex)) { key = id; return true; }
        }
    }
    if (named.empty()) { error = std::string(what) + " carries no JAGE Hub signature"; return false; }
    error = trusted_by_id(trusted, named) != nullptr
                ? std::string(what) + " does not verify with the Hub key " + named + ": it was changed after signing"
                : std::string(what) + " is signed with the Hub key " + named + ", which this engine does not trust (it trusts " + ids(trusted) + "): refused";
    return false;
}

// the manifest and its signature as stored, bounded: nothing is inflated before the signature verifies
bool read_meta(const ZipTree& tree, std::string_view archive, std::string& text, std::string& sig, std::string& error) {
    platform::FileInfo a, b;
    constexpr const ArchiveNames& names = kArchiveNames;
    if (!tree.stat(names.manifest, a) || a.directory || !tree.stat(names.signature, b) || b.directory) {
        error = std::string(archive) + " is no package: it holds no " + std::string(names.manifest) + " and " + std::string(names.signature);
        return false;
    }
    if (a.size > kMaxManifestBytes || b.size > kMaxSignatureBytes) { error = std::string(archive) + " holds a manifest or a signature larger than any package's: refused unread"; return false; }
    std::span<const std::uint8_t> ma, mb;
    std::shared_ptr<const void> keep_a, keep_b;
    if (!tree.map(names.manifest, ma, keep_a) || !tree.map(names.signature, mb, keep_b)) { error = std::string(archive) + " holds its manifest compressed: refused unread"; return false; }
    text.assign(ma.begin(), ma.end());
    sig.assign(mb.begin(), mb.end());
    return true;
}

ExportManifest files_only(const HubManifest& m) {
    ExportManifest e;
    e.files = m.files;
    return e;
}

// What a signature proves, for an archive whose signature file is empty: the SHA-256 by which the download that carries it names it.
bool carried_here(std::span<const std::uint8_t> bytes, std::string_view carried) { return detail::hex64(carried) && detail::hash_hex(bytes) == carried; }

// an archive's bytes: the signature with a trusted Hub key, the kind hub, every file against the manifest; `key` stays empty for one without a signature,
// which is read only when `carried` is its SHA-256
bool open_hub(std::vector<std::uint8_t> bytes, std::string_view archive, std::shared_ptr<ZipTree>& tree, HubManifest& m, std::string& key, std::vector<std::string>& mismatches,
              std::string& error, std::string_view carried = {}, std::string* manifest_sha256 = nullptr) {
    key.clear();
    const bool own = !carried.empty() && carried_here(bytes, carried);
    if (!carried.empty() && !own) { error = std::string(archive) + " is not the archive the download names: refused"; return false; }
    tree = std::make_shared<ZipTree>();
    if (!tree->open_owned(std::move(bytes), "", error)) { error = std::string(archive) + ": " + error; return false; }
    std::string text, sig;
    if (!read_meta(*tree, archive, text, sig, error)) return false;
    const std::string sigs[] = {sig};
    if (!(own && sig.empty()) && !verify_hub_signature(as_bytes(text), sigs, std::string(archive) + "'s manifest", key, error)) return false;
    if (!read_hub_manifest(text, m, error)) { error = std::string(archive) + ": " + error; return false; }
    if (manifest_sha256 != nullptr) *manifest_sha256 = detail::hash_hex(as_bytes(text));
    const ZipTree& t = *tree;
    detail::check_files(files_only(m), t.names(), {}, [&](const std::string& path, std::uint64_t size, std::vector<std::uint8_t>& b) {
        platform::FileInfo info;
        return t.stat(path, info) && info.size == size && t.read(path, b);
    }, mismatches);
    return true;
}

// a query of a program: stdin closed, stdout read until it closes, ended after the limit, with only the allowlisted environment
bool query(const std::string& program, std::span<const std::string_view> args, std::string& out, int& code) {
    const std::vector<std::pair<std::string, std::string>> env = detail::hub_query_environment();
    platform::Process child;
    if (!child.start(platform::ProgramClass::Engine, program, args, {}, false, env, platform::ProcessTree::Child, true)) return false;
    child.close_stdin();
    const std::int64_t deadline = platform::wall_ns() + std::int64_t{kQueryLimitMs} * 1000000;
    while (platform::wall_ns() < deadline)
        if (!child.read(out, 100)) break;
    const std::int64_t left = (deadline - platform::wall_ns()) / 1000000;
    code = child.wait(left > 0 ? static_cast<int>(left) : 0);
    if (code == -1 && child.running()) {
        child.kill();
        (void)child.wait();
        return false;
    }
    if (!child.exited()) code = -1;
    return true;
}

// the files of a Hub's install folder by relative path: a link is refused, except the console program's link of a macOS Hub, which is left out
bool walk_root(const std::string& root, const std::string& rel, std::vector<std::string>& out, std::string& error) {
    std::vector<platform::FileInfo> entries;
    const std::string here = rel.empty() ? root : platform::join(root, rel);
    if (!platform::list_directory(here, entries)) { error = "cannot list " + here; return false; }
    for (const platform::FileInfo& e : entries) {
        if (e.name == ".DS_Store") continue;
        const std::string r = rel.empty() ? e.name : rel + "/" + e.name;
        if (e.link || platform::is_link(platform::join(root, r))) {
            if (r == hub_program_name()) continue;
            error = root + " holds the link " + r + ", which a package cannot carry";
            return false;
        }
        if (e.directory) { if (!walk_root(root, r, out, error)) return false; }
        else out.push_back(r);
    }
    return true;
}

bool lock_hub(const std::string& home, platform::FileLock& lock, std::string_view what, std::string& error) {
    const std::string locks = platform::join(home, "locks"), file = platform::join(locks, "hub.lock");
    bool busy = false;
    if (!platform::create_directories(locks) || !lock.acquire(file, &busy)) {
        std::string note;
        (void)platform::FileLock::read_note(file, note);
        error = busy ? "another JAGE Hub operation runs in " + home + (note.empty() ? std::string() : ": " + note) : "cannot lock " + file;
        return false;
    }
    (void)lock.write_note(std::string(what) + ", process " + std::to_string(platform::current_process_id()));
    return true;
}

bool write_replacing(const std::string& file, const std::string& text, std::string& error) {
    const std::string temp = platform::temp_sibling(file);
    if (!platform::create_directories(std::string(platform::parent_path(file))) || !platform::write_text(temp, text) || !platform::replace_file(temp, file)) { error = "cannot write " + file; return false; }
    return true;
}

// <home>/hub/state.json, or its empty form when there is none
bool read_state(const std::string& home, Value& v, std::string& error) {
    const std::string file = state_path(home);
    v = Value(Object{{"format", Value(kStateFormat)}, {"version", Value(std::int64_t{1})}, {"source", Value("")}, {"installed", Value(Array{})}, {"pending", Value(nullptr)},
                     {"confirmed", Value(nullptr)}, {"failed", Value(Array{})}});
    if (!platform::exists(file)) return true;
    Value read;
    if (!detail::read_json_file(file, read, error)) return false;
    const Value* format = read.find("format");
    const Value* installed = read.find("installed");
    if (format == nullptr || format->type() != Type::String || format->as_string() != kStateFormat || installed == nullptr || installed->type() != Type::Array) {
        error = file + " is no " + std::string(kStateFormat);
        return false;
    }
    v = std::move(read);
    return true;
}

const Value* state_row(const Value& state, std::string_view version) {
    const Value* installed = state.find("installed");
    if (installed == nullptr || installed->type() != Type::Array) return nullptr;
    for (const Value& r : installed->as_array())
        if (const Value* x = r.find("version"); x != nullptr && x->type() == Type::String && x->as_string() == version) return &r;
    return nullptr;
}

// the row of an installed version put in place of an earlier one; `source` set when the version came from a feed, `setup_manifest` the SHA-256 of the
// manifest a download brought without a signature
bool record_installed(const std::string& home, const HubManifest& m, std::uint64_t sequence, std::string_view source, std::string_view setup_manifest, std::string& error) {
    Value v;
    if (!read_state(home, v, error)) return false;
    Array& installed = v.find("installed")->as_array();
    std::erase_if(installed, [&](const Value& r) { const Value* x = r.find("version"); return x != nullptr && x->type() == Type::String && x->as_string() == m.hub_version; });
    installed.emplace_back(Object{{"version", Value(m.hub_version)}, {"commit", Value(m.hub_commit)}, {"sequence", Value(sequence)}, {"window", Value(m.window)},
                                  {"proof", Value(setup_manifest.empty() ? kProofManifest : kProofSetup)}});
    if (!setup_manifest.empty()) installed.back().as_object().emplace_back("manifest_sha256", Value(setup_manifest));
    std::sort(installed.begin(), installed.end(), [](const Value& a, const Value& b) { return detail::string_or_empty(a, "version") < detail::string_or_empty(b, "version"); });
    if (!source.empty()) {
        if (Value* s = v.find("source")) *s = Value(std::string(source));
        else v.as_object().emplace_back("source", Value(std::string(source)));
    }
    return write_replacing(state_path(home), core::json::write(v), error);
}

bool forget_installed(const std::string& home, std::string_view version, std::string& error) {
    Value v;
    if (!read_state(home, v, error)) return false;
    std::erase_if(v.find("installed")->as_array(), [&](const Value& r) { const Value* x = r.find("version"); return x != nullptr && x->type() == Type::String && x->as_string() == version; });
    return write_replacing(state_path(home), core::json::write(v), error);
}

// the console program's link is the one install made to the bundle's program, or it is a mismatch
void check_program_links(const std::string& folder, std::vector<std::string>& mismatches) {
    const std::string program(kHubBundleProgram), link = hub_program_in(folder);
    if (platform::is_link(link) && platform::resolved_path(link) != platform::resolved_path(platform::join(folder, program))) mismatches.push_back(hub_program_name() + " is a link to another file than " + program);
}

// the console program's link of a macOS Hub, made where it is missing
bool ensure_program_link(const std::string& folder, const HubManifest& m, std::string& error) {
    if (!macos_system(m.system)) return true;
    const bool has_bundle = std::any_of(m.files.begin(), m.files.end(), [&](const ExportFile& f) { return f.path == hub_prefix() + std::string(kHubBundleProgram); });
    const bool has_program = std::any_of(m.files.begin(), m.files.end(), [&](const ExportFile& f) { return f.path == hub_prefix() + hub_program_name(); });
    if (!has_bundle || has_program) return true;
    const std::string link = hub_program_in(folder);
    if (platform::is_link(link)) return true;
    if (!platform::create_directories(std::string(platform::parent_path(link))) || !platform::create_symlink(bundle_link_target(), link)) {
        error = "cannot make the link " + link + " to " + bundle_link_target();
        return false;
    }
    return true;
}

// `from` in the place of `dest`: an installed `dest` moved aside first, and back when that fails
bool place_folder(const std::string& from, const std::string& dest, std::string& error) {
    const std::string old = platform::join(platform::parent_path(dest), "." + std::string(platform::file_name(dest)) + ".old-" + std::to_string(platform::current_process_id()));
    detail::sweep_leftovers(dest);
    const bool had = platform::exists(dest) || platform::is_link(dest);
    (void)platform::remove_directory(old);
    std::string why;
    if (had && !platform::rename(dest, old, &why)) { error = "cannot replace the installed " + dest + (why.empty() ? std::string() : ": " + why); return false; }
    if (!platform::rename(from, dest, &why)) {
        if (had) (void)platform::rename(old, dest);
        error = "cannot move " + from + " to " + dest + (why.empty() ? std::string() : ": " + why);
        return false;
    }
    if (had) (void)platform::remove_directory(old);
    return true;
}

// `recorded`: the SHA-256 of the manifest its setup installed, which stands for the signature that manifest lacks
bool read_installed(const std::string& folder, InstalledHub& out, std::string& error, const std::string* recorded = nullptr) {
    std::string text, sig;
    const std::string manifest = platform::join(folder, std::string(kArchiveNames.manifest));
    if (!detail::read_text_bounded(manifest, kMaxManifestBytes, text) || !detail::read_text_bounded(platform::join(folder, std::string(kArchiveNames.signature)), kMaxSignatureBytes, sig)) {
        error = folder + " holds no signed manifest: no JAGE Hub package installed it";
        return false;
    }
    out.manifest_sha256 = detail::hash_hex(as_bytes(text));
    if (recorded != nullptr && (!detail::hex64(*recorded) || out.manifest_sha256 != *recorded)) { error = manifest + " is not the one JAGE Hub's setup installed: it was changed"; return false; }
    const std::string sigs[] = {sig};
    if (recorded == nullptr && !verify_hub_signature(as_bytes(text), sigs, manifest, out.key, error)) return false;
    if (!read_hub_manifest(text, out.manifest, error)) return false;
    if (platform::file_name(folder) != out.manifest.hub_version) { error = folder + " holds JAGE Hub " + out.manifest.hub_version; return false; }
    out.folder = folder;
    return true;
}

// <user cache>/JAGE/hub-verified/<sha256 of the signed manifest>.json: a row is never read against another manifest
std::string verified_cache(const std::string& manifest_sha256) {
    if (!detail::hex64(manifest_sha256)) return {};
    return platform::join(platform::join(platform::engine_cache_directory(), "hub-verified"), manifest_sha256 + ".json");
}

// the folder as the cache names it, so a check through current, a link or the home's own spelling finds the same rows
std::string cache_folder(const std::string& folder) {
    const std::string r = platform::resolved_path(folder);
    return platform::normalize_as_used(r.empty() ? folder : r);
}

// an installed version: its signed manifest, else the state's row of a version its vendor-signed bundle or its setup installed
bool find_installed(const std::string& home, std::string_view version, InstalledHub& out, std::string& error) {
    out = InstalledHub{};
    if (!version_name(version)) { error = std::string(version) + " is no JAGE Hub version"; return false; }
    const std::string folder = platform::join(hubs_folder(home), std::string(version));
    if (!platform::is_directory(folder)) { error = "JAGE Hub " + std::string(version) + " is not installed in " + home; return false; }
    Value state;
    if (!read_state(home, state, error)) return false;
    const Value* row = state_row(state, version);
    const std::string proof = row != nullptr ? detail::string_or_empty(*row, "proof") : std::string();
    if (proof == kProofSetup) {
        const std::string recorded = detail::string_or_empty(*row, "manifest_sha256");
        out.proof = proof;
        if (!read_installed(folder, out, error, &recorded)) return false;
    } else if (proof == kProofBundle) {
        out.folder = folder;
        out.proof = proof;
        out.manifest.hub_version = std::string(version);
        out.manifest.hub_commit = detail::string_or_empty(*row, "commit");
        if (const Value* w = row->find("window"); w != nullptr && w->type() == Type::Bool) out.manifest.window = w->as_bool();
    } else if (!read_installed(folder, out, error)) {
        return false;
    }
    if (row != nullptr)
        if (const Value* s = row->find("sequence"); s != nullptr && s->type() == Type::Int && s->as_int() > 0) out.sequence = static_cast<std::uint64_t>(s->as_int());
    out.current = selected_version(home) == version;
    return true;
}

// a version folder against its signed manifest through the cache of verified files; the macOS program link exempt and checked
bool check_installed(InstalledHub& out, bool trust_cache, std::vector<std::string>& mismatches, HubVerifyCount& count, std::string& error) {
    if (out.proof == kProofBundle) return detail::check_hub_bundle(out.folder, out.manifest.hub_version, hub_vendor_team(), detail::hub_bundle_probe, mismatches, count, error);
    std::vector<std::string> rels;
    std::string why;
    if (!walk_root(out.folder, {}, rels, why)) { mismatches.push_back(why); return true; }
    std::vector<std::string> present;
    for (const std::string& r : rels)
        if (!kArchiveNames.meta(r)) present.push_back(hub_prefix() + r);
    std::sort(present.begin(), present.end());
    const std::string folder = cache_folder(out.folder);
    std::vector<std::string> components;
    detail::VerifyCount c;
    detail::check_present_cached(files_only(out.manifest), folder, hub_prefix(), present, verified_cache(out.manifest_sha256), trust_cache, components, mismatches, c);
    count = HubVerifyCount{c.files, c.hashed, c.skipped};
    // the link is the one install made, or it is a mismatch
    if (macos_system(out.manifest.system)) check_program_links(out.folder, mismatches);
    return true;
}

bool use_locked(const std::string& home, std::string_view version, InstalledHub& out, std::string& error) {
    if (!find_installed(home, version, out, error)) return false;
    if (out.proof != kProofBundle && !ensure_program_link(out.folder, out.manifest, error)) return false;
    if (!settle_current(home, true, error)) return false;
    const std::string current = current_folder(home), file = selection_file(home);
    detail::sweep_leftovers(current);
    if ((platform::exists(current) && !platform::is_directory(current)) || platform::is_link(file) || platform::is_directory(file)) {
        error = current + " is no folder of the current JAGE Hub's selection: remove it, jage-hub-package use makes it";
        return false;
    }
    // the launcher first, then the selection in one rename: no moment without a selection
    if (!write_current(home, current, version, error)) return false;
    out.current = true;
    return true;
}

// a listing's entry against the archive it names: the same release
bool entry_matches(const HubListingEntry& e, const HubManifest& m) {
    return e.system == m.system && e.hub_version == m.hub_version && e.hub_commit == m.hub_commit && e.channel == m.channel;
}

Value listing_json(std::uint64_t generation, std::int64_t expires, const std::vector<HubListingEntry>& entries) {
    Array a;
    for (const HubListingEntry& e : entries)
        a.emplace_back(Object{{"file", Value(e.file)}, {"system", Value(e.system)}, {"hub_version", Value(e.hub_version)}, {"hub_commit", Value(e.hub_commit)}, {"channel", Value(e.channel)},
                              {"sequence", Value(e.sequence)}, {"window", Value(e.window)}, {"bridge", Value(e.bridge)}, {"key", Value(e.key)},
                              {"engine", Value(Object{{"version", Value(e.engine_version)}, {"commit", Value(e.engine_commit)}})},
                              {"contract", Value(Object{{"min", Value(e.contract_min)}, {"max", Value(e.contract_max)}})}, {"size", Value(e.size)}, {"sha256", Value(e.sha256)}});
    return Value(Object{{"format", Value(kListingFormat)}, {"version", Value(std::int64_t{1})}, {"generation", Value(generation)}, {"expires", Value(expires)}, {"files", Value(std::move(a))}});
}

bool bool_member(const Value& o, const char* key, std::string_view where, bool& out, std::string& error) {
    const Value* v = o.find(key);
    if (v == nullptr || v->type() != Type::Bool) { error = std::string(where) + " has no boolean member '" + key + "'"; return false; }
    out = v->as_bool();
    return true;
}

bool range_member(const Value& o, std::string_view where, std::int64_t& min, std::int64_t& max, std::string& error) {
    const Value* c = o.find("contract");
    const std::string at = std::string(where) + " contract";
    if (c == nullptr || !detail::object_at(*c, at, error) || !detail::int_member(*c, "min", at, min, error) || !detail::int_member(*c, "max", at, max, error)) {
        if (error.empty()) error = std::string(where) + " has no object member 'contract'";
        return false;
    }
    if (min < 1 || max < min) { error = at + " is no range of contract majors"; return false; }
    return true;
}

bool engine_member(const Value& o, std::string_view where, std::string& version, std::string& commit, std::string& error) {
    const Value* e = o.find("engine");
    const std::string at = std::string(where) + " engine";
    if (e == nullptr || !detail::object_at(*e, at, error) || !detail::string_member(*e, "version", at, version, error) || !detail::string_member(*e, "commit", at, commit, error)) {
        if (error.empty()) error = std::string(where) + " has no object member 'engine'";
        return false;
    }
    if (!detail::plain_name(commit)) { error = at + " names the commit " + commit + ", which is no plain name"; return false; }
    return true;
}

// the listing and the signatures that may belong to it, read until two reads of the listing agree
bool read_listing_files(const std::string& folder, std::string& text, std::vector<std::string>& signatures, std::string& error) {
    const std::string listing = platform::join(folder, std::string(kHubListing));
    for (int attempt = 0; attempt < 5; ++attempt) {
        std::string first, again, sig, next;
        if (!detail::read_text_bounded(listing, kMaxListingBytes, first)) { error = platform::exists(listing) ? listing + " is larger than a listing can be" : "cannot read " + listing; return false; }
        signatures.clear();
        const bool has_next = detail::read_text_bounded(platform::join(folder, std::string(kNextSignature)), kMaxSignatureBytes, next);
        if (detail::read_text_bounded(platform::join(folder, std::string(kHubListingSignature)), kMaxSignatureBytes, sig)) signatures.push_back(sig);
        if (has_next) signatures.push_back(next);
        if (detail::read_text_bounded(listing, kMaxListingBytes, again) && again == first) { text = std::move(first); return true; }
        platform::sleep_ns(20000000);
    }
    error = listing + " changes faster than it can be read";
    return false;
}

bool check_generation(const std::string& home, const std::string& location, std::uint64_t generation, bool remember, std::string& error) {
    const std::string file = seen_path(home);
    platform::FileLock lock;
    if (remember) {
        if (!detail::private_home(home, error)) return false;
        bool held = false;
        for (int i = 0; i < 50 && !(held = lock.acquire(file + ".lock")); ++i) platform::sleep_ns(100000000);
        if (!held) { error = "another install holds " + file + ".lock"; return false; }
    }
    Value v(Object{{"format", Value(kSeenFormat)}, {"version", Value(std::int64_t{1})}, {"seen", Value(Array{})}});
    if (platform::exists(file)) {
        Value read;
        if (!detail::read_json_file(file, read, error)) return false;
        const Value* seen = read.find("seen");
        if (seen == nullptr || seen->type() != Type::Array) { error = file + " is no list of seen JAGE Hub listings"; return false; }
        v = std::move(read);
    }
    Array& seen = v.find("seen")->as_array();
    for (Value& s : seen) {
        const Value* l = s.find("location");
        Value* g = s.find("generation");
        if (l == nullptr || g == nullptr || l->type() != Type::String || l->as_string() != location) continue;
        const std::uint64_t had = static_cast<std::uint64_t>(std::max<std::int64_t>(0, g->as_int()));
        if (generation < had) {
            error = "feed " + location + " offers an older JAGE Hub listing than before (generation " + std::to_string(generation) + ", this home read " + std::to_string(had) + "): refused";
            return false;
        }
        if (generation == had || !remember) return true;
        *g = Value(generation);
        return write_replacing(file, core::json::write(v), error);
    }
    if (!remember) return true;
    seen.emplace_back(Object{{"location", Value(location)}, {"generation", Value(generation)}});
    return write_replacing(file, core::json::write(v), error);
}

// the archive a listing entry names, read and checked against the entry's size and SHA-256
bool fetch_entry(const FeedSource& source, const HubListingEntry& e, std::vector<std::uint8_t>& bytes, std::string& error) {
    if (!feed_file_name_valid(e.file)) { error = "the JAGE Hub listing names the file " + e.file + ", which is not in its folder"; return false; }
    if (is_feed_url(source.location)) {
        int status = 0;
        if (!detail::service_get(source, "/v1/hub/" + e.file, e.size, bytes, status, error)) return false;
    } else {
        const std::string file = platform::join(platform::join(source.location, std::string(kHubFolder)), e.file);
        if (!platform::read_file_bounded(file, e.size, bytes)) { error = "the JAGE Hub listing names " + file + (platform::exists(file) ? " with another size than the file has" : ", which does not read"); return false; }
    }
    if (bytes.size() != e.size || detail::hash_hex(bytes) != e.sha256) { error = "the feed " + source.location + " holds " + e.file + " with another size or SHA-256 than its JAGE Hub listing names"; return false; }
    return true;
}

// an entry chosen without --version is no lower version than the Hub in use
// The version in use when it is above `version` by SemVer precedence, else empty.
std::string higher_in_use(const std::string& home, std::string_view version) {
    const std::string in_use = selected_version(home);
    if (in_use.empty()) return {};
    bool valid = false;
    return compare_engine_versions(version, in_use, valid) < 0 && valid ? in_use : std::string();
}

bool newer_than_current(const std::string& home, const HubListingEntry& e, std::string_view location, std::string& error) {
    const std::string in_use = higher_in_use(home, e.hub_version);
    if (in_use.empty()) return true;
    error = "the feed " + std::string(location) + " offers JAGE Hub " + e.hub_version + ", lower than " + in_use + " in use: jage-hub-package install --version " + e.hub_version +
            " installs it on purpose";
    return false;
}

}  // namespace

bool detail::hub_query_variable_allowed(std::string_view name, bool build_tree) noexcept {
    constexpr std::string_view kAllowed[] = {"PATH",        "HOME",           "USERPROFILE",     "TMPDIR",          "TEMP",          "TMP",
                                             "SystemRoot",  "windir",         "SystemDrive",     "LOCALAPPDATA",    "APPDATA",       "ProgramData",
                                             "PATHEXT",     "ComSpec",        "LANG",            "XDG_DATA_HOME",   "XDG_CONFIG_HOME", "XDG_CACHE_HOME",
                                             "XDG_STATE_HOME", "XDG_RUNTIME_DIR", "LD_LIBRARY_PATH", "JAGE_EXPORT_HOME"};
    constexpr std::string_view kTestAllowed[] = {"JAGE_HUB_TEST_KEYS", "JAGE_HUB_TEST_TEAM"};
    const auto folded = [](char c) noexcept {
#if defined(_WIN32)
        return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
#else
        return c;
#endif
    };
    const auto same = [&](std::string_view a, std::string_view b) noexcept {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return folded(x) == folded(y); });
    };
    for (const std::string_view v : kAllowed)
        if (same(name, v)) return true;
    if (name.size() > 3 && same(name.substr(0, 3), "LC_")) return true;
    if (build_tree) {
        for (const std::string_view v : kTestAllowed)
            if (same(name, v)) return true;
    }
    return false;
}

std::vector<std::pair<std::string, std::string>> detail::hub_query_environment() {
    const bool test_inputs = engine_in_build_tree();
    std::vector<std::pair<std::string, std::string>> env;
    for (std::string& name : platform::environment_names()) {
        if (platform::is_secret_variable(name) || !hub_query_variable_allowed(name, test_inputs)) continue;
        std::string value;
        if (platform::get_env(name, value)) env.emplace_back(std::move(name), std::move(value));
    }
    return env;
}

codesign::Verdict detail::hub_bundle_probe(HubProbe probe, std::string_view bundle, std::string_view requirement, std::string& answer) {
    answer.clear();
    if (probe == HubProbe::Requirement) return codesign::verify_requirement(bundle, codesign::Kind::AppleBundle, requirement, answer);
    if (probe == HubProbe::Gatekeeper) return codesign::gatekeeper_accepts(bundle, answer);
    const std::string plist = platform::join(std::string(bundle), "Contents/Info.plist");
    constexpr std::string_view kPlutil = "/usr/bin/plutil";
    if (!platform::exists(kPlutil)) { answer = std::string(kPlutil) + " is missing"; return codesign::Verdict::ToolFailed; }
    const std::string_view args[] = {"-extract", "JageHubVersion", "raw", "-o", "-", plist};
    platform::ProcessResult r;
    if (!platform::run_process(platform::ProgramClass::Toolchain, kPlutil, args, r)) { answer = std::string(kPlutil) + " does not start"; return codesign::Verdict::ToolFailed; }
    if (r.exit_code == 0) {
        answer = r.stdout_text;
        if (answer.ends_with('\n')) answer.pop_back();
        if (!answer.empty()) return codesign::Verdict::Pass;
    }
    answer = "its Info.plist names no JageHubVersion";
    return codesign::Verdict::Refused;
}

bool detail::check_hub_bundle(const std::string& folder, std::string_view version, std::string_view team, const HubBundleCode& code, std::vector<std::string>& mismatches,
                              HubVerifyCount& count, std::string& error) {
    count = HubVerifyCount{};
    const std::string requirement = team == kHubTestAdHocTeam ? std::string("! anchor apple generic") : codesign::developer_id_requirement(team);
    if (requirement.empty()) {
        error = folder + " was installed from JAGE Hub's vendor-signed bundle, whose proof is its Developer ID signature, and this engine names no Hub vendor team (it was built without "
                "JAGE_HUB_APPLE_TEAM_ID): check it with a jage that names the team, or jage-hub-package install --use puts a version from a feed in its place, which jage-hub-package verify checks";
        return false;
    }
    const std::string_view held = kHubBundle;
    const std::string bundle_prefix = std::string(held) + "/";
    std::vector<std::string> rels;
    std::string why;
    if (!walk_root(folder, {}, rels, why)) { mismatches.push_back(why); return true; }
    std::sort(rels.begin(), rels.end());
    std::size_t files = 0;
    for (const std::string& r : rels) {
        if (r.starts_with(bundle_prefix)) ++files;
        else mismatches.push_back(hub_prefix() + r + " is not in the bundle's signature");
    }
    count.files = files;
    // the link is the one install made, or it is a mismatch
    check_program_links(folder, mismatches);
    const std::string bundle = platform::join(folder, std::string(held)), name = hub_prefix() + std::string(held);
    if (!platform::is_directory(bundle) || platform::is_link(bundle)) { mismatches.push_back(name + " is missing"); return true; }
    const auto judged = [&](codesign::Verdict v, std::string_view what) {
        if (v == codesign::Verdict::ToolFailed) mismatches.push_back(name + " could not be checked: " + why);
        else if (v == codesign::Verdict::Refused) mismatches.push_back(name + " " + std::string(what) + ": " + why);
        return v == codesign::Verdict::Pass;
    };
    // codesign reads every file of the bundle against its seal, and its exit code alone says whether the signer is the team's
    const std::string signer = team == kHubTestAdHocTeam ? std::string("ad hoc, as JAGE_HUB_TEST_TEAM names") : "with the Developer ID of the JAGE Hub vendor team " + std::string(team);
    if (!judged(code(HubProbe::Requirement, bundle, requirement, why), "is not signed " + signer)) return true;
    count.hashed = files;
    if (team != kHubTestAdHocTeam && !judged(code(HubProbe::Gatekeeper, bundle, {}, why), "is not accepted by Gatekeeper")) return true;
    if (judged(code(HubProbe::Version, bundle, {}, why), "carries no version") && why != version)
        mismatches.push_back(name + " is JAGE Hub " + why + ", and its folder and state.json name " + std::string(version));
    return true;
}

namespace {
struct InstalledTool {
    InstalledTool() { set_installed_tool_check(&detail::signed_hub_folder); }
} installed_tool;
}  // namespace

bool detail::signed_hub_folder(const std::string& folder) {
    InstalledHub x;
    std::string error;
    if (read_installed(folder, x, error)) return true;
    // a version its setup installed carries no signature: this home's state names its manifest
    return find_installed(detail::package_home({}), platform::file_name(folder), x, error) && x.proof == kProofSetup && cache_folder(x.folder) == cache_folder(folder);
}

bool hub_window_runs() {
    const std::string lock_file = hub_instance_lock_path();
    if (!platform::exists(lock_file)) return false;
    platform::FileLock lock;
    bool busy = false;
    return !lock.acquire(lock_file, &busy) && busy;
}

std::string hub_program_name() {
#if defined(_WIN32)
    return "bin/jage-hub.exe";
#else
    return "bin/jage-hub";
#endif
}

std::string hub_program_in(std::string_view folder) { return platform::join(folder, hub_program_name()); }

std::string hub_instance_lock_path() { return platform::join(platform::join(platform::engine_data_directory(), std::string(kHubFolder)), "instance.lock"); }

bool program_runs_below(std::string_view program, std::string_view folder) {
    const std::string p = platform::resolved_path(program), f = platform::resolved_path(folder);
    if (p.empty() || f.empty()) return false;
    const std::string pn = platform::normalize_as_used(p), fn = platform::normalize_as_used(f);
    return pn.size() > fn.size() && pn.compare(0, fn.size(), fn) == 0 && pn[fn.size()] == '/';
}

bool hub_listing_current(const HubListing& listing, std::string_view location, std::string& error) {
    if (now_seconds() < listing.expires) return true;
    error = "the JAGE Hub listing of feed " + std::string(location) + " expired (generation " + std::to_string(listing.generation) + ", valid until Unix time " +
            std::to_string(listing.expires) + "): its publisher renews it with jage-hub-package publish --feed; an installed JAGE Hub keeps running";
    return false;
}

std::string hub_folder_argument(std::string_view folder) {
    if (folder.empty()) return {};
    const std::string resolved = platform::resolved_path(folder);
    if (!resolved.empty()) return platform::normalize_as_used(resolved);
    return platform::normalize_as_used(platform::is_absolute(folder) ? std::string(folder) : platform::join(platform::current_directory(), std::string(folder)));
}

bool hub_signing_keys(SigningKey& key, std::vector<SigningKey>& previous, std::string& error) {
    previous.clear();
    const std::vector<HubKey> trusted = trusted_hub_keys();
    const auto take = [&](const char* name, SigningKey& out, bool& set) {
        std::string seed;
        set = platform::get_env(name, seed) && !seed.empty();
        if (!set) return true;
        if (!SigningKey::from_hex(detail::trimmed(seed), out)) { error = std::string(name) + " is 64 hex digits (an Ed25519 seed)"; return false; }
        if (trusted_by_id(trusted, hub_key_id(out.public_hex())) == nullptr) {
            error = "this engine trusts " + ids(trusted) + " and would not install a package signed with " + hub_key_id(out.public_hex()) + " (" + name + "): sign with a trusted Hub key";
            return false;
        }
        return true;
    };
    bool set = false;
    if (!take("JAGE_HUB_SIGNING_KEY", key, set)) return false;
    if (!set) {
        key = hub_development_key();
        if (trusted_by_id(trusted, hub_key_id(key.public_hex())) == nullptr) {
            error = "JAGE_HUB_SIGNING_KEY is not set, and this engine trusts no development key (it trusts " + ids(trusted) + "): set it to the Hub's seed";
            return false;
        }
    }
    SigningKey prev;
    bool prev_set = false;
    if (!take("JAGE_HUB_SIGNING_KEY_PREVIOUS", prev, prev_set)) return false;
    if (prev_set && prev.public_hex() != key.public_hex()) previous.push_back(prev);
    return true;
}

std::string write_hub_manifest(const HubManifest& m) {
    Array keys, files;
    for (const std::string& k : m.keys) keys.emplace_back(k);
    for (const ExportFile& f : m.files) {
        Object o{{"path", Value(f.path)}, {"size", Value(f.size)}, {"sha256", Value(f.sha256)}};
        if (f.executable) o.emplace_back("executable", Value(true));
        files.emplace_back(std::move(o));
    }
    return core::json::write(Value(Object{{"format", Value(kManifestFormat)}, {"version", Value(kHubFormat)}, {"kind", Value(kKindHub)}, {"hub_version", Value(m.hub_version)},
                                          {"hub_commit", Value(m.hub_commit)}, {"system", Value(m.system)}, {"channel", Value(m.channel)}, {"window", Value(m.window)},
                                          {"engine", Value(Object{{"version", Value(m.engine_version)}, {"commit", Value(m.engine_commit)}})},
                                          {"contract", Value(Object{{"min", Value(m.contract_min)}, {"max", Value(m.contract_max)}})}, {"keys", Value(std::move(keys))},
                                          {"files", Value(std::move(files))}}));
}

bool read_hub_manifest(std::string_view text, HubManifest& m, std::string& error) {
    m = HubManifest{};
    const std::string where("the package's manifest");
    Value v;
    if (text.size() > kMaxManifestBytes) { error = where + " is larger than any package's: refused unread"; return false; }
    if (!detail::parse(text, v, where, error) || !detail::object_at(v, where, error)) return false;
    std::string format, kind;
    std::int64_t version = 0;
    if (!detail::string_member(v, "format", where, format, error) || !detail::int_member(v, "version", where, version, error) || !detail::string_member(v, "kind", where, kind, error)) return false;
    if (format != kManifestFormat) { error = where + " is no " + std::string(kManifestFormat); return false; }
    if (kind != kKindHub) { error = where + " is of the kind " + kind + ": jage-hub-package reads the kind hub only"; return false; }
    if (version != kHubFormat) { error = where + " is format version " + std::to_string(version) + ", a JAGE Hub package is version " + std::to_string(kHubFormat); return false; }
    if (!detail::string_member(v, "hub_version", where, m.hub_version, error) || !detail::string_member(v, "hub_commit", where, m.hub_commit, error) ||
        !detail::string_member(v, "system", where, m.system, error) || !detail::string_member(v, "channel", where, m.channel, error) || !bool_member(v, "window", where, m.window, error) ||
        !engine_member(v, where, m.engine_version, m.engine_commit, error) || !range_member(v, where, m.contract_min, m.contract_max, error))
        return false;
    if (!version_name(m.hub_version)) { error = where + " names the version " + m.hub_version + ", which is no SemVer of a JAGE Hub"; return false; }
    if (!detail::plain_name(m.hub_commit)) { error = where + " names the commit " + m.hub_commit + ", which is no plain name"; return false; }
    if (!detail::plain_name(m.system)) { error = where + " names the system " + m.system + ", which is no plain name"; return false; }
    if (!channel_name(m.channel)) { error = where + " names the channel " + m.channel + ", neither stable nor nightly"; return false; }
    const Value* list = nullptr;
    if (!detail::array_member(v, "keys", where, list, error)) return false;
    for (const Value& k : list->as_array()) {
        if (k.type() != Type::String || !detail::hex64(k.as_string())) { error = where + " keys holds no public key of 64 hex digits"; return false; }
        m.keys.push_back(k.as_string());
    }
    if (m.keys.empty() || m.keys.size() > kHubKeysMax) { error = where + " lists " + std::to_string(m.keys.size()) + " Hub keys: one to three"; return false; }
    if (!detail::array_member(v, "files", where, list, error)) return false;
    std::set<std::string> paths;
    for (std::size_t i = 0; i < list->as_array().size(); ++i) {
        const Value& f = list->as_array()[i];
        const std::string at = where + " files " + std::to_string(i);
        ExportFile file;
        if (!detail::object_at(f, at, error) || !detail::string_member(f, "path", at, file.path, error) || !detail::size_member(f, "size", at, file.size, error) ||
            !detail::string_member(f, "sha256", at, file.sha256, error))
            return false;
        if (const Value* x = f.find("executable")) {
            if (x->type() != Type::Bool) { error = at + " has an executable that is no boolean"; return false; }
            file.executable = x->as_bool();
        }
        if (!hub_path(file.path)) { error = at + " names " + file.path + ", which is no path below " + hub_prefix(); return false; }
        if (!detail::hex64(file.sha256)) { error = at + " has no SHA-256 of 64 hex digits"; return false; }
        if (!paths.insert(file.path).second) { error = at + " names " + file.path + " twice"; return false; }
        m.files.push_back(std::move(file));
    }
    return true;
}

std::string hub_file_name(const HubManifest& m) {
    const std::string plain = m.hub_version.substr(0, m.hub_version.find('+'));
    return "hub-" + m.system + "-" + plain + "+" + m.hub_commit + std::string(kArchiveNames.export_ending);
}

bool pack_hub(const HubPackOptions& o, HubPackResult& out, std::string& error) {
    out = HubPackResult{};
    const std::string root = platform::normalize_as_used(o.root);
    if (!channel_name(o.channel)) { error = "--channel is stable or nightly"; return false; }
    if (o.out.empty()) { error = "--out names the archive"; return false; }
    if (!platform::is_directory(root)) { error = root + " is no folder"; return false; }
    // the program states what it is; nothing of it is guessed from its files
    std::string program = hub_program_in(root);
    if (!platform::exists(program)) program = platform::join(root, std::string(kHubBundleProgram));
    if (!platform::exists(program)) { error = root + " holds neither " + hub_program_name() + " nor " + std::string(kHubBundleProgram); return false; }
    const std::string_view args[] = {"hub", "status", "--json"};
    std::string text;
    int code = -1;
    if (!query(program, args, text, code) || code != 0) { error = program + " hub status --json did not answer within 30 s with exit 0" + (code > 0 ? " (exit " + std::to_string(code) + ")" : std::string()); return false; }
    Value s;
    HubManifest& m = out.manifest;
    const std::string where = program + " hub status --json";
    const Value* trusts = nullptr;
    if (!detail::parse(text, s, where, error) || !detail::object_at(s, where, error) || !detail::string_member(s, "version", where, m.hub_version, error) ||
        !detail::string_member(s, "commit", where, m.hub_commit, error) || !detail::string_member(s, "system", where, m.system, error) || !bool_member(s, "window", where, m.window, error) ||
        !engine_member(s, where, m.engine_version, m.engine_commit, error) || !range_member(s, where, m.contract_min, m.contract_max, error) ||
        !detail::array_member(s, "trusts", where, trusts, error))
        return false;
    m.channel = o.channel;
    std::vector<std::string> development;
    for (const Value& t : trusts->as_array()) {
        std::string kind, key;
        bool dev = false;
        if (!detail::object_at(t, where + " trusts", error) || !detail::string_member(t, "kind", where + " trusts", kind, error) || !detail::string_member(t, "key", where + " trusts", key, error) ||
            !bool_member(t, "development", where + " trusts", dev, error))
            return false;
        if (!detail::hex64(key)) { error = where + " trusts a key that is no 64 hex digits"; return false; }
        if (kind == kKindHub) m.keys.push_back(key);
        if (dev) development.push_back(kind + " " + hub_key_id(key));
    }
    if (!version_name(m.hub_version) || !detail::plain_name(m.hub_commit) || !detail::plain_name(m.system)) { error = where + " names no SemVer version, commit and system"; return false; }
    if (m.keys.empty() || m.keys.size() > kHubKeysMax) { error = where + " trusts " + std::to_string(m.keys.size()) + " Hub keys: one to three"; return false; }
    SigningKey key;
    out.development = !development.empty();
    if (!o.without_signature) {
        std::vector<SigningKey> previous;
        if (!hub_signing_keys(key, previous, error)) return false;
        const std::string signer = key.public_hex();
        out.key = hub_key_id(signer);
        out.development = signer == hub_development_key().public_hex();
        if (!out.development && !development.empty()) { error = "the program in " + root + " trusts a development key (" + development.front() + "): a JAGE Hub signed with a real key carries no development key"; return false; }
        if (std::find(m.keys.begin(), m.keys.end(), signer) == m.keys.end()) { error = "the program in " + root + " does not trust the Hub key " + out.key + " that signs it: it could not update itself from this package"; return false; }
    }
    std::vector<std::string> rels;
    if (!walk_root(root, {}, rels, error)) return false;
    std::sort(rels.begin(), rels.end());
    std::vector<ZipEntry> entries;
    entries.push_back(ZipEntry{std::string(kArchiveNames.manifest), {}, false});
    entries.push_back(ZipEntry{std::string(kArchiveNames.signature), {}, false});
    for (const std::string& r : rels) {
        if (kArchiveNames.meta(r)) continue;
        const std::string path = hub_prefix() + r;
        if (!hub_path(path)) { error = root + " holds " + r + ", a name a package cannot carry"; return false; }
        ZipEntry e{path, {}, true, false};
        if (!platform::read_file(platform::join(root, r), e.data)) { error = "cannot read " + platform::join(root, r); return false; }
        e.executable = detail::executable_file(platform::join(root, r));
        m.files.push_back(ExportFile{e.name, e.data.size(), detail::hash_hex(e.data), {}, e.executable});
        entries.push_back(std::move(e));
    }
    const std::string manifest = write_hub_manifest(m);
    entries[0].data.assign(manifest.begin(), manifest.end());
    if (!o.without_signature) {
        const SigningKey signing[] = {key};
        const std::string sig = signature_lines(signing, entries[0].data);
        entries[1].data.assign(sig.begin(), sig.end());
    }
    std::vector<std::uint8_t> zip;
    if (!write_zip(entries, zip, error)) return false;
    out.archive = platform::normalize_as_used(o.out);
    out.size = zip.size();
    out.sha256 = detail::hash_hex(zip);
    if (!platform::create_directories(std::string(platform::parent_path(out.archive))) || !platform::write_file(out.archive, zip)) { error = "cannot write " + out.archive; return false; }
    return true;
}

bool verify_hub_archive(std::string_view archive, HubManifest& out, std::string& key, std::vector<std::string>& mismatches, std::string& error) {
    mismatches.clear();
    std::vector<std::uint8_t> bytes;
    if (!platform::read_file_bounded(archive, kMaxArchiveBytes, bytes)) { error = "cannot read " + std::string(archive); return false; }
    std::shared_ptr<ZipTree> tree;
    return open_hub(std::move(bytes), archive, tree, out, key, mismatches, error);
}

bool verify_carried_archive(std::string_view archive, std::string_view sha256, HubManifest& out, std::string& key, std::vector<std::string>& mismatches, std::string& error) {
    mismatches.clear();
    std::vector<std::uint8_t> bytes;
    if (!platform::read_file_bounded(archive, kMaxArchiveBytes, bytes)) { error = "cannot read " + std::string(archive); return false; }
    if (!detail::hex64(sha256)) { error = std::string(archive) + " is named by no SHA-256: refused"; return false; }
    std::shared_ptr<ZipTree> tree;
    return open_hub(std::move(bytes), archive, tree, out, key, mismatches, error, sha256);
}

bool sign_carried_archive(std::string_view archive, std::string_view signed_archive, HubPackResult& out, std::string& error) {
    out = HubPackResult{};
    std::vector<std::uint8_t> bytes;
    if (!platform::read_file_bounded(archive, kMaxArchiveBytes, bytes)) { error = "cannot read " + std::string(archive); return false; }
    std::shared_ptr<ZipTree> tree;
    std::vector<std::string> mismatches;
    const std::string sha256 = detail::hash_hex(bytes);
    if (!open_hub(std::move(bytes), archive, tree, out.manifest, out.key, mismatches, error, sha256)) return false;
    if (!mismatches.empty()) { error = std::string(archive) + " does not match its manifest: " + detail::summary(mismatches); return false; }
    if (!out.key.empty()) { error = std::string(archive) + " carries the signature of the Hub key " + out.key + " already: publish it"; return false; }
    SigningKey key;
    std::vector<SigningKey> previous;
    if (!hub_signing_keys(key, previous, error)) return false;
    if (const std::vector<std::string>& k = out.manifest.keys; std::find(k.begin(), k.end(), key.public_hex()) == k.end()) {
        error = std::string(archive) + " does not trust the Hub key " + hub_key_id(key.public_hex()) + " that signs it: it could not update itself from this package";
        return false;
    }
    // the same archive but for its signature: the manifest's bytes, the files and their order stay
    constexpr const ArchiveNames& names = kArchiveNames;
    std::vector<ZipEntry> entries;
    entries.push_back(ZipEntry{std::string(names.manifest), {}, false});
    entries.push_back(ZipEntry{std::string(names.signature), {}, false});
    if (!tree->read(names.manifest, entries[0].data)) { error = "cannot read the manifest of " + std::string(archive); return false; }
    const SigningKey signing[] = {key};
    const std::string sig = signature_lines(signing, entries[0].data);
    entries[1].data.assign(sig.begin(), sig.end());
    for (const ExportFile& f : out.manifest.files) {
        ZipEntry e{f.path, {}, true, false};
        if (!tree->read(f.path, e.data)) { error = "cannot read " + f.path + " of " + std::string(archive); return false; }
        e.executable = f.executable;
        entries.push_back(std::move(e));
    }
    std::vector<std::uint8_t> zip;
    if (!write_zip(entries, zip, error)) return false;
    out.key = hub_key_id(key.public_hex());
    out.development = key.public_hex() == hub_development_key().public_hex();
    out.archive = platform::normalize_as_used(signed_archive);
    out.size = zip.size();
    out.sha256 = detail::hash_hex(zip);
    if (!platform::create_directories(std::string(platform::parent_path(out.archive))) || !platform::write_file(out.archive, zip)) { error = "cannot write " + out.archive; return false; }
    return true;
}

bool take_signature(const InstalledHub& installed, const std::vector<std::uint8_t>& bytes, std::string_view archive, std::string& error) {
    std::vector<std::uint8_t> sig;
    std::shared_ptr<ZipTree> tree;
    HubManifest m;
    std::string key, manifest;
    std::vector<std::string> mismatches;
    if (!open_hub(bytes, archive, tree, m, key, mismatches, error, {}, &manifest)) return false;
    if (!mismatches.empty() || installed.proof != kProofSetup || manifest != installed.manifest_sha256) { error = std::string(archive) + " is another build than the JAGE Hub in " + installed.folder; return false; }
    const std::string signature(kArchiveNames.signature);
    if (!tree->read(signature, sig)) { error = "cannot read the signature of " + std::string(archive); return false; }
    return write_replacing(platform::join(installed.folder, signature), std::string(as_text(sig)), error);
}

bool parse_hub_listing(std::string_view text, std::span<const std::string> signatures, HubListing& out, std::string& error) {
    out = HubListing{};
    const std::string where(kHubListing);
    if (text.size() > kMaxListingBytes) { error = where + " is larger than a listing can be: refused unread"; return false; }
    std::string key;
    if (!verify_hub_signature(as_bytes(text), signatures, "the JAGE Hub listing", key, error)) return false;
    Value v;
    std::string format;
    std::int64_t version = 0;
    const Value* list = nullptr;
    if (!detail::parse(text, v, where, error) || !detail::object_at(v, where, error) || !detail::string_member(v, "format", where, format, error) ||
        !detail::int_member(v, "version", where, version, error) || !detail::size_member(v, "generation", where, out.generation, error) ||
        !detail::int_member(v, "expires", where, out.expires, error) || !detail::array_member(v, "files", where, list, error))
        return false;
    if (format != kListingFormat || version != 1) { error = where + " is no " + std::string(kListingFormat) + " of version 1"; return false; }
    std::set<std::string> files;
    for (std::size_t i = 0; i < list->as_array().size(); ++i) {
        const Value& f = list->as_array()[i];
        const std::string at = where + " files " + std::to_string(i);
        HubListingEntry e;
        if (!detail::object_at(f, at, error) || !detail::string_member(f, "file", at, e.file, error) || !detail::string_member(f, "system", at, e.system, error) ||
            !detail::string_member(f, "hub_version", at, e.hub_version, error) || !detail::string_member(f, "hub_commit", at, e.hub_commit, error) ||
            !detail::string_member(f, "channel", at, e.channel, error) || !detail::size_member(f, "sequence", at, e.sequence, error) || !bool_member(f, "window", at, e.window, error) ||
            !bool_member(f, "bridge", at, e.bridge, error) || !detail::string_member(f, "key", at, e.key, error) || !engine_member(f, at, e.engine_version, e.engine_commit, error) ||
            !range_member(f, at, e.contract_min, e.contract_max, error) || !detail::size_member(f, "size", at, e.size, error) || !detail::string_member(f, "sha256", at, e.sha256, error))
            return false;
        if (!feed_file_name_valid(e.file) || !e.file.starts_with("hub-")) { error = at + " names the file " + e.file + ", which is no JAGE Hub package of its folder"; return false; }
        if (!files.insert(e.file).second) { error = at + " names " + e.file + " twice"; return false; }
        if (!version_name(e.hub_version) || !detail::plain_name(e.hub_commit) || !detail::plain_name(e.system) || !channel_name(e.channel)) { error = at + " names no version, commit, system and channel"; return false; }
        if (!key_id(e.key)) { error = at + " names no key id of 16 hex digits"; return false; }
        if (!detail::hex64(e.sha256)) { error = at + " has no SHA-256 of 64 hex digits"; return false; }
        out.files.push_back(std::move(e));
    }
    return true;
}

bool publish_hub(std::string_view feed, std::span<const std::string> archives, std::uint32_t keep, bool bridge, std::vector<HubListingEntry>& added, std::string& error, std::uint32_t days) {
    added.clear();
    const std::string folder = platform::normalize_as_used(feed), hub = platform::join(folder, std::string(kHubFolder));
    const std::string named = feed_signature_class(folder);
    if (!named.empty() && named != "public") { error = "the feed " + folder + " is the feed of class " + named + ": JAGE Hub releases go into the feed of class public"; return false; }
    SigningKey key;
    std::vector<SigningKey> previous;
    if (!hub_signing_keys(key, previous, error)) return false;
    if (!platform::create_directories(hub)) { error = "cannot write " + hub; return false; }
    platform::FileLock lock;
    const std::string lock_file = platform::join(folder, "index.lock");
    bool held = false;
    for (int i = 0; i < 50 && !(held = lock.acquire(lock_file)); ++i) platform::sleep_ns(100000000);
    if (!held) { error = "another publisher writes the feed " + folder + " (it holds " + lock_file + ")"; return false; }
    HubListing listing;
    const std::string listing_file = platform::join(hub, std::string(kHubListing));
    if (archives.empty() && !platform::exists(listing_file)) { error = "the feed " + folder + " holds no JAGE Hub listing to renew: publish an archive into it"; return false; }
    if (platform::exists(listing_file)) {
        std::string text;
        std::vector<std::string> sigs;
        if (!read_listing_files(hub, text, sigs, error) || !parse_hub_listing(text, sigs, listing, error)) { error = folder + ": " + error; return false; }
    }
    std::uint64_t sequence = 0;
    std::set<std::string> gone;
    for (const HubListingEntry& e : listing.files) sequence = std::max(sequence, e.sequence);
    for (const std::string& archive : archives) {
        std::vector<std::uint8_t> bytes;
        if (!platform::read_file_bounded(archive, kMaxArchiveBytes, bytes)) { error = "cannot read " + archive; return false; }
        std::shared_ptr<ZipTree> tree;
        HubManifest m;
        std::string signer;
        std::vector<std::string> mismatches;
        if (!open_hub(bytes, archive, tree, m, signer, mismatches, error)) return false;
        if (!mismatches.empty()) { error = archive + " does not match its signed manifest: " + detail::summary(mismatches); return false; }
        if (bridge && m.keys.size() < 2) { error = archive + " trusts the one Hub key " + hub_key_id(m.keys.front()) + ": a bridge release trusts the old key and the new one"; return false; }
        tree.reset();
        const std::string name = hub_file_name(m), dest = platform::join(hub, name);
        if (platform::normalize_as_used(archive) != dest && !platform::write_file(dest, bytes)) { error = "cannot write " + dest; return false; }
        std::erase_if(listing.files, [&](const HubListingEntry& e) { return e.file == name; });
        HubListingEntry e{name, m.system, m.hub_version, m.hub_commit, m.channel, signer, m.engine_version, m.engine_commit, detail::hash_hex(bytes), ++sequence, bytes.size(), m.window,
                          bridge, m.contract_min, m.contract_max};
        listing.files.push_back(e);
        added.push_back(std::move(e));
    }
    if (keep > 0) {
        std::set<std::string> systems;
        for (const HubListingEntry& e : listing.files) systems.insert(e.system);
        for (const std::string& system : systems) {
            std::vector<const HubListingEntry*> nights;
            for (const HubListingEntry& e : listing.files)
                if (e.system == system && e.channel == "nightly" && !e.bridge) nights.push_back(&e);
            std::sort(nights.begin(), nights.end(), [](const HubListingEntry* a, const HubListingEntry* b) { return a->sequence > b->sequence; });
            for (std::size_t i = keep; i < nights.size(); ++i) gone.insert(nights[i]->file);
        }
        std::erase_if(listing.files, [&](const HubListingEntry& e) { return gone.count(e.file) != 0; });
    }
    std::sort(listing.files.begin(), listing.files.end(), [](const HubListingEntry& a, const HubListingEntry& b) { return a.sequence < b.sequence; });
    const std::string text = core::json::write(listing_json(listing.generation + 1, now_seconds() + std::int64_t{days} * 24 * 3600, listing.files));
    std::vector<SigningKey> signers{key};
    signers.insert(signers.end(), previous.begin(), previous.end());
    const std::string sig = signature_lines(signers, as_bytes(text));
    const std::string next = platform::join(hub, std::string(kNextSignature)), signature = platform::join(hub, std::string(kHubListingSignature));
    // the new signature beside the old one, the listing, then the signature in place: a reader finds a pair that verifies at every moment
    if (!platform::write_text(next, sig)) { error = "cannot write " + next; return false; }
    if (!platform::write_text(listing_file, text)) { (void)platform::remove_file(next); error = "cannot write " + listing_file; return false; }
    if (!write_replacing(signature, sig, error)) return false;
    (void)platform::remove_file(next);
    for (const std::string& g : gone) (void)platform::remove_file(platform::join(hub, g));
    return true;
}

bool read_hub_listing_files(std::string_view feed, std::string& text, std::vector<std::string>& signatures, bool& none, std::string& error) {
    const std::string hub = platform::join(platform::normalize_as_used(feed), std::string(kHubFolder));
    none = !platform::exists(platform::join(hub, std::string(kHubListing)));
    return none || read_listing_files(hub, text, signatures, error);
}

bool read_hub_listing(std::string_view home, const FeedSource& source, bool remember, HubListing& out, bool& none, std::string& error) {
    out = HubListing{};
    none = false;
    const std::string h = detail::package_home(home);
    std::string text;
    std::vector<std::string> sigs;
    if (is_feed_url(source.location)) {
        std::vector<std::uint8_t> body;
        int status = 0;
        if (!detail::service_get(source, "/v1/hub", kMaxListingBytes * 2, body, status, error, nullptr, assets::http::small_answer_deadline(60000))) {
            if (status == 404) { none = true; error.clear(); return true; }
            return false;
        }
        Value v;
        std::string format;
        const Value* list = nullptr;
        const std::string where = source.location + "/v1/hub";
        if (!detail::parse(as_text(body), v, where, error) || !detail::object_at(v, where, error) || !detail::string_member(v, "format", where, format, error) ||
            !detail::string_member(v, "listing", where, text, error) || !detail::array_member(v, "signatures", where, list, error))
            return false;
        if (format != kViewFormat) { error = where + " is no " + std::string(kViewFormat); return false; }
        for (const Value& s : list->as_array())
            if (s.type() == Type::String) sigs.push_back(s.as_string());
    } else {
        if (!read_hub_listing_files(source.location, text, sigs, none, error)) return false;
        if (none) return true;
    }
    if (!parse_hub_listing(text, sigs, out, error)) { error = source.location + ": " + error; return false; }
    return check_generation(h, feed_location(source.location), out.generation, remember, error);
}

bool forget_hub_generations(std::string_view home, std::string_view location, std::string& error, std::size_t* forgotten) {
    if (forgotten != nullptr) *forgotten = 0;
    const std::string file = seen_path(detail::package_home(home));
    if (!platform::exists(file)) return true;
    Value v;
    if (!detail::read_json_file(file, v, error)) return false;
    Value* seen = v.find("seen");
    if (seen == nullptr || seen->type() != Type::Array) { error = file + " is no list of seen JAGE Hub listings"; return false; }
    const std::string key = feed_location(location);
    const std::size_t gone = std::erase_if(seen->as_array(), [&](const Value& s) { const Value* l = s.find("location"); return l != nullptr && l->type() == Type::String && l->as_string() == key; });
    if (forgotten != nullptr) *forgotten = gone;
    return write_replacing(file, core::json::write(v), error);
}

const HubListingEntry* choose_hub(const HubListing& listing, std::string_view version, std::string_view channel, std::string& error) {
    const std::string system(core::build_platform());
    const std::vector<HubKey> trusted = trusted_hub_keys();
    const HubListingEntry* pick = nullptr;
    bool untrusted = false;
    for (const HubListingEntry& e : listing.files) {
        if (e.system != system || (!version.empty() && e.hub_version != version) || (channel != "nightly" && e.channel != "stable")) continue;
        if (trusted_by_id(trusted, e.key) == nullptr) { untrusted = true; continue; }
        if (pick == nullptr || e.sequence > pick->sequence) pick = &e;
    }
    if (pick == nullptr)
        error = "the listing offers no JAGE Hub for " + system + (version.empty() ? std::string() : " of version " + std::string(version)) + " on the " + std::string(channel) + " channel" +
                (untrusted ? " signed with a Hub key this engine trusts" : "");
    return pick;
}

bool install_hub(const HubInstallOptions& o, InstalledHub& out, std::string& error) {
    out = InstalledHub{};
    if (!channel_name(o.channel)) { error = "--channel is stable or nightly"; return false; }
    if (!detail::check_running_engine(error)) return false;
    const std::string home = detail::package_home(o.home);
    if (!detail::private_home(home, error)) return false;
    platform::FileLock lock;
    if (!lock_hub(home, lock, "hub install", error)) return false;
    std::string selected, refused;
    if ((!settle_current(home, o.use, refused) || !read_selection(home, selected, refused)) && !o.use) {
        error = refused + ": jage-hub-package install --use, or jage-hub-package use <version>, writes it again";
        return false;
    }
    std::vector<std::uint8_t> bytes;
    std::string archive, source;
    const HubListingEntry* entry = nullptr;
    HubListing listing;
    if (!o.from.empty() && !is_feed_url(o.from) && platform::exists(o.from) && !platform::is_directory(o.from)) {
        if (!o.version.empty()) { error = "an archive names its version itself: jage-hub-package install --from <archive>, without --version"; return false; }
        archive = platform::normalize_as_used(o.from);
        if (!platform::read_file_bounded(archive, kMaxArchiveBytes, bytes)) { error = "cannot read " + archive + ", or it is larger than a package can be"; return false; }
    } else {
        std::vector<FeedSource> sources;
        if (!o.from.empty()) {
            FeedSource s;
            if (!resolve_feed(home, o.from, o.token_file, o.pin, s, error)) return false;
            sources.push_back(std::move(s));
        } else if (!read_feed_sources(home, sources, error)) {
            return false;
        }
        if (sources.empty()) { error = "no feed is configured: jage-hub-package install --from <archive, feed folder or URL>"; return false; }
        std::string why;
        for (const FeedSource& s : sources) {
            bool none = false;
            if (!read_hub_listing(home, s, true, listing, none, error)) return false;
            if (none) { why = "the feed " + s.location + " holds no JAGE Hub listing"; continue; }
            if (!hub_listing_current(listing, feed_location(s.location), error)) return false;
            if ((entry = choose_hub(listing, o.version, o.channel, why)) == nullptr) continue;
            if (o.version.empty() && !o.older && !newer_than_current(home, *entry, s.location, error)) return false;
            if (!fetch_entry(s, *entry, bytes, error)) return false;
            archive = entry->file;
            source = feed_location(s.location);
            break;
        }
        if (entry == nullptr) { error = why.empty() ? "no configured feed lists a JAGE Hub" : why; return false; }
    }
    std::shared_ptr<ZipTree> tree;
    std::vector<std::string> mismatches;
    HubManifest& m = out.manifest;
    std::string manifest;
    // a feed's archive carries the Hub key's signature whatever the caller says
    if (entry != nullptr && !o.carried_sha256.empty()) { error = archive + " comes from a feed, which carries no download"; return false; }
    if (!open_hub(std::move(bytes), archive, tree, m, out.key, mismatches, error, o.carried_sha256, &manifest)) return false;
    if (!mismatches.empty()) { error = archive + " does not match its signed manifest: " + detail::summary(mismatches); return false; }
    if (entry != nullptr && (!entry_matches(*entry, m) || entry->key != out.key)) { error = archive + " is another release than its listing entry names: refused"; return false; }
    if (m.system != core::build_platform()) { error = "the JAGE Hub package is for " + m.system + ", this machine runs " + std::string(core::build_platform()); return false; }
    if (entry == nullptr && o.use && !o.older) {
        if (const std::string in_use = higher_in_use(home, m.hub_version); !in_use.empty()) {
            error = "JAGE Hub " + in_use + " is installed and newer than the " + m.hub_version + " of " + archive + ": --older installs this one all the same";
            return false;
        }
    }
    const std::string dest = platform::join(hubs_folder(home), m.hub_version);
    if (program_runs_below(platform::executable_path(), dest)) { error = "this program runs from " + dest + ": install that JAGE Hub again from another one"; return false; }
    const std::string partial = platform::join(hubs_folder(home), "." + m.hub_version + ".partial-" + std::to_string(platform::current_process_id()));
    ExportManifest files = files_only(m);
    if (macos_system(m.system)) {
        // unpacked beside its place and looked at there, so a version the check refuses was never installed
        if (!o.platform_check && (hub_keys_compiled() || !engine_in_build_tree())) {
            error = "this program does not compare Apple's signature of a JAGE Hub: jage-hub hub install --from <archive, feed folder or URL> does, and installs it";
            return false;
        }
        const std::string unpacked = platform::join(partial, "hub");
        std::string note;
        (void)platform::remove_directory(partial);
        const bool placed = detail::extract_package(*tree, archive, files, hub_prefix(), {}, platform::join(partial, "new"), unpacked, error) &&
                            (!o.platform_check || o.platform_check(unpacked, note, error)) && place_folder(unpacked, dest, error);
        (void)platform::remove_directory(partial);
        if (!placed) return false;
    } else if (!detail::extract_package(*tree, archive, files, hub_prefix(), {}, partial, dest, error)) {
        return false;
    }
    if (!ensure_program_link(dest, m, error)) return false;
    // the files just written from the verified archive; a cache that cannot be written is only lost time
    (void)detail::record_verified(files_only(m), cache_folder(dest), hub_prefix(), {}, verified_cache(manifest));
    out.folder = dest;
    out.manifest_sha256 = manifest;
    out.proof = out.key.empty() ? kProofSetup : kProofManifest;
    out.sequence = entry != nullptr ? entry->sequence : 0;
    if (!record_installed(home, m, out.sequence, source, out.key.empty() ? std::string_view(manifest) : std::string_view(), error)) return false;
    if (o.use || selected.empty()) {
        InstalledHub used;
        if (!use_locked(home, m.hub_version, used, error)) return false;
    }
    out.current = selected_version(home) == m.hub_version;
    return true;
}

bool list_hubs(std::string_view home, std::vector<InstalledHub>& out, std::vector<std::string>& problems, std::string& error) {
    out.clear();
    problems.clear();
    error.clear();
    const std::string h = detail::package_home(home), folder = hubs_folder(h);
    std::vector<platform::FileInfo> entries;
    if (!platform::is_directory(folder) || !platform::list_directory(folder, entries)) return true;
    std::string selected, refused;
    if (!read_selection(h, selected, refused)) problems.push_back(std::string(kHubCurrent) + ": " + refused);
    for (const platform::FileInfo& e : entries) {
        if (!e.directory || e.link || e.name.starts_with(".") || e.name == kHubCurrent) continue;
        InstalledHub x;
        std::string why;
        if (!find_installed(h, e.name, x, why)) { problems.push_back(e.name + ": " + why); continue; }
        out.push_back(std::move(x));
    }
    return true;
}

bool use_hub(std::string_view home, std::string_view version, InstalledHub& out, std::string& error) {
    out = InstalledHub{};
    platform::FileLock lock;
    return lock_hub(detail::package_home(home), lock, "hub use", error) && use_hub_locked(home, version, out, error);
}

bool use_hub_locked(std::string_view home, std::string_view version, InstalledHub& out, std::string& error) {
    out = InstalledHub{};
    const std::string h = detail::package_home(home);
    // the state's row before the switch: false always leaves the selection as it was
    if (!find_installed(h, version, out, error)) return false;
    if (out.proof == kProofManifest) {
        Value state;
        if (!read_state(h, state, error)) return false;
        if (state_row(state, version) == nullptr && !record_installed(h, out.manifest, out.sequence, {}, {}, error)) return false;
    }
    return use_locked(h, version, out, error);
}

bool current_hub(std::string_view home, std::string& version, std::string& error) { return read_selection(detail::package_home(home), version, error); }

std::string hub_launcher_path(std::string_view home) { return platform::join(current_folder(detail::package_home(home)), std::string(kHubWindowProgram)); }

bool place_hub_launcher(std::string_view home, std::string& error) {
#if defined(_WIN32)
    platform::FileLock lock;
    return lock_hub(detail::package_home(home), lock, "hub launcher", error) && place_hub_launcher_locked(home, error);
#else
    return place_hub_launcher_locked(home, error);
#endif
}

bool place_hub_launcher_locked(std::string_view home, std::string& error) {
#if defined(_WIN32)
    const std::string h = detail::package_home(home);
    if (!settle_current(h, false, error)) return false;
    std::string version;
    if (!read_selection(h, version, error)) return false;
    if (version.empty()) { error = "no JAGE Hub is current in " + h + ": jage-hub-package use <version> selects one"; return false; }
    const std::vector<std::string> sources = launcher_sources(h, version);
    std::vector<std::uint8_t> bytes;
    if (detail::launcher_source(sources, bytes).empty()) {
        error = "no " + std::string(kHubLauncher) + ".exe in " + platform::join(hubs_folder(h), version) + " or beside this program in " + platform::executable_directory() +
                ": the system entries would find no JAGE Hub in " + current_folder(h);
        return false;
    }
    return detail::replace_launcher(hub_launcher_path(h), bytes, error);
#else
    (void)home;
    error.clear();
    return true;
#endif
}

bool remove_hub(std::string_view home, std::string_view version, bool& was_current, std::string& error) {
    was_current = false;
    const std::string h = detail::package_home(home);
    platform::FileLock lock;
    if (!lock_hub(h, lock, "hub remove", error)) return false;
    if (!version_name(version) || !platform::is_directory(platform::join(hubs_folder(h), std::string(version)))) { error = "JAGE Hub " + std::string(version) + " is not installed in " + h; return false; }
    std::string unsettled;
    (void)settle_current(h, false, unsettled);
    const std::string folder = platform::join(hubs_folder(h), std::string(version));
    std::string selected, refused;
    const bool readable = read_selection(h, selected, refused);
    was_current = readable && selected == version;
    if (program_runs_below(platform::executable_path(), folder)) { error = "this program runs from " + folder + ": remove that JAGE Hub from another one, or jage-hub-package use <another version> and quit it first"; return false; }
    if (was_current && hub_window_runs()) {
        error = "JAGE Hub " + std::string(version) + " is in use and its window runs (it holds " + hub_instance_lock_path() + "): quit JAGE Hub, or jage-hub-package use <another version>, then remove it";
        return false;
    }
    if (!readable && hub_window_runs()) {
        error = "JAGE Hub " + std::string(version) + " may be the one whose window runs (it holds " + hub_instance_lock_path() + "), and which one is current is not known: " + refused +
                ". Quit JAGE Hub, or jage-hub-package use <another version>, then remove it";
        return false;
    }
    // the selection first: a process that ends in between leaves an installed version nobody selects, never a selection of a missing one
    const std::string selection = selection_file(h);
    if (was_current && !platform::remove_file(selection)) { error = "cannot remove the selection " + selection; return false; }
    if (!detail::remove_aside(folder, error)) {
        // gone from its place with files left aside: no version to select
        if (was_current && platform::is_directory(folder) && !platform::write_text(selection, std::string(version) + "\n")) error += "; no JAGE Hub is current now: jage-hub-package use <version> selects one";
        return false;
    }
    return forget_installed(h, version, error);
}

bool verify_hub(std::string_view home, std::string_view version, InstalledHub& out, std::vector<std::string>& mismatches, std::string& error) {
    HubVerifyCount count;
    return verify_hub(home, version, false, out, mismatches, count, error);
}

bool verify_hub(std::string_view home, std::string_view version, bool trust_cache, InstalledHub& out, std::vector<std::string>& mismatches, HubVerifyCount& count,
                std::string& error) {
    out = InstalledHub{};
    mismatches.clear();
    count = HubVerifyCount{};
    const std::string h = detail::package_home(home);
    std::string v(version);
    if (v.empty()) {
        if (!read_selection(h, v, error)) return false;
        if (v.empty()) { error = "no JAGE Hub is current in " + h + ": name a version"; return false; }
    }
    if (!find_installed(h, v, out, error)) return false;
    return check_installed(out, trust_cache, mismatches, count, error);
}

std::string hub_version_folder(std::string_view program) {
    const std::string p = platform::normalize_as_used(program);
    for (const std::string_view rel : {std::string_view("bin/jage-hub"), std::string_view("bin/jage-hub.exe"), std::string_view("JAGE Hub.exe"), kHubBundleProgram}) {
        if (p.size() <= rel.size() + 1 || !p.ends_with(rel) || p[p.size() - rel.size() - 1] != '/') continue;
        const std::string folder = p.substr(0, p.size() - rel.size() - 1);
        if (platform::file_name(platform::parent_path(folder)) == kHubFolder && version_name(platform::file_name(folder))) return folder;
    }
    return {};
}

bool check_hub_program(std::string_view program, InstalledHub& out, std::vector<std::string>& mismatches, bool& packaged, HubVerifyCount& count, std::string& error) {
    out = InstalledHub{};
    mismatches.clear();
    count = HubVerifyCount{};
    const std::string folder = hub_version_folder(program);
    packaged = !folder.empty();
    if (!packaged) return true;
    const std::string hubs(platform::parent_path(folder));
    if (!find_installed(std::string(platform::parent_path(hubs)), platform::file_name(folder), out, error)) return false;
    return check_installed(out, true, mismatches, count, error);
}

bool check_running_hub(InstalledHub& out, std::vector<std::string>& mismatches, bool& packaged, HubVerifyCount& count, std::string& error) {
    return check_hub_program(platform::executable_path(), out, mismatches, packaged, count, error);
}

bool check_hub_start(std::string_view home, std::string_view version, std::string& error) {
    InstalledHub x;
    if (!find_installed(detail::package_home(home), version, x, error)) return false;
    if (x.proof == kProofBundle) return true;
    std::vector<std::string> mismatches;
    HubVerifyCount count;
    if (!check_installed(x, true, mismatches, count, error)) return false;
    if (mismatches.empty()) return true;
    error = "JAGE Hub " + x.manifest.hub_version + " in " + x.folder + " is not as it was installed: " + detail::summary(mismatches);
    return false;
}

bool check_running_start(std::string& error) {
    const std::string folder = hub_version_folder(platform::executable_path());
    return folder.empty() || check_hub_start(platform::parent_path(platform::parent_path(folder)), platform::file_name(folder), error);
}

bool record_hub_verified(std::string_view folder, std::string& error) {
    InstalledHub x;
    const std::string f = cache_folder(std::string(folder));
    if (!read_installed(f, x, error)) return false;
    const std::string cache = verified_cache(x.manifest_sha256);
    if (!detail::record_verified(files_only(x.manifest), f, hub_prefix(), {}, cache)) { error = "cannot write " + cache; return false; }
    return true;
}

bool find_hub(FoundHub& out) {
    out = FoundHub{};
    std::string named;
    if (platform::get_env("JAGE_HUB", named) && !named.empty()) {
        if (!platform::exists(named)) return false;
        out.program = platform::normalize_as_used(named);
        out.window = true;
        out.named = true;
        return true;
    }
    const std::string home = export_home();
    std::string version;
    if (!read_selection(home, version, out.refused) || version.empty()) return false;
    const std::string program = hub_program_in(platform::join(hubs_folder(home), version));
    if (!platform::exists(program)) return false;
    out.program = program;
    Value state;
    std::string error;
    if (read_state(home, state, error))
        if (const Value* row = state_row(state, version))
            if (const Value* w = row->find("window"); w != nullptr && w->type() == Type::Bool) { out.window = w->as_bool(); return true; }
    InstalledHub x;
    if (read_installed(platform::join(hubs_folder(home), version), x, error)) out.window = x.manifest.window;
    return true;
}

std::vector<std::string> hub_open_arguments(std::string_view page, std::string_view project, std::string_view engine_commit) {
    std::vector<std::string> a{"open"};
    if (!page.empty()) { a.emplace_back("--page"); a.emplace_back(page); }
    if (!project.empty()) { a.emplace_back("--project"); a.emplace_back(hub_folder_argument(project)); }
    if (!engine_commit.empty()) { a.emplace_back("--engine"); a.emplace_back(engine_commit); }
    return a;
}

std::vector<std::string> hub_project_add_arguments(std::string_view folder, std::string_view engine_commit) {
    std::vector<std::string> a{"project", "add", hub_folder_argument(folder)};
    if (!engine_commit.empty()) { a.emplace_back("--engine"); a.emplace_back(engine_commit); }
    a.emplace_back("--opened");
    return a;
}

}  // namespace jage::build
