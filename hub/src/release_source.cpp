#include "release_source.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "jage/assets/http.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

namespace http = assets::http;
namespace j = core::json;

constexpr std::string_view kEngineRepository = "jage-engine";
constexpr std::string_view kHubRepository = "jage-hub";
constexpr std::string_view kNewest = "/releases/latest/download/";
constexpr std::string_view kDownload = "/releases/download/";
constexpr std::string_view kAddressFile = "address.txt";
constexpr std::string_view kPlacesFile = "places.json";
constexpr std::string_view kListLock = ".lists.lock";
constexpr std::uint64_t kMaxListBytes = std::uint64_t{16} << 20;
constexpr std::int64_t kStaleNs = std::int64_t{7} * 24 * 3600 * 1'000'000'000;
constexpr int kTries = 5;

struct List {
    std::string address, text;
    std::vector<std::string> signatures;
    j::Value places;
};

bool word_character(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || c == '+'; }

// a plus sign means a space to some servers
std::string url_of(std::string_view address, std::string_view place) {
    std::string out = std::string(address) + "/";
    for (const char c : place) out += c == '+' ? std::string("%2B") : std::string(1, c);
    return out;
}

// what a download that failed says, in the words trouble_of knows
std::string refusal(std::string_view address, std::string_view what, const http::DownloadResult& r) {
    const std::string who = "the release source " + std::string(address);
    if (r.tls_failed) return who + " answers with a certificate that does not verify (untrusted): refused";
    if (r.wrong_bytes) return who + " sent " + std::string(what) + " with another size or SHA-256 than its index names";
    if (r.status == 404) return who + " has no file " + std::string(what);
    if (r.status == 429) return who + " is busy (429): try again in a minute";
    if (r.status != 0 && r.status != 200 && r.status != 206) return who + " answered " + std::to_string(r.status) + " for the file " + std::string(what);
    if (r.status == 0 && r.error.empty()) return who + " does not answer";
    return r.status == 0 ? who + " does not answer: " + r.error : r.error;
}

// false with an empty error: the address has no such list
bool fetch_list(const std::string& folder, std::string_view address, std::string_view repository, std::string_view name, List& out, std::string& error) {
    out = List{};
    error.clear();
    out.address = url_of(address, std::string(repository) + std::string(kNewest) + std::string(name));
    const std::string file = platform::join(folder, "." + std::string(repository) + "-" + std::string(name));
    http::DownloadOptions o;
    o.max_bytes = kMaxListBytes;
    o.stall_timeout_ms = 20000;
    http::DownloadResult r;
    std::string text;
    const bool came = http::download(out.address, file, o, r) && platform::read_text(file, text);
    (void)platform::remove_file(file);
    (void)platform::remove_file(file + ".partial");
    if (!came) {
        if (r.status != 404) error = refusal(address, name, r);
        return false;
    }
    j::Value v;
    j::ParseError perr;
    const auto member = [&](const char* key, j::Type type) -> const j::Value* {
        const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
        return m != nullptr && m->type() == type ? m : nullptr;
    };
    if (j::parse(text, v, perr)) {
        const j::Value *format = member("format", j::Type::String), *list = member("list", j::Type::String), *signatures = member("signatures", j::Type::Array), *files = member("files", j::Type::Object);
        if (format != nullptr && format->as_string() == kReleaseList && list != nullptr && signatures != nullptr && files != nullptr) {
            out.text = list->as_string();
            for (const j::Value& s : signatures->as_array())
                if (s.type() == j::Type::String) out.signatures.push_back(s.as_string());
            out.places = *files;
            return true;
        }
    }
    error = out.address + " is no list of versions: refused";
    return false;
}

// the next signature first, so a reader between two steps finds the one that belongs to the text it read
bool write_list(const std::string& folder, std::string_view list, std::string_view signature, const List& l, std::string& error) {
    const std::string text = platform::join(folder, list), sig = platform::join(folder, signature), next = sig + ".next";
    if (!platform::create_private_directories(folder)) { error = "cannot write " + folder; return false; }
    if (!platform::write_text(platform::join(folder, kPlacesFile), j::write(l.places)) || !platform::write_text(next, l.signatures.front()) || !platform::write_text(text, l.text) ||
        !platform::rename(next, sig)) {
        error = "cannot write " + text;
        return false;
    }
    return true;
}

// one lock for the lists and one for a file, so a page reads the lists while an engine downloads
bool lock_named(const std::string& file, platform::FileLock& lock, const std::function<bool()>& go_on, std::string& error) {
    for (bool busy = false; !lock.acquire(file, &busy);) {
        if (!busy) { error = "cannot lock " + file; return false; }
        if (!go_on()) { error = std::string(build::kProgressStopped); return false; }
        platform::sleep_ns(200'000'000);
    }
    return true;
}

void sweep(const std::string& folder) {
    std::vector<platform::FileInfo> files;
    if (!platform::list_directory(folder, files)) return;
    for (const platform::FileInfo& f : files)
        if (!f.directory && (f.name.ends_with(".partial") || f.name.ends_with(".partial.etag")) && platform::wall_ns() - f.modified_ns > kStaleNs) (void)platform::remove_file(platform::join(folder, f.name));
}

// no word of a feed's access travels with these requests, and the bytes count only with the size and hash of the signed list
bool bring(const std::string& folder, std::string_view address, const std::string& name, std::uint64_t size, const std::string& sha256, const std::string& step, build::ProgressSink* progress,
           const std::atomic<bool>* cancel, std::string& error) {
    if (!build::feed_file_name_valid(name)) { error = "the list of versions names the file " + name + ", which is no file name of a package: refused"; return false; }
    std::string text;
    j::Value places;
    j::ParseError perr;
    const j::Value* place = nullptr;
    if (platform::read_text(platform::join(folder, kPlacesFile), text) && j::parse(text, places, perr) && places.type() == j::Type::Object) place = places.find(name);
    if (place == nullptr || place->type() != j::Type::String || !release_place_valid(place->as_string(), name)) {
        error = "the list of versions of " + std::string(address) + " names no place for the file " + name + ": refused";
        return false;
    }
    sweep(folder);
    std::atomic<bool> stop{false};
    http::DownloadOptions o;
    o.expected_size = size;
    o.expected_sha256 = sha256;
    o.cancel = &stop;
    o.progress = [&](std::uint64_t done, std::uint64_t) {
        if ((cancel != nullptr && cancel->load()) || (progress != nullptr && !stop.load() && !progress->report(step, done, size))) stop.store(true);
    };
    const std::string url = url_of(address, place->as_string()), target = platform::join(folder, name);
    http::DownloadResult r;
    std::uint64_t had = 0;
    // a cut connection goes on where it ended while each try brings bytes
    for (int i = 0; i < kTries; ++i) {
        const bool ok = http::download(url, target, o, r);
        if (stop.load()) { error = cancel != nullptr && cancel->load() ? std::string("cancelled") : std::string(build::kProgressStopped); return false; }
        if (ok) return true;
        platform::FileInfo partial;
        const std::uint64_t has = platform::stat(target + ".partial", partial) ? partial.size : 0;
        if (r.tls_failed || r.wrong_bytes || (r.status != 200 && r.status != 206) || has <= had) break;
        had = has;
    }
    error = refusal(address, name, r);
    return false;
}

}  // namespace

std::string release_folder(std::string_view home) {
    const std::string real = platform::canonical_path(home);
    return platform::join(real.empty() ? platform::normalize(home) : platform::normalize(real), kReleaseFolder);
}

bool prepare_release_folder(std::string_view home, std::string_view address, std::string& error) {
    const std::string folder = release_folder(home), file = platform::join(folder, kAddressFile);
    std::string held;
    if (platform::is_directory(folder) && platform::read_text(file, held) && held == address) return true;
    if (platform::exists(folder)) {
        const std::string location = build::feed_location(folder);
        if (!build::forget_feed_generations(home, location, error) || !build::forget_hub_generations(home, location, error)) return false;
        if (!platform::remove_directory(folder)) { error = "cannot write " + folder; return false; }
    }
    if (platform::create_private_directories(folder) && platform::write_text(file, address)) return true;
    error = "cannot write " + folder;
    return false;
}

bool release_place_valid(std::string_view place, std::string_view name) noexcept {
    for (const std::string_view repository : {kEngineRepository, kHubRepository}) {
        if (!place.starts_with(repository) || !place.substr(repository.size()).starts_with(kDownload)) continue;
        const std::string_view rest = place.substr(repository.size() + kDownload.size());
        const std::size_t slash = rest.find('/');
        if (slash == std::string_view::npos || slash == 0 || rest.substr(slash + 1) != name || name.empty()) return false;
        return rest.front() != '.' && rest.find("..") == std::string_view::npos && std::ranges::all_of(rest.substr(0, slash), word_character) && std::ranges::all_of(name, word_character);
    }
    return false;
}

bool refresh_engine_list(std::string_view home, std::string_view address, std::string& note, std::string& error) {
    note.clear();
    if (!prepare_release_folder(home, address, error)) return false;
    const std::string folder = release_folder(home);
    platform::FileLock lock;
    if (!lock_named(platform::join(folder, kListLock), lock, [] { return true; }, error)) return false;
    List best;
    build::FeedIndex newest;
    bool found = false;
    std::string unanswered, missing;
    for (const std::string_view repository : {kEngineRepository, kHubRepository}) {
        List l;
        std::string why;
        if (!fetch_list(folder, address, repository, kEngineList, l, why)) {
            if (!why.empty() && unanswered.empty()) unanswered = why;
            missing = "there is no list of versions at " + l.address + (why.empty() ? std::string() : " (" + why + ")") + ": the one at the other address counts";
            continue;
        }
        build::FeedIndex index;
        if (l.signatures.empty() || !build::parse_feed_index(l.text, l.signatures, {}, home, index, why)) {
            error = "the list of versions at " + l.address + ": " + (l.signatures.empty() ? std::string("it carries no signature") : why);
            return false;
        }
        if (found && index.generation <= newest.generation) continue;
        newest = std::move(index);
        best = std::move(l);
        found = true;
    }
    if (!found) {
        error = unanswered.empty() ? "the release source " + std::string(address) + " has no list of versions" : unanswered;
        return false;
    }
    // the other address may hold the newer one: an older list is no answer while that address gives none
    if (std::string older; !unanswered.empty() && !build::check_feed_generation(home, build::feed_location(folder), newest, false, older)) { error = unanswered; return false; }
    if (!write_list(folder, build::kExportIndex, build::kExportIndexSignature, best, error)) return false;
    note = missing;
    return true;
}

bool refresh_hub_list(std::string_view home, std::string_view address, bool& none, std::string& error) {
    none = false;
    if (!prepare_release_folder(home, address, error)) return false;
    const std::string folder = release_folder(home);
    platform::FileLock lock;
    if (!lock_named(platform::join(folder, kListLock), lock, [] { return true; }, error)) return false;
    List l;
    if (!fetch_list(folder, address, kHubRepository, kHubList, l, error)) {
        none = error.empty();
        return none;
    }
    build::HubListing listing;
    std::string why = "it carries no signature";
    if (l.signatures.empty() || !build::parse_hub_listing(l.text, l.signatures, listing, why)) {
        error = "the listing at " + l.address + ": " + why;
        return false;
    }
    return write_list(platform::join(folder, build::kHubFolder), build::kHubListing, build::kHubListingSignature, l, error);
}

bool install_engine_from_release(std::string_view home, std::string_view address, const build::FeedSource& source, const build::EngineInstallOptions& options, build::InstalledEngine& out,
                                 std::string& error, build::ProgressSink* progress) {
    out = build::InstalledEngine{};
    // `remember` at once: what an install has read is never undercut by a later list
    build::FeedView view;
    if (!build::read_feed_view(home, source, {}, view, error, true)) return false;
    const build::FeedEntry* pick = nullptr;
    std::string why;
    for (const build::FeedIndex& c : view.classes)
        if ((pick = build::choose_engine(c.packages, options.commit, why, true, options.version)) != nullptr) break;
    if (pick == nullptr) { error = "the release source " + std::string(address) + " offers " + (why.empty() ? std::string("no engine") : why); return false; }
    const std::string folder = release_folder(home), step = "download " + pick->file;
    if (!build::report_progress(progress, step, 0, pick->size, error)) return false;
    platform::FileLock lock;
    if (!lock_named(platform::join(folder, pick->file + ".lock"), lock, [&] { return progress == nullptr || progress->report(step, 0, pick->size); }, error)) return false;
    if (!bring(folder, address, pick->file, pick->size, pick->sha256, step, progress, nullptr, error)) return false;
    build::EngineInstallOptions o = options;
    o.commit = pick->engine_commit;
    o.version.clear();
    o.full = true;
    const bool ok = build::install_engine_from_feed(home, source, o, out, error, progress);
    (void)platform::remove_file(platform::join(folder, pick->file));
    return ok;
}

bool bring_hub_file(std::string_view home, std::string_view address, const build::HubListingEntry& entry, build::ProgressSink* progress, const std::atomic<bool>* cancel, std::string& error) {
    const std::string folder = release_folder(home), step = "download JAGE Hub " + entry.hub_version;
    platform::FileLock lock;
    if (!lock_named(platform::join(folder, entry.hub_version + ".lock"), lock, [&] { return cancel == nullptr || !cancel->load(); }, error)) return false;
    return bring(platform::join(folder, build::kHubFolder), address, entry.file, entry.size, entry.sha256, step, progress, cancel, error);
}

void drop_hub_file(std::string_view home, const build::HubListingEntry& entry) {
    if (build::feed_file_name_valid(entry.file)) (void)platform::remove_file(platform::join(platform::join(release_folder(home), build::kHubFolder), entry.file));
}

}  // namespace jage::hub
