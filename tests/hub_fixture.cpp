#include "hub_fixture.hpp"

#include <algorithm>
#include <span>
#include <utility>

#include "jage/build/export_package.hpp"
#include "jage/build/zip.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace p = jage::platform;
namespace j = jage::core::json;
namespace b = jage::build;

namespace hubtest {

namespace {

std::span<const std::uint8_t> bytes_of(std::string_view s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }
std::string hex(std::span<const std::uint8_t> data) { return jage::core::sha256(data).hex(); }

}  // namespace

b::SigningKey test_key(char digit) {
    b::SigningKey k;
    (void)b::SigningKey::from_hex(std::string(64, digit), k);
    return k;
}

Env::~Env() {
    for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) {
        if (it->second.first) (void)p::set_env(it->first, it->second.second);
        else (void)p::unset_env(it->first);
    }
}

void Env::set(const std::string& name, const std::string& value) {
    std::string old;
    const bool had = p::get_env(name, old);
    saved_.emplace_back(name, std::make_pair(had, old));
    (void)p::set_env(name, value);
}

Release release_of(std::string version, std::string commit, std::string system) {
    Release r;
    r.version = std::move(version);
    r.commit = std::move(commit);
    r.system = std::move(system);
    return r;
}

std::int64_t unix_now() { return p::wall_ns() / 1'000'000'000; }

std::string signature_line(const b::SigningKey& key, std::string_view text) { return key.sign_hex(bytes_of(text)) + " hub:" + b::hub_key_id(key.public_hex()) + "\n"; }

bool write_release(const std::string& file, const Release& r, const b::SigningKey& signer) {
    std::vector<std::uint8_t> program;
    if (r.program.empty()) {
        const std::string text = "not a program\n";
        program.assign(text.begin(), text.end());
    } else if (!p::read_file(r.program, program)) {
        return false;
    }
    std::vector<b::ZipEntry> files;
    const std::string mz = "MZ a program\n";
    switch (r.layout) {
        case Layout::Bin: files.push_back(b::ZipEntry{"hub/" + b::hub_program_name(), program, false, true}); break;
        case Layout::Bundle: {
            const std::string plist = "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>JAGE Hub</string><key>CFBundleIdentifier</key><string>" + r.bundle_identifier +
                                      "</string>\n\t<key>JageHubVersion</key>\n\t<string>" + (r.bundle_version.empty() ? r.version : r.bundle_version) + "</string></dict></plist>\n";
            files.push_back(b::ZipEntry{"hub/" + std::string(b::kHubBundleProgram), program, false, true});
            files.push_back(b::ZipEntry{"hub/JAGE Hub.app/Contents/Info.plist", std::vector<std::uint8_t>(plist.begin(), plist.end()), false, false});
            files.push_back(b::ZipEntry{"hub/JAGE Hub.app/Contents/MacOS/jage-launcher", program, false, true});
            break;
        }
        case Layout::Windows:
            files.push_back(b::ZipEntry{"hub/JAGE Hub.exe", std::vector<std::uint8_t>(mz.begin(), mz.end()), false, true});
            files.push_back(b::ZipEntry{"hub/bin/jage-hub.exe", std::vector<std::uint8_t>(mz.begin(), mz.end()), false, true});
            files.push_back(b::ZipEntry{"hub/jage-launcher.exe", std::vector<std::uint8_t>(mz.begin(), mz.end()), false, true});
            files.push_back(b::ZipEntry{"hub/bin/jage-launcher.exe", std::vector<std::uint8_t>(mz.begin(), mz.end()), false, true});
            files.push_back(b::ZipEntry{"hub/bin/jage-hub-launcher.exe", std::vector<std::uint8_t>(kHubLauncherText.begin(), kHubLauncherText.end()), false, true});
            break;
    }
    for (const ExtraFile& x : r.extra) files.push_back(b::ZipEntry{"hub/" + x.path, std::vector<std::uint8_t>(x.bytes.begin(), x.bytes.end()), false, x.executable});
    files.push_back(b::ZipEntry{"hub/bin/jage-hub.cfg", std::vector<std::uint8_t>(r.cfg.begin(), r.cfg.end()), false, false});
    const std::string readme = "JAGE Hub " + r.version + "\n";
    files.push_back(b::ZipEntry{"hub/share/jage-hub/readme.txt", std::vector<std::uint8_t>(readme.begin(), readme.end()), false, false});
    std::sort(files.begin(), files.end(), [](const b::ZipEntry& x, const b::ZipEntry& y) { return x.name < y.name; });
    b::HubManifest m;
    m.hub_version = r.version;
    m.hub_commit = r.commit;
    m.system = r.system;
    m.channel = r.channel;
    m.engine_version = "0.1.0-dev";
    m.engine_commit = "0ff3a47041d9";
    m.contract_min = 1;
    m.contract_max = 1;
    m.keys = r.keys.empty() ? std::vector<std::string>{signer.public_hex()} : r.keys;
    for (const b::ZipEntry& f : files) m.files.push_back(b::ExportFile{f.name, f.data.size(), hex(f.data), {}, f.executable});
    std::string manifest = b::write_hub_manifest(m);
    if (r.export_kind) {
        b::ExportManifest e;
        e.platform = "macos";
        e.engine_version = "0.1.0-dev";
        e.engine_commit = r.commit;
        e.access = "public";
        e.files = m.files;
        manifest = b::write_export_manifest(e);
    }
    if (r.tamper) files.back().data.push_back('!');
    const std::string sig = r.without_signature ? std::string() : signature_line(signer, manifest);
    std::vector<b::ZipEntry> entries;
    entries.push_back(b::ZipEntry{std::string(b::kArchiveNames.manifest), std::vector<std::uint8_t>(manifest.begin(), manifest.end()), false, false});
    entries.push_back(b::ZipEntry{std::string(b::kArchiveNames.signature), std::vector<std::uint8_t>(sig.begin(), sig.end()), false, false});
    for (b::ZipEntry& f : files) entries.push_back(std::move(f));
    std::vector<std::uint8_t> zip;
    std::string error;
    return b::write_zip(entries, zip, error) && p::create_directories(std::string(p::parent_path(file))) && p::write_file(file, zip);
}

bool add_release(const std::string& feed, const Release& r, const b::SigningKey& signer, std::uint64_t sequence, bool bridge, b::HubListingEntry& out) {
    b::HubManifest m;
    m.hub_version = r.version;
    m.hub_commit = r.commit;
    m.system = r.system;
    const std::string name = b::hub_file_name(m), file = p::join(p::join(feed, "hub"), name);
    std::vector<std::uint8_t> bytes;
    if (!write_release(file, r, signer) || !p::read_file(file, bytes)) return false;
    out = b::HubListingEntry{name, r.system, r.version, r.commit, r.channel, b::hub_key_id(signer.public_hex()), "0.1.0-dev", "0ff3a47041d9", hex(bytes), sequence,
                             bytes.size(), false, bridge, 1, 1};
    return true;
}

std::string listing_text(const std::vector<b::HubListingEntry>& entries, std::uint64_t generation, std::int64_t expires) {
    j::Array a;
    for (const b::HubListingEntry& e : entries)
        a.emplace_back(j::Object{{"file", j::Value(e.file)}, {"system", j::Value(e.system)}, {"hub_version", j::Value(e.hub_version)}, {"hub_commit", j::Value(e.hub_commit)},
                                 {"channel", j::Value(e.channel)}, {"sequence", j::Value(e.sequence)}, {"window", j::Value(e.window)}, {"bridge", j::Value(e.bridge)},
                                 {"key", j::Value(e.key)}, {"engine", j::Value(j::Object{{"version", j::Value(e.engine_version)}, {"commit", j::Value(e.engine_commit)}})},
                                 {"contract", j::Value(j::Object{{"min", j::Value(e.contract_min)}, {"max", j::Value(e.contract_max)}})}, {"size", j::Value(e.size)},
                                 {"sha256", j::Value(e.sha256)}});
    return j::write(j::Value(j::Object{{"format", j::Value("jage-hub-listing")}, {"version", j::Value(std::int64_t{1})}, {"generation", j::Value(generation)},
                                       {"expires", j::Value(expires)}, {"files", j::Value(std::move(a))}}));
}

bool write_listing(const std::string& feed, const std::vector<b::HubListingEntry>& entries, std::uint64_t generation, std::int64_t expires, const std::vector<b::SigningKey>& signers) {
    const std::string hub = p::join(feed, "hub"), text = listing_text(entries, generation, expires);
    std::string sig;
    for (const b::SigningKey& k : signers) sig += signature_line(k, text);
    return p::create_directories(hub) && p::write_text(p::join(hub, "hub.json"), text) && p::write_text(p::join(hub, "hub.sig"), sig);
}

std::string windows_program(std::uint32_t certificate_bytes) {
    std::string b(0x200, '\0');
    const auto put = [&](std::size_t at, std::uint32_t v, int n) {
        for (int k = 0; k < n; ++k) b[at + static_cast<std::size_t>(k)] = static_cast<char>((v >> (8 * k)) & 0xff);
    };
    constexpr std::size_t kPe = 0x80, kOptional = kPe + 24, kDirectories = kOptional + 112;
    b.replace(0, 2, "MZ");
    put(0x3c, kPe, 4);
    b.replace(kPe, 2, "PE");
    put(kPe + 4, 0x8664, 2);
    put(kPe + 20, 112 + 16 * 8, 2);
    put(kOptional, 0x20b, 2);
    put(kDirectories - 4, 16, 4);
    if (certificate_bytes != 0) {
        put(kDirectories + 4 * 8, static_cast<std::uint32_t>(b.size()), 4);
        put(kDirectories + 4 * 8 + 4, certificate_bytes, 4);
        b.append(certificate_bytes, 'c');
    }
    return b;
}

}  // namespace hubtest
