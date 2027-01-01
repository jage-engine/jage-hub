#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "jage/build/codesign.hpp"

// JAGE Hub's vendor signature per system through the engine's signing component (docs/development.md "Packaging").
namespace jage::hub {

inline constexpr std::string_view kBundleIdentifier = "io.jage.hub";
// The engine's launcher in the bundle, nested code signed before the bundle with the same identity and flags.
inline constexpr std::string_view kBundleLauncher = "Contents/MacOS/" JAGE_HUB_LAUNCHER_NAME;
// The launcher of a Windows install folder, beside each program.
inline constexpr std::string_view kWindowsLaunchers[] = {JAGE_HUB_LAUNCHER_NAME ".exe", "bin/" JAGE_HUB_LAUNCHER_NAME ".exe"};
// The launcher copied to <home>/hub/current/JAGE Hub.exe, which the Start menu and uninstall entries name.
inline constexpr std::string_view kWindowsHubLauncher = "bin/jage-hub-launcher.exe";
inline constexpr std::string_view kUnsignedMark = "-unsigned";  // a label in the name of every dry-run archive and image; publish judges the signatures
inline constexpr std::string_view kWithoutPublisher = "--without-publisher-signature";
inline constexpr std::string_view kWithoutHubKey = "--without-hub-signature";  // no key is read: the download carries the archive, and hub seal signs it after the release
inline constexpr std::string_view kTimestampVariable = "JAGE_WINDOWS_TIMESTAMP_URL";
inline constexpr std::string_view kAppleTeamVariable = "JAGE_APPLE_TEAM_ID";
inline constexpr std::string_view kWindowsSignerKeyVariable = "JAGE_WINDOWS_SIGNER_KEY";
inline constexpr std::string_view kDryRunSubject = "JAGE dry run";
inline constexpr std::string_view kDeveloperId = "Developer ID Application: ";

// What a release is signed with and by whom, as the environment names it; values are names, ids and fingerprints, never a credential.
struct ReleaseInputs {
    std::string apple_identity, notary_profile, team;              // JAGE_APPLE_SIGN_IDENTITY, JAGE_NOTARY_KEYCHAIN_PROFILE, JAGE_APPLE_TEAM_ID
    std::string windows_identity, timestamp_url, windows_key;     // JAGE_WINDOWS_SIGN, JAGE_WINDOWS_TIMESTAMP_URL, JAGE_WINDOWS_SIGNER_KEY
};
[[nodiscard]] ReleaseInputs release_inputs_from_environment();

// A certificate of the Windows signer's store as the release check reads it.
struct WindowsCertificate {
    std::string thumbprint, subject, issuer, key;  // key: SHA-256 of the DER SubjectPublicKeyInfo, as codesign::Report::key
    bool code_signing = false;                     // the code signing extended key use
    bool self_signed = true;                       // the chain ends at the certificate itself
    bool machine_chain = false;                    // the chain builds in the machine's context to a root of the machine's store
};

// The tools a signature takes; system_sign_tools() are the signing component's and the system's, the suite passes fixtures.
struct SignTools {
    std::function<bool(const build::codesign::Request&, build::codesign::Report&, std::string&)> sign;
    std::function<bool(std::string_view, build::codesign::Kind, build::codesign::Report&, std::string&)> verify;
    std::function<bool(std::string_view, std::string_view, build::codesign::Report&, std::string&)> notarize;
    std::function<bool(build::codesign::Kind, std::vector<build::codesign::Report>&, std::string&)> identities;
    std::function<bool(std::string_view, std::string&)> notary_profile;  // the profile authenticates with Apple's notary service; nothing submitted
    std::function<bool(std::string_view, WindowsCertificate&, std::string&)> windows_certificate;
};
[[nodiscard]] SignTools system_sign_tools();

struct SignedFile {
    std::string path;  // relative to what was signed
    build::codesign::Kind kind = build::codesign::Kind::AppleCode;
    build::codesign::Report report;
};
struct SignResult {
    std::string system;
    bool dry_run = false;
    bool refused_vendor = false;  // the identity or the signature made is not the vendor's release signature (exit 3)
    std::vector<SignedFile> files;
    std::string note;  // why nothing was signed (Linux)
};

// An install folder or a macOS disk image signed with the identities `in` names: a release checks who signs before it signs and judges
// what it made (refused_vendor on a mismatch); `dry_run` takes the dry-run identity and submits nothing.
[[nodiscard]] bool sign_hub(std::string_view path, std::string_view system, bool dry_run, const ReleaseInputs& in, const SignTools& tools, SignResult& out, std::string& error);
[[nodiscard]] bool sign_hub(std::string_view path, std::string_view system, bool dry_run, SignResult& out, std::string& error);
// The install folder's code for `system`: macOS nothing executable outside JAGE Hub.app, no link; `pe` lists the Windows PE files.
[[nodiscard]] bool check_install_folder(std::string_view root, std::string_view system, std::vector<std::string>& pe, std::string& error);

// The release's inputs before a tool runs: set, no stand-in ("-", "dry-run"), the vendor named (team, signer key).
[[nodiscard]] bool judge_release_inputs(std::string_view system, const ReleaseInputs& in, std::string& error);
// The Apple identity `wanted` names among `listed`: exactly one, a Developer ID Application identity of `team`, given back in `chosen`.
[[nodiscard]] bool judge_apple_identity(const std::vector<build::codesign::Report>& listed, std::string_view wanted, std::string_view team, build::codesign::Report& chosen,
                                        std::string& error);
// The Windows certificate: code signing, not self-signed, chained to a machine root, not the dry run's, the vendor's key.
[[nodiscard]] bool judge_windows_certificate(const WindowsCertificate& c, std::string_view key, std::string& error);
// The fields of a certificate line as system_sign_tools().windows_certificate reads them.
[[nodiscard]] bool parse_windows_certificate(std::string_view line, WindowsCertificate& out);
// A verified signature against the vendor's release: Developer ID of the team, timestamped, notarised and stapled; Windows the vendor's key,
// an issuer that is not the signer, timestamped.
[[nodiscard]] bool judge_release_signature(build::codesign::Kind kind, const build::codesign::Report& r, const ReleaseInputs& vendor, std::string& error);

// A folder of `system` whose code carries the vendor's release signature (macOS the bundle, Windows every PE); Linux carries none.
[[nodiscard]] bool check_vendor_folder(std::string_view folder, std::string_view system, const ReleaseInputs& vendor, const SignTools& tools, std::string& note, std::string& error);
// A Windows folder a release packs on purpose without a publisher's signature (hub pack --without-publisher-signature): Windows alone, no publisher
// named in `vendor`, and no program with a signature of any kind, so a folder somebody else or the dry run signed stays refused.
[[nodiscard]] bool check_unsigned_folder(std::string_view folder, std::string_view system, const ReleaseInputs& vendor, std::string& note, std::string& error);
// An archive for a feed: its Hub key signature over the manifest and every file, then the platform signature of its code, unpacked, by
// check_vendor_folder; a macOS or Windows archive is judged on its own system, where its signature can be read.
[[nodiscard]] bool check_publishable(std::string_view archive, std::string_view running_system, const ReleaseInputs& vendor, const SignTools& tools, std::string& note,
                                     std::string& error);
// An archive the signing step sealed for a feed: Linux carries no platform signature, a Windows program none of any publisher, and macOS has the Developer ID,
// judged by check_vendor_folder on a Mac and elsewhere by every Mac before it takes the update.
[[nodiscard]] bool check_sealed(std::string_view archive, std::string_view running_system, const ReleaseInputs& vendor, const SignTools& tools, std::string& note, std::string& error);
// The system an install folder is for, by its layout: macos, windows or linux.
[[nodiscard]] std::string folder_system(std::string_view root);

}  // namespace jage::hub
