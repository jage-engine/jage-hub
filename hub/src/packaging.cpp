#include "packaging.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include "code_files.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/build/zip.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"

namespace jage::hub {

namespace {

namespace cs = build::codesign;

std::string env(std::string_view name) {
    std::string v;
    return platform::get_env(name, v) ? v : std::string();
}

std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return out;
}

bool hex_digits(std::string_view s, std::size_t n) {
    return s.size() == n && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); });
}

bool team_form(std::string_view s) {
    return s.size() == 10 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'); });
}

bool stand_in(std::string_view identity) { return identity == cs::kAdHoc || identity == cs::kDryRun; }

std::string quoted(std::string_view s) { return "\"" + std::string(s) + "\""; }

std::string short_key(std::string_view key) { return key.empty() ? std::string("none") : std::string(key.substr(0, 16)) + "..."; }

std::string last_line(std::string_view text) {
    std::string t(text);
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
    const std::size_t at = t.find_last_of('\n');
    return at == std::string::npos ? t : t.substr(at + 1);
}

bool vendor_refusal(SignResult& out, std::string& error, std::string text) {
    out.refused_vendor = true;
    error = std::move(text);
    return false;
}

std::vector<std::uint8_t> from_hex(std::string_view hex) {
    std::vector<std::uint8_t> out;
    const auto nibble = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (std::size_t k = 0; k + 1 < hex.size(); k += 2) {
        const int hi = nibble(hex[k]), lo = nibble(hex[k + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
    }
    return out;
}

// notarytool's history with the profile: it reads the keychain item and signs in to Apple's notary service, and submits nothing
bool notary_profile_answers(std::string_view profile, std::string& error) {
    const std::array<std::string, 6> args{"notarytool", "history", "--keychain-profile", std::string(profile), "--output-format", "json"};
    cs::detail::ToolRun r;
    if (!cs::detail::start("notarytool", "/usr/bin/xcrun", args, r, error, 120)) return false;
    if (r.exit_code == 0) return true;
    error = "the notary profile " + quoted(profile) + " does not sign in to Apple's notary service (xcrun notarytool history, exit " + std::to_string(r.exit_code) +
            "): " + last_line(r.output);
    return false;
}

// the certificate of the signer's store with its code signing use and its chain built in the machine's context, one tab-separated line
bool read_windows_certificate(std::string_view thumbprint, WindowsCertificate& out, std::string& error) {
    out = WindowsCertificate{};
    if (!hex_digits(thumbprint, 40)) { error = "no SHA-1 thumbprint: " + std::string(thumbprint); return false; }
    std::string root;
    if (!platform::get_env("SystemRoot", root) || root.empty()) { error = "SystemRoot is not set: powershell.exe is found in its System32 folder"; return false; }
    const std::string tool = platform::join(root, "System32/WindowsPowerShell/v1.0/powershell.exe");
    const std::string script =
        "$want = '" + std::string(thumbprint) + "'; $c = Get-ChildItem Cert:\\CurrentUser\\My | Where-Object { $_.Thumbprint -eq $want } | Select-Object -First 1; if (-not $c) { exit 0 }; "
        "$eku = [int](@($c.EnhancedKeyUsageList | Where-Object { $_.ObjectId -eq '1.3.6.1.5.5.7.3.3' }).Count -gt 0); "
        "$m = New-Object System.Security.Cryptography.X509Certificates.X509Chain($true); $m.ChainPolicy.RevocationMode = 'NoCheck'; $built = $m.Build($c); "
        "$n = $m.ChainElements.Count; $top = if ($n -gt 0) { $m.ChainElements[$n - 1].Certificate } else { $c }; "
        "$self = [int]($top.Thumbprint -eq $c.Thumbprint); $machine = [int]($built -and $n -gt 1); "
        "@($eku, $self, $machine, $c.Thumbprint, $c.GetNameInfo('SimpleName', $false), $c.GetNameInfo('SimpleName', $true), "
        "[BitConverter]::ToString($c.RawData).Replace('-', '')) -join [char]9";
    const std::array<std::string, 4> args{"-NoProfile", "-NonInteractive", "-Command", script};
    cs::detail::ToolRun r;
    if (!cs::detail::start("powershell", tool, args, r, error, 60)) return false;
    if (r.exit_code != 0) { error = "the certificate query of Cert:\\CurrentUser\\My failed: " + last_line(r.output); return false; }
    const std::string line = last_line(r.stdout_text);
    if (line.empty()) return true;
    if (!parse_windows_certificate(line, out)) { error = "the certificate " + std::string(thumbprint) + " could not be read from Cert:\\CurrentUser\\My"; return false; }
    return true;
}

bool sign_one(const SignTools& t, const cs::Request& q, std::string_view rel, SignResult& out, std::string& error) {
    SignedFile f{std::string(rel), q.kind, {}};
    if (!t.sign(q, f.report, error)) { error = std::string(rel) + ": " + error; return false; }
    out.files.push_back(std::move(f));
    return true;
}

// Apple's notary service for a bundle (zipped by the component) or an image, the ticket stapled; a dry run submits nothing
bool notarize(const SignTools& t, std::string_view path, std::string_view profile, cs::Report& report, std::string& error) {
    cs::Report n;
    if (!t.notarize(path, profile, n, error)) return false;
    if (!n.skipped.empty()) report.skipped = n.skipped;
    report.steps.insert(report.steps.end(), n.steps.begin(), n.steps.end());
    return true;
}

// the stapled container verified as a whole; its report is what the file carries and what a release is judged by
bool verified(const SignTools& t, std::string_view rel, const std::string& path, cs::Kind kind, cs::Report& report, std::string& error) {
    cs::Report checked;
    if (!t.verify(path, kind, checked, error)) { error = std::string(rel) + " does not verify after signing: " + error; return false; }
    checked.mode = report.mode;
    checked.skipped = report.skipped;
    checked.steps = report.steps;
    checked.steps.push_back("verify " + path);
    report = std::move(checked);
    return true;
}

// macOS release: the identity is the team's Developer ID Application and the notary profile signs in, before anything is signed
bool apple_signer(const ReleaseInputs& in, const SignTools& t, std::string& identity, SignResult& out, std::string& error) {
    std::vector<cs::Report> listed;
    if (!t.identities(cs::Kind::AppleBundle, listed, error)) return false;
    cs::Report chosen;
    std::string why;
    if (!judge_apple_identity(listed, in.apple_identity, in.team, chosen, why)) return vendor_refusal(out, error, why);
    if (!t.notary_profile(in.notary_profile, why)) return vendor_refusal(out, error, why);
    identity = chosen.digest.empty() ? chosen.signer : chosen.digest;
    return true;
}

// the launcher nested in the bundle: the vendor's team and a secure timestamp of its own, not only the outer seal over its hash
bool judge_bundle_launcher(const std::string& root, const ReleaseInputs& in, const SignTools& t, std::string& error) {
    const std::string rel = std::string(build::kHubBundle) + "/" + std::string(kBundleLauncher);
    cs::Report r;
    std::string why;
    if (!t.verify(platform::join(root, rel), cs::Kind::AppleCode, r, why)) { error = rel + " carries no valid signature: " + why; return false; }
    if (!judge_release_signature(cs::Kind::AppleCode, r, in, why)) { error = rel + ": " + why; return false; }
    return true;
}

bool sign_macos_root(const std::string& root, bool dry_run, const ReleaseInputs& in, const SignTools& t, SignResult& out, std::string& error) {
    std::vector<std::string> pe;
    if (!check_install_folder(root, "macos", pe, error)) return false;
    cs::Request q;
    q.kind = cs::Kind::AppleBundle;
    q.path = platform::join(root, std::string(build::kHubBundle));
    q.apple.hardened = true;
    q.apple.timestamp = true;
    q.apple.identifier = std::string(kBundleIdentifier);
    q.apple.nested = {std::string(kBundleLauncher)};
    q.identity = std::string(cs::kDryRun);
    if (!dry_run && !apple_signer(in, t, q.identity, out, error)) return false;
    if (!sign_one(t, q, build::kHubBundle, out, error)) return false;
    cs::Report& report = out.files.back().report;
    if (!notarize(t, q.path, dry_run ? cs::kDryRun : std::string_view(in.notary_profile), report, error)) { error = std::string(build::kHubBundle) + ": " + error; return false; }
    if (!verified(t, build::kHubBundle, q.path, q.kind, report, error)) return false;
    std::string why;
    if (!dry_run && !judge_release_signature(q.kind, report, in, why)) return vendor_refusal(out, error, std::string(build::kHubBundle) + ": " + why);
    if (!dry_run && !judge_bundle_launcher(root, in, t, why)) return vendor_refusal(out, error, why);
    return true;
}

bool sign_image(const std::string& image, bool dry_run, const ReleaseInputs& in, const SignTools& t, SignResult& out, std::string& error) {
    cs::Request q;
    q.kind = cs::Kind::AppleDiskImage;
    q.path = image;
    q.apple.hardened = false;
    q.apple.timestamp = true;
    q.identity = std::string(cs::kDryRun);
    const std::string rel(platform::file_name(image));
    if (!dry_run && !apple_signer(in, t, q.identity, out, error)) return false;
    if (!sign_one(t, q, rel, out, error)) return false;
    cs::Report& report = out.files.back().report;
    if (!notarize(t, image, dry_run ? cs::kDryRun : std::string_view(in.notary_profile), report, error)) { error = rel + ": " + error; return false; }
    if (!verified(t, rel, image, q.kind, report, error)) return false;
    std::string why;
    if (!dry_run && !judge_release_signature(q.kind, report, in, why)) return vendor_refusal(out, error, rel + ": " + why);
    return true;
}

bool sign_windows_files(const std::string& root, const std::vector<std::string>& pe, bool dry_run, const ReleaseInputs& in, const SignTools& t, SignResult& out, std::string& error) {
    if (!dry_run) {
        WindowsCertificate c;
        std::string why;
        if (!t.windows_certificate(std::string_view(in.windows_identity).substr(std::string_view("thumbprint:").size()), c, error)) return false;
        if (!judge_windows_certificate(c, in.windows_key, why)) return vendor_refusal(out, error, why);
    }
    for (const std::string& rel : pe) {
        cs::Request q;
        q.kind = cs::Kind::WindowsImage;
        q.path = platform::join(root, rel);
        q.identity = dry_run ? std::string(cs::kDryRun) : in.windows_identity;
        q.windows.timestamp = !dry_run;
        q.windows.timestamp_url = dry_run ? std::string() : in.timestamp_url;
        if (!sign_one(t, q, rel, out, error)) return false;
        std::string why;
        if (!dry_run && !judge_release_signature(q.kind, out.files.back().report, in, why)) return vendor_refusal(out, error, rel + ": " + why);
    }
    return true;
}

bool sign_windows_root(const std::string& root, bool dry_run, const ReleaseInputs& in, const SignTools& t, SignResult& out, std::string& error) {
    std::vector<std::string> pe;
    if (!check_install_folder(root, "windows", pe, error)) return false;
    return sign_windows_files(root, pe, dry_run, in, t, out, error);
}

bool safe_relative(std::string_view rel) {
    if (rel.empty() || rel.front() == '/' || rel.find('\\') != std::string_view::npos || rel.find(':') != std::string_view::npos) return false;
    std::size_t start = 0;
    while (start <= rel.size()) {
        const std::size_t end = std::min(rel.find('/', start), rel.size());
        const std::string_view part = rel.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    return true;
}

}  // namespace

ReleaseInputs release_inputs_from_environment() {
    ReleaseInputs in;
    in.apple_identity = env(cs::identity_variable(cs::Kind::AppleBundle));
    in.notary_profile = env(cs::notary_profile_variable());
    in.team = env(kAppleTeamVariable);
    in.windows_identity = env(cs::identity_variable(cs::Kind::WindowsImage));
    in.timestamp_url = env(kTimestampVariable);
    in.windows_key = lower(env(kWindowsSignerKeyVariable));
    return in;
}

SignTools system_sign_tools() {
    SignTools t;
    t.sign = [](const cs::Request& q, cs::Report& r, std::string& e) { return cs::sign(q, r, e); };
    t.verify = [](std::string_view p, cs::Kind k, cs::Report& r, std::string& e) { return cs::verify(p, k, r, e); };
    t.notarize = [](std::string_view c, std::string_view p, cs::Report& r, std::string& e) { return cs::notarize(c, p, r, e); };
    t.identities = [](cs::Kind k, std::vector<cs::Report>& l, std::string& e) { return cs::identities(k, l, e); };
    t.notary_profile = notary_profile_answers;
    t.windows_certificate = read_windows_certificate;
    return t;
}

bool judge_release_inputs(std::string_view system, const ReleaseInputs& in, std::string& error) {
    const std::string apple(cs::identity_variable(cs::Kind::AppleBundle)), windows(cs::identity_variable(cs::Kind::WindowsImage)), notary(cs::notary_profile_variable());
    if (system.starts_with("macos")) {
        if (in.apple_identity.empty()) { error = "no signing identity: set " + apple + " to the release's Developer ID Application identity, or sign the dry run with --dry-run"; return false; }
        if (stand_in(in.apple_identity)) { error = apple + " is " + quoted(in.apple_identity) + ", the dry run's stand-in that signs ad hoc: a release is signed by a Developer ID Application identity"; return false; }
        if (in.notary_profile.empty()) { error = "no notary profile: set " + notary + " to the keychain item notarytool store-credentials made, or sign the dry run"; return false; }
        if (in.notary_profile == cs::kDryRun) { error = notary + " is \"dry-run\", which submits nothing: a release is notarised by Apple"; return false; }
        if (!team_form(in.team)) { error = std::string(kAppleTeamVariable) + " names no Apple team (ten capitals and digits): the release's signer is compared with it"; return false; }
    }
    if (system.starts_with("windows")) {
        if (in.windows_identity.empty()) { error = "no signing identity: set " + windows + " to thumbprint:<SHA-1> of the vendor's code signing certificate, or sign the dry run with --dry-run"; return false; }
        if (in.windows_identity == cs::kDryRun) { error = windows + " is \"dry-run\", the job's self-signed certificate: a release is signed by the vendor's code signing certificate"; return false; }
        if (!in.windows_identity.starts_with("thumbprint:") || !hex_digits(std::string_view(in.windows_identity).substr(11), 40)) {
            error = windows + " is no thumbprint:<40 hex digits> of a certificate in the signer's Cert:\\CurrentUser\\My";
            return false;
        }
        if (in.timestamp_url.empty()) { error = "no timestamp server: set " + std::string(kTimestampVariable) + " to the RFC 3161 server of the certificate's vendor"; return false; }
        if (!hex_digits(in.windows_key, 64)) { error = std::string(kWindowsSignerKeyVariable) + " names no SHA-256 of the vendor's public key (64 hex digits): the release's signer is compared with it"; return false; }
    }
    return true;
}

bool judge_apple_identity(const std::vector<cs::Report>& listed, std::string_view wanted, std::string_view team, cs::Report& chosen, std::string& error) {
    const std::vector<cs::Report> hits = cs::match_identity(listed, wanted);
    if (hits.size() != 1) {
        error = hits.empty() ? "no identity of this Mac's keychains matches " + std::string(cs::identity_variable(cs::Kind::AppleBundle)) + " (" + std::to_string(listed.size()) +
                                   " listed by security find-identity -v -p codesigning)"
                             : std::string(cs::identity_variable(cs::Kind::AppleBundle)) + " matches " + std::to_string(hits.size()) + " identities: name one by its SHA-1";
        return false;
    }
    chosen = hits.front();
    if (!chosen.signer.starts_with(kDeveloperId)) { error = "the identity " + quoted(chosen.signer) + " is no Developer ID Application identity: a release is signed by one"; return false; }
    if (chosen.team != team) {
        error = "the identity " + quoted(chosen.signer) + " is of the team " + (chosen.team.empty() ? std::string("none") : chosen.team) + ", the release's team " +
                std::string(kAppleTeamVariable) + " is " + std::string(team);
        return false;
    }
    return true;
}

bool judge_windows_certificate(const WindowsCertificate& c, std::string_view key, std::string& error) {
    if (c.thumbprint.empty()) { error = "the certificate " + std::string(cs::identity_variable(cs::Kind::WindowsImage)) + " names is not in this user's Cert:\\CurrentUser\\My"; return false; }
    if (c.subject == kDryRunSubject) {
        error = "the certificate is the dry run's CN=" + c.subject + ": a release is signed by the vendor's certificate";
        return false;
    }
    if (!c.code_signing) { error = "the certificate " + quoted(c.subject) + " carries no code signing use"; return false; }
    if (c.self_signed) { error = "the certificate " + quoted(c.subject) + " is self-signed: a release is signed by a certificate a certification authority issued"; return false; }
    if (!c.machine_chain) { error = "the certificate " + quoted(c.subject) + " does not chain to a root of the machine's store (Cert:\\LocalMachine\\Root)"; return false; }
    if (lower(c.key) != lower(key)) {
        error = "the certificate " + quoted(c.subject) + " has the key " + short_key(c.key) + ", the vendor's " + std::string(kWindowsSignerKeyVariable) + " is " + short_key(key);
        return false;
    }
    return true;
}

bool parse_windows_certificate(std::string_view line, WindowsCertificate& out) {
    std::vector<std::string_view> f;
    while (true) {
        const std::size_t tab = line.find('\t');
        f.push_back(line.substr(0, tab));
        if (tab == std::string_view::npos) break;
        line.remove_prefix(tab + 1);
    }
    if (f.size() != 7 || !hex_digits(f[3], 40)) return false;
    const auto flag = [](std::string_view v) { return v == "1"; };
    out.code_signing = flag(f[0]);
    out.self_signed = flag(f[1]);
    out.machine_chain = flag(f[2]);
    out.thumbprint = std::string(f[3]);
    out.subject = std::string(f[4]);
    out.issuer = std::string(f[5]);
    std::string der(f[6]);
    while (!der.empty() && (der.back() == '\r' || der.back() == ' ')) der.pop_back();
    out.key = cs::detail::public_key_sha256(from_hex(der));
    return !out.key.empty();
}

bool judge_release_signature(cs::Kind kind, const cs::Report& r, const ReleaseInputs& vendor, std::string& error) {
    const std::string by = r.signer.empty() ? std::string("no one named") : r.signer;
    if (r.mode != cs::Mode::Release) { error = "signed in the mode " + std::string(cs::mode_name(r.mode)) + ": a release is the vendor's signature"; return false; }
    if (kind == cs::Kind::WindowsImage) {
        if (r.signer.empty() || r.signer == kDryRunSubject) { error = "signed by " + by + ": a release carries the vendor's Authenticode signature"; return false; }
        if (r.issuer.empty() || r.issuer == r.signer) { error = "signed by " + by + " with a self-signed certificate: a release's certificate is issued by a certification authority"; return false; }
        if (r.key.empty() || lower(r.key) != lower(vendor.windows_key)) {
            error = "signed by " + by + " with the key " + short_key(r.key) + ", the vendor's " + std::string(kWindowsSignerKeyVariable) + " is " + short_key(vendor.windows_key);
            return false;
        }
        if (!r.timestamped) { error = "its signature carries no RFC 3161 timestamp"; return false; }
        return true;
    }
    if (!r.signer.starts_with(kDeveloperId)) { error = "signed by " + by + ": a release carries a Developer ID Application signature"; return false; }
    if (vendor.team.empty() || r.team != vendor.team) {
        error = "signed by the team " + (r.team.empty() ? std::string("none") : r.team) + ", the release's team " + std::string(kAppleTeamVariable) + " is " +
                (vendor.team.empty() ? std::string("not set") : vendor.team);
        return false;
    }
    if (!r.timestamped) { error = "its signature carries no secure timestamp"; return false; }
    if (kind != cs::Kind::AppleCode && !r.notarized) { error = "Gatekeeper does not assess it as notarised Developer ID"; return false; }
    if (kind != cs::Kind::AppleCode && !r.stapled) { error = "its notarisation ticket is not stapled"; return false; }
    return true;
}

std::string folder_system(std::string_view root_view) {
    const std::string root(root_view);
    if (platform::exists(platform::join(root, std::string(build::kHubBundle)))) return "macos";
    if (platform::exists(platform::join(root, "JAGE Hub.exe")) || platform::exists(platform::join(root, "bin/jage-hub.exe"))) return "windows";
    return "linux";
}

bool check_vendor_folder(std::string_view folder_view, std::string_view system, const ReleaseInputs& vendor, const SignTools& tools, std::string& note, std::string& error) {
    const std::string folder(folder_view);
    const bool macos = system.starts_with("macos"), windows = system.starts_with("windows");
    if (!macos && !windows) {
        note = std::string(system) + " carries no platform signature: the archive's Hub key signature is the proof";
        return true;
    }
    if (macos && !team_form(vendor.team)) { error = std::string(kAppleTeamVariable) + " is not set: the release's signer is compared with the vendor's team"; return false; }
    if (windows && !hex_digits(vendor.windows_key, 64)) { error = std::string(kWindowsSignerKeyVariable) + " is not set: the release's signer is compared with the vendor's key"; return false; }
    std::vector<std::string> pe;
    if (!check_install_folder(folder, system, pe, error)) return false;
    std::string why;
    if (macos) {
        cs::Report r;
        if (!tools.verify(platform::join(folder, std::string(build::kHubBundle)), cs::Kind::AppleBundle, r, why)) { error = std::string(build::kHubBundle) + " carries no valid signature: " + why; return false; }
        if (!judge_release_signature(cs::Kind::AppleBundle, r, vendor, why)) { error = std::string(build::kHubBundle) + ": " + why; return false; }
        if (!judge_bundle_launcher(folder, vendor, tools, error)) return false;
        note = std::string(build::kHubBundle) + " signed by " + r.signer + ", notarised and stapled";
        return true;
    }
    if (pe.empty()) { error = folder + " holds no Windows program"; return false; }
    std::string signer;
    for (const std::string& rel : pe) {
        cs::Report r;
        if (!tools.verify(platform::join(folder, rel), cs::Kind::WindowsImage, r, why)) { error = rel + " carries no valid Authenticode signature: " + why; return false; }
        if (!judge_release_signature(cs::Kind::WindowsImage, r, vendor, why)) { error = rel + ": " + why; return false; }
        signer = r.signer;
    }
    note = std::to_string(pe.size()) + " Windows programs signed by " + signer + " with a timestamp";
    return true;
}

bool check_unsigned_folder(std::string_view folder_view, std::string_view system, const ReleaseInputs& vendor, std::string& note, std::string& error) {
    const std::string folder(folder_view), option(kWithoutPublisher);
    if (!system.starts_with("windows")) {
        error = option + " is for a Windows Hub alone: " + (system.starts_with("macos") ? "a macOS release carries the Developer ID and Apple's ticket" : std::string(system) + " carries no platform signature");
        return false;
    }
    for (const auto& [name, value] : {std::pair<std::string_view, std::string_view>{cs::identity_variable(cs::Kind::WindowsImage), vendor.windows_identity}, {kTimestampVariable, vendor.timestamp_url},
                                      {kWindowsSignerKeyVariable, vendor.windows_key}})
        if (!value.empty()) { error = std::string(name) + " is set: a release whose publisher is named is signed, not packed with " + option; return false; }
    std::vector<std::string> pe;
    if (!check_install_folder(folder, system, pe, error)) return false;
    if (pe.empty()) { error = folder + " holds no Windows program"; return false; }
    for (const std::string& rel : pe) {
        const PeSignature s = pe_signature(platform::join(folder, rel));
        if (s == PeSignature::NoProgram) { error = rel + " is no Windows program whose signature can be read"; return false; }
        if (s == PeSignature::Present) { error = rel + " carries a signature: " + option + " takes only programs without any"; return false; }
    }
    note = std::to_string(pe.size()) + " Windows programs without a publisher's signature, packed on purpose";
    return true;
}

namespace {

// an archive's signature and files verified, then its files below `folder` as an install folder
bool unpack_verified(const std::string& archive, const std::string& folder, build::HubManifest& m, std::string& error) {
    build::ZipTree tree;
    const std::string prefix = std::string(build::kHubFolder) + "/";
    if (!tree.open(archive, prefix, error)) return false;
    for (const build::ExportFile& f : m.files) {
        if (!f.path.starts_with(prefix) || !safe_relative(std::string_view(f.path).substr(prefix.size()))) { error = archive + " names the file " + f.path + ", which no install folder holds"; return false; }
        const std::string rel = f.path.substr(prefix.size()), dest = platform::join(folder, rel);
        std::vector<std::uint8_t> bytes;
        if (!tree.read(rel, bytes) || !platform::create_directories(std::string(platform::parent_path(dest))) || !platform::write_file(dest, bytes) ||
            (f.executable && !platform::set_executable(dest))) {
            error = "cannot unpack " + f.path + " of " + archive + " for its signature check";
            return false;
        }
    }
    return true;
}

bool read_verified(const std::string& archive, build::HubManifest& m, std::string& error) {
    std::string key;
    std::vector<std::string> mismatches;
    if (!build::verify_hub_archive(archive, m, key, mismatches, error)) return false;
    if (!mismatches.empty()) { error = archive + " does not match its signed manifest (" + mismatches.front() + ")"; return false; }
    return true;
}

}  // namespace

bool check_sealed(std::string_view archive_view, std::string_view running_system, const ReleaseInputs& vendor, const SignTools& tools, std::string& note, std::string& error) {
    const std::string archive(archive_view);
    build::HubManifest m;
    if (!read_verified(archive, m, error)) return false;
    const bool macos = m.system.starts_with("macos"), windows = m.system.starts_with("windows");
    platform::ScopedTempDir tmp("hub-seal-check", true, platform::kTempPrefix, false);
    if (!macos && !windows) return check_vendor_folder(archive, m.system, vendor, tools, note, error);
    if (!unpack_verified(archive, tmp.path(), m, error)) return false;
    if (windows) return check_unsigned_folder(tmp.path(), m.system, vendor, note, error);
    if (running_system.starts_with("macos")) return check_vendor_folder(tmp.path(), m.system, vendor, tools, note, error);
    std::vector<std::string> pe;
    if (!check_install_folder(tmp.path(), m.system, pe, error)) return false;
    note = m.system + " carries Apple's signature, which every Mac compares before it takes the update";
    return true;
}

bool check_publishable(std::string_view archive_view, std::string_view running_system, const ReleaseInputs& vendor, const SignTools& tools, std::string& note, std::string& error) {
    const std::string archive(archive_view);
    build::HubManifest m;
    if (!read_verified(archive, m, error)) return false;
    const bool macos = m.system.starts_with("macos"), windows = m.system.starts_with("windows");
    if (!macos && !windows) return check_vendor_folder(archive, m.system, vendor, tools, note, error);
    if (!running_system.starts_with(macos ? "macos" : "windows")) {
        error = archive + " is a JAGE Hub for " + m.system + ": it is published on " + (macos ? "a Mac" : "Windows") + ", where its platform signature is verified before a listing names it";
        return false;
    }
    platform::ScopedTempDir tmp("hub-publish-check", true, platform::kTempPrefix, false);
    return unpack_verified(archive, tmp.path(), m, error) && check_vendor_folder(tmp.path(), m.system, vendor, tools, note, error);
}

bool check_install_folder(std::string_view root_view, std::string_view system, std::vector<std::string>& pe, std::string& error) {
    pe.clear();
    const std::string root(root_view);
    std::vector<TreeEntry> entries;
    if (!platform::is_directory(root) || !walk(root, {}, entries)) { error = "cannot list the install folder " + root; return false; }
    const bool macos = system.starts_with("macos"), windows = system.starts_with("windows");
    const std::string sealed = std::string(build::kHubBundle) + "/";
    if (macos)
        for (const std::string& needed : {std::string(build::kHubBundleProgram), std::string(build::kHubBundle) + "/" + std::string(kBundleLauncher)})
            if (!platform::exists(platform::join(root, needed))) { error = root + " holds no " + needed; return false; }
    if (windows)
        for (const std::string_view needed : {std::string_view("JAGE Hub.exe"), std::string_view("bin/jage-hub.exe"), kWindowsLaunchers[0], kWindowsLaunchers[1], kWindowsHubLauncher})
            if (!platform::exists(platform::join(root, needed))) { error = root + " holds no " + std::string(needed); return false; }
    for (const TreeEntry& e : entries) {
        const std::string path = platform::join(root, e.rel);
        if (e.link) { error = root + " holds the link " + e.rel + ": a package carries files only, and its links are made when it is installed"; return false; }
        if (macos && !e.rel.starts_with(sealed) && (platform::is_executable(path) || mach_o(head_of(path)))) {
            error = root + " holds " + e.rel + ", code outside " + std::string(build::kHubBundle) + " that no vendor signature would seal";
            return false;
        }
        if (windows && (pe_name(e.rel) || pe_head(head_of(path)))) pe.push_back(e.rel);
    }
    return true;
}

bool sign_hub(std::string_view path_view, std::string_view system, bool dry_run, const ReleaseInputs& in, const SignTools& tools, SignResult& out, std::string& error) {
    out = SignResult{};
    out.system = std::string(system);
    out.dry_run = dry_run;
    std::string why;
    if (!dry_run && !judge_release_inputs(system, in, why)) return vendor_refusal(out, error, why);
    const std::string path = platform::normalize(std::string(path_view));
    if (system.starts_with("macos")) {
        if (!platform::is_directory(path) && platform::extension(path) == ".dmg") return sign_image(path, dry_run, in, tools, out, error);
        if (!platform::is_directory(path)) { error = path + " is neither an install folder nor a disk image (.dmg)"; return false; }
        return sign_macos_root(path, dry_run, in, tools, out, error);
    }
    // the Windows setup program is signed as the programs are
    if (system.starts_with("windows") && platform::is_regular_file(path) && platform::extension(path) == ".exe")
        return sign_windows_files(std::string(platform::parent_path(path)), {std::string(platform::file_name(path))}, dry_run, in, tools, out, error);
    if (!platform::is_directory(path)) { error = path + " is no install folder"; return false; }
    if (system.starts_with("windows")) return sign_windows_root(path, dry_run, in, tools, out, error);
    std::vector<std::string> pe;
    if (!check_install_folder(path, system, pe, error)) return false;
    out.note = std::string(system) + " carries no platform signature: the archive's Hub key signature is the proof";
    return true;
}

bool sign_hub(std::string_view path, std::string_view system, bool dry_run, SignResult& out, std::string& error) {
    return sign_hub(path, system, dry_run, release_inputs_from_environment(), system_sign_tools(), out, error);
}

}  // namespace jage::hub
