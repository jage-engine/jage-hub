// hub.first_install: the first install of a Hub outside the home, the hand-over, the system entries and the uninstall (docs/development.md "Tests").
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <algorithm>
#include <functional>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "commands/run.hpp"
#include "first_install.hpp"
#include "hub_fixture.hpp"
#include "identity.hpp"
#include "projects.hpp"
#include "self_update.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/test.hpp"
#include "jage/test/timing.hpp"
#include "standin.hpp"

namespace p = jage::platform;
namespace b = jage::build;
namespace h = jage::hub;
namespace j = jage::core::json;
namespace cs = jage::build::codesign;

namespace {

const std::string kSystem(jage::core::build_platform());

struct Launched {
    std::string program;
    std::vector<std::string> args;
};

h::Launch recorder(std::vector<Launched>& calls) {
    return [&calls](std::string_view program, std::span<const std::string_view> args) {
        calls.push_back(Launched{std::string(program), std::vector<std::string>(args.begin(), args.end())});
        return std::uint32_t{4242};
    };
}

h::FreeBytes free_of(std::uint64_t n) {
    return [n](std::string_view, std::uint64_t& out) { out = n; return true; };
}

// A home, a state folder and the test key `1` trusted, as a build tree's Hub trusts test keys.
struct Home {
    jage::test::TempDir tmp;
    std::string home, state;
    b::SigningKey key = hubtest::test_key('1');
    hubtest::Env env;
    explicit Home(const char* name) : tmp(name) {
        home = tmp.child("home");
        state = tmp.child("state");
        (void)p::create_directories(home);
        (void)p::create_directories(state);
        env.set("JAGE_HUB_TEST_KEYS", key.public_hex());
        env.set("JAGE_EXPORT_HOME", home);
        env.set("JAGE_HUB_STATE", state);
        env.set("JAGE_HUB_TEST_INTEGRATION", tmp.child("integration"));
    }
    // an archive as a download carries it: no signature, `program`'s bytes as its bin/jage-hub
    std::string bare(const std::string& version, const std::string& commit, const std::string& program = {}) {
        hubtest::Release r = hubtest::release_of(version, commit, kSystem);
#if defined(_WIN32)
        r.layout = hubtest::Layout::Windows;
#endif
        r.program = program;
        r.without_signature = true;
        const std::string file = tmp.child(version + "-bare.jageexport");
        return hubtest::write_release(file, r, key) ? file : std::string();
    }
    std::string archive(const std::string& version, const std::string& commit, bool tamper = false, bool export_kind = false) {
        hubtest::Release r = hubtest::release_of(version, commit, kSystem);
#if defined(_WIN32)
        // the Windows install folder: the system entries point at its JAGE Hub.exe
        r.layout = hubtest::Layout::Windows;
#endif
        r.tamper = tamper;
        r.export_kind = export_kind;
        const std::string file = tmp.child(version + (tamper ? "-tampered" : export_kind ? "-export" : "") + ".jageexport");
        return hubtest::write_release(file, r, key) ? file : std::string();
    }
    std::string current() const {
        std::string version, error;
        return b::current_hub(home, version, error) ? version : std::string();
    }
};

p::ProcessResult hub(std::vector<std::string_view> args, const Home& h) {
    p::ProcessResult r;
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", h.state}, {"JAGE_EXPORT_HOME", h.home}, {"JAGE_BATCH", "1"}};
    if (!p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, args, r, {}, env)) std::printf("    cannot start %s\n", HUB_PROGRAM);
    return r;
}

bool parsed(const p::ProcessResult& r, j::Value& v) {
    j::ParseError e;
    if (j::parse(r.stdout_text, v, e)) return true;
    std::printf("    no JSON (exit %d): %s\n", r.exit_code, r.stdout_text.c_str());
    return false;
}

#if defined(__APPLE__)
// A bundle of `version` signed ad hoc with the system's codesign, as a dry run signs JAGE Hub.app.
std::string adhoc_bundle(const jage::test::TempDir& tmp, std::string_view name, std::string_view version) {
    const std::string bundle = p::join(tmp.child(std::string(name)), "JAGE Hub.app"), macos = p::join(bundle, "Contents/MacOS");
    std::vector<std::uint8_t> program;
    if (!p::create_directories(macos) || !p::read_file(NEW_HUB_STANDIN, program) || !p::write_file(p::join(macos, "JAGE Hub"), program) || !p::set_executable(p::join(macos, "JAGE Hub")))
        return {};
    if (!p::write_text(p::join(bundle, "Contents/Info.plist"), "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>JAGE Hub</string>"
                                                              "<key>CFBundleIdentifier</key><string>de.silentfuture.hub.test</string><key>JageHubVersion</key><string>" +
                                                                  std::string(version) + "</string></dict></plist>\n"))
        return {};
    p::ProcessResult r;
    const std::string_view sign[] = {"-s", "-", "--force", "--deep", bundle};
    return p::run_process(p::ProgramClass::Toolchain, "/usr/bin/codesign", sign, r) && r.exit_code == 0 ? bundle : std::string();
}
#endif

}  // namespace

JAGE_TEST(first_install, the_start_way_follows_the_key_the_place_and_the_homes_current) {
    using W = h::StartWay;
    const auto way = [](bool keys, bool build, bool below, bool current, bool newer) { return h::start_way(h::StartFacts{keys, build, below, current, newer}); };
    // a Hub without a compiled Hub key runs where it lies, as it offers no self-update
    JAGE_CHECK(way(false, false, false, false, false) == W::Run && way(false, false, false, true, false) == W::Run);
    JAGE_CHECK(way(true, true, false, false, false) == W::Run && way(true, false, true, false, false) == W::Run);
    JAGE_CHECK(way(true, false, false, false, false) == W::Install);
    JAGE_CHECK(way(true, false, false, true, false) == W::HandOver && way(true, false, false, true, true) == W::Install);
    // this build tree's program: no key, so it runs here; the test seam takes a packaged Hub's way
    Home home("hub-first-install-way");
    JAGE_CHECK(h::start_way(h::start_facts(home.home)) == W::Run);
    home.env.set("JAGE_HUB_TEST_FIRST_INSTALL", "1");
    h::StartFacts f = h::start_facts(home.home);
    JAGE_CHECK(f.keys_compiled && !f.build_folder && !f.below_home && !f.current && h::start_way(f) == W::Install);
    // a current Hub of a lower version: this copy is newer and offers its install; of a higher one: it hands over
    const std::string hubs = p::join(home.home, "hub");
    JAGE_CHECK(p::create_directories(p::join(hubs, "0.0.1")) && p::create_directories(p::join(hubs, "99.0.0")));
    // the link an earlier Hub made
    JAGE_CHECK(p::retarget_directory_link("0.0.1", p::join(hubs, "current")));
    f = h::start_facts(home.home);
    JAGE_CHECK(f.current && f.newer && h::start_way(f) == W::Install);
    // the selection in its place
    JAGE_CHECK(p::remove_link(p::join(hubs, "current")) && p::create_directories(p::join(hubs, "current")) && p::write_text(p::join(hubs, "current/selected"), "99.0.0\n"));
    f = h::start_facts(home.home);
    JAGE_CHECK(f.current && !f.newer && h::start_way(f) == W::HandOver);
    // trial setups are numbered: the next one is newer than the one before, and every real version is newer than any trial
    bool valid = false;
    JAGE_CHECK(b::compare_engine_versions("0.0.0-trial.10+aaaaaaaaaaaa", "0.0.0-trial.2+bbbbbbbbbbbb", valid) > 0 && valid);
    JAGE_CHECK(b::compare_engine_versions("0.1.0-dev+aaaaaaaaaaaa", "0.0.0-trial.10+bbbbbbbbbbbb", valid) > 0 && valid);
    // a selection that is refused, and one whose version is gone, name no current Hub
    for (const std::string_view text : {"../99.0.0\n", "98.0.0\n"}) {
        JAGE_CHECK(p::write_text(p::join(hubs, "current/selected"), text));
        f = h::start_facts(home.home);
        JAGE_CHECK(!f.current && h::start_way(f) == W::Install);
    }
}

JAGE_TEST(first_install, a_copy_outside_the_home_hands_over_to_the_current_hub_through_the_systems_open_call) {
    Home home("hub-first-install-hand-over");
    std::vector<Launched> calls;
    std::string error;
    const std::string args[] = {"--page", "engines"};
    JAGE_CHECK(!h::start_installed_hub(home.home, args, recorder(calls), error) && error.starts_with("no JAGE Hub is current") && calls.empty());
    JAGE_CHECK(home.archive("1.0.0", "aaaaaaaaaaaa").size() > 0);
    h::Installed x;
    JAGE_CHECK(h::install_archive(home.home, home.archive("1.0.0", "aaaaaaaaaaaa"), free_of(std::uint64_t{1} << 40), x, error));
    const std::string folder = p::join(p::join(home.home, "hub"), home.current());
    JAGE_CHECK(h::start_installed_hub(home.home, args, recorder(calls), error) && calls.size() == 1);
    if (calls.empty()) return;
#if defined(_WIN32)
    JAGE_CHECK(calls.back().program == p::join(folder, "JAGE Hub.exe") && calls.back().args == (std::vector<std::string>{"open", "--page", "engines"}));
#else
    JAGE_CHECK(calls.back().program == p::join(folder, b::hub_program_name()) && calls.back().args == (std::vector<std::string>{"open", "--page", "engines"}));
#endif
#if defined(__APPLE__)
    // a macOS version with its bundle starts through open -n, so the system starts the home's bundle and this copy ends
    JAGE_CHECK(p::create_directories(p::join(folder, "JAGE Hub.app/Contents/MacOS")));
    JAGE_CHECK(h::start_installed_hub(home.home, args, recorder(calls), error) && calls.size() == 2 && calls.back().program == "/usr/bin/open");
    JAGE_CHECK(calls.back().args == (std::vector<std::string>{"-n", p::join(folder, "JAGE Hub.app"), "--args", "open", "--page", "engines"}));
#endif
}

JAGE_TEST(first_install, an_archive_installs_and_a_damaged_archive_another_kind_and_too_little_space_are_refused) {
    Home home("hub-first-install-archive");
    const std::string good = home.archive("1.0.0", "aaaaaaaaaaaa"), damaged = home.archive("1.0.1", "bbbbbbbbbbbb", true), other = home.archive("1.0.2", "cccccccccccc", false, true);
    h::Installed x;
    std::string error;
    // the space is judged before a byte is written: the home's path and both numbers named
    JAGE_CHECK(!h::install_archive(home.home, good, free_of(10), x, error) && error.find("the home " + home.home + " needs") != std::string::npos && error.find("its volume has 0.0 MB (10 bytes)") != std::string::npos);
    JAGE_CHECK(!p::exists(p::join(p::join(home.home, "hub"), "1.0.0")));
    JAGE_CHECK(!h::install_archive(home.home, damaged, free_of(std::uint64_t{1} << 40), x, error) && error.find("does not match its signed manifest") != std::string::npos);
    JAGE_CHECK(!h::install_archive(home.home, other, free_of(std::uint64_t{1} << 40), x, error) && error.find("kind") != std::string::npos);
    JAGE_CHECK(home.current().empty());
    std::uint64_t bytes = 0;
    JAGE_CHECK(h::install_bytes(h::InstallSource{h::InstallKind::Archive, good}, bytes, error) && bytes > 0);
    // the console command: the archive installed, made current, the entries of this system named
    const p::ProcessResult r = hub({"hub", "install", "--from", good, "--json"}, home);
    j::Value v;
    JAGE_CHECK(r.exit_code == 0 && parsed(r, v) && v.find("version")->as_string() == "1.0.0" && v.find("proof")->as_string() == "manifest" && v.find("current")->as_bool());
    JAGE_CHECK(home.current() == "1.0.0");
    // a program in no bundle and without a setup resource carries nothing to install
    const p::ProcessResult none = hub({"hub", "install"}, home);
    JAGE_CHECK(none.exit_code == 1 && none.stdout_text.find("carries no JAGE Hub to install") != std::string::npos);
}

JAGE_TEST(first_install, an_archive_without_a_signature_installs_only_as_the_one_its_download_carries) {
    Home home("hub-first-install-carried");
    const h::FreeBytes room = free_of(std::uint64_t{1} << 40);
    const std::string bare = home.bare("1.0.0", "aaaaaaaaaaaa"), folder = p::join(home.home, "hub/1.0.0"), feed = home.tmp.child("feed");
    std::vector<std::uint8_t> bytes;
    JAGE_CHECK(p::read_file(bare, bytes) && !bytes.empty());
    h::Installed x;
    std::string error;
    const auto unsigned_one = [&] { return error.find("carries no JAGE Hub signature") != std::string::npos && home.current().empty() && !p::exists(folder); };
    // a file and a feed bring it: refused, by the console command too, and a caller that names its hash beside a feed is refused as well
    JAGE_CHECK(!h::install_archive(home.home, bare, room, x, error) && unsigned_one());
    const p::ProcessResult from_file = hub({"hub", "install", "--from", bare, "--json"}, home);
    JAGE_CHECK(from_file.exit_code == 1 && from_file.stdout_text.find("carries no JAGE Hub signature") != std::string::npos && !p::exists(folder));
    hubtest::Release offered = hubtest::release_of("1.0.0", "aaaaaaaaaaaa", kSystem);
    offered.without_signature = true;
    b::HubListingEntry e;
    JAGE_CHECK(hubtest::add_release(feed, offered, home.key, 1, false, e) && hubtest::write_listing(feed, {e}, 1, hubtest::unix_now() + 3600, {home.key}));
    b::HubInstallOptions o;
    o.from = feed;
    o.use = true;
    o.home = home.home;
    b::InstalledHub installed;
    JAGE_CHECK(!b::install_hub(o, installed, error) && unsigned_one());
    o.carried_sha256 = e.sha256;
    JAGE_CHECK(!b::install_hub(o, installed, error) && error.find("comes from a feed") != std::string::npos && !p::exists(folder));
    // one byte changed: not the archive the hash names, and against its own hash not what its manifest names
    std::vector<std::uint8_t> changed = bytes;
    const std::string readme = "JAGE Hub 1.0.0\n";
    const auto at = std::search(changed.begin(), changed.end(), readme.begin(), readme.end());
    JAGE_CHECK(at != changed.end());
    if (at == changed.end()) return;
    *at ^= 1;
    const std::string other = home.tmp.child("changed.jageexport");
    o.from = other;
    JAGE_CHECK(p::write_file(other, changed) && !b::install_hub(o, installed, error) && error.find("is not the archive the download names") != std::string::npos);
    JAGE_CHECK(!h::install_carried(home.home, changed, room, x, error) && !p::exists(folder) && home.current().empty());
    // a signature is judged wherever the archive comes from
    hubtest::Release foreign = hubtest::release_of("1.0.0", "aaaaaaaaaaaa", kSystem);
    foreign.keys = {home.key.public_hex()};
    std::vector<std::uint8_t> signed_by_another;
    JAGE_CHECK(hubtest::write_release(other, foreign, hubtest::test_key('3')) && p::read_file(other, signed_by_another));
    JAGE_CHECK(!h::install_carried(home.home, signed_by_another, room, x, error) && error.find("does not trust") != std::string::npos && !p::exists(folder));
    // the bytes the running download carries: installed, current, its manifest's hash recorded
    const bool taken = h::install_carried(home.home, bytes, room, x, error);
    if (!taken) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(taken && x.proof == b::kProofSetup && home.current() == "1.0.0");
    j::Value state;
    std::string manifest;
    JAGE_CHECK(h::read_update_state(home.home, state, error) && p::read_text(p::join(folder, std::string(b::kArchiveNames.manifest)), manifest));
    const j::Value* rows = state.find("installed");
    JAGE_CHECK(rows != nullptr && rows->as_array().size() == 1 && rows->as_array()[0].find("proof")->as_string() == "setup" &&
               rows->as_array()[0].find("manifest_sha256")->as_string() == jage::core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(manifest.data()), manifest.size())).hex());
    const p::ProcessResult verified = hub({"hub", "verify", "--json"}, home);
    if (verified.exit_code != 0) std::printf("    %s\n", verified.stdout_text.c_str());
    JAGE_CHECK(verified.exit_code == 0 && verified.stdout_text.find("compared with the manifest recorded then") != std::string::npos);
}

JAGE_TEST(first_install, an_installed_hub_whose_files_changed_does_not_start) {
    for (const bool carried : {true, false}) {
        Home home("hub-first-install-changed");
        const h::FreeBytes room = free_of(std::uint64_t{1} << 40);
        const std::string folder = p::join(home.home, "hub/1.0.0"), readme = p::join(folder, "share/jage-hub/readme.txt"), manifest_file = p::join(folder, std::string(b::kArchiveNames.manifest));
        std::vector<std::uint8_t> bytes;
        std::vector<Launched> calls;
        std::string error, was;
        h::Installed x;
        if (carried) JAGE_CHECK(p::read_file(home.bare("1.0.0", "aaaaaaaaaaaa"), bytes) && h::install_carried(home.home, bytes, room, x, error));
        else JAGE_CHECK(h::install_archive(home.home, home.archive("1.0.0", "aaaaaaaaaaaa"), room, x, error));
        JAGE_CHECK(h::start_installed_hub(home.home, {}, recorder(calls), error) && calls.size() == 1);
        JAGE_CHECK(p::read_text(readme, was) && p::write_text(readme, "another text\n"));
        JAGE_CHECK(!h::start_installed_hub(home.home, {}, recorder(calls), error) && calls.size() == 1 && error.find("is not as it was installed") != std::string::npos && error.find("readme.txt") != std::string::npos);
        JAGE_CHECK(p::write_text(readme, was) && h::start_installed_hub(home.home, {}, recorder(calls), error) && calls.size() == 2);
        // a manifest that names the changed file is not the one that was installed
        std::string manifest;
        JAGE_CHECK(p::read_text(manifest_file, manifest) && p::write_text(manifest_file, manifest + "\n"));
        JAGE_CHECK(!h::start_installed_hub(home.home, {}, recorder(calls), error) && calls.size() == 2 && error.find(carried ? "it was changed" : "changed after signing") != std::string::npos);
    }
}

#if !defined(_WIN32)
JAGE_TEST(first_install, the_linux_install_file_installs_the_archive_it_carries_through_the_program_it_carries) {
    Home home("hub-first-install-script");
    const auto script = [&](const std::string& name, const std::string& archive) {
        std::vector<std::uint8_t> bytes, whole;
        JAGE_CHECK(p::read_file(archive, bytes));
        const std::string text = "#!/bin/sh\nset -eu\n# Installs JAGE Hub 1.0.0 for this user.\nname='hub.jageexport'\nsha='" + jage::core::sha256(std::span<const std::uint8_t>(bytes)).hex() + "'\nsize='" +
                                 std::to_string(bytes.size()) + "'\nexit 0\n";
        whole.assign(text.begin(), text.end());
        whole.insert(whole.end(), bytes.begin(), bytes.end());
        const std::string file = home.tmp.child(name);
        JAGE_CHECK(p::write_file(file, whole));
        return file;
    };
    const auto refused = [&](const p::ProcessResult& r, std::string_view expect) {
        const bool hit = r.exit_code == 1 && r.stdout_text.find(expect) != std::string::npos;
        if (!hit) std::printf("    expected exit 1 naming '%.*s', got exit %d: %s\n", static_cast<int>(expect.size()), expect.data(), r.exit_code, r.stdout_text.c_str());
        return hit;
    };
    const std::string own = script("own.sh", home.bare("1.0.0", "aaaaaaaaaaaa", HUB_PROGRAM)), other = script("other.sh", home.bare("1.0.1", "bbbbbbbbbbbb")), signed_one = script("signed.sh", home.archive("0.9.0", "cccccccccccc"));
    // the archive of another program, and a byte that differs from what the script names
    JAGE_CHECK(refused(hub({"hub", "install", "--from", other, "--json"}, home), "carries no JAGE Hub signature") && home.current().empty());
    std::vector<std::uint8_t> whole;
    JAGE_CHECK(p::read_file(own, whole) && !whole.empty());
    whole.back() ^= 1;
    JAGE_CHECK(p::write_file(home.tmp.child("damaged.sh"), whole) && refused(hub({"hub", "install", "--from", home.tmp.child("damaged.sh"), "--json"}, home), "is damaged or not whole") && home.current().empty());
    // any program takes an archive with the Hub key's signature
    j::Value v;
    const p::ProcessResult with_key = hub({"hub", "install", "--from", signed_one, "--json"}, home);
    JAGE_CHECK(with_key.exit_code == 0 && parsed(with_key, v) && v.find("proof")->as_string() == "manifest" && home.current() == "0.9.0");
    const p::ProcessResult taken = hub({"hub", "install", "--from", own, "--json"}, home);
    if (taken.exit_code != 0) std::printf("    %s\n", taken.stdout_text.c_str());
    JAGE_CHECK(taken.exit_code == 0 && parsed(taken, v) && v.find("proof")->as_string() == "setup" && home.current() == "1.0.0");
    // the installed Hub is the same program and takes no archive this way; it starts as long as its files are the ones it was installed with
    const std::string installed = p::join(home.home, "hub/1.0.0/" + b::hub_program_name()), readme = p::join(home.home, "hub/1.0.0/share/jage-hub/readme.txt");
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", home.state}, {"JAGE_EXPORT_HOME", home.home}, {"JAGE_BATCH", "1"}};
    const auto run = [&](std::vector<std::string_view> args) {
        p::ProcessResult r;
        JAGE_CHECK(p::run_process(p::ProgramClass::Engine, installed, args, r, {}, env));
        return r;
    };
    JAGE_CHECK(refused(run({"hub", "install", "--from", own, "--json"}), "carries no JAGE Hub signature"));
    const std::vector<std::string_view> open{"open", "--headless", "--frames", "1", "--json"};
    const auto changed_sentence = [&] {
        const p::ProcessResult r = run(open);
        return r.exit_code == 1 && (r.stdout_text + r.stderr_text).find("is not as it was installed") != std::string::npos;
    };
    JAGE_CHECK(!changed_sentence());
    JAGE_CHECK(p::write_text(readme, "another text\n") && changed_sentence());
}
#endif

JAGE_TEST(first_install, the_setup_program_carries_the_archive_as_its_resource) {
    Home home("hub-first-install-setup");
    const std::string archive = home.archive("1.0.0", "aaaaaaaaaaaa"), setup = home.tmp.child("JAGE-Hub-Setup.exe");
    std::string error;
#if defined(_WIN32)
    JAGE_CHECK(h::make_setup_program(HUB_WINDOW_PROGRAM, archive, setup, error));
    if (!error.empty()) std::printf("    %s\n", error.c_str());
    // the resource read back as the setup program reads its own, then installed from those bytes
    std::vector<std::uint8_t> want, got;
    JAGE_CHECK(p::read_file(archive, want));
    std::wstring wide(static_cast<std::size_t>(::MultiByteToWideChar(CP_UTF8, 0, setup.data(), static_cast<int>(setup.size()), nullptr, 0)), L'\0');
    (void)::MultiByteToWideChar(CP_UTF8, 0, setup.data(), static_cast<int>(setup.size()), wide.data(), static_cast<int>(wide.size()));
    HMODULE m = ::LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    JAGE_CHECK(m != nullptr);
    if (m != nullptr) {
        HRSRC found = ::FindResourceW(m, L"JAGE_HUB_ARCHIVE", MAKEINTRESOURCEW(10));
        HGLOBAL loaded = found != nullptr ? ::LoadResource(m, found) : nullptr;
        const auto* data = loaded != nullptr ? static_cast<const std::uint8_t*>(::LockResource(loaded)) : nullptr;
        if (data != nullptr) got.assign(data, data + ::SizeofResource(m, found));
        ::FreeLibrary(m);
    }
    JAGE_CHECK(!got.empty() && got == want);
    const std::string written = home.tmp.child("from-resource.jageexport");
    h::Installed x;
    JAGE_CHECK(p::write_file(written, got) && h::install_archive(home.home, written, free_of(std::uint64_t{1} << 40), x, error) && home.current() == "1.0.0");
    // the setup program itself, alone in an empty folder of the build tree: its data comes from its archive, and it draws the install page
    hubtest::Release full = hubtest::release_of("1.0.2", "cccccccccccc", kSystem);
    full.layout = hubtest::Layout::Windows;
    std::vector<std::string> data_files;
    const std::function<void(const std::string&)> collect = [&](const std::string& rel) {
        std::vector<p::FileInfo> entries;
        if (!p::list_directory(rel.empty() ? std::string(HUB_DATA_DIR) : p::join(HUB_DATA_DIR, rel), entries)) return;
        for (const p::FileInfo& e : entries) {
            const std::string child = rel.empty() ? e.name : rel + "/" + e.name;
            if (e.directory) collect(child);
            else data_files.push_back(child);
        }
    };
    collect({});
    for (const std::string& f : data_files) {
        std::vector<std::uint8_t> bytes;
        JAGE_CHECK(p::read_file(p::join(HUB_DATA_DIR, f), bytes));
        full.extra.push_back(hubtest::ExtraFile{"share/jage-hub/" + f, std::string(bytes.begin(), bytes.end()), false});
    }
    const std::string full_archive = home.tmp.child("full.jageexport");
    const std::string alone = p::join(p::join(std::string(p::parent_path(HUB_PROGRAM)), ".."), "setup-alone-" + std::to_string(p::current_process_id()));
    // one folder deeper, so no share/jage-hub of the build tree lies where the window looks for its data
    const std::string program = p::join(alone, "downloads/JAGE-Hub-Setup-1.0.2.exe"), shot = p::join(alone, "page.png");
    // as a release makes it: the archive carries no signature, and the setup program that carries it needs none
    full.without_signature = true;
    JAGE_CHECK(hubtest::write_release(full_archive, full, home.key) && p::create_directories(p::join(alone, "downloads")) && h::make_setup_program(HUB_WINDOW_PROGRAM, full_archive, program, error));
    home.env.set("JAGE_HUB_TEST_FIRST_INSTALL", "1");
    p::ProcessResult run;
    const std::string_view args[] = {"open", "--headless", "--frames", "2", "--screenshot", shot, "--json"};
    // a home with no current Hub: the one installed above is newer than this program and would make it hand over
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", p::join(alone, "state")}, {"JAGE_EXPORT_HOME", p::join(alone, "home")}};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, program, args, run, alone, env));
    if (run.exit_code != 0 || run.stdout_text.find("\"page\": \"install\"") == std::string::npos) std::printf("    exit %d: %s %s\n", run.exit_code, run.stdout_text.c_str(), run.stderr_text.c_str());
    JAGE_CHECK(run.exit_code == 0 && run.stdout_text.find("\"page\": \"install\"") != std::string::npos && p::exists(shot));
    // a script installs from the setup program itself; every other command stays the console program's
    p::ProcessResult scripted;
    const std::string_view install[] = {"hub", "install", "--json"}, list[] = {"hub", "versions"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, program, install, scripted, alone, env) && scripted.exit_code == 0);
    j::Value v;
    JAGE_CHECK(parsed(scripted, v) && v.find("proof")->as_string() == "setup" && v.find("version")->as_string().starts_with("1.0.2") && v.find("current")->as_bool() && p::exists(p::join(v.find("folder")->as_string(), "bin/jage-hub.exe")));
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, program, list, scripted, alone, env) && scripted.exit_code == 2);
    // a newer current Hub stays: the setup program refuses unless --older asks for it
    const std::string selected = p::join(alone, "home/hub/current/selected"), above = p::join(alone, "home/hub/9.0.0+dddddddddddd");
    std::string was;
    JAGE_CHECK(p::read_text(selected, was) && p::rename(p::join(alone, "home/hub/" + was.substr(0, was.find_first_of("\r\n"))), above) && p::write_text(selected, "9.0.0+dddddddddddd\n"));
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, program, install, scripted, alone, env) && scripted.exit_code == 1 && scripted.stdout_text.find("JAGE Hub 9.0.0+dddddddddddd is installed and newer than this ") != std::string::npos);
    const std::string_view older[] = {"hub", "install", "--older", "--json"};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, program, older, scripted, alone, env) && scripted.exit_code == 0);
    JAGE_CHECK(p::remove_directory(alone));
#else
    JAGE_CHECK(!h::make_setup_program(HUB_PROGRAM, archive, setup, error) && error.find("made on Windows") != std::string::npos && !p::exists(setup));
#endif
    // what is no JAGE Hub archive is refused on every system
    JAGE_CHECK(p::write_text(home.tmp.child("not.jageexport"), "not an archive"));
    JAGE_CHECK(!h::make_setup_program(HUB_PROGRAM, home.tmp.child("not.jageexport"), setup + ".2", error) && !p::exists(setup + ".2"));
}

JAGE_TEST(first_install, an_archive_file_below_the_hub_in_use_is_refused_unless_older_asks_for_it) {
    Home home("hub-first-install-older");
    const std::string low = home.archive("1.0.0", "aaaaaaaaaaaa"), high = home.archive("2.0.0", "bbbbbbbbbbbb");
    j::Value v;
    JAGE_CHECK(hub({"hub", "install", "--from", low, "--json"}, home).exit_code == 0 && home.current() == "1.0.0");
    JAGE_CHECK(hub({"hub", "install", "--from", high, "--json"}, home).exit_code == 0 && home.current() == "2.0.0");
    const p::ProcessResult refused = hub({"hub", "install", "--from", low, "--json"}, home);
    if (refused.exit_code != 1) std::printf("    exit %d: %s\n", refused.exit_code, refused.stdout_text.c_str());
    JAGE_CHECK(refused.exit_code == 1 && refused.stdout_text.find("JAGE Hub 2.0.0 is installed and newer than the 1.0.0 of ") != std::string::npos && refused.stdout_text.find("--older") != std::string::npos);
    JAGE_CHECK(home.current() == "2.0.0");
    // the same version again is no older one
    JAGE_CHECK(hub({"hub", "install", "--from", high, "--json"}, home).exit_code == 0 && home.current() == "2.0.0");
    const p::ProcessResult older = hub({"hub", "install", "--from", low, "--older", "--json"}, home);
    JAGE_CHECK(older.exit_code == 0 && parsed(older, v) && v.find("version")->as_string() == "1.0.0" && home.current() == "1.0.0");
}

#if defined(__APPLE__)
JAGE_TEST(first_install, macos_the_bundle_installs_itself_with_its_signature_as_proof_and_a_changed_or_foreign_bundle_is_refused) {
    Home home("hub-first-install-bundle");
    home.env.set("JAGE_HUB_TEST_TEAM", std::string(b::kHubTestAdHocTeam));
    const std::string version = "2.0.0+bbbbbbbbbbbb";
    const std::string bundle = adhoc_bundle(home.tmp, "image", version);
    JAGE_CHECK(!bundle.empty());
    h::BundleInstall in{home.home, bundle, version, "bbbbbbbbbbbb", std::string(b::kHubTestAdHocTeam), true, h::system_bundle_code(), free_of(std::uint64_t{1} << 40)};
    h::Installed x;
    std::string error;
    // without a vendor team nothing proves the bundle, so nothing is installed
    h::BundleInstall nobody = in;
    nobody.team.clear();
    JAGE_CHECK(!h::install_bundle(nobody, x, error) && error.find("names no vendor team") != std::string::npos);
    // too little space: refused with the path and the bytes before a byte is copied
    h::BundleInstall small = in;
    small.free_bytes = free_of(100);
    JAGE_CHECK(!h::install_bundle(small, x, error) && error.find("needs") != std::string::npos && !p::exists(p::join(p::join(home.home, "hub"), version)));
    // the version the bundle seals is the one this program names
    h::BundleInstall other = in;
    other.version = "2.0.1+bbbbbbbbbbbb";
    JAGE_CHECK(!h::install_bundle(other, x, error) && error.find("is JAGE Hub " + version) != std::string::npos);
    // a Developer ID team: the requirement and Gatekeeper are asked, and a refusal of either installs nothing
    h::BundleInstall vendor = in;
    vendor.team = "AB12CD34EF";
    std::vector<std::string> asked;
    vendor.code = [&](h::BundleProbe probe, std::string_view, std::string_view requirement, std::string& answer) {
        asked.push_back(probe == h::BundleProbe::Requirement ? "requirement " + std::string(requirement) : probe == h::BundleProbe::Gatekeeper ? "gatekeeper" : "version");
        answer = probe == h::BundleProbe::Version ? version : "rejected";
        return probe == h::BundleProbe::Gatekeeper ? cs::Verdict::Refused : cs::Verdict::Pass;
    };
    JAGE_CHECK(!h::install_bundle(vendor, x, error) && error.find("is not accepted by Gatekeeper") != std::string::npos);
    JAGE_CHECK(asked.size() == 2 && asked[0] == "requirement " + cs::developer_id_requirement("AB12CD34EF") && asked[1] == "gatekeeper");
    // the real install: the copy checked again, the link, the row with the proof bundle, current
    error.clear();
    JAGE_CHECK(h::install_bundle(in, x, error));
    if (!error.empty()) std::printf("    %s\n", error.c_str());
    const std::string folder = p::join(p::join(home.home, "hub"), version);
    JAGE_CHECK(x.proof == "bundle" && x.folder == folder && home.current() == version);
    JAGE_CHECK(p::is_link(p::join(folder, "bin/jage-hub")) && p::resolved_path(p::join(folder, "bin/jage-hub")) == p::resolved_path(p::join(folder, std::string(b::kHubBundleProgram))));
    std::vector<b::InstalledHub> hubs;
    std::vector<std::string> problems;
    JAGE_CHECK(b::list_hubs(home.home, hubs, problems, error) && hubs.size() == 1 && hubs[0].proof == "bundle" && hubs[0].current && hubs[0].manifest.hub_commit == "bbbbbbbbbbbb");
    std::vector<std::string> mismatches;
    JAGE_CHECK(h::check_bundle_version(folder, version, b::kHubTestAdHocTeam, h::system_bundle_code(), mismatches, error) && mismatches.empty());
    // the console's verify reads the bundle's proof, not a manifest it has none of
    const p::ProcessResult verify = hub({"hub", "verify", version, "--json"}, home);
    j::Value v;
    JAGE_CHECK(verify.exit_code == 0 && parsed(verify, v) && v.find("mismatches")->as_array().empty());
    // a second install of the same version takes the folder it finds, and a file put beside the bundle is a mismatch
    JAGE_CHECK(h::install_bundle(in, x, error) && home.current() == version);
    JAGE_CHECK(p::write_text(p::join(folder, "extra.txt"), "x"));
    JAGE_CHECK(h::check_bundle_version(folder, version, b::kHubTestAdHocTeam, h::system_bundle_code(), mismatches, error) && mismatches.size() == 1 &&
               mismatches[0] == "extra.txt is not in the bundle's signature");
    JAGE_CHECK(!h::install_bundle(in, x, error) && error.find("does not verify") != std::string::npos);
    // a bundle changed after its signature is refused before a byte is copied
    JAGE_CHECK(p::remove_file(p::join(folder, "extra.txt")));
    const std::string changed = adhoc_bundle(home.tmp, "changed", "3.0.0+cccccccccccc");
    JAGE_CHECK(p::create_directories(p::join(changed, "Contents/Resources")) && p::write_text(p::join(changed, "Contents/Resources/added.txt"), "after the signature"));
    h::BundleInstall bad = in;
    bad.bundle = changed;
    bad.version = "3.0.0+cccccccccccc";
    JAGE_CHECK(!h::install_bundle(bad, x, error) && error.find("is not signed ad hoc") != std::string::npos && !p::exists(p::join(p::join(home.home, "hub"), bad.version)));
    JAGE_CHECK(home.current() == version);
}
#endif

#if defined(_WIN32)
namespace {
// the user's Path in a hive file, written first when `set` is given
std::string hive_path(const std::string& hive, const char* set = nullptr) {
    HKEY root = nullptr, env = nullptr;
    char text[2048] = {};
    DWORD bytes = sizeof text - 1;
    if (::RegLoadAppKeyA(hive.c_str(), &root, KEY_ALL_ACCESS, 0, 0) != ERROR_SUCCESS) return "no hive";
    if (::RegCreateKeyExA(root, "Environment", 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &env, nullptr) == ERROR_SUCCESS) {
        if (set != nullptr) (void)::RegSetValueExA(env, "Path", 0, REG_EXPAND_SZ, reinterpret_cast<const BYTE*>(set), static_cast<DWORD>(std::string_view(set).size() + 1));
        if (::RegQueryValueExA(env, "Path", nullptr, nullptr, reinterpret_cast<BYTE*>(text), &bytes) != ERROR_SUCCESS) text[0] = 0;
        ::RegCloseKey(env);
    }
    ::RegCloseKey(root);
    return text;
}
}  // namespace
#endif

JAGE_TEST(first_install, the_system_entries_are_recorded_and_the_uninstall_undoes_them) {
    Home home("hub-first-install-entries");
    h::Installed x;
    std::string error;
    JAGE_CHECK(h::install_archive(home.home, home.archive("1.0.0", "aaaaaaaaaaaa"), free_of(std::uint64_t{1} << 40), x, error));
    p::IntegrationRoots roots;
    roots.applications = home.tmp.child("Start Menu/Programs");
    roots.registry_hive = home.tmp.child("hive.dat");
    roots.register_with_system = false;
    std::vector<std::string> written;
#if defined(_WIN32)
    JAGE_CHECK(hive_path(roots.registry_hive, "C:\\Tools") == "C:\\Tools");
#endif
    JAGE_CHECK(h::integrate(home.home, kSystem, roots, written, error));
    if (!error.empty()) std::printf("    %s\n", error.c_str());
    const std::string record = h::integration_record_path(home.home);
#if defined(_WIN32)
    // the Start menu entry and the uninstall entry, both through <home>\hub\current, recorded before they change anything
    JAGE_CHECK(written == (std::vector<std::string>{"application", "uninstall", "path"}) && p::exists(record) && p::exists(p::join(roots.applications, "JAGE Hub.lnk")));
    std::string text;
    p::IntegrationRecord parsed_record;
    JAGE_CHECK(p::read_text(record, text) && p::parse_integration_record(text, parsed_record, error) && parsed_record.entries.size() >= 2);
    JAGE_CHECK(text.find("Uninstall") != std::string::npos);
    p::detail::ShortcutFields link;
    JAGE_CHECK(p::detail::read_shortcut(p::join(roots.applications, "JAGE Hub.lnk"), link, error) && link.target.find("current") != std::string::npos);
    // the entries name the launcher, a file of its own on a path without a link
    std::string launcher;
    JAGE_CHECK(p::read_text(b::hub_launcher_path(home.home), launcher) && launcher == hubtest::kHubLauncherText && !p::is_link(p::join(home.home, "hub/current")));
    // the PATH gains the one folder whose jage starts the selected engine, behind what was there
    const std::string with_jage = hive_path(roots.registry_hive);
    JAGE_CHECK(with_jage.starts_with("C:\\Tools;") && with_jage.ends_with("\\home\\current\\bin") && std::ranges::count(with_jage, ';') == 1);
    // a second install changes nothing
    JAGE_CHECK(h::integrate(home.home, kSystem, roots, written, error) && p::exists(p::join(roots.applications, "JAGE Hub.lnk")) && hive_path(roots.registry_hive) == with_jage);
#else
    // macOS keeps the person's own copy as its entry, Linux writes its menu entry on the person's click alone: nothing here
    JAGE_CHECK(written.empty() && !p::exists(record));
#endif
#if defined(__linux__)
    // the person's click: the entry starts the program it was made from, a second one follows a program that moved, and the uninstall takes it along
    roots.icons = home.tmp.child("icons");
    const std::string entry = p::join(roots.applications, "io.jage.hub.desktop");
    std::string text;
    JAGE_CHECK(!h::menu_entry_written(home.home) && h::write_menu_entry(home.home, roots, "/opt/JAGE-Hub/bin/jage-hub", error) && h::menu_entry_written(home.home));
    h::follow_menu_entry(home.home, roots, "/srv/JAGE-Hub/bin/jage-hub");
    JAGE_CHECK(p::read_text(entry, text) && text.find("/srv/JAGE-Hub/bin/jage-hub") != std::string::npos && text.find("/opt/") == std::string::npos);
    // one the person deleted by hand is not made again
    JAGE_CHECK(p::remove_file(entry));
    h::follow_menu_entry(home.home, roots, "/opt/JAGE-Hub/bin/jage-hub");
    JAGE_CHECK(!p::exists(entry) && h::write_menu_entry(home.home, roots, "/opt/JAGE-Hub/bin/jage-hub", error) && p::exists(entry));
#endif
    h::UninstallPlan plan;
    h::UninstallResult r;
    JAGE_CHECK(h::plan_uninstall(home.home, home.state, false, plan, error) && h::run_uninstall(plan, roots, r, error));
    if (!error.empty()) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(!p::exists(p::join(home.home, "hub")));
#if defined(_WIN32)
    JAGE_CHECK(!r.entries.empty() && !p::exists(p::join(roots.applications, "JAGE Hub.lnk")) && hive_path(roots.registry_hive) == "C:\\Tools");
#elif defined(__linux__)
    JAGE_CHECK(r.entries == std::vector<std::string>{"the entry of the applications menu"} && !p::exists(entry) && !p::exists(p::join(roots.icons, "hicolor/256x256/apps/io.jage.hub.png")));
#endif
}

JAGE_TEST(first_install, uninstall_removes_only_what_jage_wrote_and_never_a_folder_with_a_project) {
    Home home("hub-first-install-uninstall");
    h::Installed x;
    std::string error;
    JAGE_CHECK(h::install_archive(home.home, home.archive("1.0.0", "aaaaaaaaaaaa"), free_of(std::uint64_t{1} << 40), x, error));
    hubtest::Standin engine;
    const std::string work = home.tmp.child("work");
    JAGE_CHECK(p::create_directories(work) &&
               hubtest::install_standin(home.home, "eeeeeeeeeeee", hubtest::recorded(hubtest::recorded_numbers().back()), work, home.tmp.child("scratch"), true, engine));
    for (const char* folder : {"tools/android/1.0", "downloads", "locks", "feed-access", "projects/Game", "tools/mine"})
        JAGE_CHECK(p::create_directories(p::join(home.home, folder)));
    // a listed project, an unlisted one inside a folder JAGE writes, a person's own file and an unlisted project beside them
    const std::string listed = p::join(home.home, "projects/Game"), unlisted = p::join(home.home, "tools/mine"), outside = home.tmp.child("Outside");
    JAGE_CHECK(p::write_text(p::join(listed, "project.json"), "{}") && p::write_text(p::join(unlisted, "project.json"), "{}") && p::create_directories(outside) &&
               p::write_text(p::join(outside, "project.json"), "{}") && p::write_text(p::join(home.home, "notes.txt"), "mine"));
    JAGE_CHECK(p::write_text(p::join(home.state, "settings.json"), "{}") && p::write_text(p::join(home.state, "my-file.txt"), "mine"));
    JAGE_CHECK(h::record_project(home.state, h::ProjectEntry{listed, "Game", {}, {}, 0}) && h::record_project(home.state, h::ProjectEntry{outside, "Outside", {}, {}, 0}));
    const auto has = [](const std::vector<std::string>& list, const std::string& path) { return std::find(list.begin(), list.end(), path) != list.end(); };
    const auto kept = [](const std::vector<std::string>& list, const std::string& path) {
        return std::any_of(list.begin(), list.end(), [&](const std::string& k) { return k.starts_with(path + " ("); });
    };
    // the Hub alone: its versions and the state folder's own files; the person's file in it stays and is named
    h::UninstallPlan plan;
    JAGE_CHECK(h::plan_uninstall(home.home, home.state, false, plan, error) && plan.hub_versions == (std::vector<std::string>{"1.0.0"}));
    JAGE_CHECK(has(plan.remove, p::join(home.home, "hub")) && has(plan.remove, p::join(home.state, "settings.json")) && has(plan.remove, p::join(home.state, "projects.json")));
    JAGE_CHECK(!has(plan.remove, home.state) && !has(plan.remove, home.home) && kept(plan.kept, p::join(home.state, "my-file.txt")));
    // with the engines: the engine, the tool home and the downloads; the folder of a project, listed or not, and what is not JAGE's stay, named
    h::UninstallPlan all;
    const std::string cache = p::engine_cache_directory();  // shared by every engine and game, so it stays and is named
    JAGE_CHECK(p::create_directories(cache) && h::plan_uninstall(home.home, home.state, true, all, error));
    JAGE_CHECK(kept(all.kept, cache) && !has(all.remove, cache) && !kept(plan.kept, cache));
    JAGE_CHECK(has(all.remove, p::join(home.home, "eeeeeeeeeeee")) && has(all.remove, p::join(home.home, "downloads")) && has(all.remove, p::join(home.home, "locks")) && has(all.remove, p::join(home.home, "feed-access")));
    JAGE_CHECK(kept(all.kept, p::join(home.home, "tools")) && kept(all.kept, p::join(home.home, "projects")) && kept(all.kept, p::join(home.home, "notes.txt")) && !has(all.remove, p::join(home.home, "tools")));
    // the console keeps the engines unless --remove-engines names them (no terminal answers its question here)
#if defined(_WIN32)
    // Bug: started from the folder that goes, it took the entries out and then failed on its own program
    const std::string own = p::join(home.home, "hub/1.0.0/bin/jage-hub.exe");
    std::vector<std::uint8_t> program;
    JAGE_CHECK(p::read_file(HUB_PROGRAM, program) && p::write_file(own, program));
    p::ProcessResult r;
    const std::string temp = home.tmp.child("J\xc3\xbcrgen & Co");
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", home.state}, {"JAGE_EXPORT_HOME", home.home}, {"JAGE_BATCH", "1"}, {"TEMP", temp}, {"TMP", temp}};
    const std::string_view words[] = {"hub", "uninstall"};
    JAGE_CHECK(p::create_directories(temp) && p::run_process(p::ProgramClass::Engine, own, words, r, {}, env));
    if (r.exit_code != 0) std::printf("    %s\n", r.stdout_text.c_str());
    // the folder it moved to and the script beside it go by themselves
    std::vector<p::FileInfo> left;
    for (const jage::test::HangDeadline wait(30); p::list_directory(temp, left) && !left.empty() && wait.open();) p::sleep_ns(100'000'000);
    JAGE_CHECK(left.empty());
#else
    p::ProcessResult r = hub({"hub", "uninstall"}, home);
#endif
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("--remove-engines removes them") != std::string::npos);
    JAGE_CHECK(!p::exists(p::join(home.home, "hub")) && p::exists(p::join(home.home, "eeeeeeeeeeee")) && p::exists(p::join(home.state, "my-file.txt")) && !p::exists(p::join(home.state, "settings.json")));
    r = hub({"hub", "uninstall", "--remove-engines", "--json"}, home);
    j::Value v;
    JAGE_CHECK(r.exit_code == 0 && parsed(r, v) && v.find("engines_removed")->as_bool());
    JAGE_CHECK(!p::exists(p::join(home.home, "eeeeeeeeeeee")) && !p::exists(p::join(home.home, "downloads")) && p::exists(p::join(home.home, "tools/android")));
    JAGE_CHECK(p::exists(p::join(listed, "project.json")) && p::exists(p::join(unlisted, "project.json")) && p::exists(p::join(outside, "project.json")) && p::exists(p::join(home.home, "notes.txt")));
    JAGE_CHECK(p::exists(home.home) && p::exists(home.state));
}

JAGE_TEST(first_install, uninstall_refuses_foreign_scopes_and_waits_for_running_editors_and_operations) {
    Home home("hub-first-install-scope");
    std::string error;
    h::UninstallScope plain;
    // a volume's root, the user's home or a folder holding it, and two folders holding one another remove nothing
    JAGE_CHECK(!h::uninstall_scope("/", home.state, plain, error) && error.find("root") != std::string::npos);
    plain.user_home = home.tmp.child("user");
    JAGE_CHECK(p::create_directories(plain.user_home));
    JAGE_CHECK(!h::uninstall_scope(plain.user_home, home.state, plain, error) && error.find("user's home") != std::string::npos);
    JAGE_CHECK(!h::uninstall_scope(home.tmp.path(), home.state, plain, error) && error.find("user's home") != std::string::npos);
    JAGE_CHECK(!h::uninstall_scope(home.home, p::join(home.home, "state"), plain, error) && error.find("hold one another") != std::string::npos);
    JAGE_CHECK(h::uninstall_scope(home.home, home.state, plain, error));
    // a released Hub takes its default folders only
    h::UninstallScope release = plain;
    release.release = release.overridden = true;
    JAGE_CHECK(!h::uninstall_scope(home.home, home.state, release, error) && error.find("JAGE_EXPORT_HOME") != std::string::npos);
    release.overridden = false;
    JAGE_CHECK(h::uninstall_scope(home.home, home.state, release, error));
    // the default home by its name is no other folder
    home.env.set("JAGE_HUB_STATE", "");
    home.env.set("JAGE_EXPORT_HOME", "");
    home.env.set("JAGE_EXPORT_HOME", b::export_home());
    JAGE_CHECK(!h::this_uninstall_scope().overridden);
    home.env.set("JAGE_EXPORT_HOME", home.home);
    home.env.set("JAGE_HUB_STATE", home.state);
    JAGE_CHECK(h::this_uninstall_scope().overridden);
    // an editor started from the home's engines and an operation's lock stop the uninstall before anything goes
    h::Installed x;
    JAGE_CHECK(h::install_archive(home.home, home.archive("1.0.0", "aaaaaaaaaaaa"), free_of(std::uint64_t{1} << 40), x, error));
    JAGE_CHECK(h::record_editor(home.state, h::EditorRecord{"aaaaaaaaaaaa", home.tmp.child("Game"), p::current_process_id(), {}}));
    JAGE_CHECK(h::uninstall_blockers(home.home, home.state).size() == 1);
    p::ProcessResult r = hub({"hub", "uninstall"}, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("nothing is removed while the editor of") != std::string::npos && p::exists(p::join(home.home, "hub/1.0.0")));
    // Bug: a living process that got the ended editor's id stopped the uninstall
    const std::string row = R"({"format":"jage-hub-editors","version":1,"editors":[{"commit":"aaaaaaaaaaaa","project":"/g","pid":)" + std::to_string(p::current_process_id());
    for (const char* rest : {"}]}", R"(,"started":"1"}]})"}) {
        JAGE_CHECK(p::write_text(p::join(home.state, "editors.json"), row + rest));
        JAGE_CHECK(h::uninstall_blockers(home.home, home.state).empty());
    }
    JAGE_CHECK(p::remove_file(p::join(home.state, "editors.json")));
    p::FileLock held;
    JAGE_CHECK(p::create_directories(p::join(home.home, "locks")) && held.acquire(p::join(home.home, "locks/engine.lock")) && held.write_note("engine install, process 1"));
    r = hub({"hub", "uninstall"}, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("an operation holds engine.lock") != std::string::npos && p::exists(p::join(home.home, "hub/1.0.0")));
    held.release();
    r = hub({"hub", "uninstall"}, home);
    JAGE_CHECK(r.exit_code == 0 && !p::exists(p::join(home.home, "hub")));
}

JAGE_TEST(first_install, the_note_after_an_uninstall_names_the_copy_outside_the_home) {
    const jage::test::TempDir tmp("hub-first-install-note");
    const std::string home = tmp.child("home"), inside = p::join(home, "hub/1.0.0+aaaaaaaaaaaa/bin/jage-hub"), outside = tmp.child("JAGE-Hub/bin/jage-hub");
    JAGE_CHECK(p::create_directories(std::string(p::parent_path(inside))) && p::write_text(inside, "x") && p::create_directories(std::string(p::parent_path(outside))) && p::write_text(outside, "x"));
    JAGE_CHECK(h::outside_copy_note("linux-x86_64", home, outside) == "The folder JAGE Hub ran from, " + tmp.child("JAGE-Hub") + ", is yours to delete.");
    JAGE_CHECK(h::outside_copy_note("linux-x86_64", home, inside).empty() && h::outside_copy_note("windows-x64", home, outside).empty());
    JAGE_CHECK(h::outside_copy_note("macos-arm64", home, outside).find("in Applications") != std::string::npos);
}

JAGE_TEST(first_install, the_console_program_of_an_installed_window_is_found_in_every_layout) {
    const jage::test::TempDir tmp("hub-first-install-console");
    // a Windows install folder: JAGE Hub.exe above bin\jage-hub.exe
    const std::string win = tmp.child("win");
    JAGE_CHECK(p::create_directories(p::join(win, "bin")) && p::write_text(p::join(win, "JAGE Hub.exe"), "MZ") && p::write_text(p::join(win, "bin/jage-hub.exe"), "MZ"));
    JAGE_CHECK(h::console_program_for(p::join(win, "JAGE Hub.exe"), true) == p::join(win, "bin/jage-hub.exe"));
    JAGE_CHECK(h::console_program_for(p::join(win, "bin/jage-hub.exe"), true) == p::join(win, "bin/jage-hub.exe"));
    // a macOS bundle: its program is console and window in one
    const std::string mac = p::join(tmp.child("mac"), "JAGE Hub.app/Contents/MacOS");
    JAGE_CHECK(p::create_directories(mac) && p::write_text(p::join(mac, "JAGE Hub"), "x"));
    JAGE_CHECK(h::console_program_for(p::join(mac, "JAGE Hub"), false) == p::join(mac, "JAGE Hub"));
    // a build tree: the console program beside the window program
    const std::string tree = tmp.child("tree");
    JAGE_CHECK(p::create_directories(tree) && p::write_text(p::join(tree, "jage-hub"), "x") && p::write_text(p::join(tree, "JAGE Hub"), "x"));
    JAGE_CHECK(h::console_program_for(p::join(tree, "JAGE Hub"), false) == p::join(tree, "jage-hub"));
}

JAGE_TEST(first_install, the_setup_programs_data_comes_from_its_verified_archive) {
    Home home("hub-first-install-setup-data");
    hubtest::Release r = hubtest::release_of("1.0.0", "aaaaaaaaaaaa", kSystem);
    r.extra.push_back(hubtest::ExtraFile{"share/jage-hub/hub.uss", ".hub { }\n", false});
    r.extra.push_back(hubtest::ExtraFile{"share/jage-hub/fonts/a.ttf", "font", false});
    const std::string file = home.tmp.child("with-data.jageexport");
    JAGE_CHECK(hubtest::write_release(file, r, home.key));
    std::vector<std::uint8_t> bytes;
    std::string data, error;
    JAGE_CHECK(p::read_file(file, bytes) && h::unpack_setup_data(bytes, home.tmp.child("data"), data, error));
    std::string text;
    JAGE_CHECK(data == p::join(home.tmp.child("data"), "share/jage-hub") && p::read_text(p::join(data, "hub.uss"), text) && text == ".hub { }\n" && p::exists(p::join(data, "fonts/a.ttf")));
    JAGE_CHECK(!p::exists(p::join(home.tmp.child("data"), "bin")));
    // a key this program does not trust and a damaged file unpack nothing
    const std::string other = home.tmp.child("other.jageexport");
    JAGE_CHECK(hubtest::write_release(other, r, hubtest::test_key('7')) && p::read_file(other, bytes));
    JAGE_CHECK(!h::unpack_setup_data(bytes, home.tmp.child("data-key"), data, error) && error.find("does not trust") != std::string::npos && !p::exists(p::join(home.tmp.child("data-key"), "share")));
    r.tamper = true;
    JAGE_CHECK(hubtest::write_release(other, r, home.key) && p::read_file(other, bytes));
    JAGE_CHECK(!h::unpack_setup_data(bytes, home.tmp.child("data-bad"), data, error) && !p::exists(p::join(home.tmp.child("data-bad"), "share")));
}
