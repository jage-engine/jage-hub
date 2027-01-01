// hub.packaging: the release's check of who signs and of what it signed, publish's and pack's check of the vendor's signature (docs/development.md "Tests").
#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "hub_fixture.hpp"
#include "packaging.hpp"
#include "jage/build/codesign.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/platform/file.hpp"
#include "jage/test/test.hpp"

namespace p = jage::platform;
namespace b = jage::build;
namespace cs = jage::build::codesign;
namespace h = jage::hub;

namespace {

constexpr std::string_view kTeam = "AB12CD34EF";
constexpr std::string_view kSha1 = "0123456789ABCDEF0123456789ABCDEF01234567";
const std::string kWindowsKey(64, 'c');

h::ReleaseInputs vendor() {
    h::ReleaseInputs in;
    in.apple_identity = "Developer ID Application: SilentFuture UG (AB12CD34EF)";
    in.notary_profile = "jage-notary";
    in.team = std::string(kTeam);
    in.windows_identity = "thumbprint:" + std::string(kSha1);
    in.timestamp_url = "http://timestamp.example.test";
    in.windows_key = kWindowsKey;
    return in;
}

// a `security find-identity -v -p codesigning` listing with the vendor's identity, another team's and a development identity
const char* const kListing =
    "  1) 0123456789ABCDEF0123456789ABCDEF01234567 \"Developer ID Application: SilentFuture UG (AB12CD34EF)\"\n"
    "  2) 1111111111111111111111111111111111111111 \"Developer ID Application: Someone Else (ZZ99ZZ99ZZ)\"\n"
    "  3) 2222222222222222222222222222222222222222 \"Apple Development: Somebody (AB12CD34EF)\"\n"
    "     3 valid identities found\n";

cs::Report released(cs::Kind kind) {
    cs::Report r;
    r.mode = cs::Mode::Release;
    if (kind == cs::Kind::WindowsImage) {
        r.signer = "SilentFuture UG";
        r.issuer = "A Code Signing CA";
        r.key = kWindowsKey;
    } else {
        r.signer = "Developer ID Application: SilentFuture UG (AB12CD34EF)";
        r.issuer = "Developer ID Certification Authority";
        r.team = std::string(kTeam);
        r.notarized = r.stapled = true;
    }
    r.timestamped = true;
    return r;
}

// Fixture tools: what each call got and in which order; `verified` is the report verify gives
struct Fake {
    std::vector<std::string> calls;
    std::vector<cs::Request> requests;
    cs::Report verified = released(cs::Kind::AppleBundle), signed_windows = released(cs::Kind::WindowsImage);
    std::string override_name;  // the file whose verify answers `override_report`
    cs::Report override_report;
    h::WindowsCertificate certificate{std::string(kSha1), "SilentFuture UG", "A Code Signing CA", kWindowsKey, true, false, true};
    bool profile_answers = true;
    h::SignTools tools() {
        h::SignTools t;
        t.sign = [this](const cs::Request& q, cs::Report& r, std::string&) {
            calls.push_back("sign " + std::string(p::file_name(q.path)));
            requests.push_back(q);
            r = q.kind == cs::Kind::WindowsImage ? signed_windows : cs::Report{};
            if (q.identity == cs::kDryRun) r.mode = cs::Mode::DryRun;
            return true;
        };
        t.verify = [this](std::string_view path, cs::Kind, cs::Report& r, std::string&) {
            calls.push_back("verify " + std::string(p::file_name(path)));
            r = !override_name.empty() && p::file_name(path) == override_name ? override_report : verified;
            return true;
        };
        t.notarize = [this](std::string_view path, std::string_view profile, cs::Report&, std::string&) {
            calls.push_back("notarize " + std::string(p::file_name(path)) + " " + std::string(profile));
            return true;
        };
        t.identities = [this](cs::Kind kind, std::vector<cs::Report>& out, std::string&) {
            calls.push_back("identities");
            out = cs::parse_identities(kind, kListing);
            return true;
        };
        t.notary_profile = [this](std::string_view profile, std::string& error) {
            calls.push_back("profile " + std::string(profile));
            if (!profile_answers) error = "the notary profile does not sign in";
            return profile_answers;
        };
        t.windows_certificate = [this](std::string_view thumbprint, h::WindowsCertificate& c, std::string&) {
            calls.push_back("certificate " + std::string(thumbprint));
            c = certificate;
            return true;
        };
        return t;
    }
    bool signed_anything() const { return std::any_of(calls.begin(), calls.end(), [](const std::string& c) { return c.starts_with("sign "); }); }
};

bool write_text(const std::string& path, std::string_view text) {
    return p::create_directories(std::string(p::parent_path(path))) && p::write_file(path, std::vector<std::uint8_t>(text.begin(), text.end()));
}

std::string mac_folder(const jage::test::TempDir& tmp, std::string_view name) {
    const std::string root = tmp.child(std::string(name));
    (void)write_text(p::join(root, std::string(b::kHubBundleProgram)), "a program");
    (void)p::set_executable(p::join(root, std::string(b::kHubBundleProgram)));
    (void)write_text(p::join(root, "JAGE Hub.app/Contents/Info.plist"), "<plist/>");
    (void)write_text(p::join(root, "JAGE Hub.app/" + std::string(h::kBundleLauncher)), "the launcher");
    (void)p::set_executable(p::join(root, "JAGE Hub.app/" + std::string(h::kBundleLauncher)));
    return root;
}

std::string windows_folder(const jage::test::TempDir& tmp, std::string_view name) {
    const std::string root = tmp.child(std::string(name));
    (void)write_text(p::join(root, "JAGE Hub.exe"), "MZ the window program");
    (void)write_text(p::join(root, "bin/jage-hub.exe"), "MZ the console program");
    (void)write_text(p::join(root, "share/jage-hub/hub.uss"), "a sheet");
    for (const std::string_view launcher : h::kWindowsLaunchers) (void)write_text(p::join(root, launcher), "MZ the launcher");
    (void)write_text(p::join(root, h::kWindowsHubLauncher), "MZ the Hub launcher");
    return root;
}

bool refused(bool ok, const h::SignResult& r, const std::string& error, std::string_view expect) {
    const bool hit = !ok && r.refused_vendor && error.find(expect) != std::string::npos;
    if (!hit) std::printf("    expected a vendor refusal naming '%.*s', got %s: %s\n", static_cast<int>(expect.size()), expect.data(), ok ? "success" : "a refusal", error.c_str());
    return hit;
}

}  // namespace

JAGE_TEST(packaging, a_release_refuses_the_dry_runs_stand_ins_and_an_unnamed_vendor_before_a_tool_runs) {
    jage::test::TempDir tmp("hub-packaging-inputs");
    const std::string mac = mac_folder(tmp, "mac"), win = windows_folder(tmp, "win");
    const auto case_of = [&](std::string_view system, const std::string& folder, h::ReleaseInputs in, std::string_view expect) {
        Fake f;
        h::SignResult r;
        std::string error;
        const bool ok = h::sign_hub(folder, system, false, in, f.tools(), r, error);
        return refused(ok, r, error, expect) && f.calls.empty();
    };
    h::ReleaseInputs in = vendor();
    in.apple_identity = "-";
    JAGE_CHECK(case_of("macos-arm64", mac, in, "stand-in that signs ad hoc"));
    in.apple_identity = "dry-run";
    JAGE_CHECK(case_of("macos-arm64", mac, in, "stand-in that signs ad hoc"));
    in = vendor();
    in.apple_identity.clear();
    JAGE_CHECK(case_of("macos-arm64", mac, in, "no signing identity"));
    in = vendor();
    in.notary_profile = "dry-run";
    JAGE_CHECK(case_of("macos-arm64", mac, in, "submits nothing"));
    in = vendor();
    in.team.clear();
    JAGE_CHECK(case_of("macos-arm64", mac, in, "JAGE_APPLE_TEAM_ID names no Apple team"));
    in = vendor();
    in.windows_identity = "dry-run";
    JAGE_CHECK(case_of("windows-x64", win, in, "self-signed certificate"));
    in.windows_identity = "JAGE";
    JAGE_CHECK(case_of("windows-x64", win, in, "no thumbprint:<40 hex digits>"));
    in = vendor();
    in.timestamp_url.clear();
    JAGE_CHECK(case_of("windows-x64", win, in, "no timestamp server"));
    in = vendor();
    in.windows_key = "abc";
    JAGE_CHECK(case_of("windows-x64", win, in, "JAGE_WINDOWS_SIGNER_KEY names no SHA-256"));
}

JAGE_TEST(packaging, the_apple_identity_is_one_developer_id_application_identity_of_the_team) {
    const std::vector<cs::Report> listed = cs::parse_identities(cs::Kind::AppleBundle, kListing);
    JAGE_CHECK(listed.size() == 3);
    const auto judged = [&](std::string_view wanted, std::string_view team, std::string_view expect) {
        cs::Report chosen;
        std::string error;
        const bool ok = h::judge_apple_identity(listed, wanted, team, chosen, error);
        if (expect.empty()) return ok && chosen.digest == kSha1;
        if (ok || error.find(expect) == std::string::npos) std::printf("    expected '%.*s', got: %s\n", static_cast<int>(expect.size()), expect.data(), error.c_str());
        return !ok && error.find(expect) != std::string::npos;
    };
    JAGE_CHECK(judged("Developer ID Application: SilentFuture UG (AB12CD34EF)", kTeam, ""));
    JAGE_CHECK(judged(kSha1, kTeam, ""));
    JAGE_CHECK(judged("Apple Development", kTeam, "no Developer ID Application identity"));
    JAGE_CHECK(judged("Someone Else", kTeam, "is of the team ZZ99ZZ99ZZ"));
    JAGE_CHECK(judged("Developer ID Application", kTeam, "matches 2 identities"));
    JAGE_CHECK(judged("Nobody", kTeam, "no identity of this Mac's keychains matches"));
}

JAGE_TEST(packaging, the_windows_certificate_is_the_vendors_and_issued_by_a_machine_root) {
    const h::WindowsCertificate good{std::string(kSha1), "SilentFuture UG", "A Code Signing CA", kWindowsKey, true, false, true};
    const auto judged = [&](h::WindowsCertificate c, std::string_view expect) {
        std::string error;
        const bool ok = h::judge_windows_certificate(c, kWindowsKey, error);
        if (expect.empty()) return ok;
        if (ok || error.find(expect) == std::string::npos) std::printf("    expected '%.*s', got: %s\n", static_cast<int>(expect.size()), expect.data(), error.c_str());
        return !ok && error.find(expect) != std::string::npos;
    };
    JAGE_CHECK(judged(good, ""));
    h::WindowsCertificate c = good;
    c.thumbprint.clear();
    JAGE_CHECK(judged(c, "is not in this user's"));
    c = good;
    c.subject = std::string(h::kDryRunSubject);
    JAGE_CHECK(judged(c, "the dry run's"));
    c = good;
    c.code_signing = false;
    JAGE_CHECK(judged(c, "no code signing use"));
    c = good;
    c.self_signed = true;
    JAGE_CHECK(judged(c, "is self-signed"));
    c = good;
    c.machine_chain = false;
    JAGE_CHECK(judged(c, "does not chain to a root of the machine's store"));
    c = good;
    c.key = std::string(64, 'd');
    JAGE_CHECK(judged(c, "has the key dddddddddddddddd"));
    // the line the certificate query prints: flags, thumbprint, names and the certificate's bytes
    const std::string der =
    "3082016b30820110a00302010202147fa4ad192a5c2a342550f0e26be581580b262120300a06082a8648ce3d040302301b3119301706035504030c104a414745207465737420"
    "7369676e6572301e170d3236313230383130333934385a170d3236313230393130333934385a301b3119301706035504030c104a4147452074657374207369676e6572305930"
    "1306072a8648ce3d020106082a8648ce3d03010703420004b0b83eff764e3e8640fe95aa0f2881cd460a7c923f927f1040b08e7a3a2e4cf0152d49b46dafac1dace1aa9f9d9c"
    "f5dcf23d04c51f117afaea02f43a07106baaa3323030301d0603551d0e0416041404adb863822e4cc050de5a61273c3258e8c14e5a300f0603551d130101ff040530030101ff"
    "300a06082a8648ce3d0403020349003046022100b146624d479252a4240d8f113127eddf24466c40782f22e4ddcd20f4fedbbee1022100d9a91c2f9714c24ce951d110d09b89"
    "4b713426c602c1c4e6467966632eddc754";
    h::WindowsCertificate read;
    JAGE_CHECK(h::parse_windows_certificate("1\t0\t1\t" + std::string(kSha1) + "\tJAGE test signer\tA Code Signing CA\t" + der + "\r", read));
    JAGE_CHECK(read.code_signing && !read.self_signed && read.machine_chain && read.subject == "JAGE test signer" && read.issuer == "A Code Signing CA");
    JAGE_CHECK(read.key == "44d70d1c5423c8cc7f71d89ff82e08e48015ba9e09a980d4ceb13d72393e7cdc");
    JAGE_CHECK(!h::parse_windows_certificate("1\t0\t1\tnot a thumbprint\tx\ty\t" + der, read));
}

JAGE_TEST(packaging, a_macos_release_signs_with_the_release_flags_notarises_before_it_verifies_and_judges_the_result) {
    jage::test::TempDir tmp("hub-packaging-macos");
    const std::string mac = mac_folder(tmp, "mac");
    Fake f;
    h::SignResult r;
    std::string error;
    JAGE_CHECK(h::sign_hub(mac, "macos-arm64", false, vendor(), f.tools(), r, error));
    if (!error.empty()) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(f.requests.size() == 1);
    if (f.requests.size() == 1) {
        const cs::Request& q = f.requests[0];
        JAGE_CHECK(q.kind == cs::Kind::AppleBundle && q.apple.hardened && q.apple.timestamp && q.apple.identifier == h::kBundleIdentifier && q.apple.entitlements.empty());
        JAGE_CHECK(q.identity == kSha1);
        // the launcher beside the program is nested code: signed first with the same identity, runtime and timestamp
        JAGE_CHECK(q.apple.nested == std::vector<std::string>{std::string(h::kBundleLauncher)});
    }
    const std::vector<std::string> order{"identities", "profile jage-notary", "sign JAGE Hub.app", "notarize JAGE Hub.app jage-notary", "verify JAGE Hub.app", "verify jage-launcher"};
    JAGE_CHECK(f.calls == order);
    JAGE_CHECK(!r.refused_vendor && r.files.size() == 1 && r.files[0].report.notarized && r.files[0].report.stapled);
    // what the verify reads back is judged: each of these leaves no release
    const auto judged = [&](cs::Report verified, std::string_view expect) {
        Fake g;
        g.verified = std::move(verified);
        h::SignResult s;
        std::string e;
        return refused(h::sign_hub(mac, "macos-arm64", false, vendor(), g.tools(), s, e), s, e, expect);
    };
    cs::Report v = released(cs::Kind::AppleBundle);
    v.signer = "ad hoc";
    JAGE_CHECK(judged(v, "a release carries a Developer ID Application signature"));
    v = released(cs::Kind::AppleBundle);
    v.team = "ZZ99ZZ99ZZ";
    JAGE_CHECK(judged(v, "signed by the team ZZ99ZZ99ZZ"));
    v = released(cs::Kind::AppleBundle);
    v.timestamped = false;
    JAGE_CHECK(judged(v, "no secure timestamp"));
    v = released(cs::Kind::AppleBundle);
    v.notarized = false;
    JAGE_CHECK(judged(v, "notarised Developer ID"));
    v = released(cs::Kind::AppleBundle);
    v.stapled = false;
    JAGE_CHECK(judged(v, "not stapled"));
    // the nested launcher is judged on its own: another team or no timestamp leaves no release
    const auto launcher_judged = [&](cs::Report launcher, std::string_view expect) {
        Fake g;
        g.override_name = std::string(p::file_name(h::kBundleLauncher));
        g.override_report = std::move(launcher);
        h::SignResult s;
        std::string e;
        return refused(h::sign_hub(mac, "macos-arm64", false, vendor(), g.tools(), s, e), s, e, expect) && e.find("jage-launcher") != std::string::npos;
    };
    v = released(cs::Kind::AppleCode);
    v.timestamped = false;
    JAGE_CHECK(launcher_judged(v, "no secure timestamp"));
    v = released(cs::Kind::AppleCode);
    v.team = "ZZ99ZZ99ZZ";
    JAGE_CHECK(launcher_judged(v, "signed by the team ZZ99ZZ99ZZ"));
    // a bundle without the launcher is no install folder
    JAGE_CHECK(p::remove_file(p::join(mac, "JAGE Hub.app/" + std::string(h::kBundleLauncher))));
    Fake bare;
    JAGE_CHECK(!h::sign_hub(mac, "macos-arm64", false, vendor(), bare.tools(), r, error) && error.find("holds no JAGE Hub.app/" + std::string(h::kBundleLauncher)) != std::string::npos);
    JAGE_CHECK(write_text(p::join(mac, "JAGE Hub.app/" + std::string(h::kBundleLauncher)), "the launcher"));
    // the identity and the profile are checked before anything is signed
    Fake other;
    h::ReleaseInputs in = vendor();
    in.apple_identity = "Apple Development";
    JAGE_CHECK(refused(h::sign_hub(mac, "macos-arm64", false, in, other.tools(), r, error), r, error, "no Developer ID Application identity") && !other.signed_anything());
    Fake silent;
    silent.profile_answers = false;
    JAGE_CHECK(refused(h::sign_hub(mac, "macos-arm64", false, vendor(), silent.tools(), r, error), r, error, "does not sign in") && !silent.signed_anything());
    // the disk image: signed, notarised, then verified and judged as the bundle is
    const std::string image = tmp.child("JAGE-Hub-1.0.0.dmg");
    JAGE_CHECK(write_text(image, "an image"));
    Fake img;
    img.verified.notarized = false;
    JAGE_CHECK(refused(h::sign_hub(image, "macos-arm64", false, vendor(), img.tools(), r, error), r, error, "notarised Developer ID"));
    JAGE_CHECK(img.calls.back() == "verify JAGE-Hub-1.0.0.dmg" && img.requests.size() == 1 && img.requests[0].kind == cs::Kind::AppleDiskImage && img.requests[0].apple.timestamp);
}

JAGE_TEST(packaging, a_windows_release_signs_every_program_with_a_timestamp_by_the_vendors_certificate) {
    jage::test::TempDir tmp("hub-packaging-windows");
    const std::string win = windows_folder(tmp, "win");
    Fake f;
    h::SignResult r;
    std::string error;
    JAGE_CHECK(h::sign_hub(win, "windows-x64", false, vendor(), f.tools(), r, error));
    if (!error.empty()) std::printf("    %s\n", error.c_str());
    // the two programs, the engine launcher beside each and the Hub launcher
    JAGE_CHECK(f.calls.front() == std::string("certificate ") + std::string(kSha1) && f.requests.size() == 5 && r.files.size() == 5);
    for (const std::string_view launcher : {h::kWindowsLaunchers[0], h::kWindowsLaunchers[1], h::kWindowsHubLauncher})
        JAGE_CHECK(std::any_of(r.files.begin(), r.files.end(), [&](const h::SignedFile& x) { return x.path == launcher; }));
    for (const cs::Request& q : f.requests)
        JAGE_CHECK(q.kind == cs::Kind::WindowsImage && q.identity == "thumbprint:" + std::string(kSha1) && q.windows.timestamp && q.windows.timestamp_url == vendor().timestamp_url);
    const auto judged = [&](cs::Report made, std::string_view expect) {
        Fake g;
        g.signed_windows = std::move(made);
        h::SignResult s;
        std::string e;
        return refused(h::sign_hub(win, "windows-x64", false, vendor(), g.tools(), s, e), s, e, expect);
    };
    cs::Report w = released(cs::Kind::WindowsImage);
    w.issuer = w.signer;
    JAGE_CHECK(judged(w, "self-signed certificate"));
    w = released(cs::Kind::WindowsImage);
    w.key = std::string(64, 'd');
    JAGE_CHECK(judged(w, "with the key dddddddddddddddd"));
    w = released(cs::Kind::WindowsImage);
    w.timestamped = false;
    JAGE_CHECK(judged(w, "no RFC 3161 timestamp"));
    w = released(cs::Kind::WindowsImage);
    w.signer = std::string(h::kDryRunSubject);
    JAGE_CHECK(judged(w, "the vendor's Authenticode signature"));
    Fake dry;
    dry.certificate.subject = std::string(h::kDryRunSubject);
    JAGE_CHECK(refused(h::sign_hub(win, "windows-x64", false, vendor(), dry.tools(), r, error), r, error, "the dry run's CN=JAGE dry run") && !dry.signed_anything());
}

JAGE_TEST(packaging, publish_takes_an_archive_only_with_the_vendors_platform_signature_on_its_own_system) {
    jage::test::TempDir tmp("hub-packaging-publish");
    const b::SigningKey a = hubtest::test_key('1');
    hubtest::Env env;
    env.set("JAGE_HUB_TEST_KEYS", a.public_hex());
    const auto archive_of = [&](std::string_view system, hubtest::Layout layout) {
        hubtest::Release rel = hubtest::release_of("1.0.0", "aaaaaaaaaaaa", std::string(system));
        rel.layout = layout;
        const std::string file = tmp.child(std::string(system) + ".jageexport");
        return hubtest::write_release(file, rel, a) ? file : std::string();
    };
    const std::string mac = archive_of("macos-arm64", hubtest::Layout::Bundle), win = archive_of("windows-x64", hubtest::Layout::Windows), lin = archive_of("linux-x64", hubtest::Layout::Bin);
    JAGE_CHECK(!mac.empty() && !win.empty() && !lin.empty());
    const auto publishable = [&](const std::string& archive, std::string_view running, const cs::Report& verified, std::string_view expect) {
        Fake f;
        f.verified = verified;
        std::string note, error;
        const bool ok = h::check_publishable(archive, running, vendor(), f.tools(), note, error);
        if (expect.empty()) {
            if (!ok) std::printf("    %s\n", error.c_str());
            return ok;
        }
        if (ok || error.find(expect) == std::string::npos) std::printf("    expected '%.*s', got: %s\n", static_cast<int>(expect.size()), expect.data(), ok ? note.c_str() : error.c_str());
        return !ok && error.find(expect) != std::string::npos;
    };
    cs::Report adhoc;
    adhoc.signer = "ad hoc";
    // a valid Hub key signature over programs without the vendor's signature is refused
    JAGE_CHECK(publishable(mac, "macos-arm64", adhoc, "a release carries a Developer ID Application signature"));
    JAGE_CHECK(publishable(mac, "macos-arm64", released(cs::Kind::AppleBundle), ""));
    JAGE_CHECK(publishable(win, "windows-x64", cs::Report{}, "the vendor's Authenticode signature"));
    JAGE_CHECK(publishable(win, "windows-x64", released(cs::Kind::WindowsImage), ""));
    JAGE_CHECK(publishable(mac, "linux-x64", released(cs::Kind::AppleBundle), "it is published on a Mac"));
    JAGE_CHECK(publishable(win, "macos-arm64", released(cs::Kind::WindowsImage), "it is published on Windows"));
    JAGE_CHECK(publishable(lin, "linux-x64", adhoc, ""));
    // the Hub key signature is checked first: a damaged archive never reaches the platform check
    hubtest::Release tampered = hubtest::release_of("1.0.1", "bbbbbbbbbbbb", "macos-arm64");
    tampered.layout = hubtest::Layout::Bundle;
    tampered.tamper = true;
    const std::string bad = tmp.child("tampered.jageexport");
    JAGE_CHECK(hubtest::write_release(bad, tampered, a));
    JAGE_CHECK(publishable(bad, "macos-arm64", released(cs::Kind::AppleBundle), "does not match its signed manifest"));
    // and the vendor is named: without the team nothing is judged a release
    Fake f;
    h::ReleaseInputs nobody = vendor();
    nobody.team.clear();
    std::string note, error;
    JAGE_CHECK(!h::check_publishable(mac, "macos-arm64", nobody, f.tools(), note, error) && error.find("JAGE_APPLE_TEAM_ID is not set") != std::string::npos);
}

JAGE_TEST(packaging, a_windows_folder_without_a_publisher_passes_its_own_check_alone_and_only_when_nobody_signed_it) {
    jage::test::TempDir tmp("hub-packaging-unsigned");
    const auto folder = [&](std::string_view name) {
        const std::string root = windows_folder(tmp, name);
        for (const std::string_view exe : {std::string_view("JAGE Hub.exe"), std::string_view("bin/jage-hub.exe"), h::kWindowsLaunchers[0], h::kWindowsLaunchers[1], h::kWindowsHubLauncher})
            (void)write_text(p::join(root, exe), hubtest::windows_program());
        return root;
    };
    const auto refused_for = [](const std::string& root, std::string_view system, const h::ReleaseInputs& in, std::string_view expect) {
        std::string note, error;
        const bool ok = h::check_unsigned_folder(root, system, in, note, error);
        if (ok || error.find(expect) == std::string::npos) std::printf("    expected '%.*s', got: %s\n", static_cast<int>(expect.size()), expect.data(), ok ? note.c_str() : error.c_str());
        return !ok && error.find(expect) != std::string::npos;
    };
    const h::ReleaseInputs nobody;
    const std::string win = folder("win");
    std::string note, error;
    JAGE_CHECK(h::check_unsigned_folder(win, "windows-x64", nobody, note, error));
    if (!error.empty()) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(note.find("5 Windows programs without a publisher's signature") != std::string::npos);
    // the release's check without the switch refuses the same folder, and so does publish
    Fake f;
    f.verified = cs::Report{};
    JAGE_CHECK(!h::check_vendor_folder(win, "windows-x64", vendor(), f.tools(), note, error) && error.find("the vendor's Authenticode signature") != std::string::npos);
    JAGE_CHECK(!h::check_vendor_folder(win, "windows-x64", nobody, f.tools(), note, error) && error.find("JAGE_WINDOWS_SIGNER_KEY is not set") != std::string::npos);
    // one program with a signature of any kind, one that is no program, a missing one
    const std::string touched = folder("signed");
    JAGE_CHECK(write_text(p::join(touched, h::kWindowsHubLauncher), hubtest::windows_program(1024)));
    JAGE_CHECK(refused_for(touched, "windows-x64", nobody, "bin/jage-hub-launcher.exe carries a signature"));
    const std::string broken = folder("broken");
    JAGE_CHECK(write_text(p::join(broken, "JAGE Hub.exe"), "MZ the window program"));
    JAGE_CHECK(refused_for(broken, "windows-x64", nobody, "JAGE Hub.exe is no Windows program"));
    std::string cut = hubtest::windows_program();
    cut.resize(0xa0);
    JAGE_CHECK(write_text(p::join(broken, "JAGE Hub.exe"), cut));
    JAGE_CHECK(refused_for(broken, "windows-x64", nobody, "JAGE Hub.exe is no Windows program"));
    JAGE_CHECK(p::remove_file(p::join(broken, "JAGE Hub.exe")) && refused_for(broken, "windows-x64", nobody, "holds no JAGE Hub.exe"));
    // Windows alone, and only while no publisher is named
    JAGE_CHECK(refused_for(mac_folder(tmp, "mac"), "macos-arm64", nobody, "is for a Windows Hub alone"));
    JAGE_CHECK(refused_for(win, "linux-x64", nobody, "is for a Windows Hub alone"));
    h::ReleaseInputs in;
    in.windows_identity = vendor().windows_identity;
    JAGE_CHECK(refused_for(win, "windows-x64", in, "a release whose publisher is named is signed"));
    in = {};
    in.timestamp_url = vendor().timestamp_url;
    JAGE_CHECK(refused_for(win, "windows-x64", in, "a release whose publisher is named is signed"));
    in = {};
    in.windows_key = vendor().windows_key;
    JAGE_CHECK(refused_for(win, "windows-x64", in, "a release whose publisher is named is signed"));
}
