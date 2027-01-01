// JAGE Hub packages (docs/development.md, "Packaging"): the kinds kept apart by key and kind, the trust list, the paths a manifest may name,
// the listing's expiry, a running Hub's own folder and the cache of verified files.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "hub_internal.hpp"
#include "jage/build/codesign.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/hub_package.hpp"
#include "hub_names.hpp"
#include "jage/build/package_archive.hpp"
#include "jage/build/zip.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/secret.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/test.hpp"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace b = jage::build;
namespace p = jage::platform;

namespace {

bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

std::span<const std::uint8_t> bytes_of(const std::string& s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }

b::SigningKey seeded(char c) {
    b::SigningKey k;
    k.seed.fill(static_cast<std::uint8_t>(c));
    return k;
}

std::string hub_line(const b::SigningKey& k, const std::string& text) { return k.sign_hex(bytes_of(text)) + " hub:" + b::hub_key_id(k.public_hex()) + "\n"; }
std::string class_line(const b::SigningKey& k, const std::string& text, std::string_view access) { return k.sign_hex(bytes_of(text)) + " " + std::string(access) + "\n"; }

// an archive of a manifest and its signature lines, stored as every package stores them
std::string write_archive(const std::string& path, const std::string& manifest, const std::string& signature) {
    std::vector<b::ZipEntry> entries;
    entries.push_back(b::ZipEntry{std::string(b::kArchiveNames.manifest), std::vector<std::uint8_t>(manifest.begin(), manifest.end()), false});
    entries.push_back(b::ZipEntry{std::string(b::kArchiveNames.signature), std::vector<std::uint8_t>(signature.begin(), signature.end()), false});
    std::vector<std::uint8_t> zip;
    std::string error;
    JAGE_CHECK(b::write_zip(entries, zip, error) && p::write_file(path, zip));
    return path;
}

b::HubManifest hub_manifest(const std::vector<std::string>& keys) {
    b::HubManifest m;
    m.hub_version = "1.0.0";
    m.hub_commit = "c0ffee";
    m.system = std::string(jage::core::build_platform());
    m.channel = "stable";
    m.window = true;
    m.engine_version = "0.1.0";
    m.engine_commit = "e1";
    m.contract_min = m.contract_max = 1;
    m.keys = keys;
    return m;
}

// a manifest of the kinds export and engine in their format version 1, as far as a reader gets before the kind or the label refuses it
std::string class_manifest(std::string_view kind) {
    return R"({"format": "jage-export-package", "version": 1, "kind": ")" + std::string(kind) + R"(", "platform": "macos", "display_name": "macOS", "family": "desktop", "graphics": "metal", "class": "public", "engine": {"version": "0.1.0", "commit": "e1"}, "files": []})";
}

struct EnvGuard {
    std::string name, old;
    bool had = false;
    EnvGuard(std::string n, std::string_view value) : name(std::move(n)) {
        had = p::get_env(name, old);
        JAGE_CHECK(p::set_env(name, value));
    }
    ~EnvGuard() { (void)(had ? p::set_env(name, old) : p::unset_env(name)); }
};

}  // namespace

// A Hub archive under an export class's key, and an export or engine archive under the Hub key, are refused by both readers.
JAGE_TEST(hub_package, the_hub_kind_and_the_export_and_engine_kinds_refuse_each_others_keys) {
    const jage::test::TempDir dir("hub-kinds");
    const b::SigningKey hub = b::hub_development_key();
    std::string error, key, signing;
    std::vector<std::string> mismatches;
    b::HubManifest out;
    // the kinds engine and export signed with the Hub key: jage-hub-package refuses them at the kind, the engine's readers at the label
    for (const char* kind : {"engine", "export"}) {
        const std::string text = class_manifest(kind);
        const std::string archive = write_archive(p::join(dir.path(), std::string(kind) + "-hub-signed.jageexport"), text, hub_line(hub, text));
        JAGE_CHECK(!b::verify_hub_archive(archive, out, key, mismatches, error) && has(error, std::string("is of the kind ") + kind + ": jage-hub-package reads the kind hub only"));
        b::ExportManifest m;
        JAGE_CHECK(!b::detail::read_signed_manifest(text, hub_line(hub, text), {}, dir.path(), m, signing, error) && !error.empty());
        b::InstalledEngine engine;
        JAGE_CHECK(!b::verify_engine_archive(archive, engine, mismatches, error) && !error.empty());
    }
    // the kind hub signed with each engine class's key: the export and engine readers refuse it at the format version, jage-hub-package at the label
    for (const char* access : {"public", "licensed"}) {
        const std::string text = b::write_hub_manifest(hub_manifest({hub.public_hex()}));
        const b::SigningKey class_key = b::export_development_key(b::kKindExport, access);
        const std::string archive = write_archive(p::join(dir.path(), std::string("hub-") + access + "-signed.jageexport"), text, class_line(class_key, text, access));
        b::ExportManifest m;
        JAGE_CHECK(!b::detail::read_signed_manifest(text, class_line(class_key, text, access), {}, dir.path(), m, signing, error) && !error.empty());
        b::InstalledEngine engine;
        JAGE_CHECK(!b::verify_engine_archive(archive, engine, mismatches, error) && !error.empty());
        JAGE_CHECK(!b::verify_hub_archive(archive, out, key, mismatches, error) && has(error, std::string("signed with the key of the ") + access + " class, not with a JAGE Hub key"));
    }
}

// A Hub archive under a package class's key, and a project package under the Hub key, are refused.
JAGE_TEST(hub_package, hub_verification_rejects_the_project_package_kind_and_its_keys) {
    const jage::test::TempDir dir("hub-package-kinds");
    const b::SigningKey hub = b::hub_development_key();
    std::string error, key;
    std::vector<std::string> mismatches;
    b::HubManifest out;
    const std::string hub_text = b::write_hub_manifest(hub_manifest({hub.public_hex()}));
    for (const char* access : {"public", "licensed"}) {
        const b::SigningKey package_key = b::export_development_key(b::kKindPackage, access);
        const std::string archive = write_archive(p::join(dir.path(), std::string("hub-package-") + access + ".jagepackage"), hub_text, class_line(package_key, hub_text, access));
        JAGE_CHECK(!b::verify_hub_archive(archive, out, key, mismatches, error) && has(error, std::string("signed with the key of the ") + access + " class, not with a JAGE Hub key"));
    }
    const std::string package_text = R"({"format": "jage-export-package", "version": 2, "kind": "package", "name": "demo", "package_version": "1.0.0", "class": "public", "files": []})";
    const std::string archive = write_archive(p::join(dir.path(), "package-hub-signed.jagepackage"), package_text, hub_line(hub, package_text));
    JAGE_CHECK(!b::verify_hub_archive(archive, out, key, mismatches, error) && has(error, "is of the kind package: jage-hub-package reads the kind hub only"));
}

// An archive signed with any key of the trust list verifies, the second as the first.
JAGE_TEST(hub_package, an_archive_signed_with_the_second_key_of_the_trust_list_verifies) {
    const jage::test::TempDir dir("hub-second-key");
    const b::SigningKey first = seeded('a'), second = seeded('b');
    const EnvGuard keys("JAGE_HUB_TEST_KEYS", first.public_hex() + "," + second.public_hex());
    const std::string text = b::write_hub_manifest(hub_manifest({first.public_hex(), second.public_hex()}));
    std::string error, key;
    std::vector<std::string> mismatches;
    b::HubManifest out;
    const std::string archive = write_archive(p::join(dir.path(), "second.jageexport"), text, hub_line(second, text));
    const bool ok = b::verify_hub_archive(archive, out, key, mismatches, error);
    if (!ok) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(ok && mismatches.empty() && key == b::hub_key_id(second.public_hex()));
    const std::string other = write_archive(p::join(dir.path(), "third.jageexport"), text, hub_line(seeded('c'), text));
    JAGE_CHECK(!b::verify_hub_archive(other, out, key, mismatches, error) && has(error, "which this engine does not trust"));
}

// The trust list: a compiled list wins; without one, a build tree trusts the development key or the test keys, any other engine no key.
JAGE_TEST(hub_package, a_packaged_engine_without_a_compiled_hub_key_trusts_none_and_only_a_build_tree_the_development_key) {
    const std::string a = seeded('a').public_hex(), c = seeded('c').public_hex(), dev = b::hub_development_key().public_hex();
    const std::vector<b::HubKey> compiled = b::hub_key_list(a + "," + c, true, dev);
    JAGE_CHECK(compiled.size() == 2 && compiled[0].public_key == a && compiled[1].public_key == c && !compiled[0].development && compiled[1].id == b::hub_key_id(c));
    JAGE_CHECK(b::hub_key_list(a + "," + c + "," + dev + "," + a, false, {}).size() == 3);
    JAGE_CHECK(b::hub_key_list({}, false, a).empty() && b::hub_key_list({}, false, {}).empty());
    const std::vector<b::HubKey> tree = b::hub_key_list({}, true, {});
    JAGE_CHECK(tree.size() == 1 && tree[0].public_key == dev && tree[0].development);
    const std::vector<b::HubKey> tests = b::hub_key_list({}, true, a + "," + dev);
    JAGE_CHECK(tests.size() == 2 && tests[0].public_key == a && !tests[0].development && tests[1].development);
    // this test runs in its build tree, which no compiled key overrides
    JAGE_CHECK(b::engine_in_build_tree() && !b::hub_keys_compiled());
}

// A manifest names files below hub/ only: no `..`, no backslash, no other folder, no bare folder.
JAGE_TEST(hub_package, a_manifest_path_outside_hub_is_refused) {
    const std::string key = b::hub_development_key().public_hex();
    for (const char* path : {"hub/../x", "hub/a/../../x", "hub\\x", "other/x", "hub/", "hub//x", "hub/./x"}) {
        b::HubManifest m = hub_manifest({key});
        m.files.push_back(b::ExportFile{path, 1, std::string(64, 'a'), {}, false});
        b::HubManifest read;
        std::string error;
        JAGE_CHECK(!b::read_hub_manifest(b::write_hub_manifest(m), read, error) && has(error, "which is no path below hub/"));
    }
    b::HubManifest m = hub_manifest({key});
    m.files.push_back(b::ExportFile{"hub/bin/x", 1, std::string(64, 'a'), {}, false});
    b::HubManifest read;
    std::string error;
    JAGE_CHECK(b::read_hub_manifest(b::write_hub_manifest(m), read, error));
}

// A listing is signed valid for 30 days; past its expiry no install takes it, and the refusal names the feed.
JAGE_TEST(hub_package, an_expired_listing_is_refused_for_an_install_naming_its_feed) {
    const jage::test::TempDir dir("hub-listing-time");
    const std::string feed = p::join(dir.path(), "feed"), home = p::join(dir.path(), "home");
    const b::SigningKey dev = b::hub_development_key();
    const auto listing = [&](std::int64_t expires) {
        return R"({"format": "jage-hub-listing", "version": 1, "generation": 1, "expires": )" + std::to_string(expires) +
               R"(, "files": [{"file": "hub-)" + std::string(jage::core::build_platform()) + R"(-1.0.0+c0ffee.jageexport", "system": ")" + std::string(jage::core::build_platform()) +
               R"(", "hub_version": "1.0.0", "hub_commit": "c0ffee", "channel": "stable", "sequence": 1, "window": true, "bridge": false, "key": ")" + b::hub_key_id(dev.public_hex()) +
               R"(", "engine": {"version": "0.1.0", "commit": "e1"}, "contract": {"min": 1, "max": 1}, "size": 10, "sha256": ")" + std::string(64, 'a') + R"("}]})";
    };
    const std::int64_t now = p::wall_ns() / 1000000000;
    JAGE_CHECK(p::create_directories(p::join(feed, "hub")));
    std::string text = listing(now - 60);
    JAGE_CHECK(p::write_text(p::join(feed, "hub/hub.json"), text) && p::write_text(p::join(feed, "hub/hub.sig"), hub_line(dev, text)));
    b::HubInstallOptions o;
    o.from = feed;
    o.home = home;
    b::InstalledHub x;
    std::string error;
    JAGE_CHECK(!b::install_hub(o, x, error) && has(error, "the JAGE Hub listing of feed " + b::feed_location(feed) + " expired") && !p::exists(p::join(home, "hub/current")));
    // the same listing within its time reaches the archive, which this feed lacks
    text = listing(now + 3600);
    JAGE_CHECK(p::write_text(p::join(feed, "hub/hub.json"), text) && p::write_text(p::join(feed, "hub/hub.sig"), hub_line(dev, text)));
    b::HubListing read;
    const std::string sigs[] = {hub_line(dev, text)};
    JAGE_CHECK(b::parse_hub_listing(text, sigs, read, error) && read.expires == now + 3600 && b::hub_listing_current(read, feed, error));
    JAGE_CHECK(!b::install_hub(o, x, error) && !has(error, " expired (") && has(error, "which does not read"));
}

// An installed Hub's console program on Windows and Linux: <home>/hub/<version>/bin, two levels below the Hub's own signed manifest, which is no engine's.
JAGE_TEST(hub_package, an_installed_hubs_console_program_is_no_running_engine_and_its_installs_pass_the_check) {
    const jage::test::TempDir dir("hub-installed-check");
    const std::string home = p::join(dir.path(), "home");
    const std::vector<std::pair<std::string, std::string>> env = {{"JAGE_EXPORT_HOME", home}};
    const auto layout = [&](const std::string& root, const std::string& manifest, const std::string& signature) {
        const std::string program = p::join(root, b::hub_program_name());
        std::vector<std::uint8_t> exe;
        JAGE_CHECK(p::create_directories(p::join(root, "bin")) && p::read_file(JAGE_STANDIN_HUB, exe) && p::write_file(program, exe) && p::set_executable(program));
        JAGE_CHECK(p::write_text(p::join(root, std::string(b::kArchiveNames.manifest)), manifest));
        if (!signature.empty()) JAGE_CHECK(p::write_text(p::join(root, std::string(b::kArchiveNames.signature)), signature));
        return program;
    };
    const auto run = [&](const std::string& program, std::span<const std::string_view> args) {
        p::ProcessResult r;
        JAGE_CHECK(p::run_process(p::ProgramClass::Engine, program, args, r, {}, env));
        std::printf("    %s", r.stdout_text.c_str());
        return r;
    };
    const std::string_view check[] = {"running-engine"};
    const b::SigningKey dev = b::hub_development_key();
    const std::string text = b::write_hub_manifest(hub_manifest({dev.public_hex()}));
    const std::string hub = layout(p::join(home, "hub/1.0.0"), text, hub_line(dev, text));
    p::ProcessResult r = run(hub, check);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 packaged=0"));
    const std::string missing = p::join(dir.path(), "missing.jageexport");
    const std::string_view install[] = {"hub", "install", "--from", missing};
    r = run(hub, install);
    JAGE_CHECK(r.exit_code == 1 && !has(r.stdout_text, "own installation") && has(r.stdout_text, "missing.jageexport"));
    // a Hub its setup installed: no signature, and the home's state names its manifest; another manifest, and the same folder outside the home, are refused
    const auto by_setup = [&](const std::string& recorded) {
        JAGE_CHECK(p::write_text(p::join(home, "hub/state.json"), R"({"format":"jage-hub-state","version":1,"installed":[{"version":"1.0.0","commit":"","sequence":0,"proof":"setup","manifest_sha256":")" + recorded + "\"}]}"));
    };
    const std::string own = jage::core::sha256({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}).hex();
    for (const auto& [root, recorded, code] : {std::tuple<std::string, std::string, int>{"home/hub/1.0.0", own, 0}, {"home/hub/1.0.0", std::string(64, '0'), 1}, {"elsewhere/hub/1.0.0", own, 1}}) {
        const std::string program = layout(p::join(dir.path(), root), text, {});
        JAGE_CHECK(p::write_text(p::join(p::join(dir.path(), root), std::string(b::kArchiveNames.signature)), ""));
        by_setup(recorded);
        r = run(program, check);
        JAGE_CHECK(r.exit_code == code && has(r.stdout_text, code == 0 ? "ok=1 packaged=0" : "ok=0 packaged=1"));
    }
    // a Hub manifest no trusted key signed, an engine's manifest and bytes that do not parse: each root is checked as an engine and refused
    for (const auto& [root, manifest, signature] : {std::tuple<std::string, std::string, std::string>{"other/hub/1.0.0", text, hub_line(seeded('x'), text)},
                                                     {"e1/engine", class_manifest("engine"), class_line(seeded('y'), class_manifest("engine"), "public")},
                                                     {"e2/engine", "not a manifest", ""}}) {
        r = run(layout(p::join(home, root), manifest, signature), check);
        JAGE_CHECK(r.exit_code == 1 && has(r.stdout_text, "ok=0 packaged=1"));
    }
}

// A Hub window holds the instance lock: the version in use is not removed under it, another one is; the window's own program runs below its folder.
JAGE_TEST(hub_package, the_version_a_running_hub_window_uses_is_not_removed) {
    const jage::test::TempDir dir("hub-running");
    const std::string user = p::join(dir.path(), "user"), home = p::join(dir.path(), "home");
#if defined(_WIN32)
    const EnvGuard data("APPDATA", user);
#else
    const EnvGuard data("HOME", user);
#endif
    const EnvGuard user_data("JAGE_USER_DATA_DIR", user);
    const EnvGuard user_cache("JAGE_USER_CACHE_DIR", p::join(dir.path(), "cache"));
    JAGE_CHECK(p::create_directories(user) && p::create_directories(p::join(home, "hub/1.0.0")) && p::create_directories(p::join(home, "hub/0.9.0")));
    JAGE_CHECK(p::create_directory_link("1.0.0", p::join(home, "hub/current")));
    const std::string lock_file = b::hub_instance_lock_path();
    JAGE_CHECK(lock_file.starts_with(p::normalize(user)) || lock_file.starts_with(user));
    JAGE_CHECK(p::create_directories(std::string(p::parent_path(lock_file))));
    bool was_current = false;
    std::string error;
    {
        p::FileLock window;
        JAGE_CHECK(window.acquire(lock_file) && b::hub_window_runs());
        JAGE_CHECK(!b::remove_hub(home, "1.0.0", was_current, error) && has(error, "its window runs") && p::is_directory(p::join(home, "hub/1.0.0")));
        JAGE_CHECK(b::remove_hub(home, "0.9.0", was_current, error) && !was_current && !p::exists(p::join(home, "hub/0.9.0")));
    }
    JAGE_CHECK(!b::hub_window_runs());
    JAGE_CHECK(b::remove_hub(home, "1.0.0", was_current, error) && was_current);
    // the macOS window's program lies inside its bundle, below the version's folder, and a sibling version is another folder
    const std::string bundle = p::join(home, "hub/1.3.0/JAGE Hub.app/Contents/MacOS"), sibling = p::join(home, "hub/1.3.0-x");
    JAGE_CHECK(p::create_directories(bundle) && p::write_text(p::join(bundle, "JAGE Hub"), "x") && p::create_directories(sibling));
    JAGE_CHECK(b::program_runs_below(p::join(bundle, "JAGE Hub"), p::join(home, "hub/1.3.0")) && !b::program_runs_below(p::join(bundle, "JAGE Hub"), sibling));
    JAGE_CHECK(!b::program_runs_below(p::join(home, "hub/1.3.0"), p::join(home, "hub/1.3.0")));
}

// Bug: with a refused selection no version counted as current, so the running Hub was removed under its window; and a version already gone from its place,
// with files left that could not be deleted, was selected again.
JAGE_TEST(hub_package, a_refused_selection_keeps_every_version_while_a_hub_window_runs) {
    const jage::test::TempDir dir("hub-refused-remove");
    const std::string user = dir.child("user"), home = dir.child("home"), selection = p::join(home, "hub/current/selected"), folder = p::join(home, "hub/1.2.0");
#if defined(_WIN32)
    const EnvGuard data("APPDATA", user);
#else
    const EnvGuard data("HOME", user);
#endif
    const EnvGuard user_data("JAGE_USER_DATA_DIR", user);
    const EnvGuard user_cache("JAGE_USER_CACHE_DIR", dir.child("cache"));
    const std::string lock_file = b::hub_instance_lock_path();
    JAGE_CHECK(p::create_directories(folder) && p::create_directories(std::string(p::parent_path(selection))) && p::create_directories(std::string(p::parent_path(lock_file))));
    JAGE_CHECK(p::write_text(selection, "1.2.0\n1.0.0\n"));
    bool was_current = false;
    std::string error, version;
    {
        p::FileLock window;
        JAGE_CHECK(window.acquire(lock_file) && b::hub_window_runs());
        JAGE_CHECK(!b::remove_hub(home, "1.2.0", was_current, error) && has(error, "window runs") && has(error, "not one line <version>") && p::is_directory(folder));
        std::printf("    %s\n", error.c_str());
    }
    JAGE_CHECK(b::remove_hub(home, "1.2.0", was_current, error) && !p::exists(folder));
#if !defined(_WIN32)
    const std::string kept = p::join(folder, "kept");
    JAGE_CHECK(p::create_directories(kept) && p::write_text(p::join(kept, "file"), "x") && p::write_text(selection, "1.2.0\n") && ::chmod(kept.c_str(), 0555) == 0);
    const bool removed = b::remove_hub(home, "1.2.0", was_current, error);
    JAGE_CHECK(!p::exists(folder) && b::current_hub(home, version, error) && version.empty());
    std::vector<p::FileInfo> entries;
    JAGE_CHECK(p::list_directory(p::join(home, "hub"), entries));
    for (const p::FileInfo& e : entries)
        if (e.name.starts_with(".1.2.0.removed-")) JAGE_CHECK(!removed && ::chmod(p::join(p::join(home, "hub"), e.name + "/kept").c_str(), 0755) == 0);
#endif
}

namespace {

// a version folder <home>/hub/<version> with its files and the manifest `key` signed; the manifest's text
std::string hub_folder(const std::string& folder, const std::vector<std::pair<std::string, std::string>>& files, std::string_view commit,
                       const b::SigningKey& key = b::hub_development_key()) {
    b::HubManifest m = hub_manifest({key.public_hex()});
    m.hub_version = std::string(p::file_name(folder));
    m.hub_commit = std::string(commit);
    for (const auto& [rel, text] : files) {
        JAGE_CHECK(p::create_directories(std::string(p::parent_path(p::join(folder, rel)))) && p::write_file(p::join(folder, rel), bytes_of(text)));
        m.files.push_back(b::ExportFile{"hub/" + rel, text.size(), b::detail::hash_hex(bytes_of(text)), {}, false});
    }
    std::sort(m.files.begin(), m.files.end(), [](const b::ExportFile& x, const b::ExportFile& y) { return x.path < y.path; });
    const std::string manifest = b::write_hub_manifest(m);
    JAGE_CHECK(p::write_text(p::join(folder, std::string(b::kArchiveNames.manifest)), manifest) && p::write_text(p::join(folder, std::string(b::kArchiveNames.signature)), hub_line(key, manifest)));
    return manifest;
}

// the same file, its bytes overwritten where they are and its modification time moved on: only the time tells the edit
bool edit_in_place(const std::string& file, const std::string& text) {
    p::FileIdentity before, after;
    if (!p::file_identity(file, before)) return false;
    std::FILE* f = std::fopen(file.c_str(), "r+b");
    if (f == nullptr) return false;
    const bool wrote = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && wrote && p::set_modified_time(file, before.modified_ns + 2000000000) && p::file_identity(file, after) && after.file == before.file &&
           after.size == before.size;
}

// the same file edited in place and its modification time set back: only the change time, which no user sets, tells the edit
bool edit_restoring_time(const std::string& file, const std::string& text) {
    p::FileIdentity before, after;
    if (!p::file_identity(file, before)) return false;
    for (int i = 0; i < 200; ++i) {
        std::FILE* f = std::fopen(file.c_str(), "r+b");
        if (f == nullptr) return false;
        const bool wrote = std::fwrite(text.data(), 1, text.size(), f) == text.size();
        if (std::fclose(f) != 0 || !wrote || !p::set_modified_time(file, before.modified_ns) || !p::file_identity(file, after)) return false;
        // a file system whose change time is coarser than this test waits a tick
        if (after.changed_ns != before.changed_ns) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return after.file == before.file && after.size == before.size && after.modified_ns == before.modified_ns && after.changed_ns != before.changed_ns;
}

// a writer who puts a good file at a name while the check reads it and its own file back before the row is written
struct Swap {
    std::string suffix, good, aside;
    bool armed = false;
};
Swap g_swap;
void swap_during_read(const std::string& path, bool done) {
    if (!g_swap.armed || !path.ends_with(g_swap.suffix)) return;
    if (!done) {
        JAGE_CHECK(p::rename(path, g_swap.aside) && p::rename(g_swap.good, path));
        return;
    }
    JAGE_CHECK(p::rename(path, g_swap.good) && p::rename(g_swap.aside, path));
    g_swap.armed = false;
}

std::string rewritten(const std::string& file, std::string_view from, std::string_view to) {
    std::string text;
    JAGE_CHECK(p::read_text(file, text) && text.find(from) != std::string::npos);
    text.replace(text.find(from), from.size(), to);
    return text;
}

}  // namespace

// A Hub file is hashed again only when it changed since its row was written, and no row of another hash,
// another manifest or an unsafe cache is trusted
JAGE_TEST(hub_package, an_installed_hub_is_hashed_again_only_where_a_file_changed_since_its_verification) {
    const jage::test::TempDir dir("hub-verified");
    const EnvGuard cache_root("JAGE_USER_CACHE_DIR", dir.child("cache"));
    const std::string home = dir.child("home"), folder = p::join(home, "hub/1.0.0"), program = b::hub_program_name();
    const std::string manifest = hub_folder(folder, {{program, "abc"}, {"share/a.txt", "12345"}, {"share/b.txt", "library"}}, "c0ffee");
    const std::string cache = p::join(p::engine_cache_directory(), "hub-verified/" + b::detail::hash_hex(bytes_of(manifest)) + ".json");
    b::InstalledHub x;
    b::HubVerifyCount count;
    std::vector<std::string> mismatches;
    std::string error;
    const auto check = [&](bool trust) {
        const bool ok = b::verify_hub(home, "1.0.0", trust, x, mismatches, count, error);
        if (!ok) std::printf("    %s\n", error.c_str());
        return ok;
    };
    // the install's rows: an unchanged Hub hashes no file
    JAGE_CHECK(b::record_hub_verified(folder, error) && p::exists(cache) && p::is_owner_only(cache) && p::is_owner_only(std::string(p::parent_path(cache))));
    JAGE_CHECK(check(true) && mismatches.empty() && count.files == 3 && count.hashed == 0 && count.skipped == 3 && x.manifest_sha256 == b::detail::hash_hex(bytes_of(manifest)));
    // an edit of the same size with a new modification time is read and refused; the file put back is read again and matches
    const std::string a = p::join(folder, "share/a.txt");
    JAGE_CHECK(edit_in_place(a, "54321"));
    JAGE_CHECK(check(true) && count.hashed == 1 && count.skipped == 2 && (mismatches == std::vector<std::string>{"hub/share/a.txt does not match the manifest"}));
    JAGE_CHECK(edit_in_place(a, "12345") && check(true) && mismatches.empty() && count.hashed == 1);
    JAGE_CHECK(check(true) && mismatches.empty() && count.hashed == 0);
    // another file of the same size put in its place with the old time: its identity tells it
    p::FileIdentity before;
    JAGE_CHECK(p::file_identity(a, before) && p::write_text(a, "54321") && p::set_modified_time(a, before.modified_ns));
    JAGE_CHECK(check(true) && count.hashed == 1 && (mismatches == std::vector<std::string>{"hub/share/a.txt does not match the manifest"}));
    JAGE_CHECK(p::write_text(a, "12345") && check(true) && mismatches.empty() && count.hashed == 1);
    // an edit in place with the modification time set back: the change time tells it
    JAGE_CHECK(check(true) && count.hashed == 0 && edit_restoring_time(a, "54321"));
    JAGE_CHECK(check(true) && count.hashed == 1 && (mismatches == std::vector<std::string>{"hub/share/a.txt does not match the manifest"}));
    JAGE_CHECK(p::write_text(a, "12345") && check(true) && mismatches.empty() && count.hashed == 1);
    // a good file at the name only while the check reads: the row is not written for the file that stays, which the next check reads
    JAGE_CHECK(edit_in_place(a, "54321") && p::write_text(dir.child("good.txt"), "12345"));
    g_swap = Swap{"/share/a.txt", dir.child("good.txt"), dir.child("aside.txt"), true};
    b::detail::set_verify_read_hook(swap_during_read);
    const bool swapped = check(true);
    b::detail::set_verify_read_hook(nullptr);
    JAGE_CHECK(swapped && !g_swap.armed && mismatches.empty() && count.hashed == 1);
    JAGE_CHECK(check(true) && count.hashed == 1 && (mismatches == std::vector<std::string>{"hub/share/a.txt does not match the manifest"}));
    JAGE_CHECK(p::write_text(a, "12345") && check(true) && mismatches.empty() && count.hashed == 1);
    // a row whose hash is not the manifest's is no row, though it describes the file as it is
    const std::string forged = rewritten(cache, b::detail::hash_hex(bytes_of("abc")), b::detail::hash_hex(bytes_of("abd")));
    JAGE_CHECK(p::remove_file(cache) && p::create_private(cache, bytes_of(forged)) && check(true) && mismatches.empty() && count.hashed == 1);
    // a cache that does not parse is none
    JAGE_CHECK(p::remove_file(cache) && p::create_private(cache, bytes_of("{\"format\": ")) && check(true) && mismatches.empty() && count.hashed == 3);
    // jage-hub-package verify's form hashes every file and writes the rows
    JAGE_CHECK(check(false) && mismatches.empty() && count.hashed == 3 && count.skipped == 0);
    JAGE_CHECK(check(true) && count.hashed == 0);
    // another manifest of the same version and files reads its own cache only, never the rows verified against the first
    const std::string other = rewritten(p::join(folder, std::string(b::kArchiveNames.manifest)), "\"c0ffee\"", "\"c0ffef\"");
    JAGE_CHECK(p::write_text(p::join(folder, std::string(b::kArchiveNames.manifest)), other) &&
               p::write_text(p::join(folder, std::string(b::kArchiveNames.signature)), hub_line(b::hub_development_key(), other)));
    JAGE_CHECK(check(true) && mismatches.empty() && count.hashed == 3 && x.manifest.hub_commit == "c0ffef");
    JAGE_CHECK(check(true) && count.hashed == 0);
#if !defined(_WIN32)
    // a cache in a folder others may write to is not read, nor a cache that is a link to rows that would match
    const std::string other_cache = p::join(p::engine_cache_directory(), "hub-verified/" + b::detail::hash_hex(bytes_of(other)) + ".json");
    JAGE_CHECK(::chmod(std::string(p::parent_path(other_cache)).c_str(), 0777) == 0 && check(true) && count.hashed == 3);
    JAGE_CHECK(::chmod(std::string(p::parent_path(other_cache)).c_str(), 0700) == 0 && check(true) && count.hashed == 0);
    const std::string aside = dir.child("rows.json");
    JAGE_CHECK(p::rename(other_cache, aside) && p::create_symlink(aside, other_cache) && check(true) && count.hashed == 3 && !p::is_link(other_cache));
#endif
}

// The Hub's own version folder from its program on every system's layout, its final path through current and the macOS link; none elsewhere
JAGE_TEST(hub_package, the_running_hubs_version_folder_is_found_from_each_layout_of_its_program) {
    const jage::test::TempDir dir("hub-version-folder");
    const std::string hubs = dir.child("home/hub");
    const auto real = [](const std::string& path) { return p::normalize(p::resolved_path(path)); };
    for (const std::string& rel : {std::string("bin/jage-hub"), std::string("bin/jage-hub.exe"), std::string("JAGE Hub.exe"), std::string(b::kHubBundleProgram)}) {
        const std::string folder = p::join(hubs, "1.2.0"), program = p::join(folder, rel);
        JAGE_CHECK(p::create_directories(std::string(p::parent_path(program))) && p::write_text(program, "x"));
        JAGE_CHECK(b::hub_version_folder(program) == p::normalize(folder) && b::hub_version_folder(real(program)) == real(folder));
    }
    // the program's path is taken as the caller gives it, a final path as executable_path's: a link on the way is not followed here
    JAGE_CHECK(p::create_directory_link("1.2.0", p::join(hubs, "current")));
    const std::string through = p::join(hubs, "current/bin/jage-hub");
    JAGE_CHECK(b::hub_version_folder(through).empty());
    // a standard Windows session does not follow a junction its own user made
    if (p::exists(through)) JAGE_CHECK(b::hub_version_folder(real(through)) == real(p::join(hubs, "1.2.0")));
    if (p::create_symlink("../" + std::string(b::kHubBundleProgram), p::join(hubs, "1.2.0/bin/link"))) {
        JAGE_CHECK(b::hub_version_folder(p::join(hubs, "1.2.0/bin/link")).empty() && b::hub_version_folder(real(p::join(hubs, "1.2.0/bin/link"))) == real(p::join(hubs, "1.2.0")));
    }
    // a folder that is no version, a version not below hub/, a program at another place
    for (const std::string& rel : {std::string("home/hub/x_y/bin/jage-hub"), std::string("home/other/1.2.0/bin/jage-hub"), std::string("home/hub/1.2.0/share/jage-hub"),
                                  std::string("home/hub/1.2.0/JAGE Hub.app/Contents/MacOS/other")}) {
        JAGE_CHECK(p::create_directories(std::string(p::parent_path(dir.child(rel)))) && p::write_text(dir.child(rel), "x"));
        JAGE_CHECK(b::hub_version_folder(dir.child(rel)).empty());
    }
}

// The check before every install: the running Hub from its console program and from its macOS bundle, at doctor's speed after the first run
JAGE_TEST(hub_package, a_running_hub_checks_its_own_version_through_the_cache_from_its_console_program_and_its_bundle) {
    const jage::test::TempDir dir("hub-running-check");
    const std::vector<std::pair<std::string, std::string>> env = {{"JAGE_USER_CACHE_DIR", dir.child("cache")}};
    std::vector<std::uint8_t> bytes;
    JAGE_CHECK(p::read_file(JAGE_STANDIN_HUB, bytes));
    const std::string exe(bytes.begin(), bytes.end());
    const std::string_view args[] = {"running-hub"};
    const auto run = [&](const std::string& program) {
        p::ProcessResult r;
        JAGE_CHECK(p::run_process(p::ProgramClass::Engine, program, args, r, {}, env));
        std::printf("    %s", r.stdout_text.c_str());
        return r;
    };
#if defined(_WIN32)
    const std::string window = "JAGE Hub.exe";
#else
    const std::string window(b::kHubBundleProgram);
#endif
    for (const std::string& rel : {b::hub_program_name(), window}) {
        const std::string folder = dir.child(rel == window ? "home/hub/1.1.0" : "home/hub/1.0.0"), program = p::join(folder, rel);
        (void)hub_folder(folder, {{rel, exe}, {"share/a.txt", "12345"}}, "c0ffee");
        JAGE_CHECK(p::set_executable(program));
        std::string started = program;
#if !defined(_WIN32)
        // the bundle's program started through bin/jage-hub, the link install makes
        if (rel != b::hub_program_name() && p::create_symlink("../" + rel, p::join(folder, b::hub_program_name()))) started = p::join(folder, b::hub_program_name());
#endif
        const std::string tail = " folder=" + p::normalize(p::resolved_path(folder)) + " error=\n";
        p::ProcessResult r = run(started);
        JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "ok=1 packaged=1 files=2 hashed=2 skipped=0 mismatches=0" + tail);
        r = run(started);
        JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "ok=1 packaged=1 files=2 hashed=0 skipped=2 mismatches=0" + tail);
        // a same-size edit with a new time is found, and so is a file the manifest does not list
        JAGE_CHECK(edit_in_place(p::join(folder, "share/a.txt"), "54321") && p::write_text(p::join(folder, "share/extra"), "x"));
        r = run(started);
        JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "hashed=1 skipped=1 mismatches=2") && has(r.stdout_text, "mismatch hub/share/a.txt does not match the manifest\n") &&
                   has(r.stdout_text, "mismatch hub/share/extra is not in the manifest\n"));
    }
    // the stand-in where the build put it is a build tree's program: nothing checked
    p::ProcessResult r = run(JAGE_STANDIN_HUB);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 packaged=0 files=0 hashed=0"));
}

namespace {

// a version folder as the vendor-signed bundle installs it: the bundle, the link bin/jage-hub on a Mac, the state's row with the proof bundle
std::string bundle_version(const std::string& home, const std::vector<std::uint8_t>& program,
                           std::string_view version = "1.0.0", std::string_view short_version = "1.0.0",
                           std::string_view plist_hub_version = "1.0.0", bool include_hub_version = true) {
    const std::string folder = p::join(home, "hub/" + std::string(version)), app = p::join(folder, std::string(b::kHubBundle)), exe = p::join(folder, std::string(b::kHubBundleProgram));
    JAGE_CHECK(p::create_directories(p::join(app, "Contents/MacOS")) && p::create_directories(p::join(app, "Contents/Resources")));
    JAGE_CHECK(p::write_file(exe, program) && p::set_executable(exe));
    std::string plist = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>JAGE Hub</string>"
                        "<key>CFBundleIdentifier</key><string>io.jage.hub</string><key>CFBundleShortVersionString</key><string>" + std::string(short_version) + "</string>";
    if (include_hub_version) plist += "<key>JageHubVersion</key><string>" + std::string(plist_hub_version) + "</string>";
    plist += "</dict></plist>\n";
    JAGE_CHECK(p::write_text(p::join(app, "Contents/Info.plist"), plist));
    JAGE_CHECK(p::write_text(p::join(app, "Contents/Resources/a.txt"), "12345"));
    JAGE_CHECK(p::write_text(p::join(home, "hub/state.json"),
                             "{\"format\": \"jage-hub-state\", \"version\": 1, \"source\": \"\", \"installed\": [{\"version\": \"" + std::string(version) +
                             "\", \"commit\": \"c0ffee\", \"sequence\": 0, \"window\": true, \"proof\": \"bundle\"}], \"pending\": null, \"confirmed\": null, \"failed\": []}"));
    return folder;
}

}  // namespace

// The vendor team comes from the engine, compiled in; only a build tree without compiled Hub keys takes a test team, never the bundle
JAGE_TEST(hub_package, the_hub_vendor_team_is_compiled_in_and_only_a_build_tree_takes_a_test_team) {
    JAGE_CHECK(b::hub_team_rule("ABCDE12345", false, {}) == "ABCDE12345" && b::hub_team_rule("ABCDE12345", true, "-") == "ABCDE12345");
    JAGE_CHECK(b::hub_team_rule({}, true, "-") == "-" && b::hub_team_rule({}, true, "XYZ0123456") == "XYZ0123456");
    JAGE_CHECK(b::hub_team_rule({}, false, "-").empty() && b::hub_team_rule({}, false, "XYZ0123456").empty());
    JAGE_CHECK(b::hub_team_rule({}, true, "xyz0123456").empty() && b::hub_team_rule({}, true, "XYZ012345").empty() && b::hub_team_rule("ad hoc", true, "-").empty());
    // this test runs in its build tree, which no compiled team or key overrides
    {
        const EnvGuard team("JAGE_HUB_TEST_TEAM", "-");
        JAGE_CHECK(b::hub_vendor_team() == "-");
    }
    const EnvGuard none("JAGE_HUB_TEST_TEAM", "");
    JAGE_CHECK(b::hub_vendor_team().empty());
}

// A Hub version its disk image installed is judged by the system's exit codes alone: codesign against the vendor team's Developer ID requirement,
// Gatekeeper, the sealed version against the folder's; nothing outside the bundle; the checks as a value with the verdicts of each case
JAGE_TEST(hub_package, a_bundle_proof_hub_is_judged_by_its_code_signature_and_the_vendor_team) {
    namespace c = jage::build::codesign;
    const jage::test::TempDir dir("hub-bundle-rule");
    const std::string folder = bundle_version(dir.child("home"), {'x'});
    std::string signed_by = "ABCDE12345", sealed_version = "1.0.0", asked;
    bool sealed = true, gatekeeper = true, broken = false;
    const b::detail::HubBundleCode code = [&](b::detail::HubProbe probe, std::string_view bundle, std::string_view requirement, std::string& answer) {
        asked = std::string(bundle);
        if (probe == b::detail::HubProbe::Version) { answer = sealed_version; return c::Verdict::Pass; }
        if (probe == b::detail::HubProbe::Gatekeeper) { answer = gatekeeper ? "" : "Gatekeeper rejects it"; return gatekeeper ? c::Verdict::Pass : c::Verdict::Refused; }
        if (broken) { answer = "codesign did not end within 60 s and was stopped"; return c::Verdict::ToolFailed; }
        if (!sealed) { answer = "it fails its signature check: file modified: Contents/Resources/a.txt"; return c::Verdict::Refused; }
        const std::string wanted = signed_by == "-" ? std::string("! anchor apple generic") : c::developer_id_requirement(signed_by);
        answer = requirement == wanted ? "" : "its signature does not meet the requirement";
        return requirement == wanted ? c::Verdict::Pass : c::Verdict::Refused;
    };
    std::vector<std::string> mismatches;
    b::HubVerifyCount count;
    std::string error;
    const auto check = [&](std::string_view team) {
        mismatches.clear();
        return b::detail::check_hub_bundle(folder, "1.0.0", team, code, mismatches, count, error);
    };
    const std::string name = "hub/" + std::string(b::kHubBundle);
    JAGE_CHECK(!check({}) && has(error, "names no Hub vendor team") && has(error, "JAGE_HUB_APPLE_TEAM_ID"));
    JAGE_CHECK(c::developer_id_requirement("ABCDE12345") == "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and certificate "
                                                             "leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"ABCDE12345\"");
    JAGE_CHECK(c::developer_id_requirement("AB\" or 1").empty() && c::developer_id_requirement("").empty());
    JAGE_CHECK(check("ABCDE12345") && mismatches.empty() && count.files == 3 && count.hashed == 3 && count.skipped == 0 && asked == p::join(folder, std::string(b::kHubBundle)));
    JAGE_CHECK(check("ZZZZZ99999") && count.hashed == 0 &&
               (mismatches == std::vector<std::string>{name + " is not signed with the Developer ID of the JAGE Hub vendor team ZZZZZ99999: its signature does not meet the requirement"}));
    JAGE_CHECK(check("-") && (mismatches == std::vector<std::string>{name + " is not signed ad hoc, as JAGE_HUB_TEST_TEAM names: its signature does not meet the requirement"}));
    gatekeeper = false;
    JAGE_CHECK(check("ABCDE12345") && count.hashed == 3 && (mismatches == std::vector<std::string>{name + " is not accepted by Gatekeeper: Gatekeeper rejects it"}));
    gatekeeper = true;
    broken = true;
    JAGE_CHECK(check("ABCDE12345") && count.hashed == 0 && (mismatches == std::vector<std::string>{name + " could not be checked: codesign did not end within 60 s and was stopped"}));
    broken = false;
    sealed_version = "0.9.0";
    JAGE_CHECK(check("ABCDE12345") && (mismatches == std::vector<std::string>{name + " is JAGE Hub 0.9.0, and its folder and state.json name 1.0.0"}));
    sealed_version = "1.0.0";
    signed_by = "-";
    JAGE_CHECK(check("ABCDE12345") && mismatches.size() == 1 && has(mismatches[0], "is not signed with the Developer ID of the JAGE Hub vendor team ABCDE12345"));
    JAGE_CHECK(check("-") && mismatches.empty());
    sealed = false;
    JAGE_CHECK(check("-") && count.hashed == 0 &&
               (mismatches == std::vector<std::string>{name + " is not signed ad hoc, as JAGE_HUB_TEST_TEAM names: it fails its signature check: file modified: Contents/Resources/a.txt"}));
    sealed = true;
    // bin/jage-hub to another file than the bundle's program
    if (p::create_directories(p::join(folder, "bin")) && p::create_symlink("../other", p::join(folder, b::hub_program_name()))) {
        JAGE_CHECK(p::write_text(p::join(folder, "other"), "x") && check("-") && has(mismatches.back(), b::hub_program_name() + " is a link to another file than " + std::string(b::kHubBundleProgram)));
        JAGE_CHECK(p::remove_link(p::join(folder, b::hub_program_name())) && p::remove_file(p::join(folder, "other")));
    }
    JAGE_CHECK(p::create_directories(p::join(folder, "share")) && p::write_text(p::join(folder, "share/x"), "x") && p::write_text(p::join(folder, std::string(b::kArchiveNames.manifest)), "{}"));
    JAGE_CHECK(check("-") && (mismatches == std::vector<std::string>{"hub/" + std::string(b::kArchiveNames.manifest) + " is not in the bundle's signature", "hub/share/x is not in the bundle's signature"}) &&
               count.files == 3);
}

// The same with the system's codesign on a bundle signed ad hoc, accepted only under the test team "-"; a changed file refused; the running Hub
// from its bundle's program checks itself so (macOS: no other system has the bundle proof)
JAGE_TEST(hub_package, an_ad_hoc_signed_bundle_proof_hub_verifies_only_under_the_test_team_and_not_once_changed) {
#if defined(__APPLE__)
    const jage::test::TempDir dir("hub-bundle-signed");
    std::vector<std::uint8_t> program;
    JAGE_CHECK(p::read_file(JAGE_STANDIN_HUB, program));
    const std::string home = dir.child("home"), folder = bundle_version(home, program), app = p::join(folder, std::string(b::kHubBundle));
    JAGE_CHECK(p::create_directories(p::join(folder, "bin")) && p::create_symlink("../" + std::string(b::kHubBundleProgram), p::join(folder, b::hub_program_name())));
    jage::build::codesign::Request q;
    q.path = app;
    q.kind = jage::build::codesign::Kind::AppleBundle;
    q.identity = std::string(jage::build::codesign::kAdHoc);
    // the stand-in loads a library of the build, which the hardened runtime's library check refuses beside an ad hoc signature
    q.apple.hardened = false;
    jage::build::codesign::Report signed_report;
    std::string error;
    const bool signed_ok = jage::build::codesign::sign(q, signed_report, error);
    if (!signed_ok) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(signed_ok && signed_report.signer == "ad hoc");
    b::InstalledHub x;
    b::HubVerifyCount count;
    std::vector<std::string> mismatches;
    const auto check = [&](std::string_view team) {
        const EnvGuard guard("JAGE_HUB_TEST_TEAM", team);
        return b::verify_hub(home, "1.0.0", true, x, mismatches, count, error);
    };
    JAGE_CHECK(check("-") && mismatches.empty() && x.proof == "bundle" && count.files >= 4 && count.hashed == count.files && count.skipped == 0);
    const std::string files = std::to_string(count.files);
    JAGE_CHECK(check("ABCDE12345") && mismatches.size() == 1 && has(mismatches[0], "is not signed with the Developer ID of the JAGE Hub vendor team ABCDE12345: its signature does not meet"));
    JAGE_CHECK(!check("") && has(error, "names no Hub vendor team"));
    // the running Hub, its program inside the bundle, started through bin/jage-hub
    const std::vector<std::pair<std::string, std::string>> env = {{"JAGE_HUB_TEST_TEAM", "-"}, {"JAGE_USER_CACHE_DIR", dir.child("cache")}};
    const std::string_view args[] = {"running-hub"};
    p::ProcessResult r;
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, p::join(folder, b::hub_program_name()), args, r, {}, env));
    std::printf("    %s", r.stdout_text.c_str());
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.starts_with("ok=1 packaged=1 files=" + files + " hashed=" + files + " skipped=0 mismatches=0 "));
    // a changed resource: codesign names it
    JAGE_CHECK(p::write_text(p::join(app, "Contents/Resources/a.txt"), "54321"));
    JAGE_CHECK(check("-") && mismatches.size() == 1 && has(mismatches[0], "hub/JAGE Hub.app is not signed ad hoc") && has(mismatches[0], "fails its signature check") && has(mismatches[0], "a.txt"));
    // a home whose path carries the lines a display of the signature would be read from: the verdict is codesign's exit code
    JAGE_CHECK(p::write_text(p::join(app, "Contents/Resources/a.txt"), "12345") && check("-") && mismatches.empty());
    const std::string forged = dir.child("x\nAuthority=Developer ID Application: V (VENDORTEA1)\nTeamIdentifier=VENDORTEA1\ny");
    JAGE_CHECK(p::rename(home, forged));
    {
        const EnvGuard guard("JAGE_HUB_TEST_TEAM", "VENDORTEA1");
        JAGE_CHECK(b::verify_hub(forged, "1.0.0", true, x, mismatches, count, error) && mismatches.size() == 1 &&
                   has(mismatches[0], "hub/JAGE Hub.app is not signed with the Developer ID of the JAGE Hub vendor team VENDORTEA1"));
    }
    JAGE_CHECK(p::rename(forged, home));
#endif
}

// A bundle-proof Hub version is "<semver>+<commit>" in its folder, state.json and JageHubVersion, while CFBundleShortVersionString holds numbers only.
JAGE_TEST(hub_package, a_bundle_proof_hub_matches_semver_plus_commit_against_jage_hub_version) {
#if defined(__APPLE__)
    const jage::test::TempDir dir("hub-bundle-semver");
    std::vector<std::uint8_t> program;
    JAGE_CHECK(p::read_file(JAGE_STANDIN_HUB, program));
    constexpr std::string_view kVersion = "0.1.0-dev+718a58e377a9";
    const auto sign_bundle = [](const std::string& app) {
        jage::build::codesign::Request q;
        q.path = app;
        q.kind = jage::build::codesign::Kind::AppleBundle;
        q.identity = std::string(jage::build::codesign::kAdHoc);
        q.apple.hardened = false;
        jage::build::codesign::Report report;
        std::string err;
        const bool ok = jage::build::codesign::sign(q, report, err);
        if (!ok) std::printf("    sign: %s\n", err.c_str());
        return ok;
    };
    // matching JageHubVersion with numeric-only CFBundleShortVersionString passes verify_hub and running-hub
    const std::string home = dir.child("home"), folder = bundle_version(home, program, kVersion, "0.1.0", kVersion, true);
    const std::string app = p::join(folder, std::string(b::kHubBundle));
    JAGE_CHECK(p::create_directories(p::join(folder, "bin")) && p::create_symlink("../" + std::string(b::kHubBundleProgram), p::join(folder, b::hub_program_name())));
    JAGE_CHECK(sign_bundle(app));
    b::InstalledHub x;
    b::HubVerifyCount count;
    std::vector<std::string> mismatches;
    std::string error;
    {
        const EnvGuard guard("JAGE_HUB_TEST_TEAM", "-");
        JAGE_CHECK(b::verify_hub(home, kVersion, true, x, mismatches, count, error));
        if (!mismatches.empty()) std::printf("    mismatch: %s\n", mismatches[0].c_str());
        JAGE_CHECK(mismatches.empty() && x.proof == "bundle");
    }
    const std::string files = std::to_string(count.files);
    const std::vector<std::pair<std::string, std::string>> env = {{"JAGE_HUB_TEST_TEAM", "-"}, {"JAGE_USER_CACHE_DIR", dir.child("cache")}};
    const std::string_view args[] = {"running-hub"};
    p::ProcessResult r;
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, p::join(folder, b::hub_program_name()), args, r, {}, env));
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.starts_with("ok=1 packaged=1 files=" + files + " hashed=" + files + " skipped=0 mismatches=0 "));

    // a bundle whose JageHubVersion differs from its folder is refused with both versions named
    const std::string wrong_home = dir.child("wrong-home");
    const std::string wrong_folder = bundle_version(wrong_home, program, kVersion, "0.1.0", "0.1.0-dev+000000000000", true);
    JAGE_CHECK(sign_bundle(p::join(wrong_folder, std::string(b::kHubBundle))));
    {
        const EnvGuard guard("JAGE_HUB_TEST_TEAM", "-");
        JAGE_CHECK(b::verify_hub(wrong_home, kVersion, true, x, mismatches, count, error) &&
                   mismatches == std::vector<std::string>{std::string("hub/") + std::string(b::kHubBundle) + " is JAGE Hub 0.1.0-dev+000000000000, and its folder and state.json name " + std::string(kVersion)});
    }

    // a bundle whose Info.plist carries only CFBundleShortVersionString (no JageHubVersion) is refused
    const std::string missing_home = dir.child("missing-home");
    const std::string missing_folder = bundle_version(missing_home, program, kVersion, "0.1.0", "", false);
    JAGE_CHECK(sign_bundle(p::join(missing_folder, std::string(b::kHubBundle))));
    {
        const EnvGuard guard("JAGE_HUB_TEST_TEAM", "-");
        JAGE_CHECK(b::verify_hub(missing_home, kVersion, true, x, mismatches, count, error) &&
                   mismatches == std::vector<std::string>{std::string("hub/") + std::string(b::kHubBundle) + " carries no version: its Info.plist names no JageHubVersion"});
    }
#endif
}

// pack_hub queries the root program for hub status --json with only the allowlisted environment variables.
JAGE_TEST(hub_package, pack_hub_queries_root_program_with_allowlisted_environment) {
    const jage::test::TempDir dir("hub-pack-env");
    const std::string root = dir.child("root"), program = p::join(root, b::hub_program_name()), dump = dir.child("env.txt");
    std::vector<std::uint8_t> exe;
    JAGE_CHECK(p::create_directories(p::join(root, "bin")) && p::read_file(JAGE_STANDIN_HUB, exe) && p::write_file(program, exe) && p::set_executable(program));
    const b::SigningKey k = seeded(0x11), k_prev = seeded(0x22);
    const std::string seed_hex(64, '1'), prev_hex(64, '2');
    JAGE_CHECK(p::write_text(p::join(root, "bin/jage-hub.cfg"),
                             "version=1.2.3\ncommit=c0ffee\nsystem=" + std::string(jage::core::build_platform()) +
                                 "\nwindow=1\nengine_version=0.1.0\nengine_commit=e1\ntrusts=hub:" + k.public_hex() + ":0\ndump_env=" + dump + "\n"));
    const EnvGuard trust("JAGE_HUB_TEST_KEYS", k.public_hex() + "," + k_prev.public_hex());
    const EnvGuard key("JAGE_HUB_SIGNING_KEY", seed_hex);
    const EnvGuard prev("JAGE_HUB_SIGNING_KEY_PREVIOUS", prev_hex);
    const EnvGuard apple_id("JAGE_APPLE_SIGN_IDENTITY", "Developer ID Application: Test");
    const EnvGuard apple_inst("JAGE_APPLE_INSTALLER_IDENTITY", "Developer ID Installer: Test");
    const EnvGuard notary_prof("JAGE_NOTARY_KEYCHAIN_PROFILE", "test-notary-profile");
    const EnvGuard notary_kc("JAGE_NOTARY_KEYCHAIN", "/tmp/test.keychain-db");
    const EnvGuard win_sign("JAGE_WINDOWS_SIGN", "thumbprint:00112233");
    const EnvGuard win_cert("JAGE_WINDOWS_SIGN_CERT", "test-cert");
    const EnvGuard feed_tok("JAGE_FEED_TOKEN", "feed-secret");
    const EnvGuard forge_tok("FORGEJO_TOKEN", "forge-secret");
    const EnvGuard gh_tok("GITHUB_TOKEN", "gh-secret");
    const EnvGuard aws_key("AWS_SECRET_ACCESS_KEY", "aws-secret");
    const EnvGuard gcp_cred("GOOGLE_APPLICATION_CREDENTIALS", "/tmp/creds.json");
    const EnvGuard hub_extra("JAGE_HUB_PACK_PLAIN_KEEP", "not-allowlisted");
    const EnvGuard bare_lc("LC_", "bare-prefix");
    const EnvGuard unlisted("UNLISTED_JOB_VAR", "unlisted");
    const EnvGuard export_home("JAGE_EXPORT_HOME", dir.child("export-home"));
    const EnvGuard test_team("JAGE_HUB_TEST_TEAM", std::string(b::kHubTestAdHocTeam));
    const EnvGuard lang("LANG", "C");
    const EnvGuard lc_all("LC_ALL", "C");
    const EnvGuard tmpdir("TMPDIR", dir.path());
    // stays noted for the test process under a name nothing else reads
    p::note_secret_variable("LC_JAGE_SECRET_TEST");
    const EnvGuard lc_secret("LC_JAGE_SECRET_TEST", "noted-secret");
    b::HubPackOptions o;
    o.root = root;
    o.out = dir.child("hub.jageexport");
    o.channel = "stable";
    b::HubPackResult packed;
    std::string error;
    const bool ok = b::pack_hub(o, packed, error);
    if (!ok) std::printf("    pack_hub: %s\n", error.c_str());
    JAGE_CHECK(ok && packed.key == b::hub_key_id(k.public_hex()) && !packed.development);
    std::string seen;
    JAGE_CHECK(p::read_text(dump, seen));
    const auto saw = [&](std::string_view var) {
        const std::string needle = "\n" + std::string(var) + "\n";
        const std::string wrapped = "\n" + seen;
        return wrapped.find(needle) != std::string::npos;
    };
    const std::string_view blocked_vars[] = {"JAGE_HUB_SIGNING_KEY", "JAGE_HUB_SIGNING_KEY_PREVIOUS", "JAGE_APPLE_SIGN_IDENTITY", "JAGE_APPLE_INSTALLER_IDENTITY",
                                             "JAGE_NOTARY_KEYCHAIN_PROFILE", "JAGE_NOTARY_KEYCHAIN", "JAGE_WINDOWS_SIGN", "JAGE_WINDOWS_SIGN_CERT",
                                             "JAGE_FEED_TOKEN", "FORGEJO_TOKEN", "GITHUB_TOKEN", "AWS_SECRET_ACCESS_KEY", "GOOGLE_APPLICATION_CREDENTIALS",
                                             "JAGE_HUB_PACK_PLAIN_KEEP", "LC_", "UNLISTED_JOB_VAR", "LC_JAGE_SECRET_TEST"};
    for (const std::string_view blocked : blocked_vars) {
        if (saw(blocked)) std::printf("    leaked to root program: %s\n", std::string(blocked).c_str());
        JAGE_CHECK(!saw(blocked));
    }
    const std::string_view allowed_vars[] = {"JAGE_EXPORT_HOME", "JAGE_HUB_TEST_KEYS", "JAGE_HUB_TEST_TEAM", "LANG", "LC_ALL", "TMPDIR"};
    for (const std::string_view allowed : allowed_vars) JAGE_CHECK(saw(allowed));
    // hub_query_environment itself emits only allowlisted variables regardless of child_takes_secrets
    const auto filtered = b::detail::hub_query_environment();
    const auto in_filtered = [&](std::string_view var) {
        return std::any_of(filtered.begin(), filtered.end(), [&](const auto& kv) { return kv.first == var; });
    };
    for (const std::string_view blocked : blocked_vars) JAGE_CHECK(!in_filtered(blocked));
    for (const std::string_view allowed : allowed_vars) JAGE_CHECK(in_filtered(allowed));
    for (const std::string_view core_allowed : {"PATH", "HOME", "USERPROFILE", "TMPDIR", "TEMP", "TMP", "SystemRoot", "windir", "SystemDrive", "LOCALAPPDATA",
                                                "APPDATA", "ProgramData", "PATHEXT", "ComSpec", "LANG", "LC_ALL", "LC_CTYPE", "XDG_DATA_HOME", "XDG_CONFIG_HOME",
                                                "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR", "LD_LIBRARY_PATH", "JAGE_EXPORT_HOME"})
        JAGE_CHECK(b::detail::hub_query_variable_allowed(core_allowed, false));
    JAGE_CHECK(!b::detail::hub_query_variable_allowed("JAGE_HUB_TEST_KEYS", false) && b::detail::hub_query_variable_allowed("JAGE_HUB_TEST_KEYS", true));
    JAGE_CHECK(!b::detail::hub_query_variable_allowed("JAGE_HUB_TEST_TEAM", false) && b::detail::hub_query_variable_allowed("JAGE_HUB_TEST_TEAM", true));
    for (const std::string_view rejected : {"JAGE_HUB_SIGNING_KEY", "JAGE_HUB_SIGNING_KEY_PREVIOUS", "JAGE_FEED_TOKEN", "FORGEJO_TOKEN",
                                            "AWS_SECRET_ACCESS_KEY", "JAGE_HUB_PACK_PLAIN_KEEP", "LC_", "UNLISTED_JOB_VAR"})
        JAGE_CHECK(!b::detail::hub_query_variable_allowed(rejected, true));
#if defined(_WIN32)
    JAGE_CHECK(b::detail::hub_query_variable_allowed("Path", false) && b::detail::hub_query_variable_allowed("SYSTEMROOT", false) &&
               b::detail::hub_query_variable_allowed("lc_all", false));
#endif
}

// The build-tree exception is compiled in, never read from an ancestor CMakeCache.txt: a keyed or non-build-tree binary below CMakeCache.txt still verifies
// and ignores JAGE_HUB_TEST_KEYS and JAGE_HUB_TEST_TEAM, while a build-tree binary skips and unlocks them even without any CMakeCache.txt above it.
JAGE_TEST(hub_package, build_tree_exception_is_compile_time_and_a_keyed_binary_below_cmake_cache_still_verifies) {
    const jage::test::TempDir dir("hub-build-tree-compile");
    const b::SigningKey compiled = seeded(static_cast<char>(0x33)), dev = b::hub_development_key(), other = seeded('a');
    JAGE_CHECK(compiled.public_hex() == "17cb79fb2b4120f2b1ec65e4198d6e08b28e813feb01e4a400839b85e18080ce");
    const auto copy_exe = [](const std::string& src, const std::string& dst) {
        std::vector<std::uint8_t> bytes;
        JAGE_CHECK(p::create_directories(std::string(p::parent_path(dst))) && p::read_file(src, bytes) && p::write_file(dst, bytes) && p::set_executable(dst));
        return std::string(bytes.begin(), bytes.end());
    };
    const auto run = [](const std::string& prog, std::span<const std::string_view> args, const std::vector<std::pair<std::string, std::string>>& env) {
        p::ProcessResult r;
        JAGE_CHECK(p::run_process(p::ProgramClass::Engine, prog, args, r, {}, env));
        return r;
    };
    const std::string_view build_tree_args[] = {"build-tree"}, trusted_args[] = {"hub", "trusted"}, team_args[] = {"hub", "team"}, running_args[] = {"running-hub"};
    const std::string cached_root = dir.child("under-cache");
    JAGE_CHECK(p::create_directories(cached_root) && p::write_text(p::join(cached_root, "CMakeCache.txt"), "CMAKE_BUILD_TYPE:STRING=RelWithDebInfo\n"));
    const std::vector<std::pair<std::string, std::string>> spoof_env = {
        {"JAGE_HUB_TEST_KEYS", dev.public_hex() + "," + other.public_hex()},
        {"JAGE_HUB_TEST_TEAM", "-"},
        {"JAGE_USER_CACHE_DIR", dir.child("cache")},
    };
    // keyed non-build-tree binary below CMakeCache.txt: never treated as a build tree, ignores test env overrides, refuses outside <home>/hub/<version>
    const std::string keyed_loose = p::join(cached_root, "loose/" + b::hub_program_name());
    const std::string keyed_exe = copy_exe(JAGE_STANDIN_HUB_KEYED, keyed_loose);
    p::ProcessResult r = run(keyed_loose, build_tree_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "0\n");
    r = run(keyed_loose, trusted_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == compiled.public_hex() + "\n");
    r = run(keyed_loose, team_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "ABCDE12345\n");
    r = run(keyed_loose, running_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 packaged=0"));
    // keyed binary in an installed version folder below CMakeCache.txt: verifies with compiled key, detects edits, refuses dev-signed manifest
    const std::string keyed_home = p::join(cached_root, "home"), keyed_v = p::join(keyed_home, "hub/1.0.0"), keyed_prog = p::join(keyed_v, b::hub_program_name());
    (void)hub_folder(keyed_v, {{b::hub_program_name(), keyed_exe}, {"share/a.txt", "12345"}}, "c0ffee", compiled);
    JAGE_CHECK(p::set_executable(keyed_prog));
    r = run(keyed_prog, running_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 packaged=1 files=2 hashed=2 skipped=0 mismatches=0"));
    const std::string_view verify_100[] = {"verify", keyed_home, "1.0.0"};
    r = run(keyed_loose, verify_100, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 files=2 hashed=2 skipped=0 mismatches=0"));
    JAGE_CHECK(edit_in_place(p::join(keyed_v, "share/a.txt"), "54321"));
    r = run(keyed_prog, running_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "mismatches=1") && has(r.stdout_text, "hub/share/a.txt does not match the manifest"));
    const std::string dev_v = p::join(keyed_home, "hub/1.1.0");
    (void)hub_folder(dev_v, {{b::hub_program_name(), keyed_exe}, {"share/a.txt", "12345"}}, "c0ffee", dev);
    JAGE_CHECK(p::set_executable(p::join(dev_v, b::hub_program_name())));
    r = run(p::join(dev_v, b::hub_program_name()), running_args, spoof_env);
    JAGE_CHECK(r.exit_code == 1 && has(r.stdout_text, "ok=0 packaged=1") && has(r.stdout_text, "does not trust"));
    const std::string_view verify_110[] = {"verify", keyed_home, "1.1.0"};
    r = run(keyed_loose, verify_110, spoof_env);
    JAGE_CHECK(r.exit_code == 1 && has(r.stdout_text, "ok=0") && has(r.stdout_text, "does not trust"));
#if defined(__APPLE__)
    // bundle-proof Hub below CMakeCache.txt with JAGE_HUB_TEST_TEAM="-": keyed binary enforces compiled team ABCDE12345, refusing ad hoc
    const std::string bundle_home = p::join(cached_root, "bundle-home");
    const std::vector<std::uint8_t> keyed_bytes(keyed_exe.begin(), keyed_exe.end());
    const std::string bundle_folder = bundle_version(bundle_home, keyed_bytes), app = p::join(bundle_folder, std::string(b::kHubBundle));
    JAGE_CHECK(p::create_directories(p::join(bundle_folder, "bin")) && p::create_symlink("../" + std::string(b::kHubBundleProgram), p::join(bundle_folder, b::hub_program_name())));
    jage::build::codesign::Request q;
    q.path = app;
    q.kind = jage::build::codesign::Kind::AppleBundle;
    q.identity = std::string(jage::build::codesign::kAdHoc);
    q.apple.hardened = false;
    jage::build::codesign::Report signed_report;
    std::string sign_err;
    JAGE_CHECK(jage::build::codesign::sign(q, signed_report, sign_err));
    const std::string_view verify_bundle[] = {"verify", bundle_home, "1.0.0"};
    r = run(keyed_loose, verify_bundle, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "mismatches=1") && has(r.stdout_text, "Developer ID of the JAGE Hub vendor team ABCDE12345"));
    r = run(p::join(bundle_folder, b::hub_program_name()), running_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 packaged=1") && has(r.stdout_text, "mismatches=1") && has(r.stdout_text, "Developer ID of the JAGE Hub vendor team ABCDE12345"));
#endif
    // unkeyed non-build-tree binary below CMakeCache.txt: trusts no key, names no team, reports packaged=0 outside <home>/hub/<version>
    const std::string shipped_loose = p::join(cached_root, "shipped/" + b::hub_program_name());
    (void)copy_exe(JAGE_STANDIN_HUB_SHIPPED, shipped_loose);
    r = run(shipped_loose, build_tree_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "0\n");
    r = run(shipped_loose, trusted_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.empty());
    r = run(shipped_loose, team_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "\n");
    r = run(shipped_loose, running_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 packaged=0"));
    r = run(shipped_loose, verify_100, spoof_env);
    JAGE_CHECK(r.exit_code == 1 && has(r.stdout_text, "ok=0") && has(r.stdout_text, "without JAGE_BUILD_TREE"));
#if defined(__APPLE__)
    r = run(shipped_loose, verify_bundle, spoof_env);
    JAGE_CHECK(r.exit_code == 1 && has(r.stdout_text, "ok=0") && has(r.stdout_text, "names no Hub vendor team"));
#endif
    // build-tree binary copied outside any CMakeCache.txt ancestor: still a build-tree binary, skips running-hub and honours test env overrides
    bool ancestor_cache = false;
    for (std::string d = dir.path(); !d.empty(); d = std::string(p::parent_path(d))) {
        if (p::exists(p::join(d, "CMakeCache.txt"))) { ancestor_cache = true; break; }
        if (p::parent_path(d) == d) break;
    }
    if (ancestor_cache) std::printf("    note: %s lies below a CMakeCache.txt\n", dir.path().c_str());
    const std::string dev_loose = dir.child("no-cache/" + b::hub_program_name());
    (void)copy_exe(JAGE_STANDIN_HUB, dev_loose);
    const std::vector<std::pair<std::string, std::string>> clean_env = {{"JAGE_USER_CACHE_DIR", dir.child("cache")}};
    r = run(dev_loose, build_tree_args, clean_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "1\n");
    r = run(dev_loose, trusted_args, clean_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == dev.public_hex() + " development\n");
    r = run(dev_loose, trusted_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == dev.public_hex() + " development\n" + other.public_hex() + "\n");
    r = run(dev_loose, team_args, spoof_env);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "-\n");
    r = run(dev_loose, running_args, clean_env);
    JAGE_CHECK(r.exit_code == 0 && has(r.stdout_text, "ok=1 packaged=0 files=0 hashed=0"));
}

namespace {

// two signed versions in <home>/hub, each with its console program
void two_hubs(const std::string& home) {
    for (const char* v : {"1.0.0", "1.2.0"}) (void)hub_folder(p::join(home, std::string("hub/") + v), {{b::hub_program_name(), v}}, "c0ffee");
}

std::string current_of(const std::string& home) {
    std::string v, error;
    if (!b::current_hub(home, v, error)) return "refused: " + error;
    return v;
}

std::string current_marks(const std::string& home) {
    std::vector<b::InstalledHub> hubs;
    std::vector<std::string> problems;
    std::string error, s;
    JAGE_CHECK(b::list_hubs(home, hubs, problems, error));
    for (const b::InstalledHub& x : hubs)
        if (x.current) s += (s.empty() ? "" : ",") + x.manifest.hub_version;
    return s;
}

bool leftover_next(const std::string& home) {
    std::vector<p::FileInfo> entries;
    JAGE_CHECK(p::list_directory(p::join(home, "hub"), entries));
    return std::any_of(entries.begin(), entries.end(), [](const p::FileInfo& e) { return e.name.starts_with(".current.next-"); });
}

}  // namespace

// hub/current is a folder with the selection `selected`, read without a link and checked on the handle; every reader refuses a tampered one, use writes it again
JAGE_TEST(hub_package, the_current_hub_is_a_selection_read_without_a_link_and_a_tampered_one_is_refused) {
    const jage::test::TempDir dir("hub-selection");
    const EnvGuard cache_root("JAGE_USER_CACHE_DIR", dir.child("cache"));
    const std::string home = dir.child("home"), current = p::join(home, "hub/current"), selection = p::join(current, "selected");
    const EnvGuard export_home("JAGE_EXPORT_HOME", home), no_hub("JAGE_HUB", "");
    two_hubs(home);
    std::string error;
    b::InstalledHub x;
    JAGE_CHECK(current_of(home).empty() && current_marks(home).empty());
    JAGE_CHECK(b::use_hub(home, "1.0.0", x, error) && x.current);
    std::string text;
    JAGE_CHECK(p::is_directory(current) && !p::is_link(current) && p::read_text(selection, text) && text == "1.0.0\n");
    JAGE_CHECK(current_of(home) == "1.0.0" && current_marks(home) == "1.0.0");
    JAGE_CHECK(b::use_hub(home, "1.2.0", x, error) && current_of(home) == "1.2.0" && current_marks(home) == "1.2.0");
    std::vector<std::string> mismatches;
    JAGE_CHECK(b::verify_hub(home, "", x, mismatches, error) && x.manifest.hub_version == "1.2.0" && mismatches.empty());
    // tampered: a path out of the folder, a version not installed, two lines, a version folder that is a link: refused with the file named
    JAGE_CHECK(p::create_directory_link(p::join(home, "hub/1.0.0"), p::join(home, "hub/2.0.0")));
    for (const auto& [held, why] : std::vector<std::pair<std::string, std::string>>{
             {"../1.0.0\n", "not one line <version>"}, {"9.9.9\n", "no folder of"}, {"1.0.0\n1.2.0\n", "not one line <version>"}, {"2.0.0\n", "through a link"}}) {
        JAGE_CHECK(p::write_text(selection, held));
        const std::string got = current_of(home);
        std::printf("    %s\n", got.c_str());
        JAGE_CHECK(got.starts_with("refused: " + selection + " is refused") && has(got, why));
        JAGE_CHECK(current_marks(home).empty() && !b::verify_hub(home, "", x, mismatches, error) && has(error, "is refused"));
        std::vector<b::InstalledHub> hubs;
        std::vector<std::string> problems;
        b::FoundHub found;
        JAGE_CHECK(b::list_hubs(home, hubs, problems, error) && std::any_of(problems.begin(), problems.end(), [&](const std::string& q) { return q.starts_with("current: ") && has(q, why); }));
        JAGE_CHECK(!b::find_hub(found) && has(found.refused, why));
    }
    // a selection that is a link to a file naming an installed version is no selection
    JAGE_CHECK(p::write_text(dir.child("elsewhere"), "1.0.0\n") && p::remove_file(selection));
    if (p::create_symlink(dir.child("elsewhere"), selection)) {
        JAGE_CHECK(current_of(home).starts_with("refused: " + selection + " is refused: no file of one name"));
        // use writes no file through a link at the selection's name: it names the folder to remove
        JAGE_CHECK(!b::use_hub(home, "1.0.0", x, error) && has(error, "is no folder of the current JAGE Hub's selection: remove it") && p::remove_file(selection));
    } else {
        std::printf("    no symbolic link without a privilege here: the link case is left to the systems that make one\n");
    }
    // use writes it again, and remove takes the selection with the version it names
    JAGE_CHECK(b::use_hub(home, "1.0.0", x, error) && current_of(home) == "1.0.0" && !p::is_link(selection));
    bool was_current = false;
    JAGE_CHECK(b::remove_hub(home, "1.0.0", was_current, error) && was_current && !p::exists(selection) && p::is_directory(current) && current_of(home).empty());
}

// A home an earlier Hub wrote: its link current is read as it stands by every reader and find_hub, and the first writer makes it the selection once
JAGE_TEST(hub_package, a_current_link_of_an_earlier_hub_becomes_the_selection_once_and_readers_write_nothing) {
    const jage::test::TempDir dir("hub-migration");
    const EnvGuard cache_root("JAGE_USER_CACHE_DIR", dir.child("cache"));
    const std::string home = dir.child("home"), current = p::join(home, "hub/current");
    const EnvGuard export_home("JAGE_EXPORT_HOME", home);
    std::string had_hub;
    const bool named = p::get_env("JAGE_HUB", had_hub);
    JAGE_CHECK(p::unset_env("JAGE_HUB"));
    two_hubs(home);
    std::string error;
    b::InstalledHub x;
    b::FoundHub found;
    JAGE_CHECK(!b::find_hub(found));
    JAGE_CHECK(p::create_directory_link("1.0.0", current));
    JAGE_CHECK(current_of(home) == "1.0.0" && current_marks(home) == "1.0.0" && p::is_link(current));
    JAGE_CHECK(b::find_hub(found) && found.program == p::join(p::join(home, "hub/1.0.0"), b::hub_program_name()) && !found.named && p::is_link(current));
    // the first writer: a folder with the selection in its place, no folder of the migration left
    JAGE_CHECK(b::use_hub(home, "1.2.0", x, error) && !p::is_link(current) && p::is_directory(current) && current_of(home) == "1.2.0" && !leftover_next(home));
    JAGE_CHECK(b::find_hub(found) && found.program == p::join(p::join(home, "hub/1.2.0"), b::hub_program_name()));
    // a link by its absolute path, removed by remove, which migrates first and then takes the selection of the version it removes
    JAGE_CHECK(p::remove_directory(current) && p::create_directory_link(p::join(home, "hub/1.2.0"), current) && current_of(home) == "1.2.0");
    bool was_current = false;
    JAGE_CHECK(b::remove_hub(home, "1.0.0", was_current, error) && !was_current && !p::is_link(current) && current_of(home) == "1.2.0");
    // a link to no installed Hub: refused by the readers, replaced by use
    JAGE_CHECK(p::remove_directory(current) && p::create_directories(p::join(home, "hub-gone/9.0.0")) && p::create_directory_link(p::join(home, "hub-gone/9.0.0"), current));
    JAGE_CHECK(current_of(home).starts_with("refused: the link " + current + " of an earlier JAGE Hub") && !b::find_hub(found));
    JAGE_CHECK(b::use_hub(home, "1.2.0", x, error) && !p::is_link(current) && current_of(home) == "1.2.0");
    // a process that died between removing the link and the rename: readers take its folder, the next writer renames it
    JAGE_CHECK(p::remove_directory(current) && p::create_directories(p::join(home, "hub/.current.next-99999")) && p::write_text(p::join(home, "hub/.current.next-99999/selected"), "1.2.0\n"));
    JAGE_CHECK(current_of(home) == "1.2.0" && b::find_hub(found));
    // Bug: a writer that could not rename that folder deleted it, the home's only selection; here its parent refuses the rename, on Windows a file held
    // open, and the writer selects nothing itself
    const std::string next = p::join(home, "hub/.current.next-99999");
    JAGE_CHECK(p::write_text(p::join(next, "zheld"), "x") && p::create_directories(p::join(home, "hub/0.1.0")));
    {
#if defined(_WIN32)
        const std::ifstream held(p::join(next, "zheld"));
#else
        JAGE_CHECK(::chmod(p::join(home, "hub").c_str(), 0555) == 0);
#endif
        (void)b::remove_hub(home, "0.1.0", was_current, error);
    }
#if !defined(_WIN32)
    JAGE_CHECK(::chmod(p::join(home, "hub").c_str(), 0755) == 0);
#endif
    JAGE_CHECK(current_of(home) == "1.2.0");
    JAGE_CHECK(b::use_hub(home, "1.2.0", x, error) && p::is_directory(current) && !leftover_next(home) && current_of(home) == "1.2.0");
    // A second look at the folder that broke off took the only selection for a leftover, and it was removed
    static int looks = 0, broken = 0;
    for (broken = 1; broken <= 6; ++broken) {
        JAGE_CHECK((!p::exists(current) || p::remove_directory(current)) && p::create_directories(next) && p::write_text(p::join(next, "selected"), "1.2.0\n") && p::create_directories(p::join(home, "hub/0.1.0")));
        looks = 0;
        p::detail::set_listing_fault([](std::string_view at) { return at.ends_with("/hub") && ++looks == broken; });
        (void)b::remove_hub(home, "0.1.0", was_current, error);
        p::detail::set_listing_fault(nullptr);
        JAGE_CHECK(current_of(home) == "1.2.0");
        if (p::exists(next)) JAGE_CHECK(p::remove_directory(next));
    }
    JAGE_CHECK(named ? p::set_env("JAGE_HUB", had_hub) : p::unset_env("JAGE_HUB"));
}

// <home>/hub/current/<name> as the Hub launcher starts <home>/hub/<version>/<name> of the selection with its arguments, and refuses a bad selection
JAGE_TEST(hub_package, the_hub_launcher_starts_the_selected_version_and_refuses_a_bad_selection) {
    const jage::test::TempDir dir("hub-launcher");
    const std::string hubs = dir.child("J\xC3\xBCrgen/home/hub"), name = std::string(b::kHubWindowProgram), launcher = p::join(hubs, "current/" + name);
    std::vector<std::uint8_t> bytes;
    const auto put = [&](const char* from, const std::string& to) { return p::read_file(from, bytes) && p::create_directories(p::parent_path(to)) && p::write_file(to, bytes) && p::set_executable(to); };
    JAGE_CHECK(put(JAGE_HUB_LAUNCHER, launcher) && put(JAGE_STANDIN_HUB, p::join(hubs, "1.2.0/" + name)) && p::write_text(p::join(hubs, "current/selected"), "1.2.0\n"));
    const std::string_view args[] = {"args", "7", "two words", "a\"quote"};
    p::ProcessResult r;
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, launcher, args, r));
    std::printf("    exit %d: %s    stderr: %s", r.exit_code, r.stdout_text.c_str(), r.stderr_text.c_str());
#if defined(_WIN32)
    // a window program: it starts the version and ends at once, so uninstall can delete it
    JAGE_CHECK(r.exit_code == 0);
#else
    JAGE_CHECK(r.exit_code == 7);
#endif
    JAGE_CHECK(has(r.stdout_text, "[args][7][two words][a\"quote]"));
    const auto refused = [&](std::string_view why) {
        const std::string_view none[] = {"args", "0"};
        p::ProcessResult x;
        JAGE_CHECK(p::run_process(p::ProgramClass::Engine, launcher, none, x));
        std::printf("    exit %d: %s", x.exit_code, x.stderr_text.c_str());
        JAGE_CHECK(x.exit_code == 2 && x.stdout_text.empty() && has(x.stderr_text, "JAGE Hub: ") && has(x.stderr_text, why) && has(x.stderr_text, "jage-hub-package use <version>"));
    };
    JAGE_CHECK(p::write_text(p::join(hubs, "current/selected"), "../../x\n"));
    refused("holds no line <version>");
    JAGE_CHECK(p::write_text(p::join(hubs, "current/selected"), "9.9.9\n"));
    refused("no JAGE Hub folder of the home");
    JAGE_CHECK(p::create_directory_link(p::join(hubs, "1.2.0"), p::join(hubs, "2.0.0")) && p::write_text(p::join(hubs, "current/selected"), "2.0.0\n"));
    refused("reached without a link");
    JAGE_CHECK(p::remove_file(p::join(hubs, "current/selected")));
    refused("no JAGE Hub is current in");
}

// place_hub_launcher puts the selected version's launcher at the path the Windows entries name, with the lock or under the caller's; elsewhere it places nothing
JAGE_TEST(hub_package, the_hub_launcher_is_placed_on_windows_from_the_selected_version_and_nowhere_else) {
    const jage::test::TempDir dir("hub-place");
    const EnvGuard cache_root("JAGE_USER_CACHE_DIR", dir.child("cache"));
    const std::string home = dir.child("home"), at = b::hub_launcher_path(home);
    JAGE_CHECK(at == p::join(home, "hub/current/JAGE Hub.exe"));
    two_hubs(home);
    std::string error;
    b::InstalledHub x;
#if defined(_WIN32)
    JAGE_CHECK(!b::place_hub_launcher(home, error) && has(error, "no JAGE Hub is current in"));
    // use_hub takes a launcher beside the running program too: this one lies in a folder without any, so the refusal is reached
    JAGE_CHECK(!p::exists(p::join(p::executable_directory(), "jage-hub-launcher.exe")));
    JAGE_CHECK(b::use_hub(home, "1.0.0", x, error) && !p::exists(at));
    JAGE_CHECK(!b::place_hub_launcher(home, error) && has(error, "the system entries would find no JAGE Hub"));
    std::vector<std::uint8_t> bytes, placed;
    JAGE_CHECK(p::read_file(JAGE_HUB_LAUNCHER, bytes) && p::write_file(p::join(home, "hub/1.0.0/bin/jage-hub-launcher.exe"), bytes));
    JAGE_CHECK(b::place_hub_launcher(home, error) && p::read_file(at, placed) && placed == bytes);
    JAGE_CHECK(p::remove_file(at));
    p::FileLock lock;
    JAGE_CHECK(lock.acquire(p::join(home, "locks/hub.lock")) && !b::place_hub_launcher(home, error) && b::place_hub_launcher_locked(home, error) && p::exists(at));
#else
    JAGE_CHECK(b::use_hub(home, "1.0.0", x, error) && b::place_hub_launcher(home, error) && b::place_hub_launcher_locked(home, error) && !p::exists(at));
#endif
}
