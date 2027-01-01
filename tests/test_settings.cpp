// hub.settings: settings.json, its format, a broken file moved aside, members of other Hub versions kept, the lock.
#include <cstdio>
#include <string>

#include "settings.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/test.hpp"
#include "state.hpp"

namespace p = jage::platform;
namespace j = jage::core::json;

JAGE_TEST(settings, the_page_is_kept_members_of_other_versions_stay_a_broken_file_moves_aside) {
    const jage::test::TempDir tmp("hub-settings");
    const std::string state = tmp.path();
    const std::string file = jage::hub::settings_path(state);
    JAGE_CHECK(jage::hub::last_page(jage::hub::read_settings(state)).empty() && !p::exists(file));
    JAGE_CHECK(jage::hub::write_setting(state, "last_page", j::Value("engines")));
    JAGE_CHECK(jage::hub::last_page(jage::hub::read_settings(state)) == "engines");
    std::string text;
    JAGE_CHECK(p::read_text(file, text) && text.starts_with("{\n  \"format\": \"jage-hub-settings\",\n  \"version\": 1,"));
    // a member a newer Hub wrote survives this Hub's write
    JAGE_CHECK(p::write_text(file, "{\"format\": \"jage-hub-settings\", \"version\": 1, \"channel\": \"nightly\", \"last_page\": \"learn\"}"));
    JAGE_CHECK(jage::hub::write_setting(state, "last_page", j::Value("about")));
    const j::Value kept = jage::hub::read_settings(state);
    JAGE_CHECK(jage::hub::last_page(kept) == "about" && kept.find("channel") != nullptr && kept.find("channel")->as_string() == "nightly");
    // a file that does not parse, or of another format, is read as empty and left in place; the next write moves it to settings.json.bad
    for (const char* broken : {"{\"format\": ", "{\"format\": \"jage-hub-projects\", \"version\": 1}"}) {
        (void)p::remove_file(file + ".bad");
        JAGE_CHECK(p::write_text(file, broken));
        JAGE_CHECK(jage::hub::last_page(jage::hub::read_settings(state)).empty() && p::exists(file) && !p::exists(file + ".bad"));
        JAGE_CHECK(jage::hub::write_setting(state, "last_page", j::Value("learn")));
        std::string moved;
        JAGE_CHECK(p::read_text(file + ".bad", moved) && moved == broken && jage::hub::last_page(jage::hub::read_settings(state)) == "learn");
    }
}

JAGE_TEST(settings, the_state_folder_is_named_by_the_variable) {
    std::string named;
    const bool had = p::get_env("JAGE_HUB_STATE", named);
    JAGE_CHECK(p::unset_env("JAGE_HUB_STATE") && jage::hub::named_state_directory().empty() && jage::hub::state_directory() == p::join(jage::hub::jage_folder(), "hub"));
    JAGE_CHECK(p::set_env("JAGE_HUB_STATE", "/own/state") && jage::hub::state_directory() == "/own/state");
    (void)(had ? p::set_env("JAGE_HUB_STATE", named) : p::unset_env("JAGE_HUB_STATE"));
}

JAGE_TEST(settings, a_file_of_a_newer_hub_is_never_written_or_moved) {
    const jage::test::TempDir tmp("hub-settings-newer");
    const std::string state = tmp.path();
    const std::string file = jage::hub::settings_path(state);
    const std::string newer = "{\"format\": \"jage-hub-settings\", \"version\": 2, \"channel\": \"beta\", \"last_page\": \"learn\"}";
    JAGE_CHECK(p::write_text(file, newer));
    JAGE_CHECK(jage::hub::last_page(jage::hub::read_settings(state)).empty());
    JAGE_CHECK(!jage::hub::write_setting(state, "last_page", j::Value("about")));
    std::string text;
    JAGE_CHECK(p::read_text(file, text) && text == newer && !p::exists(file + ".bad"));
}

JAGE_TEST(settings, a_window_start_keeps_the_previous_log_as_hub_prev_log) {
    const jage::test::TempDir tmp("hub-settings-log");
    const std::string log = jage::hub::log_path(tmp.path());
    JAGE_CHECK(p::create_directories(p::parent_path(log)) && p::write_text(log, "first run\n"));
    JAGE_CHECK(p::write_text(p::join(p::parent_path(log), "hub-prev.log"), "run before\n"));
    jage::hub::rotate_log(tmp.path());
    std::string prev;
    JAGE_CHECK(!p::exists(log) && p::read_text(p::join(p::parent_path(log), "hub-prev.log"), prev) && prev == "first run\n");
}

JAGE_TEST(settings, a_lock_another_process_keeps_leaves_the_file_untouched_after_a_second) {
    const jage::test::TempDir tmp("hub-settings-lock");
    const std::string state = tmp.path();
    JAGE_CHECK(jage::hub::write_setting(state, "last_page", j::Value("engines")));
    p::FileLock other;
    JAGE_CHECK(other.acquire(jage::hub::settings_path(state) + ".lock"));
    const std::int64_t start = p::monotonic_ns();
    JAGE_CHECK(!jage::hub::write_setting(state, "last_page", j::Value("about")));
    const std::int64_t waited_ms = (p::monotonic_ns() - start) / 1'000'000;
    std::printf("    the writer gave up after %lld ms\n", static_cast<long long>(waited_ms));
    JAGE_CHECK(waited_ms >= 1000);
    JAGE_CHECK(jage::hub::last_page(jage::hub::read_settings(state)) == "engines");
    // a broken file is moved aside by the lock's holder only
    JAGE_CHECK(p::write_text(jage::hub::settings_path(state), "{\"format\": "));
    JAGE_CHECK(!jage::hub::write_setting(state, "last_page", j::Value("about")) && !p::exists(jage::hub::settings_path(state) + ".bad"));
    other.release();
    JAGE_CHECK(jage::hub::write_setting(state, "last_page", j::Value("about")) && jage::hub::last_page(jage::hub::read_settings(state)) == "about");
}
