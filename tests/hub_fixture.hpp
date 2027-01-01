#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "jage/build/hub_package.hpp"
#include "jage/build/pack.hpp"

namespace hubtest {

// A test key of the kind hub: the seed is one hex digit 64 times. Test builds trust such keys through JAGE_HUB_TEST_KEYS only.
[[nodiscard]] jage::build::SigningKey test_key(char digit);

// Environment variables set for a test's life and put back afterwards.
class Env {
public:
    Env() = default;
    ~Env();
    Env(const Env&) = delete;
    Env& operator=(const Env&) = delete;
    void set(const std::string& name, const std::string& value);
private:
    std::vector<std::pair<std::string, std::pair<bool, std::string>>> saved_;
};

// A file a fixture release carries besides its program: its path below hub/, its bytes, its executable bit.
struct ExtraFile {
    std::string path, bytes;
    bool executable = false;
};
// The bytes of bin/jage-hub-launcher.exe in a Windows release.
inline constexpr std::string_view kHubLauncherText = "MZ the Hub launcher\n";
// How a release lays out its programs: bin/jage-hub, a macOS bundle with its launcher, or the Windows programs with their launchers.
enum class Layout : unsigned char { Bin, Bundle, Windows };

// One JAGE Hub release as a fixture archive: its program is `program`'s bytes (a text when empty) with `cfg` beside bin/jage-hub.
struct Release {
    std::string version, commit, system;
    std::string channel = "stable";
    std::string program, cfg;
    Layout layout = Layout::Bin;
    std::vector<ExtraFile> extra;
    std::vector<std::string> keys;  // the trusted keys its manifest lists; empty: the signer's
    bool export_kind = false;       // the manifest of an export package in place of the kind hub
    bool tamper = false;            // a file's bytes differ from what the signed manifest names
    std::string bundle_identifier = "io.jage.hub", bundle_version;  // what the Info.plist of Layout::Bundle says; the version empty: `version`
    bool without_signature = false;  // the signature file is empty, as in the archive a download carries
};
[[nodiscard]] Release release_of(std::string version, std::string commit, std::string system);
// Writes the archive below `<feed>/hub/` (its name as the library names it) signed with `signer`, and returns its listing entry.
[[nodiscard]] bool add_release(const std::string& feed, const Release& r, const jage::build::SigningKey& signer, std::uint64_t sequence, bool bridge,
                               jage::build::HubListingEntry& out);
// The archive alone, written to `file`.
[[nodiscard]] bool write_release(const std::string& file, const Release& r, const jage::build::SigningKey& signer);
// <feed>/hub/hub.json with `entries` and hub.sig with one line per signer.
[[nodiscard]] bool write_listing(const std::string& feed, const std::vector<jage::build::HubListingEntry>& entries, std::uint64_t generation, std::int64_t expires,
                                 const std::vector<jage::build::SigningKey>& signers);
// The listing's text as write_listing writes it, and a signature line of it.
[[nodiscard]] std::string listing_text(const std::vector<jage::build::HubListingEntry>& entries, std::uint64_t generation, std::int64_t expires);
[[nodiscard]] std::string signature_line(const jage::build::SigningKey& key, std::string_view text);
[[nodiscard]] std::int64_t unix_now();
// The headers of a 64-bit Windows program alone; `certificate_bytes` of its certificate table, 0 for a program nobody signed.
[[nodiscard]] std::string windows_program(std::uint32_t certificate_bytes = 0);

}  // namespace hubtest
