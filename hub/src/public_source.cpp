#include "public_source.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

#include "engine_client.hpp"
#include "engines.hpp"
#include "identity.hpp"
#include "release_source.hpp"
#include "settings.hpp"
#include "jage/build/feed.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

// one line for as long as the same list is missing, however often a page reads
void say_once(const std::string& note) {
    static std::mutex lock;
    static std::string said;
    const std::scoped_lock held(lock);
    if (!note.empty() && note != said) core::emit(core::Severity::Info, "hub", note);
    said = note;
}

constexpr std::string_view kSetting = "public_source";
// the word file an entry of an earlier Hub names, whose source was a server
constexpr std::string_view kEarlierWord = "public.token";

std::string earlier_word_file(std::string_view home) {
    const std::string real = platform::canonical_path(home);
    return platform::join(platform::join(real.empty() ? platform::normalize(home) : platform::normalize(real), kFeedAccessFolder), kEarlierWord);
}

// under the settings' lock, so two starts at once write one entry
bool write_source(std::string_view state, std::string_view home, const PublicSource& source, std::string& error) {
    platform::FileLock lock;
    if (!platform::create_private_directories(state) || !lock_state_file(settings_path(state), lock)) { error = "cannot lock " + settings_path(state); return false; }
    std::vector<build::FeedSource> feeds;
    if (!platform::create_directories(home)) { error = "cannot make the folder " + std::string(home); return false; }
    if (!build::read_feed_sources(home, feeds, error)) return false;
    if (!prepare_release_folder(home, source.location, error)) return false;
    if (std::ranges::any_of(feeds, [&](const build::FeedSource& f) { return is_public_source(home, f.location); })) return true;
    const auto earlier = [&, word = earlier_word_file(home)](const build::FeedSource& f) { return f.token_file == word; };
    for (const build::FeedSource& f : feeds)
        if (earlier(f) && !build::remove_feed_source(home, f.name, error)) return false;
    if (std::erase_if(feeds, earlier) > 0) (void)platform::remove_file(earlier_word_file(home));
    std::string name = source.name;
    for (int n = 2; std::ranges::any_of(feeds, [&](const build::FeedSource& f) { return f.name == name; }); ++n) name = source.name + "-" + std::to_string(n);
    build::FeedSource entry;
    entry.name = std::move(name);
    entry.location = release_folder(home);
    return build::add_feed_source(home, entry, error);
}

}  // namespace

PublicSource public_source() {
    PublicSource s{std::string(hub_public_source_name()), std::string(hub_public_source())};
    if (std::string seam; !build::hub_keys_compiled() && build::engine_in_build_tree() && platform::get_env("JAGE_HUB_TEST_SOURCE", seam) && !seam.empty())
        s.location = seam == "off" ? std::string() : seam;
    return s;
}

bool public_source_kept(const core::json::Value& settings) {
    const core::json::Value* v = settings.type() == core::json::Type::Object ? settings.find(kSetting) : nullptr;
    return v == nullptr || v->type() != core::json::Type::Bool || v->as_bool();
}

bool keep_public_source(std::string_view state, std::string_view home, std::string& error) {
    const PublicSource s = public_source();
    if (!s.there() || batch_run() || !public_source_kept(read_settings(state))) return true;
    return write_source(state, home, s, error);
}

bool add_public_source(std::string_view state, std::string_view home, std::string& error) {
    const PublicSource s = public_source();
    if (!s.there()) { error = "this JAGE Hub was built without a public source: add a feed or an access file"; return false; }
    if (!write_source(state, home, s, error)) return false;
    if (public_source_kept(read_settings(state)) || write_setting(state, kSetting, core::json::Value(true))) return true;
    error = "the setting could not be written: hub.log says why";
    return false;
}

bool is_public_source(std::string_view home, std::string_view location) { return !build::is_feed_url(location) && build::feed_location(location) == build::feed_location(release_folder(home)); }

bool read_source_view(std::string_view home, const build::FeedSource& source, build::FeedView& out, std::string& error, bool* unreachable, std::string* note) {
    const PublicSource s = public_source();
    if (s.there() && is_public_source(home, source.location)) {
        std::string missing;
        if (!refresh_engine_list(home, s.location, missing, error)) return false;
        say_once(missing);
        if (note != nullptr) *note = missing;
    }
    return build::read_feed_view(home, source, {}, out, error, false, unreachable);
}

bool install_from_source(std::string_view home, const build::FeedSource& source, const build::EngineInstallOptions& options, build::InstalledEngine& out, std::string& error,
                         build::ProgressSink* progress) {
    const PublicSource s = public_source();
    if (s.there() && is_public_source(home, source.location)) return install_engine_from_release(home, s.location, source, options, out, error, progress);
    return build::install_engine_from_feed(home, source, options, out, error, progress);
}

bool remove_configured_feed(std::string_view state, std::string_view home, std::string_view name, std::string& error) {
    std::vector<FeedRow> feeds;
    if (!configured_feeds(home, feeds, error)) return false;
    const auto it = std::ranges::find_if(feeds, [&](const FeedRow& f) { return f.name == name; });
    const bool ours = it != feeds.end() && it->open_source;
    if (ours && !write_setting(state, kSetting, core::json::Value(false))) { error = "the setting could not be written: hub.log says why"; return false; }
    if (!remove_feed(home, name, error)) return false;
    return true;
}

}  // namespace jage::hub
