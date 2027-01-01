#include "first_install.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <utility>

#include "code_files.hpp"
#include "engine_client.hpp"
#include "identity.hpp"
#include "projects.hpp"
#include "release_source.hpp"
#include "self_update.hpp"
#include "state.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/build/zip.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/app_icon.hpp"
#include "jage/platform/engine_pin.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;
namespace cs = build::codesign;

constexpr std::string_view kEntryId = "io.jage.hub";
constexpr std::string_view kPublisher = "SilentFuture UG (haftungsbeschraenkt)";
constexpr std::string_view kIntegrationFile = "integration.json";
constexpr std::string_view kScriptStart = "#!/bin/sh\nset -eu\n# Installs JAGE Hub ";
constexpr std::size_t kScriptBytes = 16384;  // more than the script before the archive takes
constexpr int kLockTries = 500;  // 20 ms each: another writer of the home's Hub holds hub.lock for one install at most

std::string hubs_folder(std::string_view home) { return platform::join(home, std::string(build::kHubFolder)); }

// the folder of the home's current Hub, empty with the reason when none is selected, its selection is refused or its folder is gone
std::string current_hub_folder(std::string_view home, std::string& error) {
    std::string version;
    if (!build::current_hub(home, version, error)) return {};
    const std::string folder = version.empty() ? std::string() : platform::join(hubs_folder(home), version);
    if (!folder.empty() && platform::is_directory(folder)) return folder;
    error = "no JAGE Hub is current in " + hubs_folder(home);
    return {};
}

bool macos_system(std::string_view system) { return system.starts_with("macos"); }

std::string bytes_text(std::uint64_t n) {
    char text[48];
    std::snprintf(text, sizeof text, "%.1f MB (%llu bytes)", static_cast<double>(n) / 1e6, static_cast<unsigned long long>(n));
    return text;
}

bool lock_home(std::string_view home, platform::FileLock& lock, std::string& error) {
    for (int i = 0; i < kLockTries; ++i) {
        bool busy = false;
        if (lock_hub_group(home, lock, "hub install", error, &busy)) return true;
        if (!busy) return false;
        platform::sleep_ns(20'000'000);
    }
    return false;
}

// the volume's free bytes where the home is or will be: the nearest folder that exists
bool enough_space(std::string_view home, std::uint64_t needed, const FreeBytes& free_bytes, std::string_view what, std::string& error) {
    std::string probe(home);
    while (!probe.empty() && !platform::exists(probe)) {
        const std::string_view parent = platform::parent_path(probe);
        if (parent == probe) break;
        probe = std::string(parent);
    }
    std::uint64_t free = 0;
    if (probe.empty() || !free_bytes || !free_bytes(probe, free) || free >= needed) return true;
    error = "the home " + std::string(home) + " needs " + bytes_text(needed) + " free for " + std::string(what) + ", its volume has " + bytes_text(free) +
            ": free some space, then install again";
    return false;
}

// the files of a folder by relative path, a link refused: a bundle a vendor sealed carries none
bool folder_files(const std::string& folder, std::vector<std::string>& files, std::uint64_t& bytes, std::string& error) {
    std::vector<TreeEntry> entries;
    if (!platform::is_directory(folder) || !walk(folder, {}, entries)) { error = "cannot read " + folder; return false; }
    bytes = 0;
    for (const TreeEntry& e : entries) {
        if (e.link) { error = folder + " holds the link " + e.rel + ", which JAGE Hub's bundle never carries"; return false; }
        platform::FileInfo info;
        if (!platform::stat(platform::join(folder, e.rel), info)) { error = "cannot read " + platform::join(folder, e.rel); return false; }
        bytes += info.size;
        files.push_back(e.rel);
    }
    return true;
}

bool copy_files(const std::string& from, const std::vector<std::string>& files, const std::string& to, std::string& error) {
    for (const std::string& rel : files) {
        const std::string src = platform::join(from, rel), dst = platform::join(to, rel);
        std::vector<std::uint8_t> bytes;
        if (!platform::read_file(src, bytes)) { error = "cannot read " + src; return false; }
        if (!platform::create_directories(std::string(platform::parent_path(dst))) || !platform::write_file(dst, bytes) ||
            (platform::is_executable(src) && !platform::set_executable(dst))) {
            error = "cannot write " + dst;
            return false;
        }
    }
    return true;
}

// the archive's unpacked size from its manifest, read only after its signature verified with a trusted Hub key and every file matched; `carried`: the
// SHA-256 of the archive this program came with, which may lack the signature
bool archive_bytes(const std::string& file, std::string_view carried, std::uint64_t& out, std::string& error) {
    build::HubManifest m;
    std::string key;
    std::vector<std::string> mismatches;
    if (carried.empty() ? !build::verify_hub_archive(file, m, key, mismatches, error) : !build::verify_carried_archive(file, carried, m, key, mismatches, error)) return false;
    if (!mismatches.empty()) { error = file + " does not match its signed manifest: " + mismatches.front(); return false; }
    out = 0;
    for (const build::ExportFile& f : m.files) out += f.size;
    return true;
}

std::string sha256_of(const std::vector<std::uint8_t>& bytes) { return core::sha256(std::span<const std::uint8_t>(bytes)).hex(); }

// the setup resource as a file in a private folder of its own, so the library's verifier reads it
bool resource_file(std::string& file, std::string& folder, std::string& sha256, std::string& error) {
    std::vector<std::uint8_t> bytes;
    if (!setup_archive(bytes)) { error = "this program carries no JAGE Hub archive"; return false; }
    sha256 = sha256_of(bytes);
    folder = platform::join(platform::temp_directory(), "jage-hub-setup-" + std::to_string(platform::current_process_id()));
    file = platform::join(folder, "setup.jageexport");
    if (!platform::create_private_directories(folder) || !platform::write_file(file, bytes)) { error = "cannot write " + file; return false; }
    return true;
}

bool save_record(const platform::IntegrationRecord& record, void* user) {
    const std::string& file = *static_cast<const std::string*>(user);
    const std::string temp = platform::temp_sibling(file);
    return platform::create_directories(std::string(platform::parent_path(file))) && platform::write_text(temp, platform::integration_record_json(record)) && platform::replace_file(temp, file);
}

bool install_file(std::string_view home, const std::string& archive, std::string_view carried, const FreeBytes& free_bytes, Installed& out, std::string& error, bool older) {
    out = Installed{};
    std::uint64_t bytes = 0;
    if (!archive_bytes(archive, carried, bytes, error)) { error = archive + ": " + error; return false; }
    if (!enough_space(home, bytes, free_bytes, "JAGE Hub", error)) return false;
    build::HubInstallOptions o;
    o.from = archive;
    o.use = true;
    o.older = older;
    o.home = std::string(home);
    o.carried_sha256 = std::string(carried);
    o.platform_check = own_platform_check();
    build::InstalledHub x;
    if (!build::install_hub(o, x, error)) return false;
    out.version = x.manifest.hub_version;
    out.commit = x.manifest.hub_commit;
    out.folder = x.folder;
    out.proof = x.proof;
    return true;
}

// the value of the line `<name>='<value>'` of an install file's script
std::string script_value(std::string_view script, std::string_view name) {
    const std::string start = "\n" + std::string(name) + "='";
    const std::size_t at = script.find(start);
    if (at == std::string_view::npos) return {};
    const std::size_t from = at + start.size(), to = script.find("'\n", from);
    return to == std::string_view::npos ? std::string() : std::string(script.substr(from, to - from));
}

// `inner` lies at or below `outer`, both resolved where they exist
bool inside(std::string_view inner, std::string_view outer) {
    const std::string a = platform::normalize(platform::resolved_path(inner).empty() ? std::string(inner) : platform::resolved_path(inner));
    const std::string b = platform::normalize(platform::resolved_path(outer).empty() ? std::string(outer) : platform::resolved_path(outer));
    return a == b || (a.size() > b.size() && a.starts_with(b) && a[b.size()] == '/');
}

}  // namespace

StartWay start_way(const StartFacts& f) noexcept {
    if (!f.keys_compiled || f.build_folder || f.below_home) return StartWay::Run;
    if (f.current && !f.newer) return StartWay::HandOver;
    return StartWay::Install;
}

StartFacts start_facts(std::string_view home) {
    StartFacts f;
    std::string seam;
    const bool test = !build::hub_keys_compiled() && build::engine_in_build_tree() && platform::get_env("JAGE_HUB_TEST_FIRST_INSTALL", seam) && seam == "1";
    f.keys_compiled = build::hub_keys_compiled() || test;
    f.build_folder = hub_from_build_folder() && !test;
    f.below_home = build::program_runs_below(platform::executable_path(), hubs_folder(home));
    std::string why;
    const std::string folder = current_hub_folder(home, why);
    f.current = !folder.empty();
    if (f.current) {
        bool valid = false;
        const int order = build::compare_engine_versions(hub_version(), platform::file_name(folder), valid);
        f.newer = valid && order > 0;
    }
    return f;
}

std::string newer_current_hub(std::string_view home) {
    std::string why;
    const std::string folder = current_hub_folder(home, why);
    bool valid = false;
    const std::string version(platform::file_name(folder));
    const int order = folder.empty() ? 0 : build::compare_engine_versions(hub_version(), version, valid);
    return valid && order < 0 ? version : std::string();
}

Launch system_launch() {
    return [](std::string_view program, std::span<const std::string_view> args) { return platform::launch_detached(platform::ProgramClass::Engine, program, args); };
}

bool hand_over(std::string_view home, std::span<const std::string> open_args, const Launch& launch, std::string& error) {
    std::string back, why;
    if (!end_open_switch(home, back, why)) core::emit(core::Severity::Warning, "hub", "open: " + why);
    else if (!back.empty()) core::emit(core::Severity::Warning, "hub", "open: the JAGE Hub switched to did not confirm its start, so " + back + " is current again");
    return start_installed_hub(home, open_args, launch, error);
}

bool start_installed_hub(std::string_view home, std::span<const std::string> open_args, const Launch& launch, std::string& error) {
    const std::string folder = current_hub_folder(home, error);
    if (folder.empty() || !build::check_hub_start(home, platform::file_name(folder), error)) return false;
    std::string program;
    std::vector<std::string_view> args;
#if defined(__APPLE__)
    const std::string bundle = platform::join(folder, std::string(build::kHubBundle));
    if (platform::is_directory(bundle)) {
        program = "/usr/bin/open";
        args = {"-n", bundle, "--args"};
    }
#elif defined(_WIN32)
    program = platform::join(folder, std::string(build::kHubWindowProgram));
#endif
    if (program.empty()) program = build::hub_program_in(folder);
    args.emplace_back("open");
    for (const std::string& a : open_args) args.emplace_back(a);
    if (launch(program, args) == 0) { error = "cannot start " + program; return false; }
    return true;
}

bool setup_archive(std::vector<std::uint8_t>& out) {
    out.clear();
#if defined(_WIN32)
    HRSRC found = ::FindResourceW(nullptr, L"JAGE_HUB_ARCHIVE", MAKEINTRESOURCEW(10));
    if (found == nullptr) return false;
    const DWORD size = ::SizeofResource(nullptr, found);
    HGLOBAL loaded = ::LoadResource(nullptr, found);
    const void* data = loaded != nullptr ? ::LockResource(loaded) : nullptr;
    if (data == nullptr || size == 0) return false;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    out.assign(bytes, bytes + size);
    return true;
#else
    return false;
#endif
}

bool make_setup_program(std::string_view window, std::string_view archive, std::string_view out, std::string& error) {
    std::vector<std::uint8_t> program, bytes;
    if (!platform::read_file(window, program)) { error = "cannot read " + std::string(window); return false; }
    if (!platform::read_file(archive, bytes) || bytes.empty()) { error = "cannot read " + std::string(archive); return false; }
    std::uint64_t unpacked = 0;
    if (!archive_bytes(std::string(archive), sha256_of(bytes), unpacked, error)) { error = std::string(archive) + ": " + error; return false; }
#if defined(_WIN32)
    const std::string temp = platform::temp_sibling(out);
    if (!platform::write_file(temp, program)) { error = "cannot write " + temp; return false; }
    const auto wide = [](std::string_view text) {
        std::wstring w(static_cast<std::size_t>(::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0)), L'\0');
        if (!w.empty()) (void)::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), w.data(), static_cast<int>(w.size()));
        return w;
    };
    HANDLE h = ::BeginUpdateResourceW(wide(temp).c_str(), FALSE);
    const bool added = h != nullptr && ::UpdateResourceW(h, MAKEINTRESOURCEW(10), L"JAGE_HUB_ARCHIVE", MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL), bytes.data(), static_cast<DWORD>(bytes.size())) != 0;
    const bool written = h != nullptr && ::EndUpdateResourceW(h, added ? FALSE : TRUE) != 0 && added;
    if (!written || !platform::replace_file(temp, out)) {
        (void)platform::remove_file(temp);
        error = "cannot add the archive to " + std::string(out) + " as its resource (error " + std::to_string(::GetLastError()) + ")";
        return false;
    }
    return true;
#else
    (void)out;
    error = "the setup program is made on Windows: its resource is written by the system's resource update";
    return false;
#endif
}

InstallSource own_install_source() {
#if defined(__APPLE__)
    const std::string path = platform::executable_path();
    const std::size_t at = path.find(".app/Contents/MacOS/");
    if (at != std::string::npos) return InstallSource{InstallKind::Bundle, path.substr(0, at + 4)};
#elif defined(_WIN32)
    if (::FindResourceW(nullptr, L"JAGE_HUB_ARCHIVE", MAKEINTRESOURCEW(10)) != nullptr) return InstallSource{InstallKind::Resource, {}};
#endif
    return {};
}

bool install_bytes(const InstallSource& from, std::uint64_t& out, std::string& error) {
    out = 0;
    if (from.kind == InstallKind::Bundle) {
        std::vector<std::string> files;
        return folder_files(from.path, files, out, error);
    }
    if (from.kind == InstallKind::Archive) return archive_bytes(from.path, {}, out, error);
    if (from.kind != InstallKind::Resource) { error = "this program carries nothing to install"; return false; }
    std::string file, folder, sha256;
    const bool ok = resource_file(file, folder, sha256, error) && archive_bytes(file, sha256, out, error);
    (void)platform::remove_directory(folder);
    return ok;
}

bool unpack_setup_data(const std::vector<std::uint8_t>& archive, std::string_view folder_view, std::string& data, std::string& error) {
    const std::string folder(folder_view), file = platform::join(folder, "setup.jageexport");
    if (!platform::create_private_directories(folder) || !platform::write_file(file, archive)) { error = "cannot write " + file; return false; }
    build::HubManifest m;
    std::string key;
    std::vector<std::string> mismatches;
    const bool verified = build::verify_carried_archive(file, sha256_of(archive), m, key, mismatches, error);
    (void)platform::remove_file(file);
    if (!verified) return false;
    if (!mismatches.empty()) { error = "the setup program's archive does not match its signed manifest: " + mismatches.front(); return false; }
    auto tree = std::make_shared<build::ZipTree>();
    if (!tree->open_bytes(archive, "", error)) return false;
    // only the data folder of the verified manifest, each file checked against it again
    const std::string prefix = std::string(build::kHubFolder) + "/share/jage-hub/";
    std::size_t written = 0;
    for (const build::ExportFile& f : m.files) {
        if (!f.path.starts_with(prefix)) continue;
        std::string rel, why;
        if (!platform::fold_relative(std::string_view(f.path).substr(std::string(build::kHubFolder).size() + 1), rel, why)) { error = "the manifest names " + f.path + ", which is no path below the Hub's folder"; return false; }
        std::vector<std::uint8_t> bytes;
        if (!tree->read(f.path, bytes) || bytes.size() != f.size || core::sha256(std::span<const std::uint8_t>(bytes)).hex() != f.sha256) { error = f.path + " is not the file its signed manifest names"; return false; }
        const std::string to = platform::join(folder, rel);
        if (!platform::create_directories(std::string(platform::parent_path(to))) || !platform::write_file(to, bytes)) { error = "cannot write " + to; return false; }
        ++written;
    }
    if (written == 0) { error = "the setup program's archive holds no share/jage-hub"; return false; }
    data = platform::join(folder, "share/jage-hub");
    return true;
}

BundleCode system_bundle_code() {
    return [](BundleProbe probe, std::string_view bundle, std::string_view requirement, std::string& answer) {
        answer.clear();
        if (probe == BundleProbe::Requirement) return cs::verify_requirement(bundle, cs::Kind::AppleBundle, requirement, answer);
        if (probe == BundleProbe::Gatekeeper) return cs::gatekeeper_accepts(bundle, answer);
        constexpr std::string_view kPlutil = "/usr/bin/plutil";
        if (!platform::exists(kPlutil)) { answer = std::string(kPlutil) + " is missing"; return cs::Verdict::ToolFailed; }
        const std::string plist = platform::join(bundle, "Contents/Info.plist");
        const std::string_view args[] = {"-extract", "JageHubVersion", "raw", "-o", "-", plist};
        platform::ProcessResult r;
        if (!platform::run_process(platform::ProgramClass::Toolchain, kPlutil, args, r)) { answer = std::string(kPlutil) + " does not start"; return cs::Verdict::ToolFailed; }
        if (r.exit_code != 0) { answer = "its Info.plist names no JageHubVersion"; return cs::Verdict::Refused; }
        answer = r.stdout_text;
        if (answer.ends_with('\n')) answer.pop_back();
        return cs::Verdict::Pass;
    };
}

bool check_bundle(std::string_view bundle, std::string_view version, std::string_view team, const BundleCode& code, std::string& error) {
    if (team.empty()) {
        error = "this JAGE Hub names no vendor team (it was built without JAGE_HUB_APPLE_TEAM_ID), so it cannot prove its own bundle: install JAGE Hub from a feed with "
                "jage-hub hub install --from <feed>";
        return false;
    }
    const bool adhoc = team == build::kHubTestAdHocTeam;
    const std::string requirement = adhoc ? std::string("! anchor apple generic") : cs::developer_id_requirement(team);
    const std::string name(bundle);
    std::string why;
    const auto judged = [&](cs::Verdict v, const std::string& what) {
        if (v == cs::Verdict::ToolFailed) error = name + " could not be checked: " + why;
        else if (v == cs::Verdict::Refused) error = name + " " + what + ": " + why;
        return v == cs::Verdict::Pass;
    };
    const std::string signer = adhoc ? std::string("ad hoc, as JAGE_HUB_TEST_TEAM names") : "with the Developer ID of the JAGE Hub vendor team " + std::string(team);
    if (!judged(code(BundleProbe::Requirement, bundle, requirement, why), "is not signed " + signer)) return false;
    if (!adhoc && !judged(code(BundleProbe::Gatekeeper, bundle, {}, why), "is not accepted by Gatekeeper")) return false;
    if (!judged(code(BundleProbe::Version, bundle, {}, why), "carries no version")) return false;
    if (why != version) { error = name + " is JAGE Hub " + why + ", and this program is " + std::string(version); return false; }
    return true;
}

bool check_bundle_version(std::string_view folder_view, std::string_view version, std::string_view team, const BundleCode& code, std::vector<std::string>& mismatches,
                          std::string& error) {
    const std::string folder(folder_view), sealed = std::string(build::kHubBundle) + "/";
    const std::string program = platform::resolved_path(platform::join(folder, std::string(build::kHubBundleProgram)));
    std::vector<TreeEntry> entries;
    if (!walk(folder, {}, entries)) { error = "cannot read " + folder; return false; }
    for (const TreeEntry& e : entries) {
        if (e.rel.starts_with(sealed) && !e.link) continue;
        if (e.link && e.rel == build::hub_program_name() && !program.empty() && platform::resolved_path(platform::join(folder, e.rel)) == program) continue;
        mismatches.push_back(e.rel + (e.link ? " is a link JAGE Hub's install never makes" : " is not in the bundle's signature"));
    }
    std::string why;
    if (team.empty()) return check_bundle(platform::join(folder, std::string(build::kHubBundle)), version, team, code, error);
    if (!check_bundle(platform::join(folder, std::string(build::kHubBundle)), version, team, code, why)) mismatches.push_back(why);
    return true;
}

bool install_bundle(const BundleInstall& in, Installed& out, std::string& error) {
    out = Installed{};
    const std::string hubs = hubs_folder(in.home), dest = platform::join(hubs, in.version);
    const std::string partial = platform::join(hubs, "." + in.version + ".partial-" + std::to_string(platform::current_process_id()));
    if (build::program_runs_below(platform::executable_path(), hubs)) { error = "this JAGE Hub runs from " + hubs + " already"; return false; }
    // the bundle this program runs from, before a byte of it is copied
    if (!check_bundle(in.bundle, in.version, in.team, in.code, error)) return false;
    std::vector<std::string> files;
    std::uint64_t bytes = 0;
    if (!folder_files(in.bundle, files, bytes, error)) return false;
    if (!enough_space(in.home, bytes, in.free_bytes, "JAGE Hub " + in.version, error)) return false;
    if (!platform::create_private_directories(in.home) || !platform::create_private_directories(hubs)) { error = "cannot make " + hubs + " a folder of its owner alone"; return false; }
    j::Value state;
    if (!read_update_state(in.home, state, error)) return false;
    bool placed = false;
    if (platform::exists(dest)) {
        // installed before: taken when it still is the vendor's bundle of this version, never overwritten
        std::vector<std::string> mismatches;
        std::string why;
        if (!check_bundle_version(dest, in.version, in.team, in.code, mismatches, why) || !mismatches.empty()) {
            error = "JAGE Hub " + in.version + " is in " + dest + " already and does not verify (" + (why.empty() ? mismatches.front() : why) + "): remove that folder, then install again";
            return false;
        }
        placed = true;
    }
    if (!placed) {
        (void)platform::remove_directory(partial);
        const std::string copy = platform::join(partial, std::string(build::kHubBundle));
        if (!platform::create_directories(copy) || !copy_files(in.bundle, files, copy, error)) { (void)platform::remove_directory(partial); return false; }
        // the copy is checked as the bundle was: a copy cut short or changed fails its seal
        std::string why;
        if (!check_bundle(copy, in.version, in.team, in.code, why)) { error = "the copy of JAGE Hub in " + partial + " does not verify: " + why; (void)platform::remove_directory(partial); return false; }
        const std::string link = platform::join(partial, build::hub_program_name());
        if (!platform::create_directories(std::string(platform::parent_path(link))) || !platform::create_symlink("../" + std::string(build::kHubBundleProgram), link)) {
            error = "cannot make the link " + link;
            (void)platform::remove_directory(partial);
            return false;
        }
    }
    {
        platform::FileLock lock;
        if (!lock_home(in.home, lock, error)) { (void)platform::remove_directory(partial); return false; }
        if (!placed) {
            std::string why;
            const bool renamed = !platform::exists(dest) && platform::rename(partial, dest, &why);
            (void)platform::remove_directory(partial);
            if (!renamed) { error = "cannot put JAGE Hub " + in.version + " in place" + (why.empty() ? std::string(": " + dest + " came meanwhile") : ": " + why); return false; }
        }
        if (!read_update_state(in.home, state, error)) return false;
        j::Value* installed = state.find("installed");
        j::Array& rows = installed->as_array();
        std::erase_if(rows, [&](const j::Value& r) { const j::Value* v = r.type() == j::Type::Object ? r.find("version") : nullptr; return v != nullptr && v->type() == j::Type::String && v->as_string() == in.version; });
        rows.emplace_back(j::Object{{"version", j::Value(in.version)}, {"commit", j::Value(in.commit)}, {"sequence", j::Value(std::int64_t{0})}, {"window", j::Value(in.window)},
                                    {"proof", j::Value("bundle")}});
        const auto version_of = [](const j::Value& r) {
            const j::Value* v = r.type() == j::Type::Object ? r.find("version") : nullptr;
            return v != nullptr && v->type() == j::Type::String ? v->as_string() : std::string();
        };
        std::sort(rows.begin(), rows.end(), [&](const j::Value& a, const j::Value& b) { return version_of(a) < version_of(b); });
        if (!write_update_state(in.home, state, error)) return false;
    }
    build::InstalledHub used;
    if (!build::use_hub(in.home, in.version, used, error)) return false;
    out.version = in.version;
    out.commit = in.commit;
    out.folder = dest;
    out.proof = "bundle";
    return true;
}

bool install_archive(std::string_view home, std::string_view archive, const FreeBytes& free_bytes, Installed& out, std::string& error, bool older) {
    return install_file(home, std::string(archive), {}, free_bytes, out, error, older);
}

bool install_carried(std::string_view home, const std::vector<std::uint8_t>& archive, const FreeBytes& free_bytes, Installed& out, std::string& error, bool older) {
    out = Installed{};
    if (archive.empty()) { error = "this program carries no JAGE Hub archive"; return false; }
    const std::string downloads = platform::join(home, "downloads"), file = platform::join(downloads, "hub-setup-" + std::to_string(platform::current_process_id()) + ".jageexport");
    if (!platform::create_private_directories(downloads) || !platform::write_file(file, archive)) { error = "cannot write " + file; return false; }
    const bool ok = install_file(home, file, sha256_of(archive), free_bytes, out, error, older);
    (void)platform::remove_file(file);
    return ok;
}

bool is_install_script(std::string_view file) {
    platform::MappedFile map;
    if (!map.open(file) || map.bytes().size() < kScriptStart.size()) return false;
    return std::equal(kScriptStart.begin(), kScriptStart.end(), map.bytes().begin(), [](char c, std::uint8_t b) { return static_cast<std::uint8_t>(c) == b; });
}

bool script_archive(std::string_view file_view, std::vector<std::uint8_t>& archive, std::string& error) {
    archive.clear();
    const std::string file(file_view);
    std::vector<std::uint8_t> bytes;
    if (!platform::read_file(file, bytes)) { error = "cannot read " + file; return false; }
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), (std::min)(bytes.size(), kScriptBytes));
    const std::string size_text = script_value(text, "size"), sha256 = script_value(text, "sha");
    std::uint64_t size = 0;
    const auto [end, ec] = std::from_chars(size_text.data(), size_text.data() + size_text.size(), size);
    if (size_text.empty() || ec != std::errc() || end != size_text.data() + size_text.size() || size == 0 || size >= bytes.size()) { error = file + " names no archive it carries"; return false; }
    archive.assign(bytes.end() - static_cast<std::ptrdiff_t>(size), bytes.end());
    if (sha256_of(archive) != sha256) { archive.clear(); error = file + " is damaged or not whole: the archive it carries is not the one it names"; return false; }
    return true;
}

bool install_script(std::string_view home, std::string_view file_view, const FreeBytes& free_bytes, Installed& out, std::string& error, bool older) {
    out = Installed{};
    const std::string file(file_view), own = platform::executable_path();
    std::vector<std::uint8_t> archive, carried, running;
    if (!script_archive(file, archive, error)) return false;
    // the install file starts the program it carries: another program, an installed Hub's among them, takes this archive only with a signature
    build::ZipTree tree;
    const bool system = core::build_platform().starts_with("linux") || !build::hub_keys_compiled();
    const bool started_it = system && build::hub_version_folder(own).empty() && tree.open_bytes(archive, "", error) && tree.read(std::string(build::kHubFolder) + "/" + build::hub_program_name(), carried) &&
                            platform::read_file(own, running) && carried == running;
    if (started_it) return install_carried(home, archive, free_bytes, out, error, older);
    const std::string folder = platform::join(platform::temp_directory(), "jage-hub-install-" + std::to_string(platform::current_process_id())), plain = platform::join(folder, "install.jageexport");
    if (!platform::create_private_directories(folder) || !platform::write_file(plain, archive)) { error = "cannot write " + plain; return false; }
    const bool ok = install_file(home, plain, {}, free_bytes, out, error, older);
    (void)platform::remove_file(plain);
    (void)platform::remove_directory(folder);
    if (!ok) error = file + ": " + error + ". Start the file itself: sh " + file;
    return ok;
}

platform::IntegrationRoots hub_integration_roots() {
    std::string folder;
    if (build::hub_keys_compiled() || !build::engine_in_build_tree() || !platform::get_env("JAGE_HUB_TEST_INTEGRATION", folder) || folder.empty())
        return platform::default_integration_roots();
    platform::IntegrationRoots roots;
    roots.applications = platform::join(folder, "Programs");
    roots.icons = platform::join(folder, "icons");
    roots.registry_hive = platform::join(folder, "hive.dat");
    roots.register_with_system = false;
    return roots;
}

std::string integration_record_path(std::string_view home) { return platform::join(hubs_folder(home), std::string(kIntegrationFile)); }

namespace {
// the home's record of system entries, empty when none is there; false when it cannot be read
bool read_record(const std::string& file, platform::IntegrationRecord& record, std::string& error) {
    std::string text;
    if (!platform::exists(file) || (platform::read_text(file, text) && platform::parse_integration_record(text, record, error))) return true;
    error = file + (error.empty() ? std::string(" cannot be read") : ": " + error);
    return false;
}
}  // namespace

bool menu_entry_written(std::string_view home) {
    platform::IntegrationRecord record;
    std::string error;
    return read_record(integration_record_path(home), record, error) &&
           std::any_of(record.entries.begin(), record.entries.end(), [](const platform::IntegrationEntry& e) { return e.group == platform::IntegrationGroup::Application && platform::exists(e.path); });
}

bool write_menu_entry(std::string_view home, const platform::IntegrationRoots& roots, std::string_view program, std::string& error) {
    std::string file = integration_record_path(home);
    platform::IntegrationRecord record;
    if (!read_record(file, record, error)) return false;
    record.save = &save_record;
    record.save_user = &file;
    platform::ApplicationEntry app;
    app.id = std::string(kEntryId);
    app.name = "JAGE Hub";
    app.comment = "JAGE engines, projects and packages";
    app.target = std::string(program);
    const auto icons = platform::app_icon_images();
    const auto icon = std::find_if(icons.begin(), icons.end(), [](const platform::AppIconImage& i) { return i.size == 256; });
    if (icon == icons.end()) { error = "the engine carries no app icon of 256 pixels"; return false; }
    app.icon = platform::temp_sibling(file) + ".png";
    if (!platform::create_directories(std::string(platform::parent_path(file))) || !platform::write_file(app.icon, icon->png)) { error = "cannot write " + app.icon; return false; }
    const bool ok = platform::add_application_entry(roots, app, record, error);
    (void)platform::remove_file(app.icon);
    if (!ok || save_record(record, &file)) return ok;
    error = "cannot write " + file;
    return false;
}

void follow_menu_entry(std::string_view home, const platform::IntegrationRoots& roots, std::string_view program) {
    platform::IntegrationRecord record;
    std::string error;
    if (!read_record(integration_record_path(home), record, error)) return;
    for (const platform::IntegrationEntry& e : record.entries) {
        std::string text;
        if (e.group != platform::IntegrationGroup::Application || !e.path.ends_with(".desktop") || !platform::read_text(e.path, text) || text.find(program) != std::string::npos) continue;
        if (!write_menu_entry(home, roots, program, error)) core::emit(core::Severity::Warning, "hub", "the entry of the applications menu does not follow this program: " + error);
        return;
    }
}

bool remove_menu_entry(std::string_view home, const platform::IntegrationRoots& roots, std::string& error) {
    std::string file = integration_record_path(home);
    platform::IntegrationRecord record;
    if (!read_record(file, record, error)) return false;
    record.save = &save_record;
    record.save_user = &file;
    const bool ok = platform::remove_application_entry(roots, record, error);
    if (save_record(record, &file)) return ok;
    error = "cannot write " + file;
    return false;
}

std::string_view terminal_sentence(std::string_view system) noexcept {
    if (!system.starts_with("windows")) return {};
    return "Once an engine is installed, jage runs in a terminal. Open a new one: a terminal that is open now does not find it.";
}

bool integrate(std::string_view home, std::string_view system, const platform::IntegrationRoots& roots, std::vector<std::string>& written, std::string& error) {
    written.clear();
    if (!system.starts_with("windows")) return true;
    std::string file = integration_record_path(home);
    platform::IntegrationRecord record;
    if (!read_record(file, record, error)) return false;
    record.save = &save_record;
    record.save_user = &file;
    // the entries name the launcher, whose path no update changes; it starts the selected version
    if (!build::place_hub_launcher(home, error)) return false;
    const std::string target = build::hub_launcher_path(home);
    platform::ApplicationEntry app;
    app.id = std::string(kEntryId);
    app.name = "JAGE Hub";
    app.comment = "JAGE engines, projects and packages";
    app.target = target;
    if (!platform::add_application_entry(roots, app, record, error)) return false;
    written.emplace_back("application");
    platform::UninstallEntry u;
    u.id = std::string(kEntryId);
    u.display_name = "JAGE Hub";
    u.display_version = std::string(hub_version_name());
    u.publisher = std::string(kPublisher);
    u.display_icon = target;
    u.install_location = hubs_folder(home);
    u.program = target;
    u.uninstall_arguments = {"open", "--uninstall"};
    if (!platform::add_uninstall_entry(roots, u, record, error)) return false;
    written.emplace_back("uninstall");
    // <home>/current/bin/jage is the launcher of the selected engine, so one folder serves every version and every switch
    if (!platform::add_user_path(roots, platform::UserPath{platform::join(home, "current/bin"), {}}, record, error)) return false;
    written.emplace_back("path");
    if (save_record(record, &file)) return true;
    error = "cannot write " + file;
    return false;
}

namespace {

constexpr std::string_view kStateFiles[] = {"settings.json", "projects.json", "editors.json", "engines.json"};
constexpr std::string_view kStateFolders[] = {"logs", "requests", "run", "shader-cache", "instance.lock"};
constexpr std::string_view kHomeEntries[] = {"tools", "downloads", "locks", "keys", kFeedAccessFolder, kReleaseFolder, "feeds.json", "feeds-seen.json", "feeds-seen.json.lock"};

// a project.json below `folder` that no signed manifest of JAGE's lists (`own`, paths below the folder): its path, empty when none
std::string foreign_project(const std::string& folder, const std::vector<std::string>& own) {
    std::vector<TreeEntry> entries;
    if (platform::is_link(folder) || !platform::is_directory(folder)) return platform::file_name(folder) == "project.json" ? folder : std::string();
    if (!walk(folder, {}, entries)) return folder;
    for (const TreeEntry& e : entries) {
        if (e.link || platform::file_name(e.rel) != "project.json") continue;
        const bool listed = std::any_of(own.begin(), own.end(), [&](const std::string& o) { return o == e.rel || o.ends_with("/" + e.rel) || e.rel.ends_with("/" + o); });
        if (!listed) return platform::join(folder, e.rel);
    }
    return {};
}

std::string user_home_folder() {
    std::string h;
    if (platform::get_env("HOME", h) && !h.empty()) return platform::normalize(h);
    if (platform::get_env("USERPROFILE", h) && !h.empty()) return platform::normalize(h);
    return {};
}

std::string default_export_home() {
#if defined(_WIN32)
    std::string local;
    if (platform::get_env("LOCALAPPDATA", local) && !local.empty()) return platform::join(platform::join(platform::normalize(local), platform::kEngineFolder), platform::kEnginesFolder);
#endif
    return platform::join(jage_folder(), platform::kEnginesFolder);
}

// the path with its nearest folder that exists resolved, so a folder not made yet compares with its resolved parent
std::string real(std::string_view path) {
    std::string head = platform::normalize(path), tail;
    while (!head.empty() && !platform::exists(head)) {
        const std::string parent(platform::parent_path(head));
        if (parent == head || parent.empty()) break;
        tail = std::string(platform::file_name(head)) + (tail.empty() ? "" : "/" + tail);
        head = parent;
    }
    const std::string r = platform::resolved_path(head);
    const std::string base = platform::normalize(r.empty() ? head : r);
    return tail.empty() ? base : platform::join(base, tail);
}

}  // namespace

bool uninstall_scope(std::string_view home, std::string_view state, const UninstallScope& scope, std::string& error) {
    const std::string h = real(home), st = real(state), user = scope.user_home.empty() ? std::string() : real(scope.user_home);
    const auto root = [](const std::string& x) { return x.empty() || x == "/" || (x.size() <= 3 && x.find(':') == 1); };
    if (scope.release && scope.overridden) {
        error = "a released JAGE Hub uninstalls from its default folders only, and JAGE_EXPORT_HOME or JAGE_HUB_STATE names others: unset them, then uninstall again";
        return false;
    }
    for (const auto& [name, path] : {std::pair<const char*, const std::string*>{"the export home", &h}, {"the state folder", &st}}) {
        if (root(*path)) { error = std::string(name) + " " + *path + " is a volume's root: nothing is removed"; return false; }
        if (!user.empty() && (*path == user || inside(user, *path))) { error = std::string(name) + " " + *path + " holds the user's home " + user + ": nothing is removed"; return false; }
    }
    if (inside(h, st) || inside(st, h)) { error = "the export home " + h + " and the state folder " + st + " hold one another: nothing is removed"; return false; }
    return true;
}

UninstallScope this_uninstall_scope() {
    UninstallScope s;
    s.user_home = user_home_folder();
    s.release = build::hub_keys_compiled();
    std::string v;
    const bool home_named = platform::get_env("JAGE_EXPORT_HOME", v) && !v.empty() && real(v) != real(default_export_home());
    const std::string state = named_state_directory();
    const bool state_named = !state.empty() && real(state) != real(platform::join(jage_folder(), "hub"));
    s.overridden = home_named || state_named;
    return s;
}

std::vector<std::string> uninstall_blockers(std::string_view home, std::string_view state) {
    std::vector<std::string> out;
    for (const EditorRecord& e : running_editors(state)) out.push_back("the editor of " + e.project + " runs (process " + std::to_string(e.pid) + ")");
    std::vector<platform::FileInfo> locks;
    const std::string folder = platform::join(home, "locks");
    if (platform::is_directory(folder) && platform::list_directory(folder, locks)) {
        for (const platform::FileInfo& l : locks) {
            if (!l.name.ends_with(".lock")) continue;
            platform::FileLock probe;
            bool busy = false;
            if (!probe.acquire(platform::join(folder, l.name), &busy) && busy) {
                std::string note;
                (void)platform::FileLock::read_note(platform::join(folder, l.name), note);
                out.push_back("an operation holds " + l.name + (note.empty() ? std::string() : " (" + clean_line(note, 200) + ")"));
            }
        }
    }
    return out;
}

bool plan_uninstall(std::string_view home_view, std::string_view state_view, bool engines_too, UninstallPlan& out, std::string& error) {
    out = UninstallPlan{};
    out.home = std::string(home_view);
    out.state = std::string(state_view);
    out.hub_folder = hubs_folder(out.home);
    out.tools = platform::join(out.home, "tools");
    out.downloads = platform::join(out.home, "downloads");
    out.engines_too = engines_too;
    if (!uninstall_scope(out.home, out.state, this_uninstall_scope(), error)) return false;
    std::vector<build::InstalledHub> hubs;
    std::vector<std::string> problems;
    if (!build::list_hubs(out.home, hubs, problems, error)) return false;
    std::vector<std::string> hub_own;
    for (const build::InstalledHub& x : hubs) {
        out.hub_versions.push_back(x.manifest.hub_version);
        for (const build::ExportFile& f : x.manifest.files) hub_own.push_back(x.manifest.hub_version + "/" + f.path.substr((std::min)(f.path.size(), std::string(build::kHubFolder).size() + 1)));
    }
    std::vector<std::string> projects;
    for (const ProjectEntry& p : read_projects(out.state)) projects.push_back(p.folder);
    // what JAGE wrote, unless a project lies inside it: one JAGE's own manifest does not list, or one the project list names
    const auto add = [&](const std::string& path, const std::vector<std::string>& own) {
        if (!platform::exists(path) && !platform::is_link(path)) return;
        for (const std::string& p : projects)
            if (inside(p, path)) { out.kept.push_back(path + " (the project " + p + " lies inside it)"); return; }
        if (const std::string found = foreign_project(path, own); !found.empty()) { out.kept.push_back(path + " (" + found + " lies inside it)"); return; }
        out.remove.push_back(path);
    };
    add(out.hub_folder, hub_own);
    add(platform::join(out.home, std::string(build::kHubFeedsSeen)), {});
    // the state folder: its own files and folders by name, then the folder once empty
    std::vector<platform::FileInfo> entries;
    if (platform::is_directory(out.state) && platform::list_directory(out.state, entries)) {
        for (const platform::FileInfo& e : entries) {
            const bool own = std::any_of(std::begin(kStateFiles), std::end(kStateFiles), [&](std::string_view f) { return e.name == f || e.name.starts_with(std::string(f) + "."); }) ||
                             std::any_of(std::begin(kStateFolders), std::end(kStateFolders), [&](std::string_view f) { return e.name == f; });
            if (own) add(platform::join(out.state, e.name), {});
            else out.kept.push_back(platform::join(out.state, e.name) + " (not JAGE Hub's)");
        }
    }
    if (engines_too) {
        std::vector<build::InstalledEngine> engines;
        std::vector<std::string> engine_problems;
        std::string why;
        (void)build::list_engines(out.home, engines, engine_problems, why);
        std::vector<std::string> engine_folders;
        for (const build::InstalledEngine& e : engines) {
            out.engines.push_back(e.manifest.engine_commit);
            const std::string folder(platform::parent_path(platform::normalize(e.folder)));
            std::vector<std::string> own;
            for (const build::ExportFile& f : e.manifest.files) own.push_back(f.path);
            engine_folders.push_back(folder);
            add(folder, own);
        }
        const std::string current = platform::join(out.home, std::string(build::kEngineCurrent));
        if (platform::is_link(current) || platform::exists(platform::join(current, "selected"))) add(current, {});
        for (const std::string_view name : kHomeEntries) add(platform::join(out.home, std::string(name)), {});
        // anything else in the home is no JAGE's and stays, named
        std::vector<platform::FileInfo> children;
        if (platform::is_directory(out.home) && platform::list_directory(out.home, children)) {
            for (const platform::FileInfo& c : children) {
                const std::string path = platform::join(out.home, c.name);
                const bool planned = std::find(out.remove.begin(), out.remove.end(), path) != out.remove.end() ||
                                     std::any_of(out.kept.begin(), out.kept.end(), [&](const std::string& k) { return k.starts_with(path + " ("); });
                if (!planned) out.kept.push_back(path + " (not JAGE's)");
            }
        }
        // what every JAGE engine and game of this user shares stays, named
        if (const std::string cache = platform::engine_cache_directory(); platform::is_directory(cache))
            out.kept.push_back(cache + " (the cache every JAGE engine and game of yours uses; it is made again when you delete it)");
        const std::string data = platform::engine_data_directory();
        std::vector<platform::FileInfo> shared;
        if (platform::is_directory(data) && platform::list_directory(data, shared) && std::any_of(shared.begin(), shared.end(), [&](const platform::FileInfo& e) {
                const std::string path = platform::join(data, e.name);
                return !inside(out.home, path) && !inside(out.state, path);
            }))
            out.kept.push_back(data + " (the editor's settings and logs)");
        if (platform::is_link(out.home)) out.kept.push_back(out.home + " (a link to " + platform::resolved_path(out.home) + "; what JAGE wrote there goes, the link and its folder stay)");
    }
    return true;
}

bool run_uninstall(const UninstallPlan& plan, const platform::IntegrationRoots& roots, UninstallResult& out, std::string& error) {
    out = UninstallResult{};
    // the entries first: a record that cannot be undone keeps everything else, so the next run finds it again
    std::string file = integration_record_path(plan.home), text;
    if (platform::read_text(file, text)) {
        platform::IntegrationRecord record;
        if (!platform::parse_integration_record(text, record, error)) { error = file + ": " + error; return false; }
        record.save = &save_record;
        record.save_user = &file;
        const std::size_t before = record.entries.size();
        if (!platform::remove_application_entry(roots, record, error) || !platform::remove_uninstall_entry(roots, record, error) || !platform::remove_user_path(roots, record, error)) {
            (void)save_record(record, &file);
            error = "the system entries of JAGE Hub could not be removed, so nothing else was: " + error;
            return false;
        }
#if defined(_WIN32)
        if (before > 0) out.entries.emplace_back("the Start menu entry, the uninstall entry and the PATH entry");
#else
        if (before > 0) out.entries.emplace_back("the entry of the applications menu");
#endif
    }
    platform::FileLock lock;
    std::string busy;
    const bool locked = platform::exists(plan.home) && lock_home(plan.home, lock, busy);
    if (platform::exists(plan.home) && !locked) { error = busy; return false; }
    for (const std::string& path : plan.remove) {
        // the lock's own folder goes last, once the lock is let go
        if (locked && inside(platform::join(plan.home, "locks"), path)) lock.release();
        const bool gone = platform::is_directory(path) && !platform::is_link(path) ? platform::remove_directory(path) : platform::remove_file(path);
        if (gone || (!platform::exists(path) && !platform::is_link(path))) out.removed.push_back(path);
        else out.failed.push_back(path);
    }
    lock.release();
    // a folder goes only once nothing is left in it
    if (platform::is_directory(plan.state) && platform::remove_empty_directory(plan.state)) out.removed.push_back(plan.state);
    if (plan.engines_too && !platform::is_link(plan.home) && platform::is_directory(plan.home) && platform::remove_empty_directory(plan.home)) out.removed.push_back(plan.home);
    if (out.failed.empty()) return true;
    error = "could not remove " + out.failed.front() + (out.failed.size() > 1 ? " and " + std::to_string(out.failed.size() - 1) + " more" : std::string()) +
            ": a program may still use it; close it and run the uninstall again";
    return false;
}

std::string outside_copy_note(std::string_view system, std::string_view home, std::string_view program) {
    if (system.starts_with("linux") && !build::program_runs_below(program, hubs_folder(home))) {
        // the download's folder holds the program in bin/
        const std::string_view folder = platform::parent_path(program);
        return "The folder JAGE Hub ran from, " + std::string(platform::file_name(folder) == "bin" ? platform::parent_path(folder) : folder) + ", is yours to delete.";
    }
    if (!macos_system(system)) return {};
    return "The JAGE Hub you started from the disk image (in Applications or wherever you put it) is yours to delete: drag it to the Bin.";
}

}  // namespace jage::hub
