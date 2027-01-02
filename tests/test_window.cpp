// hub.window and hub.instance: the window driven by pointer and key events, its pages as reference images, one window per user.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/data.hpp"
#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "app/instance.hpp"
#include "hub_fixture.hpp"
#include "identity.hpp"
#include "pages/pages.hpp"
#include "projects.hpp"
#include "self_update.hpp"
#include "settings.hpp"
#include "state.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/version.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/assets/image.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/platform/application.hpp"
#include "jage/platform/desktop.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "file_server.hpp"
#include "jage/platform/time.hpp"
#include "jage/platform/window.hpp"
#include "jage/rhi/rhi.hpp"
#include "jage/test/reference.hpp"
#include "jage/test/rhi.hpp"
#include "jage/test/test.hpp"
#include "jage/test/timing.hpp"
#include "jage/ui/document.hpp"
#include "standin.hpp"

namespace p = jage::platform;
namespace ui = jage::ui;
using jage::hub::HubApp;

namespace {

// A window of the test: its engine home a folder of the test, empty unless the test installs engines.
// A fixed identity with a keyless build's keys, so About and Learn draw the same on every machine.
jage::hub::Identity fixed_identity() {
    return {"0.1.0-dev", "0123456789ab", "0.1.0-dev", "0ff3a47041d9", "/Users/someone/jage/logs/editor.log", "/Users/someone/jage/hub/logs/hub.log",
            jage::build::hub_key_list({}, true, {}), true};
}

HubApp::Options options(const std::string& state, bool person = false, const std::string& home = {}) {
    return HubApp::Options{state, HUB_DATA_DIR, true, person, home.empty() ? p::join(state, "home") : home, fixed_identity(), HUB_PROGRAM};
}

// An environment variable for the time of a test, which the window's operations inherit.
struct ScopedEnv {
    std::string name, old;
    bool had = false;
    ScopedEnv(std::string n, const std::string& value) : name(std::move(n)) {
        had = p::get_env(name, old);
        (void)p::set_env(name, value);
    }
    ~ScopedEnv() {
        if (had) (void)p::set_env(name, old);
        else (void)p::unset_env(name);
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
};

// Frames until `done` holds; a hang guard of 30 s, not a measure.
template <typename F>
bool frames_until(HubApp& app, F&& done) {
    for (int i = 0; i < 1500; ++i) {
        (void)app.frame(0.016f);
        if (done()) return true;
        p::sleep_ns(20'000'000);
    }
    return done();
}

void click_at(HubApp& app, const ui::Element& e) {
    const ui::Rect r = e.box().world;
    p::Event ev;
    ev.window = app.main_window().window;
    ev.x = r.x + r.width / 2;
    ev.y = r.y + r.height / 2;
    ev.type = p::EventType::MouseMove;
    app.host().handle_event(ev);
    ev.type = p::EventType::MouseDown;
    app.host().handle_event(ev);
    ev.type = p::EventType::MouseUp;
    app.host().handle_event(ev);
    (void)app.frame(0.016f);
}

// Wheels the scroll view around `e` until its middle shows in it, as a person scrolls to a control before a click.
void bring_into_view(HubApp& app, const ui::Element& e) {
    const ui::Element* view = e.parent();
    while (view != nullptr && view->type() != "ScrollView") view = view->parent();
    if (view == nullptr) return;
    float sign = -1.0f, last = -1.0f;
    for (int i = 0; i < 400; ++i) {
        (void)app.document().update();
        const ui::Rect v = view->box().world, r = e.box().world;
        const float mid = r.y + r.height / 2, away = mid < v.y ? v.y - mid : mid - (v.y + v.height);
        if (away <= 0) return;
        // a wheel that brought it no nearer turns
        if (last >= 0 && away >= last) sign = -sign;
        last = away;
        ui::PointerEvent wheel;
        wheel.x = v.x + v.width / 2;
        wheel.y = v.y + v.height / 2;
        wheel.wheel_y = (mid > v.y + v.height ? sign : -sign) * std::min(away + v.height / 2, 400.0f);
        app.document().pointer_wheel(wheel);
    }
    std::printf("    %s stays outside its scroll view\n", std::string(e.name()).c_str());
    JAGE_CHECK(false);
}

void click(HubApp& app, std::string_view name) {
    (void)app.document().update();
    const ui::Element* e = app.document().find(name);
    if (e == nullptr) { std::printf("    no element %.*s\n", static_cast<int>(name.size()), name.data()); return; }
    bring_into_view(app, *e);
    click_at(app, *e);
}

void find_overlaps(const ui::Element& e, std::vector<std::string>& out);

// The text a dropdown shows for its selected choice.
std::string shown_choice(HubApp& app, std::string_view dropdown) {
    (void)app.document().update();
    const ui::Element* e = app.document().find(dropdown);
    if (e == nullptr) return {};
    for (const auto& c : e->children())
        if (c->has_class("jage-dropdown__label")) return c->text();
    return {};
}

// Picks the choice of an open dropdown's list that reads `text`.
bool pick(HubApp& app, std::string_view dropdown, std::string_view text) {
    click(app, dropdown);
    (void)app.document().update();
    for (const ui::Element* item : app.document().query(".jage-dropdown__item")) {
        if (item->text() != text) continue;
        click_at(app, *item);
        return true;
    }
    std::printf("    no choice %.*s\n", static_cast<int>(text.size()), text.data());
    return false;
}

void key(HubApp& app, p::Key k, bool command = false) {
    p::Event ev;
    ev.window = app.main_window().window;
    ev.type = p::EventType::KeyDown;
    ev.key = k;
    ev.mods.super = command;
    app.host().handle_event(ev);
    (void)app.frame(0.016f);
}

bool shown(HubApp& app, std::string_view name) {
    const ui::Element* e = app.document().find(name);
    return e != nullptr && !e->has_class("hidden");
}

std::string text_of(HubApp& app, std::string_view name) {
    const ui::Element* e = app.document().find(name);
    return e != nullptr ? e->text() : "(no element " + std::string(name) + ")";
}

// Frames until the window's background work ended and its result is shown; a hang guard of 30 s, not a measure.
bool settle(HubApp& app) {
    (void)app.frame(0.016f);
    for (int i = 0; i < 1500 && app.busy(); ++i) {
        (void)app.frame(0.016f);
        p::sleep_ns(20'000'000);
    }
    (void)app.frame(0.016f);
    return !app.busy();
}

// The number of the row of `folder`, -1 when it has none.
int row_of(HubApp& app, const std::string& folder) {
    const std::string key = jage::hub::project_key(folder);
    for (int i = 0; app.document().find("project-row-" + std::to_string(i)) != nullptr; ++i)
        if (text_of(app, "project-folder-" + std::to_string(i)) == key) return i;
    return -1;
}

// Waits up to 30 s until no editor this window started on `folder` runs (the stand-in's editor ends by itself); a hang guard, not a measure.
bool editor_ended(HubApp& app, const std::string& folder) {
    for (int i = 0; i < 1500 && app.running_editor(jage::hub::project_key(folder)) != 0; ++i) p::sleep_ns(20'000'000);
    return app.running_editor(jage::hub::project_key(folder)) == 0;
}

// Types `text` into the field `name` as a person's keys do: the field's text and its change handler.
void type_into(HubApp& app, std::string_view name, std::string_view text) {
    ui::Element* e = app.document().find(name);
    if (e == nullptr) return;
    e->set_text(text);
    if (e->on_text_changed) e->on_text_changed(*e);
    (void)app.frame(0.016f);
}

// Types ASCII `text` into the field `name` by events alone: a click into it, End, Backspace for each character it holds, a Text event per character.
void type_keys(HubApp& app, std::string_view name, std::string_view text) {
    click(app, name);
    const ui::Element* e = app.document().find(name);
    if (e == nullptr) return;
    key(app, p::Key::End);
    for (std::size_t held = e->text().size(); held > 0; --held) key(app, p::Key::Backspace);
    for (const char c : text) {
        p::Event ev;
        ev.window = app.main_window().window;
        ev.type = p::EventType::Text;
        ev.codepoint = static_cast<std::uint32_t>(static_cast<unsigned char>(c));
        app.host().handle_event(ev);
    }
    (void)app.frame(0.016f);
}

std::size_t editor_starts(const hubtest::Standin& s) {
    std::size_t n = 0;
    for (const std::vector<std::string>& c : hubtest::calls(s)) n += !c.empty() && c.front() == "editor";
    return n;
}

// Waits up to 30 s for the stand-in's editor start number `count` (a detached start); a hang guard, not a measure.
bool wait_editor(const hubtest::Standin& s, std::size_t count) {
    for (int i = 0; i < 1500 && editor_starts(s) < count; ++i) p::sleep_ns(20'000'000);
    return editor_starts(s) >= count;
}

// Frames until the window's work and what its end started ended; a hang guard, not a measure.
bool calm(HubApp& app) {
    for (int i = 0; i < 5; ++i) {
        if (!settle(app)) continue;
        (void)app.frame(0.016f);
        if (!app.busy()) return true;
    }
    return false;
}

// The number of the row whose element `prefix`<n> holds `text`, -1 when none does.
int row_with(HubApp& app, std::string_view prefix, std::string_view text) {
    for (int i = 0; app.document().find(std::string(prefix) + std::to_string(i)) != nullptr; ++i)
        if (text_of(app, std::string(prefix) + std::to_string(i)).find(text) != std::string::npos) return i;
    return -1;
}

}  // namespace

// Bug: the window opened larger than a small screen's work area, with About and its uninstall behind the taskbar
JAGE_TEST(window, a_window_opens_whole_inside_the_work_area_of_a_small_or_scaled_display) {
    const auto place = [](std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, float scale, bool pixels) {
        p::DisplayInfo d;
        d.x = x; d.y = y; d.width = w; d.height = h; d.scale = scale;
        return jage::hub::place_window(d, HubApp::kDefaultWidth, HubApp::kDefaultHeight, pixels);
    };
    jage::hub::WindowPlace at = place(0, 0, 1280, 752, 1.0f, true);
    JAGE_CHECK(at.width == 1264 && at.height == 712 && at.x == 0 && at.y == 0);
    // 1920 x 1080 at 150 percent with a taskbar of 72 pixels
    at = place(0, 0, 1920, 1008, 1.5f, true);
    JAGE_CHECK(at.width == 1264 && at.height == 632 && at.x == 0 && at.y == 0);
    // room enough: the wanted size, in the middle, beside a taskbar at the left
    at = place(48, 0, 2512, 1440, 1.0f, true);
    JAGE_CHECK(at.width == 1280 && at.height == 800 && at.x == 48 + 608 && at.y == 300);
    // macOS counts points whatever the scale; a display below the smallest size keeps the smallest
    at = place(0, 25, 1470, 890, 2.0f, false);
    JAGE_CHECK(at.width == 1280 && at.height == 800 && at.x == 87 && at.y == 25 + 25);
    at = place(0, 0, 800, 560, 1.0f, true);
    JAGE_CHECK(at.width == HubApp::kMinimumWidth && at.height == HubApp::kMinimumHeight && at.x == 0 && at.y == 0);
}

JAGE_TEST(window, the_rail_the_menus_and_the_shortcuts_switch_pages_and_an_idle_window_paints_nothing) {
    const jage::test::TempDir tmp("hub-window");
    HubApp app(options(tmp.path()));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    for (const jage::hub::Page& page : jage::hub::pages()) JAGE_CHECK(app.document().find("rail-" + std::string(page.id)) != nullptr && app.document().find("page-" + std::string(page.id)) != nullptr);
    // the brand is JAGE's own mark, not a letter
    const ui::Element* mark = app.document().find("brand-mark");
    JAGE_CHECK(mark != nullptr && mark->type() == "Image" && app.thumbnails().has(mark->attribute("src")));
    // the rail by pointer, then by arrows from the focused entry
    click(app, "rail-engines");
    JAGE_CHECK(app.page() == "engines" && app.document().find("page-engines")->has_class("current") && !app.document().find("page-projects")->has_class("current"));
    JAGE_CHECK(app.document().find("rail-engines")->has_class("selected") && app.document().focused() == app.document().find("rail-engines"));
    key(app, p::Key::Down);
    JAGE_CHECK(app.page() == "platforms" && app.document().focused() == app.document().find("rail-platforms"));
    key(app, p::Key::Up);
    key(app, p::Key::Up);
    JAGE_CHECK(app.page() == "new-project");
    // a menu opens below its button, Escape closes it, an entry runs its action and closes it
    click(app, "menu-help");
    JAGE_CHECK(app.open_menu_id() == "help" && shown(app, "menu-popup-help") && shown(app, "menu-scrim"));
    JAGE_CHECK(app.document().find("menu-popup-help")->box().world.y >= app.document().find("menu-help")->box().world.y + app.document().find("menu-help")->box().world.height - 1);
    key(app, p::Key::Escape);
    JAGE_CHECK(app.open_menu_id().empty() && !shown(app, "menu-popup-help") && !shown(app, "menu-scrim"));
    click(app, "menu-window");
    click(app, "menu-item-page-learn");
    JAGE_CHECK(app.page() == "learn" && app.open_menu_id().empty());
    click(app, "menu-file");
    click(app, "menu-scrim");
    JAGE_CHECK(app.open_menu_id().empty() && app.page() == "learn");
    click(app, "menu-help");
    click(app, "menu-item-about");
    JAGE_CHECK(app.page() == "about");
    const std::string keys = app.document().find("menu-keys-new-project")->text();
#if defined(__APPLE__)
    JAGE_CHECK(keys == "Cmd+N" && app.document().find("menu-keys-quit")->text() == "Cmd+Q");
#else
    JAGE_CHECK(keys == "Ctrl+N" && app.document().find("menu-keys-quit")->text() == "Ctrl+Q");
#endif
    // Cmd+N goes to New project, whose template search is hidden without an engine; Cmd+F focuses the one of Projects
    key(app, p::Key::N, true);
    JAGE_CHECK(app.page() == "new-project");
    ui::Shortcut find;
    find.ctrl = true;
    find.key = "f";
    JAGE_CHECK(!app.run_shortcut(find));
    click(app, "rail-projects");
    JAGE_CHECK(app.run_shortcut(find) && app.document().focused() == app.document().find("projects-search"));
    click(app, "rail-engines");
    JAGE_CHECK(!app.run_shortcut(find));
    JAGE_CHECK(calm(app));
    // once its transitions end, an idle window paints nothing in 120 frames
    for (int i = 0; i < 60 && app.idle_wait() <= 0; ++i) JAGE_CHECK(app.frame(0.016f));
    JAGE_CHECK(app.idle_wait() > 0);
    const std::uint64_t paints = app.host().repaints();
    for (int i = 0; i < 120; ++i) JAGE_CHECK(app.frame(0.016f));
    JAGE_CHECK(app.host().repaints() == paints && app.idle_wait() > 0);
    // Cmd+Q quits
    key(app, p::Key::Q, true);
    JAGE_CHECK(!app.frame(0.016f));
}

JAGE_TEST(window, a_start_that_fails_before_its_window_exists_ends_with_its_reason) {
    p::ScopedTempDir tmp("hub-window-failed-start");
    HubApp::Options o = options(tmp.path());
    o.data = p::join(tmp.path(), "missing");
    std::string error;
    {
        HubApp app(o);
        JAGE_CHECK(!app.init(error));
    }
    JAGE_CHECK(!error.empty());
}

JAGE_TEST(window, without_an_engine_the_window_starts_on_engines_and_says_how_to_install_one) {
    const jage::test::TempDir tmp("hub-window-noengine");
    HubApp app(options(tmp.path()));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    JAGE_CHECK(app.start_page({}, "learn") == "engines" && app.start_page("about", "learn") == "about");
    app.show_page(app.start_page({}, {}));
    JAGE_CHECK(app.frame(0.016f) && app.page() == "engines" && shown(app, "engines-line"));
    JAGE_CHECK(text_of(app, "engines-line") == "No engine is installed. Add a source or an access file, then install one.");
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f) && text_of(app, "projects-line") == "No engine is installed: the Engines page installs one." && row_of(app, tmp.path()) == -1);
    app.show_page("learn");
    JAGE_CHECK(app.frame(0.016f) && text_of(app, "learn-line") == "No engine is installed: the Engines page installs one." && app.document().find("learn-index") == nullptr);
    JAGE_CHECK(!app.document().find("learn-engine")->enabled() && text_of(app, "about-editor-log") == "Editor log: /Users/someone/jage/logs/editor.log");
    // the page settles: its read of the engines has ended and its rows are drawn, then 120 idle frames paint nothing
    JAGE_CHECK(settle(app));
    for (int i = 0; i < 60 && app.idle_wait() <= 0; ++i) JAGE_CHECK(app.frame(0.016f));
    const std::uint64_t paints = app.host().repaints();
    for (int i = 0; i < 120; ++i) JAGE_CHECK(app.frame(0.016f));
    JAGE_CHECK(app.host().repaints() == paints);
}

// The first start of a fresh Hub: one press installs the newest engine of the public source, also when it is stopped or the server is away.
JAGE_TEST(window, the_first_start_installs_the_newest_engine_with_one_press_goes_on_after_a_stop_and_leads_to_new_project) {
    const jage::test::TempDir tmp("hub-window-start");
    JAGE_CHECK(p::create_directories(tmp.child("w")) && p::create_directories(tmp.child("home")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), feed = tmp.child("feed"), site = tmp.child("site");
    hubtest::Standin older, newer;
    std::string archive, error;
    hubtest::FileServer server;
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    if (!hubtest::pack_standin(home, "aaaaaaaaaaaa", recording, work, tmp.child("scratch"), feed, older, archive) ||
        !hubtest::add_ballast(tmp.child("scratch"), "bbbbbbbbbbbb", 8) || !hubtest::pack_standin(home, "bbbbbbbbbbbb", recording, work, tmp.child("scratch"), feed, newer, archive) ||
        !hubtest::lay_out_source(feed, site) || !server.start()) {
        JAGE_CHECK(false);
        return;
    }
    server.serve(site);
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state), person("JAGE_BATCH", ""), source("JAGE_HUB_TEST_SOURCE", server.address());
    HubApp app(options(state, false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(HubApp::kMinimumWidth, HubApp::kMinimumHeight);
    app.show_page(app.start_page({}, {}));
    // the installed Hub's first start asks for no feed: the page shows the card alone
    app.ask_for_feed();
    JAGE_CHECK(calm(app) && app.first_start() && shown(app, "engines-start") && !shown(app, "engines-head") && !shown(app, "engines-body") && !shown(app, "feed-scrim"));
    JAGE_CHECK(text_of(app, "start-title") == "Welcome to JAGE" && text_of(app, "start-go") == "Install JAGE" && !shown(app, "start-trouble") && !shown(app, "start-cancel"));
    const auto overlap_free = [&](const char* what) {
        (void)app.document().update();
        std::vector<std::string> overlaps;
        find_overlaps(app.document().root(), overlaps);
        for (const std::string& o : overlaps) std::printf("    %s: %s\n", what, o.c_str());
        JAGE_CHECK(overlaps.empty());
    };
    overlap_free("the card");
    // nobody answers: one sentence and the same button
    server.silence();
    click(app, "start-go");
    JAGE_CHECK(calm(app) && text_of(app, "start-trouble") == "The JAGE download server does not answer. Check your network connection, then try again." && text_of(app, "start-go") == "Try again");
    JAGE_CHECK(shown(app, "start-file") && shown(app, "start-links") && app.engine_rows().empty());
    overlap_free("the card with a refusal");
    // the press reads the list and goes on into the install of the newest engine by itself; Cancel stops it
    server.heal();
    server.pace(40);
    click(app, "start-go");
    JAGE_CHECK(frames_until(app, [&] { return app.start().shown.bar > 10; }));
    if (!text_of(app, "start-step").starts_with("Downloading JAGE ") || text_of(app, "start-step").find(" of ") == std::string::npos) std::printf("    '%s'\n", text_of(app, "start-step").c_str());
    JAGE_CHECK(text_of(app, "start-step").starts_with("Downloading JAGE ") && text_of(app, "start-step").find(" of ") != std::string::npos);
    JAGE_CHECK(shown(app, "start-step") && shown(app, "start-progress") && shown(app, "start-cancel") && !shown(app, "start-go") && !shown(app, "start-links"));
    // the card shows the install, so the status bar does not; on another page it does
    JAGE_CHECK(app.document().find("status-text-0") == nullptr);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f) && app.document().find("status-text-0") != nullptr);
    app.show_page("engines");
    JAGE_CHECK(app.frame(0.016f) && app.document().find("status-text-0") == nullptr);
    overlap_free("the card while it installs");
    click(app, "start-cancel");
    JAGE_CHECK(calm(app) && app.engine_rows().empty() && !shown(app, "start-trouble"));
    if (text_of(app, "start-go") != "Go on") std::printf("    after Cancel: '%s', '%s'\n", text_of(app, "start-go").c_str(), text_of(app, "start-facts").c_str());
    JAGE_CHECK(text_of(app, "start-go") == "Go on" && text_of(app, "start-facts").ends_with(" are here already."));
    // a new start finds what is here
    {
        HubApp again(options(state, false, home));
        JAGE_CHECK(again.init(error));
        again.show_page("engines");
        JAGE_CHECK(calm(again) && again.first_start());
        again.check_feeds();
        JAGE_CHECK(calm(again) && text_of(again, "start-go") == "Go on" && text_of(again, "start-facts") == text_of(app, "start-facts"));
    }
    server.heal();
    const std::size_t before = server.seen().size();
    click(app, "start-go");
    JAGE_CHECK(calm(app) && app.start().ready);
    if (!app.start().ready) std::printf("    '%s'\n", text_of(app, "start-trouble").c_str());
    const std::vector<std::string> heads = server.seen();
    JAGE_CHECK(std::any_of(heads.begin() + static_cast<std::ptrdiff_t>(before), heads.end(), [](const std::string& h) { return h.find("\r\nrange: bytes=") != std::string::npos; }));
    const auto installed = jage::hub::installed_engines(home);
    JAGE_CHECK(installed.size() == 1 && jage::hub::find_engine(installed, "bbbbbbbbbbbb") != nullptr && jage::hub::find_engine(installed, "bbbbbbbbbbbb")->current);
    JAGE_CHECK(text_of(app, "start-title") == "JAGE is ready" && text_of(app, "start-go") == "New project" && !shown(app, "start-links"));
    overlap_free("the card of a ready engine");
    click(app, "start-go");
    JAGE_CHECK(app.page() == "new-project" && calm(app));
    if (!shown(app, "new-create")) std::printf("    New project: '%s'\n", text_of(app, "new-line").c_str());
    JAGE_CHECK(shown(app, "new-create") && app.document().find("new-engine") != nullptr && app.document().find("new-engine")->enabled());
    // from now on the page is the one of every day, with the public source among the feeds
    app.show_page("engines");
    JAGE_CHECK(calm(app) && !shown(app, "engines-start") && shown(app, "engines-body") && app.engine_rows().size() == 1 && text_of(app, "feed-name-0") == "JAGE releases");
    JAGE_CHECK(text_of(app, "feed-detail-0") == server.address());
    JAGE_CHECK(!shown(app, "feeds-public"));
    click(app, "feed-remove-0");
    click(app, "box-ok");
    JAGE_CHECK(calm(app) && app.document().find("feed-row-0") == nullptr && shown(app, "feeds-public"));
    click(app, "feeds-public");
    JAGE_CHECK(calm(app) && text_of(app, "feed-name-0") == "JAGE releases" && text_of(app, "feed-state-0") == "2 engines for this system" && !shown(app, "feeds-public"));
}

// A team's feed beside the public source: the page with every version, no card.
JAGE_TEST(window, a_teams_feed_beside_the_public_source_shows_every_version_in_place_of_the_card) {
    const jage::test::TempDir tmp("hub-window-start-team");
    const std::string state = tmp.child("state"), home = tmp.child("home");
    const ScopedEnv person("JAGE_BATCH", ""), source("JAGE_HUB_TEST_SOURCE", "https://downloads.example.invalid");
    std::string error;
    HubApp app(options(state, false, home));
    JAGE_CHECK(app.init(error));
    app.set_size(900, 600);
    app.show_page("engines");
    JAGE_CHECK(calm(app) && shown(app, "engines-start"));
    // the card's link opens the dialog, and the team's folder takes the card's place
    JAGE_CHECK(p::create_directories(tmp.child("team")));
    click(app, "start-feed");
    JAGE_CHECK(shown(app, "feed-scrim"));
    click(app, "feed-cancel");
    JAGE_CHECK(jage::build::add_feed_source(home, jage::build::FeedSource{"team", tmp.child("team"), {}, {}}, error));
    app.show_page("projects");
    app.show_page("engines");
    JAGE_CHECK(calm(app) && !shown(app, "engines-start") && shown(app, "engines-body"));
    JAGE_CHECK(text_of(app, "engines-line") == "No engine is installed: press Install beside one of the versions below.");
}

JAGE_TEST(window, a_row_rebuilt_while_its_button_fades_under_the_pointer_leaves_the_window_idle) {
    const jage::test::TempDir tmp("hub-window-fade");
    const std::string state = tmp.child("state");
    JAGE_CHECK(p::create_directories(tmp.child("Fading")) && jage::hub::record_project(state, jage::hub::ProjectEntry{tmp.child("Fading"), "Fading", {}, {}, 0}));
    HubApp app(options(state, false, tmp.child("home")));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    JAGE_CHECK(settle(app) && app.projects().size() == 1);
    for (int i = 0; i < 60 && app.idle_wait() <= 0; ++i) JAGE_CHECK(app.frame(0.016f));
    (void)app.document().update();
    const ui::Element* row = app.document().find("project-0");
    JAGE_CHECK(row != nullptr);
    if (row == nullptr) return;
    // the pointer onto the row starts its button's hover fade, and the search builds the rows again while it runs
    p::Event ev;
    ev.window = app.main_window().window;
    ev.x = row->box().world.x + row->box().world.width / 2;
    ev.y = row->box().world.y + row->box().world.height / 2;
    ev.type = p::EventType::MouseMove;
    app.host().handle_event(ev);
    JAGE_CHECK(app.frame(0.016f) && app.document().has_active_transitions());
    type_into(app, "projects-search", "Fad");
    JAGE_CHECK(app.document().find("project-0") != nullptr && app.document().find("projects-line") != nullptr);
    // once the new row's own fade ends, nothing runs and 120 frames paint nothing
    for (int i = 0; i < 60 && app.idle_wait() <= 0; ++i) JAGE_CHECK(app.frame(0.016f));
    JAGE_CHECK(app.idle_wait() > 0 && !app.document().has_active_transitions());
    const std::uint64_t paints = app.host().repaints();
    for (int i = 0; i < 120; ++i) JAGE_CHECK(app.frame(0.016f));
    JAGE_CHECK(app.host().repaints() == paints && app.idle_wait() > 0);
}

JAGE_TEST(window, opening_a_project_installs_the_engine_its_file_names_without_another_press) {
    const jage::test::TempDir tmp("hub-window-named-engine");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), feed = tmp.child("feed");
    const std::string fixture = p::join(work, "Fixture"), recording = hubtest::recorded(hubtest::recorded_numbers().back());
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state);
    JAGE_CHECK(p::create_directories(fixture) && p::write_text(p::join(fixture, "project.json"), "{\"engine\": {\"version\": \"0.1.0-dev\", \"commit\": \"aaaaaaaaaaaa\"}}\n"));
    hubtest::Standin a;
    std::string archive, error;
    if (!hubtest::pack_standin(home, "aaaaaaaaaaaa", recording, work, tmp.child("scratch"), feed, a, archive)) { JAGE_CHECK(false); return; }
    HubApp app(options(state, false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    // no feed offers it: the line and the dialog name the engine
    p::clear_dialog_answers();
    p::DialogAnswer answer;
    answer.paths = {fixture};
    p::queue_dialog_answer(answer);
    key(app, p::Key::O, true);
    JAGE_CHECK(settle(app) && shown(app, "dialog-scrim") && app.dialog_commit() == "aaaaaaaaaaaa" && !shown(app, "dialog-install") && !shown(app, "dialog-open-current"));
    JAGE_CHECK(text_of(app, "projects-line") == "Fixture needs engine 0.1.0-dev aaaaaaaaaaaa: no source offers the engine 0.1.0-dev (aaaaaaaaaaaa) for this system.");
    key(app, p::Key::Escape);
    // with the feed one press installs it and opens the project in it
    JAGE_CHECK(jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error));
    click(app, "project-0");
    JAGE_CHECK(settle(app) && !shown(app, "dialog-scrim") && wait_editor(a, 1) && hubtest::calls(a).back()[1] == p::resolved_path(fixture));
    JAGE_CHECK(jage::hub::installed_engines(home).size() == 1 && text_of(app, "projects-line").starts_with("Opened Fixture in the editor of engine "));
    JAGE_CHECK(editor_ended(app, fixture));
    // another engine is named and only the installed one's range allows it: the dialog offers that one, and nothing opens before the press
    JAGE_CHECK(p::write_text(p::join(fixture, "project.json"), R"({"engine": {"version": "0.1.0-dev", "commit": "cccccccccccc", "compatible": {"from": "0.1.0-dev", "below": "0.2.0"}}})"));
    const std::size_t starts = editor_starts(a);
    click(app, "project-0");
    JAGE_CHECK(settle(app) && shown(app, "dialog-scrim") && shown(app, "dialog-open-current") && editor_starts(a) == starts);
    click(app, "dialog-open-current");
    JAGE_CHECK(settle(app) && wait_editor(a, starts + 1) && text_of(app, "projects-line").ends_with(", though its project.json names engine 0.1.0-dev (cccccccccccc)."));
    JAGE_CHECK(editor_ended(app, fixture));
}

JAGE_TEST(window, the_projects_page_adds_opens_and_offers_the_engine_a_project_needs) {
    const jage::test::TempDir tmp("hub-window-projects");
    // the stand-ins answer for the folders as the system resolves them, the spelling the list keeps
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string fixture = p::join(work, "Fixture"), created = p::join(work, "Created");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    // the dialog's install runs the console program, which finds the test's home and state as a person's start would
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state);
    hubtest::Standin a, b, c;
    std::string archive, error;
    JAGE_CHECK(p::create_directories(fixture) && p::write_text(p::join(fixture, "project.json"), "{}\n"));
    JAGE_CHECK(p::create_directories(created) && p::write_text(p::join(created, "project.json"), "{}\n"));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", recording, work, scratch, false, b) ||
        !hubtest::pack_standin(home, "cccccccccccc", recording, work, scratch, tmp.child("feed"), c, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", tmp.child("feed"), {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    HubApp app(options(state, false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    JAGE_CHECK(app.start_page({}, "learn") == "learn" && app.engines().size() == 2);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f) && text_of(app, "projects-line") == "No project yet: New project makes one from a template, Open adds a folder.");
    JAGE_CHECK(text_of(app, "menu-keys-open-project") == text_of(app, "menu-keys-new-project").substr(0, text_of(app, "menu-keys-new-project").size() - 1) + "O");
    // File > Open Project and the page's Open ask for a folder; a dialog left without one adds nothing
    p::clear_dialog_answers();
    p::queue_dialog_answer(p::DialogAnswer{false, {}, {}});
    click(app, "menu-file");
    click(app, "menu-item-open-project");
    JAGE_CHECK(p::last_dialog().kind == "folder" && p::dialog_answers_pending() == 0 && app.projects().empty() && app.open_menu_id().empty());
    p::queue_dialog_answer(p::DialogAnswer{false, {}, {}});
    click(app, "projects-open");
    JAGE_CHECK(p::dialog_answers_pending() == 0 && app.projects().empty());
    // New project goes to its page
    click(app, "projects-new");
    JAGE_CHECK(app.page() == "new-project");
    app.show_page("projects");
    // Cmd+O: the folder dialog's answer is added with the name the engine gives and opened in the current engine's editor
    p::DialogAnswer answer;
    answer.paths = {fixture};
    p::queue_dialog_answer(answer);
    key(app, p::Key::O, true);
    JAGE_CHECK(settle(app) && p::last_dialog().kind == "folder" && app.projects().size() == 1 && app.projects()[0].name == "Fixture");
    JAGE_CHECK(app.selected_project() == p::resolved_path(fixture) && wait_editor(a, 1) && hubtest::calls(a).back()[1] == p::resolved_path(fixture));
    JAGE_CHECK(text_of(app, "project-engine-0-text").ends_with(" aaaaaaa") && text_of(app, "project-opened-0").starts_with("Opened ") && text_of(app, "projects-count") == "Recent projects (1)");
    JAGE_CHECK(text_of(app, "projects-line").starts_with("Opened Fixture in the editor of engine "));
    // a click on the row opens it again once its editor ended; Open with offers every installed engine and starts the one picked
    JAGE_CHECK(editor_ended(app, fixture));
    click(app, "project-0");
    JAGE_CHECK(settle(app) && wait_editor(a, 2) && editor_ended(app, fixture));
    click(app, "project-open-with-0");
    JAGE_CHECK(app.open_menu_id() == "open-with" && shown(app, "menu-popup-open-with") && app.document().find("open-with-aaaaaaaaaaaa") != nullptr);
    click(app, "open-with-bbbbbbbbbbbb");
    JAGE_CHECK(settle(app) && wait_editor(b, 1) && app.open_menu_id().empty() && app.projects()[0].commit == "bbbbbbbbbbbb" && editor_ended(app, fixture));
    // a request of open --project selects its row
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{p::resolved_path(created), "Created", {}, {}, 0}));
    std::string file;
    JAGE_CHECK(jage::hub::write_request(state, jage::hub::OpenRequest{{}, 0, fixture, {}}, file, error));
    app.poll_requests();
    JAGE_CHECK(app.frame(0.016f) && app.selected_project() == p::resolved_path(fixture) && app.document().find("project-" + std::to_string(row_of(app, fixture)))->has_class("selected"));
    // Up and Down move the focus between the rows, Enter opens the focused one, which then leads the list
    JAGE_CHECK(row_of(app, created) == 0 && row_of(app, fixture) == 1);
    key(app, p::Key::Up);
    JAGE_CHECK(app.document().focused() == app.document().find("project-0") && app.selected_project() == p::resolved_path(created));
    key(app, p::Key::Down);
    JAGE_CHECK(app.document().focused() == app.document().find("project-1") && app.selected_project() == p::resolved_path(fixture));
    key(app, p::Key::Enter);
    JAGE_CHECK(settle(app) && wait_editor(b, 2) && hubtest::calls(b).back()[1] == p::resolved_path(fixture) && editor_ended(app, fixture));
    // Open in Editor opens the row's project the same way
    click(app, "project-open-" + std::to_string(row_of(app, fixture)));
    JAGE_CHECK(settle(app) && wait_editor(b, 3) && hubtest::calls(b).back()[1] == p::resolved_path(fixture) && editor_ended(app, fixture));
    // the search field keeps the rows whose name or folder holds its text
    type_into(app, "projects-search", "CREA");
    JAGE_CHECK(row_of(app, created) == 0 && row_of(app, fixture) == -1);
    type_into(app, "projects-search", "zz");
    JAGE_CHECK(row_of(app, created) == -1 && text_of(app, "projects-line") == "No project matches zz.");
    type_into(app, "projects-search", "");
    JAGE_CHECK(row_of(app, fixture) == 0 && row_of(app, created) == 1);
    // a folder that is gone is shown as missing: no opening, Remove takes it off the list
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{tmp.child("w/Gone"), "Gone\x1b[2J\nforged", "0.1.0", "aaaaaaaaaaaa", 1}));
    app.refresh_projects();
    const int gone = row_of(app, tmp.child("w/Gone"));
    const std::string g = std::to_string(gone);
    // a name with an escape sequence and a line break is shown cleaned on one line
    JAGE_CHECK(text_of(app, "project-name-" + g) == "Gone\xEF\xBF\xBD[2J forged");
    JAGE_CHECK(gone >= 0 && app.document().find("project-row-" + g)->has_class("missing") && text_of(app, "project-opened-" + g) == "Folder missing");
    JAGE_CHECK(!app.document().find("project-" + g)->enabled() && app.document().find("project-open-with-" + g) == nullptr && app.document().find("project-more-" + g) == nullptr);
    click(app, "project-remove-" + g);
    JAGE_CHECK(app.frame(0.016f) && app.projects().size() == 2 && row_of(app, tmp.child("w/Gone")) == -1);
    // a project of an engine that is not installed: the dialog names it, Escape closes it, Open with the current engine starts that one
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{p::resolved_path(created), "Created", {}, "cccccccccccc", 0}));
    app.refresh_projects();
    click(app, "project-" + std::to_string(row_of(app, created)));
    JAGE_CHECK(settle(app) && shown(app, "dialog-scrim") && app.dialog_commit() == "cccccccccccc");
    JAGE_CHECK(text_of(app, "dialog-text") == "Created belongs to engine cccccccccccc, which is not installed. Installed is JAGE 0.1.0-dev (aaaaaaaaaaaa).");
    JAGE_CHECK(shown(app, "dialog-open-current") && text_of(app, "dialog-open-current").starts_with("Open with ") && shown(app, "dialog-install"));
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "dialog-scrim") && app.dialog_commit().empty() && editor_starts(c) == 0);
    const std::size_t a_starts = editor_starts(a);
    click(app, "project-" + std::to_string(row_of(app, created)));
    JAGE_CHECK(settle(app) && shown(app, "dialog-scrim"));
    click(app, "dialog-open-current");
    JAGE_CHECK(settle(app) && !shown(app, "dialog-scrim") && wait_editor(a, a_starts + 1) && hubtest::calls(a).back()[1] == p::resolved_path(created));
    JAGE_CHECK(editor_ended(app, created));
    // a page shortcut closes the dialog; the feed's offer installs the engine as an operation, then opens the project in it
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{p::resolved_path(created), "Created", {}, "cccccccccccc", 0}));
    app.refresh_projects();
    click(app, "project-" + std::to_string(row_of(app, created)));
    JAGE_CHECK(settle(app) && shown(app, "dialog-scrim"));
    key(app, p::Key::N, true);
    JAGE_CHECK(app.page() == "new-project" && !shown(app, "dialog-scrim") && app.dialog_commit().empty());
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    click(app, "project-" + std::to_string(row_of(app, created)));
    JAGE_CHECK(settle(app) && shown(app, "dialog-install"));
    click(app, "dialog-install");
    JAGE_CHECK(app.operation_running() || !app.operations().list().empty());
    JAGE_CHECK(settle(app) && !shown(app, "dialog-scrim") && jage::hub::find_engine(jage::hub::installed_engines(home), "cccccccccccc") != nullptr);
    JAGE_CHECK(!app.operations().list().empty() && app.operations().list().back().stage == p::OperationState::Stage::Succeeded && !shown(app, "status-operation"));
    JAGE_CHECK(wait_editor(c, 1) && hubtest::calls(c).back()[1] == p::resolved_path(created));
    // Packages goes to the Packages page with the project; Show in file manager names the folder and opens nothing in a test
    click(app, "project-more-" + std::to_string(row_of(app, created)));
    JAGE_CHECK(app.open_menu_id() == "row" && shown(app, "menu-popup-row"));
    click(app, "menu-item-row-packages");
    JAGE_CHECK(app.page() == "packages" && app.packages_project() == p::resolved_path(created) && app.open_menu_id().empty());
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    click(app, "project-more-" + std::to_string(row_of(app, created)));
    click(app, "menu-item-row-show");
    JAGE_CHECK(app.shown_folder() == p::resolved_path(created) && app.projects().size() == 2);
    // Remove from list in the row menu takes the entry off, its files stay
    click(app, "project-more-" + std::to_string(row_of(app, created)));
    click(app, "menu-item-row-remove");
    JAGE_CHECK(app.frame(0.016f) && app.projects().size() == 1 && row_of(app, created) == -1 && p::is_directory(created));
    JAGE_CHECK(editor_ended(app, created));
}

JAGE_TEST(window, a_project_whose_editor_this_window_started_gets_no_second_editor_while_it_runs) {
    const jage::test::TempDir tmp("hub-window-one-editor");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string fixture = p::join(work, "Fixture"), copy = tmp.child("recording");
    // an engine built before the contract whose editor runs for 5 s
    JAGE_CHECK(p::create_directories(fixture) && p::write_text(p::join(fixture, "project.json"), "{}\n") && hubtest::copy_recording(hubtest::recorded("before"), copy));
    JAGE_CHECK(hubtest::add_run(copy, "editor", {"editor", "{work}/Fixture"}, "", 0, "hang_ms", 5000));
    hubtest::Standin d;
    if (!hubtest::install_standin(home, "dddddddddddd", copy, work, scratch, true, d)) { JAGE_CHECK(false); return; }
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{fixture, "Fixture", {}, "dddddddddddd", 0}));
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    // two clicks before the first open ended start one editor
    click(app, "project-0");
    click(app, "project-0");
    JAGE_CHECK(settle(app) && wait_editor(d, 1) && editor_starts(d) == 1 && app.running_editor(fixture) != 0);
    // while it runs, a click and Open with are refused with the line that says so
    click(app, "project-0");
    JAGE_CHECK(!app.busy() && text_of(app, "projects-line").starts_with("The editor of " + fixture + " runs already (process "));
    click(app, "project-open-with-0");
    click(app, "open-with-dddddddddddd");
    JAGE_CHECK(!app.busy() && editor_starts(d) == 1);
    // once it ended, the next click starts the next one
    JAGE_CHECK(editor_ended(app, fixture));
    click(app, "project-0");
    JAGE_CHECK(settle(app) && wait_editor(d, 2) && editor_ended(app, fixture));
}

JAGE_TEST(window, the_dialogs_install_is_an_operation_with_progress_cancel_and_a_quit_that_asks) {
    const jage::test::TempDir tmp("hub-window-install");
    // a person's quit asks first; a scripted run (JAGE_BATCH) ends its operations without asking
    const ScopedEnv person("JAGE_BATCH", "");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string created = p::join(work, "Created"), steps = tmp.child("steps");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    hubtest::Standin a, c, hub;
    std::string archive, error;
    JAGE_CHECK(p::create_directories(created) && p::write_text(p::join(created, "project.json"), "{}\n") && p::create_directories(steps));
    // the console program stands in as a run that reported a quarter of its download and goes on for 30 s
    JAGE_CHECK(hubtest::add_run(steps, "engine-install", {"engine", "install", "--commit", "cccccccccccc", "--feed", "local", "--progress"},
                                "{\"progress\": {\"step\": \"download cccccccccccc\", \"done\": 1048576, \"total\": 4194304}}\n", 0, "hang_after_ms", 30000));
    JAGE_CHECK(hubtest::add_run(steps, "engine-list", {"engine", "list", "--feeds", "--progress"}, "{\"progress\": {\"step\": \"read feed local\", \"done\": 0, \"total\": 0}}\n", 0,
                                "hang_after_ms", 30000));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::pack_standin(home, "cccccccccccc", recording, work, scratch, tmp.child("feed"), c, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", tmp.child("feed"), {}, {}}, error) || !hubtest::make_standin(tmp.child("hub"), steps, work, hub)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{created, "Created", {}, "cccccccccccc", 0}));
    HubApp::Options o = options(state, false, home);
    o.hub_program = hub.program;
    HubApp app(o);
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    const auto install = [&](HubApp& w) {
        click(w, "project-0");
        return settle(w) && shown(w, "dialog-install") && (click(w, "dialog-install"), true) && frames_until(w, [&] { return text_of(w, "status-text-0").find("download") != std::string::npos; });
    };
    // the status bar shows the step and its bytes with a bar; Cancel ends the run and nothing is installed or opened
    JAGE_CHECK(install(app) && shown(app, "status-operation") && text_of(app, "status-text-0") == "Install engine cccccccccccc: download cccccccccccc, 1.0 of 4.0 MiB");
    JAGE_CHECK(app.document().find("status-progress-0")->value() == 25.0 && hubtest::calls(hub).back() == std::vector<std::string>({"engine", "install", "--commit", "cccccccccccc", "--feed", "local", "--progress"}));
    // while the run writes nothing, the window paints nothing
    for (int i = 0; i < 300 && app.idle_wait() <= 0; ++i) JAGE_CHECK(app.frame(0.016f));
    const std::uint64_t quiet = app.host().repaints();
    for (int i = 0; i < 120; ++i) JAGE_CHECK(app.frame(0.016f));
    JAGE_CHECK(app.host().repaints() == quiet && app.idle_wait() > 0 && app.operation_running());
    // a feed check beside it is a row of its own; the quit dialog counts both, and the row's Cancel ends that one alone
    app.show_page("engines");
    click(app, "engines-check");
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "status-text-1") == "Check for updates: read source local"; }));
    app.request_quit();
    JAGE_CHECK(app.quit_asked() && text_of(app, "quit-text") == "2 operations are running: cancel them and quit, or keep them running in the window.");
    click(app, "quit-keep");
    click(app, "status-cancel-1");
    JAGE_CHECK(frames_until(app, [&] { return app.document().find("status-operation-1") == nullptr; }) && app.operation_running());
    JAGE_CHECK(text_of(app, "engines-status") == "The check for updates was cancelled." && text_of(app, "status-text-0").starts_with("Install engine cccccccccccc: "));
    app.show_page("projects");
    click(app, "status-cancel-0");
    JAGE_CHECK(frames_until(app, [&] { return !app.operation_running(); }) && !shown(app, "status-operation"));
    JAGE_CHECK(app.frame(0.016f) && text_of(app, "projects-line") == "The install of engine cccccccccccc was cancelled: nothing was installed." && editor_starts(c) == 0);
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "cccccccccccc") == nullptr);
    // Quit while it runs asks; Keep it running keeps the window and the run, Cancel it and quit ends both
    JAGE_CHECK(install(app));
    app.request_quit();
    JAGE_CHECK(app.quit_asked() && shown(app, "quit-scrim") && app.frame(0.016f));
    click(app, "quit-keep");
    JAGE_CHECK(!app.quit_asked() && !shown(app, "quit-scrim") && app.operation_running() && app.frame(0.016f));
    key(app, p::Key::Q, true);
    JAGE_CHECK(app.quit_asked());
    click(app, "quit-cancel");
    JAGE_CHECK(!app.operation_running() && !app.frame(0.016f));
    // a batch run does not ask: it cancels the run and quits
    const ScopedEnv batch("JAGE_BATCH", "1");
    HubApp scripted(o);
    if (!scripted.init(error)) { JAGE_CHECK(false); return; }
    scripted.set_size(900, 600);
    scripted.show_page("projects");
    JAGE_CHECK(scripted.frame(0.016f) && install(scripted));
    scripted.request_quit();
    JAGE_CHECK(!scripted.quit_asked() && !scripted.operation_running() && !scripted.frame(0.016f));
}

JAGE_TEST(window, engine_cards_name_the_modules_and_keep_the_key_in_the_details) {
    const jage::test::TempDir tmp("hub-module-card");
    const std::string state = tmp.child("state"), home = tmp.child("home"), commit = "abcdef0-m123456abcdef";
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state), person("JAGE_BATCH", "");
    hubtest::Standin engine;
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    if (!hubtest::install_standin(home, commit, hubtest::recorded(hubtest::recorded_numbers().back()), tmp.child("w"), tmp.child("scratch"), true, engine)) { JAGE_CHECK(false); return; }
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { JAGE_CHECK(false); return; }
    app.set_size(900, 700);
    app.show_page("engines");
    JAGE_CHECK(calm(app) && text_of(app, "engine-commit-0") == "abcdef0");
    JAGE_CHECK(text_of(app, "engine-name-0") == "JAGE Engine 0.1.0-dev with Weather 1.2.0 and MMO-Terrain 2.0.0-dev 0123456");
    JAGE_CHECK(text_of(app, "engine-path-0").find("Weather 1.2.0, MMO-Terrain 2.0.0-dev 0123456") != std::string::npos);
    JAGE_CHECK(text_of(app, "engine-path-0").find("-m") == std::string::npos);
    JAGE_CHECK(text_of(app, "engine-detail-0").find(commit) != std::string::npos);
}

// Bug: the menu, the dialog and the lines named an engine with modules and the plain one of the same commit alike, so a person could open the wrong one.
JAGE_TEST(window, an_engine_with_modules_reads_differently_from_the_plain_one_wherever_a_person_chooses) {
    const jage::test::TempDir tmp("hub-window-modules");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch"), feed = tmp.child("feed");
    const std::string fixture = p::join(work, "Fixture"), created = p::join(work, "Created"), recording = hubtest::recorded(hubtest::recorded_numbers().back());
    const std::string plain = "aaaaaaaaaaaa", modular = plain + "-m123456abcdef", missing = plain + "-m999999999999";
    const std::string words = "0.1.0-dev with Weather 1.2.0 and MMO-Terrain 2.0.0-dev 0123456";
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state), person("JAGE_BATCH", "");
    hubtest::Standin a, m, offered;
    std::string archive, error;
    for (const std::string& folder : {fixture, created}) JAGE_CHECK(p::create_directories(folder) && p::write_text(p::join(folder, "project.json"), "{}\n"));
    if (!hubtest::install_standin(home, plain, recording, work, scratch, true, a) || !hubtest::install_standin(home, modular, recording, work, scratch, false, m) ||
        !hubtest::pack_standin(home, missing, recording, work, scratch, feed, offered, archive) || !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{fixture, "Fixture", "0.1.0-dev", plain, 0}));
    HubApp app(options(state, false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("engines");
    JAGE_CHECK(calm(app) && app.engine_rows().size() == 2);
    const std::string np = app.engine_rows()[0].commit() == plain ? "0" : "1", nm = np == "0" ? "1" : "0";
    JAGE_CHECK(text_of(app, "engine-name-" + np) == "JAGE Engine 0.1.0-dev" && text_of(app, "engine-name-" + nm) == "JAGE Engine " + words);
    click(app, "engine-remove-" + nm);
    JAGE_CHECK(text_of(app, "box-text").starts_with("Remove engine " + words + " (" + plain + ")? "));
    click(app, "box-cancel");
    // the row names an offer's modules where the engine library reads them from the index, else it says that it has some; only its details hold the key
    click(app, "engines-check");
    const std::string offers = [](const auto& entry) { return requires { entry.modules; } ? "MMO-Terrain and Weather" : "modules"; }(jage::build::FeedEntry{});
    JAGE_CHECK(settle(app) && text_of(app, "available-name-0") == "0.1.0-dev with " + offers + " (" + plain + ")" && text_of(app, "available-detail-0").starts_with(missing + ", from local, "));
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    click(app, "project-open-with-0");
    JAGE_CHECK(text_of(app, "open-with-text-" + plain) == "JAGE 0.1.0-dev (" + plain + "), current" && text_of(app, "open-with-text-" + modular) == "JAGE " + words + " (" + plain + ")");
    click(app, "open-with-" + modular);
    JAGE_CHECK(settle(app) && wait_editor(m, 1) && editor_starts(a) == 0 && text_of(app, "projects-line") == "Opened Fixture in the editor of engine " + words + " (" + plain + ").");
    JAGE_CHECK(text_of(app, "project-engine-0-text") == words + " \xC2\xB7 aaaaaaa" && editor_ended(app, fixture));
    // the engine a project needs is missing: the dialog names it with its modules and the installed one without
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{created, "Created", "0.1.0-dev", missing, 0}));
    app.refresh_projects();
    click(app, "project-" + std::to_string(row_of(app, created)));
    JAGE_CHECK(settle(app) && shown(app, "dialog-scrim"));
    JAGE_CHECK(text_of(app, "dialog-text") == "Created belongs to engine 0.1.0-dev with modules (" + plain + "), which is not installed. Installed is JAGE 0.1.0-dev (" + plain + ").");
    JAGE_CHECK(text_of(app, "dialog-open-current") == "Open with 0.1.0-dev " + plain);
    key(app, p::Key::Escape);
    // the engine choice of a page keeps its entries apart by commas, so the names stand without one
    app.show_page("learn");
    JAGE_CHECK(settle(app) && pick(app, "learn-engine", words + " \xC2\xB7 aaaaaaa") && app.learn_engine() == modular);
}

JAGE_TEST(window, the_engines_page_installs_uses_updates_verifies_and_removes_engines_and_keeps_the_feeds) {
    const jage::test::TempDir tmp("hub-window-engines");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch"), feed = tmp.child("feed");
    const std::string copy = tmp.child("recording"), as_b = tmp.child("recording-b"), access = tmp.child("studio.jageaccess");
    const std::string second = tmp.child("Zweiter F\xC3\xAB" "ed \xE2\x80\xAE" "deef"), secret = "hub-window-token-51e0";
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state), person("JAGE_BATCH", "");
    // the current engine has the package of linux installed; the feed's engines install it with their own jage
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), copy) && p::create_directories(second));
    jage::core::json::Value available;
    jage::core::json::ParseError perror;
    JAGE_CHECK(jage::core::json::parse(hubtest::run_stdout(copy, "export.available", 1), available, perror) && available.find("platforms") != nullptr);
    if (available.find("platforms") != nullptr)
        for (jage::core::json::Value& row : available.find("platforms")->as_array())
            if (row.find("platform")->as_string() == "linux") row.set("state", jage::core::json::Value("installed"));
    JAGE_CHECK(hubtest::add_run(copy, "export.available", {"export", "available", "--json"}, jage::core::json::write(available), 0));
    JAGE_CHECK(hubtest::add_run(copy, "hub-export-linux", {"export", "install", "linux", "--progress"},
                                hubtest::run_stdout(hubtest::recorded(hubtest::recorded_numbers().back()), "export.install.progress", 0), 0));
    JAGE_CHECK(hubtest::copy_recording(copy, as_b) && hubtest::answer_as(as_b, "bbbbbbbbbbbb"));
    hubtest::Standin a, b, c, d, e;
    std::string archive, error;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, scratch, true, a) || !hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, scratch, false, d) ||
        !hubtest::pack_standin(home, "cccccccccccc", copy, work, scratch, feed, c, archive) || !hubtest::pack_standin(home, "bbbbbbbbbbbb", as_b, work, scratch, feed, b, archive) ||
        !hubtest::pack_standin(home, "eeeeeeeeeeee", copy, work, scratch, second, e, archive) || !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    HubApp app(options(state, false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 700);
    app.show_page("engines");
    JAGE_CHECK(calm(app) && app.engine_rows().size() == 2 && text_of(app, "engines-available-line") == "Check for updates shows the versions you can install.");
    JAGE_CHECK(text_of(app, "feed-state-0") == "not checked yet");
    const int row_a = row_with(app, "engine-commit-", "aaaaaaaaaaaa"), row_d = row_with(app, "engine-commit-", "dddddddddddd");
    JAGE_CHECK(row_a >= 0 && text_of(app, "engine-name-" + std::to_string(row_a)) == "JAGE Engine 0.1.0-dev" && shown(app, "engine-current-" + std::to_string(row_a)) && !shown(app, "engines-update"));
    // an engine before the contract can be used, verified and removed, and has no platforms
    const std::string nd = std::to_string(row_d);
    JAGE_CHECK(row_d >= 0 && text_of(app, "engine-detail-" + nd).starts_with("built before JAGE Hub ("));
    // a public engine this Hub speaks with says no more than its name, its folder and its modules
    JAGE_CHECK(app.document().find("engine-detail-" + std::to_string(row_a)) == nullptr);
    JAGE_CHECK(app.document().find("engine-use-" + nd) != nullptr && app.document().find("engine-verify-" + nd) != nullptr && app.document().find("engine-remove-" + nd) != nullptr);
    JAGE_CHECK(app.document().find("engine-platforms-" + nd) == nullptr && app.document().find("engine-platforms-" + std::to_string(row_a)) != nullptr);
    // Reveal Folder shows the engine's folder; the head counts the installed versions
    click(app, "engine-reveal-" + std::to_string(row_a));
    JAGE_CHECK(app.shown_folder() == app.engine_rows()[static_cast<std::size_t>(row_a)].engine.folder && text_of(app, "engines-installed-title") == "Installed versions (2)");
    // Check feeds: the offers newest first, the later sequence of the same version offered as the update
    click(app, "engines-check");
    JAGE_CHECK(calm(app) && app.feeds_read() && text_of(app, "available-name-0") == "0.1.0-dev bbbbbbbbbbbb" && text_of(app, "available-name-1") == "0.1.0-dev cccccccccccc");
    JAGE_CHECK(text_of(app, "available-detail-0").starts_with("from local, ") && text_of(app, "available-detail-0").find("class") == std::string::npos);
    JAGE_CHECK(text_of(app, "available-detail-0").ends_with(", newer") && shown(app, "engines-update") && text_of(app, "engines-update") == "Update to 0.1.0-dev bbbbbbbbbbbb");
    // Install asks which of the current engine's platforms come along, then installs them with the engine
    click(app, "available-install-1");
    JAGE_CHECK(calm(app) && shown(app, "box-scrim") && text_of(app, "box-text") == "Install the export packages of these platforms for engine cccccccccccc too:");
    JAGE_CHECK(app.document().find("box-platform-linux") != nullptr && app.document().find("box-platform-linux")->checked());
    click(app, "box-ok");
    JAGE_CHECK(calm(app) && !shown(app, "box-scrim") && jage::hub::find_engine(jage::hub::installed_engines(home), "cccccccccccc") != nullptr);
    JAGE_CHECK(text_of(app, "engines-status").starts_with("Installed engine 0.1.0-dev cccccccccccc. Export package linux: installed"));
    const std::vector<std::vector<std::string>> called = hubtest::calls(c);
    JAGE_CHECK(std::find(called.begin(), called.end(), std::vector<std::string>({"export", "install", "linux", "--progress"})) != called.end());
    JAGE_CHECK(text_of(app, "available-detail-1").ends_with(", installed") && app.document().find("available-install-1") == nullptr && app.engine_rows().size() == 3);
    // Use makes it current
    click(app, "engine-use-" + std::to_string(row_with(app, "engine-commit-", "cccccccccccc")));
    JAGE_CHECK(calm(app) && text_of(app, "engines-status") == "Engine 0.1.0-dev cccccccccccc is current.");
    JAGE_CHECK(shown(app, "engine-current-" + std::to_string(row_with(app, "engine-commit-", "cccccccccccc"))));
    // Remove of an engine whose editor a Hub process started is refused before the box, naming the process
    const std::uint32_t me = p::current_process_id();
    JAGE_CHECK(jage::hub::record_editor(state, jage::hub::EditorRecord{"cccccccccccc", p::join(work, "Game"), me, {}}));
    click(app, "engine-remove-" + std::to_string(row_with(app, "engine-commit-", "cccccccccccc")));
    JAGE_CHECK(!shown(app, "box-scrim") && text_of(app, "engines-status") == "Engine 0.1.0-dev cccccccccccc runs the editor of " + p::join(work, "Game") + " (process " +
                                                                              std::to_string(me) + "): close that editor, then remove the engine.");
    JAGE_CHECK(p::remove_file(p::join(state, "editors.json")));
    // the box says when the engine is the current one
    click(app, "engine-remove-" + std::to_string(row_with(app, "engine-commit-", "cccccccccccc")));
    JAGE_CHECK(shown(app, "box-scrim") && text_of(app, "box-text").ends_with(" It is the current engine: none is current after it until Use picks one."));
    click(app, "box-cancel");
    JAGE_CHECK(!shown(app, "box-scrim"));
    // Verify shows the result in a box, a changed file by its name; Escape closes it
    click(app, "engine-verify-" + std::to_string(row_with(app, "engine-commit-", "aaaaaaaaaaaa")));
    JAGE_CHECK(calm(app) && shown(app, "box-scrim") && text_of(app, "box-text").starts_with("Engine 0.1.0-dev aaaaaaaaaaaa verifies: every file matches its signed manifest."));
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "box-scrim"));
    std::string text;
    JAGE_CHECK(p::read_text(p::join(a.engine, "bin/standin.json"), text) && p::write_text(p::join(a.engine, "bin/standin.json"), text + "\n"));
    click(app, "engine-verify-" + std::to_string(row_with(app, "engine-commit-", "aaaaaaaaaaaa")));
    JAGE_CHECK(calm(app) && text_of(app, "box-text").starts_with("Engine 0.1.0-dev aaaaaaaaaaaa does not verify: 1 file differs.") && text_of(app, "box-line-0").find("standin.json") != std::string::npos);
    click(app, "box-ok");
    JAGE_CHECK(!shown(app, "box-scrim"));
    // Remove asks first; Cancel keeps the engine, the box's Remove deletes it
    click(app, "engine-remove-" + std::to_string(row_with(app, "engine-commit-", "dddddddddddd")));
    JAGE_CHECK(shown(app, "box-scrim") && text_of(app, "box-text").starts_with("Remove engine 0.1.0-dev dddddddddddd? "));
    click(app, "box-cancel");
    JAGE_CHECK(calm(app) && jage::hub::find_engine(jage::hub::installed_engines(home), "dddddddddddd") != nullptr);
    click(app, "engine-remove-" + std::to_string(row_with(app, "engine-commit-", "dddddddddddd")));
    click(app, "box-ok");
    JAGE_CHECK(calm(app) && jage::hub::find_engine(jage::hub::installed_engines(home), "dddddddddddd") == nullptr && text_of(app, "engines-status") == "Removed engine 0.1.0-dev dddddddddddd.");
    JAGE_CHECK(row_with(app, "engine-commit-", "dddddddddddd") == -1);
    // a feed by access file: its service does not answer, which its row says, and the folder feed's offers stay
    jage::build::FeedAccess grant{"http://127.0.0.1:9/jage", secret, {}, "studio", p::wall_ns() / 1'000'000'000 + 86400};
    JAGE_CHECK(p::write_text(access, jage::build::write_feed_access(grant)));
    click(app, "feeds-add");
    JAGE_CHECK(shown(app, "feed-scrim"));
    p::clear_dialog_answers();
    p::queue_dialog_answer(p::DialogAnswer{true, {access}});
    click(app, "feed-access");
    JAGE_CHECK(calm(app) && !shown(app, "feed-scrim") && text_of(app, "engines-status") == "Added the source studio (http://127.0.0.1:9/jage). JAGE Hub keeps its own copy of the access file.");
    const int studio = row_with(app, "feed-name-", "studio");
    JAGE_CHECK(studio >= 0 && text_of(app, "feed-state-" + std::to_string(studio)).starts_with("not checked: ") && text_of(app, "available-name-0") == "0.1.0-dev bbbbbbbbbbbb");
    // a feed by hand: a name is needed; a folder whose name is not ASCII is read
    click(app, "feeds-add");
    click(app, "feed-add");
    JAGE_CHECK(shown(app, "feed-scrim") && text_of(app, "feed-line") == "A source by hand needs a name and a location: a folder or an https URL.");
    type_into(app, "feed-name", "second");
    type_into(app, "feed-location", second);
    click(app, "feed-add");
    JAGE_CHECK(calm(app) && !shown(app, "feed-scrim") && text_of(app, "feed-state-" + std::to_string(row_with(app, "feed-name-", "second"))) == "1 engine for this system");
    const std::string second_detail = text_of(app, "feed-detail-" + std::to_string(row_with(app, "feed-name-", "second")));
    JAGE_CHECK(second_detail.find("deef") != std::string::npos && second_detail.find("\xE2\x80\xAE") == std::string::npos);
    click(app, "feed-remove-" + std::to_string(row_with(app, "feed-name-", "second")));
    click(app, "box-ok");
    JAGE_CHECK(calm(app) && row_with(app, "feed-name-", "second") == -1 && row_with(app, "feed-name-", "studio") >= 0 && text_of(app, "engines-status") == "Removed the source second.");
    // Update to switches to the later sequence; the line is the operation's result: the engine, what it removed, the feed it could not read
    JAGE_CHECK(shown(app, "engines-update"));
    click(app, "engines-update");
    JAGE_CHECK(calm(app) && text_of(app, "engines-status").starts_with("Engine 0.1.0-dev bbbbbbbbbbbb is current. Removed 1 older engine. Source studio: "));
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "bbbbbbbbbbbb")->current && !shown(app, "engines-update"));
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "aaaaaaaaaaaa") == nullptr);
    JAGE_CHECK(jage::hub::update_text(jage::core::json::Value(jage::core::json::Object{
                   {"updated", jage::core::json::Value(false)},
                   {"engine", jage::core::json::Value(jage::core::json::Object{{"version", jage::core::json::Value("0.1.0-dev")}, {"commit", jage::core::json::Value("bbbbbbbbbbbb")}})}})) ==
               "Nothing newer: engine 0.1.0-dev bbbbbbbbbbbb stays current.");
    // the token reaches no argument of an engine's jage either
    for (const std::vector<std::string>& line : hubtest::calls(b))
        for (const std::string& word : line) JAGE_CHECK(word.find(secret) == std::string::npos);
    // a window that is no person's with a display reads no feed by itself, the switch on or not
    const std::size_t ops = app.operations().list().size();
    app.check_feeds_at_start();
    app.show_page("projects");
    app.show_page("engines");
    JAGE_CHECK(app.operations().list().size() == ops);
    // Install from file installs the archive the file dialog names, from no feed; a cancelled dialog runs nothing
    hubtest::Standin f;
    std::string chosen;
    JAGE_CHECK(hubtest::pack_standin(home, "ffffffffffff", copy, work, tmp.child("scratch-f"), tmp.child("chosen"), f, chosen));
    p::queue_dialog_answer(p::DialogAnswer{false, {}, {}});
    click(app, "engines-install-file");
    JAGE_CHECK(p::last_dialog().kind == "open" && app.operations().list().size() == ops);
    p::DialogAnswer answer;
    answer.paths = {chosen};
    p::queue_dialog_answer(answer);
    click(app, "engines-install-file");
    JAGE_CHECK(calm(app) && jage::hub::find_engine(jage::hub::installed_engines(home), "ffffffffffff") != nullptr);
    JAGE_CHECK(text_of(app, "engines-status") == "Installed engine 0.1.0-dev ffffffffffff from " + std::string(p::file_name(chosen)) + "." && row_with(app, "engine-commit-", "ffffffffffff") >= 0);
    jage::hub::WindowRun run;
    run.person = true;
    JAGE_CHECK(jage::hub::reads_feeds_unasked(run));
    run.headless = true;
    JAGE_CHECK(!jage::hub::reads_feeds_unasked(run));
    run.headless = false;
    run.frames = 5;
    JAGE_CHECK(!jage::hub::reads_feeds_unasked(run));
    run.frames = -1;
    run.screenshot = tmp.child("page.png");
    JAGE_CHECK(!jage::hub::reads_feeds_unasked(run));
    run.screenshot.clear();
    run.person = false;
    JAGE_CHECK(!jage::hub::reads_feeds_unasked(run));
    // one that does reads them when the Engines page opens, and at its start only with the switch on; a scripted run never
    HubApp::Options ro = options(state, true, home);
    ro.reads_feeds = true;
    HubApp reader(ro);
    if (!reader.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    reader.set_size(900, 700);
    reader.show_page("projects");
    click(app, "engines-check-feeds");
    JAGE_CHECK(!jage::hub::check_feeds(jage::hub::read_settings(state)));
    reader.check_feeds_at_start();
    JAGE_CHECK(reader.operations().list().empty());
    reader.show_page("engines");
    JAGE_CHECK(reader.operations().list().size() == 1 && calm(reader) && reader.feeds_read());
    click(app, "engines-check-feeds");
    JAGE_CHECK(jage::hub::check_feeds(jage::hub::read_settings(state)));
    {
        const ScopedEnv scripted("JAGE_BATCH", "1");
        reader.check_feeds_at_start();
        reader.show_page("projects");
        reader.show_page("engines");
        JAGE_CHECK(reader.operations().list().size() == 1);
    }
    reader.check_feeds_at_start();
    JAGE_CHECK(reader.operations().list().size() == 2 && calm(reader));
    // the access file's token reaches neither the window nor a log
    std::string log;
    (void)p::read_text(jage::hub::log_path(state), log);
    JAGE_CHECK(log.find(secret) == std::string::npos && app.document().dump().find(secret) == std::string::npos);
}

namespace {

namespace j = jage::core::json;

bool enabled(HubApp& app, std::string_view name) {
    const ui::Element* e = app.document().find(name);
    return e != nullptr && e->enabled();
}

// The recording of the pin with only the walk's runs where a file holds them (tools/record_contract.py, walk_plan): the stand-in answers the
// page with what the engine answered to the same lines in the same order.
bool walk_recording(const std::string& to) {
    if (!hubtest::copy_recording(hubtest::recorded("1.11"), to)) return false;
    std::vector<p::FileInfo> files;
    if (!p::list_directory(to, files)) return false;
    for (const p::FileInfo& f : files) {
        j::Value doc;
        if (f.directory || p::extension(f.name) != ".json" || !hubtest::read_json(p::join(to, f.name), doc) || doc.find("runs") == nullptr) continue;
        j::Array walk;
        for (const j::Value& run : doc.find("runs")->as_array())
            if (const j::Value* params = run.find("params"); params != nullptr && params->find("walk") != nullptr) walk.push_back(run);
        if (walk.empty()) continue;
        doc.set("runs", j::Value(std::move(walk)));
        if (!hubtest::write_json(p::join(to, f.name), doc)) return false;
    }
    return true;
}

// The first `count` lines of a recorded answer.
std::string first_lines(const std::string& text, std::size_t count) {
    std::size_t end = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t at = text.find('\n', end);
        if (at == std::string::npos) return text;
        end = at + 1;
    }
    return text.substr(0, end);
}

}  // namespace

JAGE_TEST(window, packages_walks_a_projects_packages_on_the_answers_the_engine_at_the_pin_recorded) {
    const jage::test::TempDir tmp("hub-window-packages");
    // a person's quit asks first; a scripted run (JAGE_BATCH) ends its operations without asking
    const ScopedEnv person("JAGE_BATCH", "");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string walk = p::join(work, "Walk"), shared = p::join(work, "Shared"), rec = tmp.child("recording");
    for (const std::string& f : {walk, shared}) JAGE_CHECK(p::create_directories(f) && p::write_text(p::join(f, "project.json"), "{}\n"));
    JAGE_CHECK(walk_recording(rec));
    // the update the window cancels: its first records, then it keeps going; the removal and Check feeds take long enough to be seen running
    JAGE_CHECK(hubtest::set_run_member(rec, "package.update", 0, "stdout", j::Value(first_lines(hubtest::run_stdout(rec, "package.update", 0), 2))));
    JAGE_CHECK(hubtest::set_run_member(rec, "package.update", 0, "hang_after_ms", j::Value(std::int64_t{30'000})));
    JAGE_CHECK(hubtest::set_run_member(rec, "package.remove", 0, "hang_ms", j::Value(std::int64_t{1500})));
    JAGE_CHECK(hubtest::set_run_member(rec, "package.search", 0, "hang_ms", j::Value(std::int64_t{1500})));
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", rec, work, scratch, true, a)) {
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{shared, "Shared", {}, {}, 0}) && jage::hub::record_project(state, jage::hub::ProjectEntry{walk, "Walk", {}, {}, 0}));
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 1000);
    const auto ran = [&](std::vector<std::string> line) {
        for (std::string& w : line) w = hubtest::with_work(w, work);
        const std::vector<std::vector<std::string>> c = hubtest::calls(a);
        return std::find(c.begin(), c.end(), line) != c.end();
    };
    const std::string store = p::join(work, "store"), unreached = "the feed http://127.0.0.1:9/jage is not reachable: the feed service http://127.0.0.1:9/jage does not answer";
    // the project's packages through its engine: no lock yet, so the banner's Resolve; the store holds the tone Shared resolved
    click(app, "rail-packages");
    JAGE_CHECK(app.page() == "packages" && settle(app) && app.frame(0.016f));
    JAGE_CHECK(text_of(app, "packages-engine") == "Engine 0.1.0-dev (aaaaaaaaaaaa), " + walk && shown_choice(app, "packages-project") == "Walk");
    JAGE_CHECK(shown(app, "packages-banner") && text_of(app, "packages-banner-text") == "The project has no lock yet: Resolve writes it." && text_of(app, "packages-banner-action") == "Resolve");
    JAGE_CHECK(text_of(app, "package-name-0") == "kit" && text_of(app, "package-source-0") == "path" && text_of(app, "package-signing-0") == "unsigned" && text_of(app, "package-location-0") == "../kit");
    JAGE_CHECK(text_of(app, "packages-storage") == "1 package, 1.3 KiB in " + store && shown(app, "packages-store-remove"));
    click(app, "packages-banner-action");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && !shown(app, "packages-banner") && text_of(app, "packages-line") == "Resolve the packages: kit added to 1.4.0.");
    JAGE_CHECK(text_of(app, "packages-note-0") == "kit is unsigned: its code builds and runs as your own" && ran({"package", "resolve", "--project", "{work}/Walk", "--progress"}));
    // Check feeds reads off the window's thread and names itself with a Cancel; the package Shared put into the store gets Add here
    ui::Shortcut cmd_f;
    cmd_f.ctrl = true;
    cmd_f.key = "f";
    JAGE_CHECK(app.run_shortcut(cmd_f) && app.document().focused() == app.document().find("packages-search"));
    type_into(app, "packages-search", "tone");
    click(app, "packages-check");
    JAGE_CHECK(app.document().find("packages-feeds-reading") != nullptr && app.busy() && !enabled(app, "packages-check") && shown(app, "packages-reading"));
    JAGE_CHECK(text_of(app, "packages-reading-text") == "Reading the feeds for Check feeds" && enabled(app, "packages-read-cancel"));
    JAGE_CHECK(settle(app) && app.frame(0.016f) && !shown(app, "packages-reading") && text_of(app, "available-name-0") == "tone" && text_of(app, "available-version-0") == "1.0.0");
    JAGE_CHECK(text_of(app, "available-state-0") == "in the store" && enabled(app, "available-add-0"));
    JAGE_CHECK(text_of(app, "packages-feed-0") == "Not reached: http://127.0.0.1:9/jage (" + unreached + ")");
    // a row's detail is package.info; Add runs package.add by name and the list follows
    click(app, "available-0");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "packages-detail") && text_of(app, "package-detail-text") == "Notes and chords. Licence MIT. 1.7 KiB.");
    click(app, "available-add-0");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && text_of(app, "packages-line") == "Add tone: tone added to 1.0.0." && text_of(app, "package-name-1") == "tone");
    JAGE_CHECK(text_of(app, "available-state-0") == "in the project" && app.document().find("available-add-0") == nullptr && text_of(app, "packages-note-0") == unreached);
    // the list's unverified is no warning; a feed row has Update, a path row not
    JAGE_CHECK(app.document().find("package-signing-1") == nullptr && enabled(app, "package-update-1") && !enabled(app, "package-update-0"));
    // the version choice starts at the locked version; another selection starts it there again
    click(app, "package-1");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "package-detail-versions") && shown_choice(app, "package-detail-versions") == "1.0.0 (locked)");
    JAGE_CHECK(text_of(app, "package-detail-update") == "Update to 1.0.0" && !enabled(app, "package-detail-update"));
    JAGE_CHECK(pick(app, "package-detail-versions", "1.1.0") && app.frame(0.016f) && text_of(app, "package-detail-update") == "Update to 1.1.0" && enabled(app, "package-detail-update"));
    click(app, "package-0");
    click(app, "package-1");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown_choice(app, "package-detail-versions") == "1.0.0 (locked)");
    // Update to runs with its progress in a status row, counted in packages; Quit asks, the row's Cancel ends it and the list is read again
    JAGE_CHECK(pick(app, "package-detail-versions", "1.1.0") && app.frame(0.016f));
    click(app, "package-detail-update");
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "status-text-0").find("walk-feed") != std::string::npos; }));
    JAGE_CHECK(text_of(app, "status-text-0") == "Update tone to 1.1.0: read feed " + work + "/walk-feed, 1 of 3");
    JAGE_CHECK(!enabled(app, "package-remove-1") && !enabled(app, "packages-update-all") && !enabled(app, "packages-store-remove"));
    app.request_quit();
    JAGE_CHECK(app.quit_asked() && text_of(app, "quit-text") == "Update tone to 1.1.0 is running: cancel it and quit, or keep it running in the window.");
    click(app, "quit-keep");
    JAGE_CHECK(!app.quit_asked() && app.operation_running());
    click(app, "status-cancel-0");
    JAGE_CHECK(frames_until(app, [&] { return !app.operation_running(); }) && settle(app) && app.frame(0.016f));
    JAGE_CHECK(text_of(app, "packages-line") == "Update tone to 1.1.0 was cancelled: the list shows what the project holds now." && text_of(app, "package-version-1") == "1.0.0");
    // Update all names what changes, and that a feed was not reached; Escape leaves it, its Update all runs it
    click(app, "packages-update-all");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "box-scrim") && text_of(app, "box-text") == "Not every feed was reached (the notes say which). Update all changes:");
    JAGE_CHECK(text_of(app, "box-line-0") == "tone 1.0.0 to 1.1.0" && app.document().find("box-line-1") == nullptr);
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "box-scrim") && !app.operation_running());
    click(app, "packages-update-all");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "box-scrim"));
    click(app, "box-ok");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && text_of(app, "packages-line") == "Update all packages: tone 1.0.0 to 1.1.0." && text_of(app, "package-version-1") == "1.1.0");
    JAGE_CHECK(ran({"package", "update", "--project", "{work}/Walk", "--progress"}));
    // Remove writes the project: it is never ended, a quit while it runs waits for it
    click(app, "package-remove-1");
    JAGE_CHECK(app.operation_running() && text_of(app, "packages-line") == "Remove tone: running");
    app.request_quit();
    JAGE_CHECK(app.quit_asked() && text_of(app, "quit-cancel") == "Quit when it has ended");
    JAGE_CHECK(text_of(app, "quit-text") == "Remove tone is running and is never ended in the middle: the Hub quits when it has ended, or keep it running in the window.");
    click(app, "quit-keep");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && text_of(app, "packages-line") == "Remove tone: done, tone 1.1.0 to removed." && app.document().find("package-row-1") == nullptr);
    // Remove unused asks every listed project's engine: Shared uses tone 1.0.0, so only 1.1.0 is offered
    JAGE_CHECK(text_of(app, "packages-storage") == "2 packages, 2.6 KiB in " + store);
    click(app, "packages-store-remove");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "box-scrim") && text_of(app, "box-text") == "No listed project uses these packages. Remove them from the store?");
    JAGE_CHECK(text_of(app, "box-line-0") == "tone 1.1.0, 1.3 KiB" && app.document().find("box-line-1") == nullptr && ran({"package", "list", "--project", "{work}/Shared", "--json"}));
    click(app, "box-ok");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && text_of(app, "packages-line") == "Remove 1 package from the store: done." && text_of(app, "packages-storage") == "1 package, 1.3 KiB in " + store);
    JAGE_CHECK(ran({"package", "cache", "remove", "tone@1.1.0", "--json"}));
    // another project: nothing of Walk stays and no control acts until Shared's list is read
    JAGE_CHECK(pick(app, "packages-project", "Shared"));
    JAGE_CHECK(app.document().find("package-row-0") == nullptr && text_of(app, "packages-engine").empty() && !shown(app, "packages-body"));
    JAGE_CHECK(!enabled(app, "packages-update-all") && !enabled(app, "packages-store-remove") && !enabled(app, "packages-check") && !enabled(app, "packages-banner-action"));
    JAGE_CHECK(settle(app) && app.frame(0.016f) && text_of(app, "packages-engine") == "Engine 0.1.0-dev (aaaaaaaaaaaa), " + shared && text_of(app, "package-name-1") == "tone");
}

JAGE_TEST(window, packages_passes_a_key_file_restores_shows_a_refusal_and_gates_what_an_engine_lacks) {
    const jage::test::TempDir tmp("hub-window-packages-gates");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string walk = p::join(work, "Walk"), old = p::join(work, "Old"), rec = tmp.child("recording"), without = tmp.child("recording-c");
    for (const std::string& f : {walk, old}) JAGE_CHECK(p::create_directories(f) && p::write_text(p::join(f, "project.json"), "{}\n"));
    const std::string pin = hubtest::recorded("1.11");
    JAGE_CHECK(walk_recording(rec));
    // the engine's own answers: a current lock with its package not installed, the vendor feed's search, a restore, a refused add
    j::Value listed;
    j::ParseError perror;
    JAGE_CHECK(j::parse(hubtest::run_stdout(rec, "package.list", 1), listed, perror));
    listed.find("packages")->as_array()[0].set("state", j::Value("missing"));
    JAGE_CHECK(hubtest::set_run_member(rec, "package.list", 0, "stdout", j::Value(j::write(listed))));
    const std::string vendor = hubtest::run_stdout(pin, "package.search", 0), keyed = "{work}/acme.key";
    JAGE_CHECK(vendor.find("nda:acme") != std::string::npos);
    JAGE_CHECK(hubtest::add_run(rec, "hub-search", {"package", "search", "--project", "{work}/Walk", "--json"}, vendor, 0));
    JAGE_CHECK(hubtest::add_run(rec, "hub-search-key", {"package", "search", "--key-file", keyed, "--project", "{work}/Walk", "--json"}, vendor, 0));
    JAGE_CHECK(hubtest::add_run(rec, "hub-restore", {"package", "restore", "--project", "{work}/Walk", "--key-file", keyed, "--progress"}, hubtest::run_stdout(pin, "package.restore", 0), 0));
    JAGE_CHECK(hubtest::add_run(rec, "hub-add", {"package", "add", "tone", "--key-file", keyed, "--project", "{work}/Walk", "--progress"}, hubtest::run_stdout(pin, "package.add", 6), 1));
    // A lacks package.cache; C lacks every package feature, as an engine before the package manager
    j::Value contract;
    JAGE_CHECK(j::parse(hubtest::run_stdout(rec, "contract", 0), contract, perror));
    j::Value lacking = contract;
    std::erase_if(contract.find("features")->as_array(), [](const j::Value& f) { return f.as_string() == "package.cache"; });
    std::erase_if(lacking.find("features")->as_array(), [](const j::Value& f) { return f.as_string().starts_with("package."); });
    JAGE_CHECK(hubtest::copy_recording(rec, without) && hubtest::rewrite_stdout(rec, "contract", j::write(contract), 0) && hubtest::rewrite_stdout(without, "contract", j::write(lacking), 0));
    namespace b = jage::build;
    const std::string hex = b::export_development_key(b::kKindExport, "public").public_hex();
    JAGE_CHECK(p::write_text(p::join(work, "acme.key"), b::write_export_key_file({"nda:acme", hex, false})));
    hubtest::Standin a, c;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", rec, work, scratch, true, a) || !hubtest::install_standin(home, "cccccccccccc", without, work, scratch, false, c)) {
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{old, "Old", "0.1.0-dev", "cccccccccccc", 0}) && jage::hub::record_project(state, jage::hub::ProjectEntry{walk, "Walk", {}, {}, 0}));
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 1000);
    const auto ran = [&](std::vector<std::string> line) {
        for (std::string& w : line) w = hubtest::with_work(w, work);
        const std::vector<std::vector<std::string>> called = hubtest::calls(a);
        return std::find(called.begin(), called.end(), line) != called.end();
    };
    click(app, "rail-packages");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "packages-banner") && text_of(app, "packages-banner-text") == "1 package is not installed." && text_of(app, "packages-banner-action") == "Restore");
    // an engine without package.cache: no storage and the reason on the page
    JAGE_CHECK(text_of(app, "packages-storage").empty() && !shown(app, "packages-store-remove") && text_of(app, "packages-closed").find("Storage: " + jage::hub::needs_engine("package.cache")) != std::string::npos);
    // a vendor class without its key: the key file is checked, kept, and every later read and change of the window passes it
    click(app, "packages-check");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && text_of(app, "key-class-0") == "The class nda:acme needs its key file");
    type_into(app, "key-file-0", p::join(work, "acme.key"));
    click(app, "key-use-0");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && ran({"package", "search", "--key-file", keyed, "--project", "{work}/Walk", "--json"}));
    click(app, "packages-banner-action");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && ran({"package", "restore", "--project", "{work}/Walk", "--key-file", keyed, "--progress"}));
    // a refused change shows the engine's sentence
    const int row = [&] {
        for (int i = 0; app.document().find("available-row-" + std::to_string(i)) != nullptr; ++i)
            if (text_of(app, "available-name-" + std::to_string(i)) == "tone") return i;
        return -1;
    }();
    JAGE_CHECK(row >= 0 && enabled(app, "available-add-" + std::to_string(row)));
    click(app, "available-add-" + std::to_string(row));
    JAGE_CHECK(settle(app) && app.frame(0.016f) && text_of(app, "packages-line").find("no-such-name") != std::string::npos && app.document().find("packages-line")->has_class("hub-line-error"));
    // an engine without package.list: the project's line says so and no control shows
    JAGE_CHECK(pick(app, "packages-project", "Old") && settle(app) && app.frame(0.016f));
    JAGE_CHECK(text_of(app, "packages-line") == "engine 0.1.0-dev (cccccccccccc): packages need " + jage::hub::needs_engine("package.list").substr(6) && !shown(app, "packages-body"));
}

JAGE_TEST(window, a_package_operation_counts_feeds_and_packages_and_names_a_git_source_by_its_host) {
    p::OperationState st;
    st.title = "Resolve the packages";
    st.group = "package";
    st.step = "fetch https://user:secret@git.example.com/team/kit.git";
    st.done = 1;
    st.total = 3;
    JAGE_CHECK(jage::hub::operation_text(st) == "Resolve the packages: fetch git.example.com, 1 of 3");
    st.step = "install tone 1.0.0";
    JAGE_CHECK(jage::hub::operation_text(st) == "Resolve the packages: install tone 1.0.0, 1 of 3");
    st.group = "engine";
    st.done = 1 << 20;
    st.total = 4 << 20;
    JAGE_CHECK(jage::hub::operation_text(st).ends_with(", 1.0 of 4.0 MiB"));
}

JAGE_TEST(window, learn_lists_the_chosen_engines_manual_and_help_manual_opens_its_index) {
    const jage::test::TempDir tmp("hub-window-learn");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    hubtest::Standin a, b;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded("1.11"), work, scratch, true, a) ||
        !hubtest::install_standin(home, "bbbbbbbbbbbb", hubtest::recorded("1.9"), work, scratch, false, b)) {
        JAGE_CHECK(false);
        return;
    }
    // the manual's index is there, chapter 39 is not until the test writes it
    const std::string html = p::join(a.engine, "share/jage/docs/manual/html");
    JAGE_CHECK(p::create_directories(html) && p::write_text(p::join(html, "index.html"), "<p>index</p>\n"));
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    // tall enough for chapter 39's link inside the chapter list, which scrolls in a shorter window
    app.set_size(900, 1100);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    // Help > Manual: the Learn page reads the current engine's manual and opens its index
    click(app, "menu-help");
    click(app, "menu-item-manual");
    JAGE_CHECK(app.page() == "learn" && settle(app) && app.frame(0.016f) && app.manual().ok && app.manual().commit == "aaaaaaaaaaaa");
    JAGE_CHECK(app.opened_page() == p::resolved_path(p::join(html, "index.html")));
    JAGE_CHECK(shown_choice(app, "learn-engine") == "0.1.0-dev \xC2\xB7 aaaaaaa");
    JAGE_CHECK(text_of(app, "about-hub-log") == "JAGE Hub log: /Users/someone/jage/hub/logs/hub.log" && !shown(app, "learn-line"));
    // a chapter whose page is gone says so on the page's line; once it is there its link opens it
    JAGE_CHECK(text_of(app, "learn-chapter-39").starts_with("39  "));
    click(app, "learn-chapter-39");
    JAGE_CHECK(shown(app, "learn-line") && text_of(app, "learn-line") == "the manual page " + p::join(html, "39-first-game.html") + " is not there");
    JAGE_CHECK(app.opened_page() == p::resolved_path(p::join(html, "index.html")));
    JAGE_CHECK(p::write_text(p::join(html, "39-first-game.html"), "<p>39</p>\n"));
    click(app, "learn-chapter-39");
    JAGE_CHECK(app.opened_page() == p::resolved_path(p::join(html, "39-first-game.html")));
    // without guides the chapters stand open, and the disclosure closes and opens them
    click(app, "learn-reference-toggle");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.document().find("learn-chapter-39") == nullptr);
    click(app, "learn-reference-toggle");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.document().find("learn-chapter-39") != nullptr);
    // the other engine, built before the manual feature: the gate's sentence and no links
    JAGE_CHECK(pick(app, "learn-engine", "0.1.0-dev \xC2\xB7 bbbbbbb"));
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.learn_engine() == "bbbbbbbbbbbb" && app.document().find("learn-chapter-39") == nullptr);
    JAGE_CHECK(text_of(app, "learn-line") == "engine 0.1.0-dev (bbbbbbbbbbbb) " + jage::hub::needs_engine("manual") && editor_starts(b) == 0);
    // open --engine chooses the Learn page's engine through the request folder
    std::string file;
    JAGE_CHECK(jage::hub::write_request(state, jage::hub::OpenRequest{"learn", 0, {}, "aaaaaaa"}, file, error));
    app.poll_requests();
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.learn_engine() == "aaaaaaaaaaaa" && app.document().find("learn-chapter-39") != nullptr);
}

// An engine of contract 1.18 names its game-creator guides: Learn lists them before the chapters and opens a guide's page once it is there.
JAGE_TEST(window, learn_lists_the_engines_guides_before_its_chapters_and_opens_a_guide) {
    const jage::test::TempDir tmp("hub-window-learn-guides");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch"), copy = tmp.child("rec");
    hubtest::Standin a;
    if (!hubtest::copy_recording(hubtest::recorded("1.11"), copy) || !hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, scratch, true, a)) {
        JAGE_CHECK(false);
        return;
    }
    const std::string html = p::join(a.engine, "share/jage/docs/manual/html"), guide = p::join(html, "guide-01-quickstart.html");
    JAGE_CHECK(p::create_directories(html) && p::write_text(p::join(html, "index.html"), "<p>home</p>\n"));
    // thirty chapters more than a 600 point window shows, so the chapter list scrolls
    std::string chapters = "{\"number\": 39, \"title\": \"Your first game\", \"file\": \"" + p::join(html, "39-first-game.html") + "\"}";
    for (int n = 1; n <= 30; ++n) chapters += ", {\"number\": " + std::to_string(n) + ", \"title\": \"Part " + std::to_string(n) + "\", \"file\": \"" + p::join(html, "part.html") + "\"}";
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "manual",
                                       "{\"index\": \"" + p::join(html, "index.html") + "\", \"guides\": [{\"id\": \"01-quickstart\", \"title\": \"Your first 3D game\", \"summary\": \"S.\", "
                                       "\"category\": \"getting-started\", \"level\": \"beginner\", \"minutes\": 10, \"file\": \"" + guide + "\"}], "
                                       "\"chapters\": [" + chapters + "]}\n", 0));
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 1100);
    app.show_page("learn");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.manual().ok && app.manual().guides.size() == 1);
    JAGE_CHECK(text_of(app, "learn-guides-title") == "Start here \xC2\xB7 Step-by-step guides" && text_of(app, "learn-guide-title-01-quickstart") == "Your first 3D game");
    JAGE_CHECK(text_of(app, "learn-guide-meta-01-quickstart") == "Beginner \xC2\xB7 10 min" && text_of(app, "learn-reference-title") == "Engine Internals & C++ Reference");
    const auto& rows = jage::hub::scroll_content(*app.document().find("learn-chapters")).children();
    JAGE_CHECK(rows.size() == 5 && rows[1]->name() == "learn-guides" && rows[3]->name() == "learn-topics" && rows[4]->name() == "learn-reference");
    // the topics are the Hub's table over the guides and the chapter titles: chapter 39 and the quickstart make Editor & Scenes
    JAGE_CHECK(text_of(app, "learn-topic-meta-editor-scenes") == "1 guide \xC2\xB7 1 chapter" && app.document().find("learn-topic-multiplayer") == nullptr);
    click(app, "learn-topic-editor-scenes");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.document().find("learn-topic-chapter-39") != nullptr && app.document().find("learn-topic-editor-scenes")->has_class("selected"));
    click(app, "learn-topic-editor-scenes");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.document().find("learn-topic-chapter-39") == nullptr);
    // with guides the chapters stand behind the reference's disclosure, which opens and closes them
    JAGE_CHECK(app.document().find("learn-chapter-39") == nullptr);
    click(app, "learn-reference-toggle");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.document().find("learn-chapter-39") != nullptr);
    click(app, "learn-reference-toggle");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.document().find("learn-chapter-39") == nullptr);
    click(app, "learn-reference-toggle");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.document().find("learn-chapter-39") != nullptr);
    // the rows live in the scroll view's content, so a wheel over the list moves them
    app.set_size(900, 600);
    JAGE_CHECK(app.frame(0.016f));
    (void)app.document().update();
    const ui::Element* list = app.document().find("learn-chapters");
    const float before = app.document().find("learn-reference")->box().world.y;
    ui::PointerEvent wheel;
    wheel.x = list->box().world.x + list->box().world.width / 2;
    wheel.y = list->box().world.y + list->box().world.height / 2;
    wheel.wheel_y = -200.0f;
    app.document().pointer_wheel(wheel);
    (void)app.document().update();
    const float down = app.document().find("learn-reference")->box().world.y;
    wheel.wheel_y = 200.0f;
    app.document().pointer_wheel(wheel);
    (void)app.document().update();
    const float back = app.document().find("learn-reference")->box().world.y;
    JAGE_CHECK(down != before || back != down);
    click(app, "learn-guide-01-quickstart");
    JAGE_CHECK(shown(app, "learn-line") && text_of(app, "learn-line") == "the manual page " + guide + " is not there" && app.opened_page().empty());
    JAGE_CHECK(p::write_text(guide, "<p>guide</p>\n"));
    click(app, "learn-guide-01-quickstart");
    JAGE_CHECK(app.opened_page() == p::resolved_path(guide));
}

JAGE_TEST(window, help_manual_opens_only_the_index_it_asked_for_and_a_failed_read_is_tried_again) {
    const jage::test::TempDir tmp("hub-window-manual-read");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string copy = tmp.child("broken");
    std::vector<std::uint8_t> manual_file;
    // c answers its manual query with no JSON until the test puts the recorded answer back
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded("1.11"), copy) && p::read_file(p::join(copy, "manual.json"), manual_file));
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "manual", "not a manual\n", 0));
    hubtest::Standin a, b, c;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded("1.9"), work, scratch, true, a) ||
        !hubtest::install_standin(home, "bbbbbbbbbbbb", hubtest::recorded("1.11"), work, scratch, false, b) ||
        !hubtest::install_standin(home, "cccccccccccc", copy, work, scratch, false, c)) {
        JAGE_CHECK(false);
        return;
    }
    for (const hubtest::Standin* s : {&b, &c}) {
        const std::string html = p::join(s->engine, "share/jage/docs/manual/html");
        JAGE_CHECK(p::create_directories(html) && p::write_text(p::join(html, "index.html"), "<p>index</p>\n"));
    }
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    // Help > Manual with a current engine before the feature: its sentence, and the wish ends with that read
    click(app, "menu-help");
    click(app, "menu-item-manual");
    JAGE_CHECK(app.page() == "learn" && settle(app) && app.frame(0.016f) && !app.manual().ok && app.opened_page().empty());
    JAGE_CHECK(text_of(app, "learn-line") == "engine 0.1.0-dev (aaaaaaaaaaaa) " + jage::hub::needs_engine("manual"));
    // picking another engine reads its manual and opens no page nobody asked for
    JAGE_CHECK(pick(app, "learn-engine", "0.1.0-dev \xC2\xB7 bbbbbbb"));
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.manual().ok && app.manual().commit == "bbbbbbbbbbbb" && app.opened_page().empty());
    // a read that failed is read again when the page is shown again, without a restart
    JAGE_CHECK(pick(app, "learn-engine", "0.1.0-dev \xC2\xB7 ccccccc"));
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.manual().commit == "cccccccccccc" && !app.manual().ok && shown(app, "learn-line"));
    // Help > Manual reads it again; that read fails too and ends the wish, so the next good read opens nothing
    click(app, "menu-help");
    click(app, "menu-item-manual");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.manual().commit == "cccccccccccc" && !app.manual().ok && app.opened_page().empty());
    JAGE_CHECK(p::write_file(p::join(copy, "manual.json"), manual_file));
    app.show_page("projects");
    app.show_page("learn");
    JAGE_CHECK(settle(app) && app.frame(0.016f) && app.manual().commit == "cccccccccccc" && app.manual().ok && app.document().find("learn-chapter-39") != nullptr);
    JAGE_CHECK(app.opened_page().empty());
}

JAGE_TEST(window, about_names_this_build_the_contract_it_speaks_and_the_keys_it_trusts) {
    const jage::test::TempDir tmp("hub-window-about");
    HubApp::Options o = options(tmp.path());
    o.identity = {};
    HubApp app(o);
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("about");
    JAGE_CHECK(app.frame(0.016f));
    const std::string version(jage::hub::hub_version()), commit(jage::hub::hub_build_commit()), pin(jage::hub::hub_engine_pin());
    JAGE_CHECK(version == std::string(jage::hub::hub_version_name()) + "+" + commit && commit.size() == 12 && pin.size() == 40);
    JAGE_CHECK(text_of(app, "about-version") == "JAGE Hub " + version && text_of(app, "about-commit") == "Commit " + commit);
    JAGE_CHECK(text_of(app, "about-engine") == "Built on JAGE engine " + std::string(jage::core::version_name()) + ", commit " + pin.substr(0, 12));
    JAGE_CHECK(text_of(app, "about-contract") == "Speaks the engine contract 1");
    // a build tree without a compiled Hub key trusts the development key and says so, and runs from a build folder
    const std::vector<jage::build::HubKey> keys = jage::build::trusted_hub_keys();
    JAGE_CHECK(!keys.empty() && text_of(app, "about-key-0") == keys[0].id + (keys[0].development ? ", the development key" : ""));
    if (!jage::build::hub_keys_compiled()) JAGE_CHECK(text_of(app, "about-development") == "This build trusts the development key: packages are checked for damage, not for origin.");
    JAGE_CHECK(shown(app, "about-build-folder") && text_of(app, "about-build-folder") == "This JAGE Hub runs from a build folder.");
    // Learn names the editor's log in the engine's user data folder and this Hub's own log
    app.show_page("learn");
    JAGE_CHECK(app.frame(0.016f) && text_of(app, "about-hub-log") == "JAGE Hub log: " + jage::hub::log_path(tmp.path()));
    JAGE_CHECK(text_of(app, "about-editor-log") == "Editor log: " + p::join(p::join(jage::hub::jage_folder(), "logs"), "editor.log"));
}

namespace {

// A recording with only the Platforms page's runs where a file holds them (tools/record_contract.py, record_platforms): the stand-in answers the
// page with what the engine answered to the same lines in the same order.
bool platforms_recording(const std::string& from, const std::string& to) {
    if (!hubtest::copy_recording(from, to)) return false;
    std::vector<p::FileInfo> files;
    if (!p::list_directory(to, files)) return false;
    for (const p::FileInfo& f : files) {
        jage::core::json::Value doc;
        if (f.directory || p::extension(f.name) != ".json" || !hubtest::read_json(p::join(to, f.name), doc) || doc.find("runs") == nullptr) continue;
        jage::core::json::Array page;
        for (const jage::core::json::Value& run : doc.find("runs")->as_array())
            if (const jage::core::json::Value* params = run.find("params"); params != nullptr && params->find("page") != nullptr) page.push_back(run);
        if (page.empty()) continue;
        doc.set("runs", jage::core::json::Value(std::move(page)));
        if (!hubtest::write_json(p::join(to, f.name), doc)) return false;
    }
    return true;
}

// The licence text of the run `index` of module.licence in a recording.
std::string licence_text(const std::string& recording, std::size_t index) {
    jage::core::json::Value v;
    jage::core::json::ParseError error;
    if (!jage::core::json::parse(hubtest::run_stdout(recording, "module.licence", index), v, error) || v.find("licences") == nullptr) return {};
    return v.find("licences")->as_array().front().find("text")->as_string();
}

}  // namespace

JAGE_TEST(window, platforms_installs_with_a_persons_acceptance_fixes_verifies_removes_and_lists_the_devices) {
    const jage::test::TempDir tmp("hub-window-platforms");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch"), rec = tmp.child("recording");
    JAGE_CHECK(platforms_recording(hubtest::recorded("1.13"), rec));
    const std::string first = licence_text(rec, 0), second = licence_text(rec, 3);
    const std::string first_hash = jage::core::sha256(first).hex(), second_hash = jage::core::sha256(second).hex();
    JAGE_CHECK(!first.empty() && !second.empty() && first != second);
    hubtest::Standin a;
    std::string error;
    if (!p::create_directories(tmp.child("feed")) || !hubtest::install_standin(home, "aaaaaaaaaaaa", rec, work, scratch, true, a) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", tmp.child("feed"), {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    HubApp app(options(state, false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 1000);
    const auto at = [&](std::vector<std::string> line) {
        for (std::string& w : line) w = hubtest::with_work(w, work);
        const std::vector<std::vector<std::string>> c = hubtest::calls(a);
        return static_cast<std::size_t>(std::find(c.begin(), c.end(), line) - c.begin());
    };
    const auto ran = [&](std::vector<std::string> line) { return at(std::move(line)) < hubtest::calls(a).size(); };
    const auto installs = [&] {
        std::size_t n = 0;
        for (const std::vector<std::string>& c : hubtest::calls(a)) n += c.size() > 3 && c[0] == "engine" && c[1] == "module" && c[2] == "install";
        return n;
    };
    // the chosen engine's platforms: the feed offers Android's runtime and its tools are missing; doctor read the feeds, so its finding of the
    // runtime is runnable, and the machine's findings stand below
    click(app, "rail-platforms");
    JAGE_CHECK(app.page() == "platforms" && settle(app) && app.frame(0.016f));
    const int row = row_with(app, "platform-name-", "Android"), ios = row_with(app, "platform-name-", "iOS"), linux_row = row_with(app, "platform-name-", "Linux");
    JAGE_CHECK(row >= 0 && ios >= 0 && linux_row >= 0);
    const std::string n = std::to_string(row), l = std::to_string(linux_row);
    JAGE_CHECK(shown_choice(app, "platforms-engine") == "0.1.0-dev \xC2\xB7 aaaaaaa");
    JAGE_CHECK(text_of(app, "platform-state-" + n) == "runtime available; tools missing, 439 bytes to download" && text_of(app, "platform-action-" + n) == "Install Android tools (439 bytes)");
    JAGE_CHECK(text_of(app, "platform-finding-text-" + n + "-0").starts_with("Error: the Android tools a build needs are missing") && app.document().find("platform-fix-" + n + "-0") == nullptr);
    JAGE_CHECK(text_of(app, "platform-finding-text-" + n + "-1").starts_with("Warning: not installed: the feed fixture offers it") && app.document().find("platform-fix-" + n + "-1") != nullptr);
    JAGE_CHECK(text_of(app, "platform-state-" + l) == "runtime available; tools from the environment: ready" && text_of(app, "platform-action-" + l) == "Install Linux");
    JAGE_CHECK(text_of(app, "platform-finding-text-" + l + "-0") == "Warning: not installed: the feed fixture offers it: linux-0.1.0-dev+bc942942a52c.jageexport. Fix: jage export install linux");
    JAGE_CHECK(text_of(app, "platforms-machine-0").starts_with("Error: the engine's C# toolchain is incomplete") && !shown(app, "platforms-reading"));
    JAGE_CHECK(ran({"doctor", "--platform", "android", "--platform", "ios", "--platform", "linux", "--platform", "macos", "--platform", "windows", "--json"}));
    // this engine speaks contract 1.13 and would speak to every device, so no list is offered
    for (const std::string& k : {n, std::to_string(ios)})
        JAGE_CHECK(text_of(app, "platform-devices-" + k).find("needs an engine of contract 1.20") != std::string::npos && app.document().find("platform-devices-look-" + k) == nullptr);
    // Install reads the plan and the text; the dialog shows the text in a scroll view with its hash, the free licence by its link
    click(app, "platform-action-" + n);
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim") && shown(app, "licence-accept") && !shown(app, "platforms-reading"));
    JAGE_CHECK(text_of(app, "licence-name-0") == "fixture-licence, SHA-256 " + first_hash && text_of(app, "licence-text-0-0") == "Fixture terms \xc2\xa9 2026 & conditions.");
    JAGE_CHECK(text_of(app, "licence-text-0-1") == "Accept them for yourself, nobody else does." && text_of(app, "licence-text-0-2") == " ");
    JAGE_CHECK(text_of(app, "licence-link-0") == "Fixture free licence: its terms ask for no acceptance here." && text_of(app, "licence-part-0") == "tool: tool-1.0.zip, 265 bytes");
    JAGE_CHECK(text_of(app, "licence-total") == "Downloads 439 bytes, after the runtime." && app.document().find("licence-texts")->type() == "ScrollView");
    // Decline starts nothing
    click(app, "licence-decline");
    JAGE_CHECK(settle(app) && !shown(app, "licence-scrim") && text_of(app, "platforms-line") == "Declined: nothing was downloaded or installed." && installs() == 0);
    JAGE_CHECK(!ran({"export", "install", "android", "--progress"}));
    // Accept: the runtime the feed offers, then the tools with the hash of the text that was shown, both operations of one chain
    click(app, "platform-action-" + n);
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim"));
    click(app, "licence-accept");
    JAGE_CHECK(!shown(app, "licence-scrim") && calm(app) && app.frame(0.016f));
    const std::vector<std::string> accepted = {"engine", "module", "install", "android", "--accept-licence", "fixture-licence=" + first_hash.substr(0, 12), "--progress"};
    JAGE_CHECK(ran({"export", "install", "android", "--progress"}) && ran(accepted) && at({"export", "install", "android", "--progress"}) < at(accepted) && installs() == 1);
    JAGE_CHECK(text_of(app, "platforms-line") == "Install Android: tool 1.0 installed, kit 2.1 installed.");
    JAGE_CHECK(text_of(app, "platform-state-" + n) == "runtime installed; tools ready (60 bytes in the tool home)" && shown(app, "platform-verify-" + n));
    // Verify shows the module's findings; Remove asks first and is a write the page waits for
    click(app, "platform-verify-" + n);
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "box-scrim") && text_of(app, "box-text") == "The Android tools verify:" && text_of(app, "box-line-0").starts_with("Ok: tool 1.0 verifies"));
    click(app, "box-ok");
    click(app, "platform-remove-" + n);
    JAGE_CHECK(shown(app, "box-scrim") && text_of(app, "box-line-0") == "Fixture tool 1.0: installed, 27 bytes, in " + hubtest::with_work("{work}/home/tools/fx/tool/1.0", work));
    click(app, "box-ok");
    JAGE_CHECK(calm(app) && app.frame(0.016f) && text_of(app, "platforms-line") == "Remove the Android tools: removed tool, kit.");
    // the text was accepted before: Install asks nothing and passes no acceptance, the engine's record decides
    JAGE_CHECK(text_of(app, "platform-action-" + n) == "Install Android tools (439 bytes)" && text_of(app, "platform-state-" + n) == "runtime installed; tools missing, 439 bytes to download");
    click(app, "platform-action-" + n);
    JAGE_CHECK(calm(app) && app.frame(0.016f) && !shown(app, "licence-scrim") && ran({"engine", "module", "install", "android", "--progress"}) && installs() == 2);
    JAGE_CHECK(text_of(app, "platforms-line") == "Install the Android tools: tool 1.0 installed, kit 2.1 installed.");
    click(app, "platform-remove-" + n);
    click(app, "box-ok");
    JAGE_CHECK(calm(app) && app.frame(0.016f) && shown(app, "platform-action-" + n));
    // the missing tools are a runnable finding now: Fix runs the module's fix as an operation
    JAGE_CHECK(app.document().find("platform-fix-" + n + "-0") != nullptr);
    click(app, "platform-details-" + n);
    click(app, "platform-fix-" + n + "-0");
    JAGE_CHECK(calm(app) && app.frame(0.016f) && ran({"engine", "module", "fix", "android", "--finding", "platform.android.tools", "--progress"}));
    JAGE_CHECK(text_of(app, "platforms-line") == "Fix platform.android.tools: the android module's tool 1.0 installed, kit 2.1 installed." && installs() == 2);
    click(app, "platform-remove-" + n);
    click(app, "box-ok");
    JAGE_CHECK(calm(app) && app.frame(0.016f) && shown(app, "platform-action-" + n));
    // doctor's finding of the linux runtime the feed offers: its Fix is the runtime's install, never doctor --fix
    click(app, "platform-details-" + l);
    std::vector<std::string> wide;
    find_overlaps(*app.document().find("platforms-list"), wide);
    for (const std::string& w : wide) std::printf("    %s\n", w.c_str());
    JAGE_CHECK(wide.empty());
    click(app, "platform-fix-" + l + "-0");
    JAGE_CHECK(calm(app) && app.frame(0.016f) && ran({"export", "install", "linux", "--progress"}));
    JAGE_CHECK(text_of(app, "platforms-line") == "Install the Linux runtime: the runtime is installed." && text_of(app, "platform-state-" + l) == "runtime installed; tools from the environment: ready");
    for (const std::vector<std::string>& c : hubtest::calls(a)) JAGE_CHECK(!(c.size() > 1 && c[0] == "doctor" && std::find(c.begin(), c.end(), "--fix") != c.end()));
    // the publisher changed the text: Install asks again with the new text, and the acceptance names its hash
    click(app, "platform-action-" + n);
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim") && text_of(app, "licence-text-0-0") == "Fixture terms \xc2\xa9 2026 & conditions, second edition.");
    JAGE_CHECK(text_of(app, "licence-name-0") == "fixture-licence, SHA-256 " + second_hash && text_of(app, "licence-total") == "Downloads 439 bytes.");
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "licence-scrim") && installs() == 2);
    click(app, "platform-action-" + n);
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim"));
    click(app, "licence-accept");
    JAGE_CHECK(calm(app) && app.frame(0.016f) && ran({"engine", "module", "install", "android", "--accept-licence", "fixture-licence=" + second_hash.substr(0, 12), "--progress"}));
    // the Hub passed no acceptance of its own: one install named the text the person accepted, the other none, as the engine's record allowed
    std::size_t without = 0;
    for (const std::vector<std::string>& c : hubtest::calls(a))
        if (c.size() > 3 && c[2] == "install" && c[0] == "engine") without += std::find(c.begin(), c.end(), "--accept-licence") == c.end();
    JAGE_CHECK(without == 1);
}

JAGE_TEST(window, platforms_gates_what_an_engine_lacks_refuses_a_text_it_cannot_show_and_cancels_an_install) {
    const jage::test::TempDir tmp("hub-window-platforms-gates");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string hostile = tmp.child("recording-a"), older = tmp.child("recording-b"), slow = tmp.child("recording-e"), all = hubtest::recorded("1.13");
    JAGE_CHECK(platforms_recording(all, hostile) && platforms_recording(hubtest::recorded("1.11"), older) && platforms_recording(all, slow));
    // A: a licence text with a right-to-left override, hashed as the engine would
    const std::string bad = "Fixture terms \xe2\x80\xae" "won't bind you.\n";
    jage::core::json::Value answer;
    jage::core::json::ParseError perror;
    JAGE_CHECK(jage::core::json::parse(hubtest::run_stdout(hostile, "module.licence", 0), answer, perror));
    jage::core::json::Value& l = answer.find("licences")->as_array().front();
    l.set("text", jage::core::json::Value(bad));
    l.set("sha256", jage::core::json::Value(jage::core::sha256(bad).hex()));
    for (std::size_t i = 0; i < 2; ++i) JAGE_CHECK(hubtest::set_run_member(hostile, "module.licence", i, "stdout", jage::core::json::Value(jage::core::json::write(answer))));
    // E: the install writes its first record and keeps going
    JAGE_CHECK(hubtest::set_run_member(slow, "module.install", 0, "stdout", jage::core::json::Value(std::string("{\"progress\":{\"step\":\"download tool\",\"done\":0,\"total\":265}}\n"))));
    JAGE_CHECK(hubtest::set_run_member(slow, "module.install", 0, "hang_after_ms", jage::core::json::Value(std::int64_t{30'000})));
    hubtest::Standin a, b, d, e;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hostile, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", older, work, scratch, false, b) ||
        !hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, scratch, false, d) || !hubtest::install_standin(home, "eeeeeeeeeeee", slow, work, scratch, false, e)) {
        JAGE_CHECK(false);
        return;
    }
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 1000);
    click(app, "rail-platforms");
    JAGE_CHECK(settle(app) && app.frame(0.016f));
    const std::string n = std::to_string(row_with(app, "platform-name-", "Android"));
    // the text holds a mark the window would not show as written: no Accept, the sentence, Escape leaves
    click(app, "platform-action-" + n);
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim") && !shown(app, "licence-accept"));
    JAGE_CHECK(text_of(app, "licence-line").find("holds characters JAGE Hub cannot show as written") != std::string::npos);
    JAGE_CHECK(text_of(app, "licence-text-0-0") == "Fixture terms \xef\xbf\xbd" "won't bind you.");
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "licence-scrim"));
    for (const std::vector<std::string>& c : hubtest::calls(a)) JAGE_CHECK(!(c.size() > 2 && c[2] == "install"));
    // B speaks contract 1.11: modules, no device list and no fix
    JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 bbbbbbb") && settle(app) && app.frame(0.016f));
    const std::string m = std::to_string(row_with(app, "platform-name-", "Android"));
    JAGE_CHECK(text_of(app, "platform-devices-" + m) == "Devices: " + jage::hub::needs_engine("devices") && jage::hub::needs_engine("devices").ends_with("(contract 1.12)"));
    JAGE_CHECK(text_of(app, "platform-action-" + m).starts_with("Install Android tools") && app.document().find("platform-fix-" + m + "-1") != nullptr);
    // D was built before the contract: the page says which engine it needs
    JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 ddddddd") && settle(app) && app.frame(0.016f));
    JAGE_CHECK(text_of(app, "platforms-line") == "Engine 0.1.0-dev (dddddddddddd): built before JAGE Hub. The Platforms page " + jage::hub::needs_engine("contract") + ".");
    JAGE_CHECK(app.document().find("platform-row-0") == nullptr);
    // E: the runtime installs, then Cancel ends the tools install's tree and the line says so
    JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 eeeeeee") && settle(app) && app.frame(0.016f));
    const std::string k = std::to_string(row_with(app, "platform-name-", "Android"));
    click(app, "platform-action-" + k);
    JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim"));
    click(app, "licence-accept");
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "status-text-0").find("download tool") != std::string::npos; }));
    JAGE_CHECK(text_of(app, "status-text-0") == "Install Android: download tool, 0 of 265 bytes" && !app.document().find("platform-action-" + k)->enabled());
    click(app, "status-cancel-0");
    JAGE_CHECK(frames_until(app, [&] { return !app.operation_running(); }) && settle(app) && app.frame(0.016f));
    JAGE_CHECK(text_of(app, "platforms-line") == "Install Android was cancelled: a part that was not finished is not in place.");
}

namespace {

// Drops the first `count` runs of `feature` in a copied recording, so the stand-in's first answer is a later one.
bool drop_runs(const std::string& folder, std::string_view feature, std::size_t count) {
    jage::core::json::Value doc;
    const std::string file = p::join(folder, std::string(feature) + ".json");
    if (!hubtest::read_json(file, doc) || doc.find("runs") == nullptr) return false;
    jage::core::json::Array& runs = doc.find("runs")->as_array();
    if (runs.size() <= count) return false;
    runs.erase(runs.begin(), runs.begin() + static_cast<std::ptrdiff_t>(count));
    return hubtest::write_json(file, doc);
}

bool any_install(const hubtest::Standin& s) {
    for (const std::vector<std::string>& c : hubtest::calls(s))
        if ((c.size() > 2 && c[2] == "install") || (c.size() > 1 && c[0] == "export" && c[1] == "install")) return true;
    return false;
}

}  // namespace

JAGE_TEST(window, platforms_runs_no_device_command_before_a_persons_press) {
    const jage::test::TempDir tmp("hub-window-device-check");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch"), rec = tmp.child("recording"), older = tmp.child("older");
    // the first list finds no adb, the next one the devices
    const std::string no_adb = "no adb to list Android devices: install JAGE's own with jage engine module install android --part platform-tools";
    JAGE_CHECK(platforms_recording(hubtest::recorded("1.20"), rec) && platforms_recording(hubtest::recorded("1.17"), older));
    jage::core::json::Value devices;
    JAGE_CHECK(hubtest::read_json(p::join(rec, "devices.json"), devices));
    jage::core::json::Array& device_runs = devices.find("runs")->as_array();
    jage::core::json::Value refused = device_runs.front();
    refused.set("stdout", jage::core::json::Value(no_adb + "\n"));
    refused.set("exit", jage::core::json::Value(std::int64_t{1}));
    device_runs.insert(device_runs.begin(), std::move(refused));
    JAGE_CHECK(hubtest::write_json(p::join(rec, "devices.json"), devices));
    hubtest::Standin a, b;
    std::string error;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", rec, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", older, work, scratch, false, b)) { JAGE_CHECK(false); return; }
    // the stand-in writes the variable into its calls when a child sees it
    const ScopedEnv serial("ANDROID_SERIAL", "TABLET");
    using Calls = std::vector<std::vector<std::string>>;
    const auto device_calls = [](const hubtest::Standin& s) {
        Calls out;
        for (const std::vector<std::string>& c : hubtest::calls(s))
            if (c.size() > 1 && c[0] == "engine" && c[1] == "devices") out.push_back(c);
        return out;
    };
    const auto shown_for = [](HubApp& app, double seconds) {
        const std::int64_t end = p::monotonic_ns() + static_cast<std::int64_t>(seconds * 1e9);
        while (p::monotonic_ns() < end) {
            (void)app.frame(0.016f);
            p::sleep_ns(20'000'000);
        }
    };
    // the page a start restores or a request names, reached again from another page, and with the older engine chosen
    HubApp app(options(tmp.child("state"), false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 1000);
    app.show_page("platforms");
    JAGE_CHECK(settle(app));
    shown_for(app, 3.0);
    app.show_page("projects");
    app.show_page("platforms");
    JAGE_CHECK(settle(app));
    shown_for(app, 3.0);
    JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 bbbbbbb") && settle(app));
    const std::string m = std::to_string(row_with(app, "platform-name-", "Android"));
    shown_for(app, 3.0);
    JAGE_CHECK(text_of(app, "platform-devices-" + m).find("needs an engine of contract 1.20") != std::string::npos && app.document().find("platform-devices-look-" + m) == nullptr);
    JAGE_CHECK(device_calls(a).empty() && device_calls(b).empty());
    // one press is one list, and nothing follows it
    JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 aaaaaaa") && settle(app) && app.frame(0.016f));
    const std::string n = std::to_string(row_with(app, "platform-name-", "Android"));
    click(app, "platform-details-" + n);
    JAGE_CHECK(text_of(app, "platform-devices-look-" + n) == "Look for connected devices");
    click(app, "platform-devices-look-" + n);
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "platform-devices-" + n) == "Devices: " + no_adb; }));
    const std::vector<std::string> list = {"engine", "devices", "--platform", "android", "--json"}, check = {"engine", "devices", "--platform", "android", "--device", "R5CX", "--json"};
    shown_for(app, 3.0);
    JAGE_CHECK(device_calls(a) == Calls{list});
    click(app, "platform-devices-look-" + n);
    JAGE_CHECK(frames_until(app, [&] { return app.document().find("platform-device-check-" + n + "-0") != nullptr; }));
    JAGE_CHECK(text_of(app, "platform-device-" + n + "-0") == "Pixel 8a (Pixel_8a): connected" && text_of(app, "platform-device-check-" + n + "-0") == "Check this device");
    JAGE_CHECK(text_of(app, "platform-device-" + n + "-3") == "LOCKED: unlock the device and allow USB debugging for this computer");
    JAGE_CHECK(app.document().find("platform-device-check-" + n + "-3") == nullptr && text_of(app, "platform-sentence-" + n).ends_with(" 3 devices connected."));
    JAGE_CHECK(device_calls(a) == (Calls{list, list}));
    // the check of one device names it, and the next look offers every check again
    click(app, "platform-device-check-" + n + "-0");
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "platform-device-" + n + "-0") == "Pixel 8a (Pixel_8a), Android API 35: usable"; }));
    JAGE_CHECK(text_of(app, "platform-device-" + n + "-1").ends_with(": connected") && device_calls(a) == (Calls{list, list, check}));
    click(app, "platform-devices-look-" + n);
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "platform-device-" + n + "-0") == "Pixel 8a (Pixel_8a): connected"; }));
    JAGE_CHECK(device_calls(a) == (Calls{list, list, check, list}));
    const std::string i = std::to_string(row_with(app, "platform-name-", "iOS"));
    click(app, "platform-details-" + i);
    click(app, "platform-devices-look-" + i);
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "platform-devices-" + i).starts_with("no iOS device is connected"); }));
    JAGE_CHECK(device_calls(a) == (Calls{list, list, check, list, {"engine", "devices", "--platform", "ios", "--json"}}));
}

JAGE_TEST(window, platforms_chains_keep_their_engine_reads_end_on_cancel_and_quit_and_a_slow_device_read_never_spins) {
    const jage::test::TempDir tmp("hub-window-platforms-chains");
    // a person's quit asks first; a scripted run (JAGE_BATCH) ends its operations without asking
    const ScopedEnv person("JAGE_BATCH", "");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string all = hubtest::recorded("1.13");
    const std::string chain = tmp.child("r-chain"), plain = tmp.child("r-plain"), stuck = tmp.child("r-stuck"), ready = tmp.child("r-ready"), update = tmp.child("r-update"),
                      fixing = tmp.child("r-fixing"), slow = tmp.child("r-slow"), late = tmp.child("r-late");
    for (const std::string& r : {chain, plain, stuck, ready, update, fixing, late}) JAGE_CHECK(platforms_recording(all, r));
    JAGE_CHECK(platforms_recording(hubtest::recorded("1.20"), slow));
    // chain: the runtime install takes a while; stuck: the licence read does not end; ready: the tools are in and their removal takes 3 s;
    // update: a part of another version; fixing: the missing tools a runnable finding whose fix keeps going; slow: every android device list takes 6 s
    JAGE_CHECK(hubtest::set_run_member(chain, "export.install.progress", 0, "hang_ms", jage::core::json::Value(std::int64_t{8000})));
    for (std::size_t i = 0; i < 5; ++i) JAGE_CHECK(hubtest::set_run_member(stuck, "module.licence", i, "hang_ms", jage::core::json::Value(std::int64_t{60'000})));
    JAGE_CHECK(drop_runs(ready, "module.list", 1) && hubtest::set_run_member(ready, "module.remove", 0, "hang_ms", jage::core::json::Value(std::int64_t{3000})));
    jage::core::json::Value listed;
    jage::core::json::ParseError perror;
    JAGE_CHECK(jage::core::json::parse(hubtest::run_stdout(update, "module.list", 0), listed, perror));
    jage::core::json::Value& android = listed.find("modules")->as_array().front();
    android.set("state", jage::core::json::Value(std::string("update")));
    android.find("parts")->as_array().front().set("installed_version", jage::core::json::Value(std::string("0.9")));
    JAGE_CHECK(hubtest::set_run_member(update, "module.list", 0, "stdout", jage::core::json::Value(jage::core::json::write(listed))));
    JAGE_CHECK(drop_runs(fixing, "module.list", 2));
    JAGE_CHECK(hubtest::set_run_member(fixing, "module.fix", 0, "stdout", jage::core::json::Value(std::string("{\"progress\":{\"step\":\"download tool\",\"done\":0,\"total\":265}}\n"))));
    JAGE_CHECK(hubtest::set_run_member(fixing, "module.fix", 0, "hang_after_ms", jage::core::json::Value(std::int64_t{30'000})));
    JAGE_CHECK(hubtest::set_run_member(slow, "devices", 0, "hang_after_ms", jage::core::json::Value(std::int64_t{6000})));
    JAGE_CHECK(hubtest::set_run_member(late, "module.licence", 0, "hang_ms", jage::core::json::Value(std::int64_t{1500})));
    hubtest::Standin a, b, c, d, e, f, g, h;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", chain, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", plain, work, scratch, false, b) ||
        !hubtest::install_standin(home, "abababababab", plain, work, scratch, false, g) || !hubtest::install_standin(home, "aeaeaeaeaeae", late, work, scratch, false, h) ||
        !hubtest::install_standin(home, "cccccccccccc", stuck, work, scratch, false, c) || !hubtest::install_standin(home, "dddddddddddd", ready, work, scratch, false, d) ||
        !hubtest::install_standin(home, "eeeeeeeeeeee", update, work, scratch, false, e) || !hubtest::install_standin(home, "ffffffffffff", fixing, work, scratch, false, f)) {
        JAGE_CHECK(false);
        return;
    }
    std::string error;
    {
        HubApp app(options(state, false, home));
        if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
        app.set_size(1100, 1000);
        click(app, "rail-platforms");
        JAGE_CHECK(settle(app) && app.frame(0.016f));
        std::string n = std::to_string(row_with(app, "platform-name-", "Android"));
        // Install Android on A, accepted; while A's runtime installs the person looks at B: the tools still install on A with A's acceptance
        click(app, "platform-action-" + n);
        JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim"));
        click(app, "licence-accept");
        JAGE_CHECK(frames_until(app, [&] { return app.operation_running(); }));
        JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 bbbbbbb"));
        JAGE_CHECK(frames_until(app, [&] { return app.platforms().read_done && app.platforms().read.engine.commit.starts_with("bbbbbbbbbbbb"); }) && app.operation_running());
        JAGE_CHECK(frames_until(app, [&] { return !app.operation_running(); }) && calm(app) && app.frame(0.016f));
        const std::string hash = jage::core::sha256(licence_text(chain, 0)).hex().substr(0, 12);
        const std::vector<std::vector<std::string>> on_a = hubtest::calls(a);
        JAGE_CHECK(std::find(on_a.begin(), on_a.end(), (std::vector<std::string>{"engine", "module", "install", "android", "--accept-licence", "fixture-licence=" + hash, "--progress"})) != on_a.end());
        JAGE_CHECK(!any_install(b) && shown_choice(app, "platforms-engine").starts_with("0.1.0-dev \xC2\xB7 bbbbbbb"));
        // a request's engine (hub.open) closes a licence dialog of the engine shown before; nothing of it starts
        JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 abababa") && settle(app) && app.frame(0.016f));
        n = std::to_string(row_with(app, "platform-name-", "Android"));
        click(app, "platform-action-" + n);
        JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim"));
        app.set_platforms_engine("cccccccccccc");
        JAGE_CHECK(!shown(app, "licence-scrim") && settle(app) && app.frame(0.016f) && !any_install(g));
        JAGE_CHECK(shown_choice(app, "platforms-engine").starts_with("0.1.0-dev \xC2\xB7 ccccccc"));
        // C: the licence read does not end; Cancel beside it ends its tree, nothing installs
        n = std::to_string(row_with(app, "platform-name-", "Android"));
        click(app, "platform-action-" + n);
        JAGE_CHECK(frames_until(app, [&] { return shown(app, "platforms-reading") && text_of(app, "platforms-reading-text") == "Reading the licence texts of the Android tools ..."; }));
        JAGE_CHECK(frames_until(app, [&] {
            for (const std::vector<std::string>& call : hubtest::calls(c))
                if (call.size() > 2 && call[1] == "module" && call[2] == "licence") return true;
            return false;
        }));
        click(app, "platforms-read-cancel");
        JAGE_CHECK(frames_until(app, [&] { return text_of(app, "platforms-line") == "Cancelled: nothing of the Android tools was downloaded or installed."; }));
        JAGE_CHECK(!shown(app, "licence-scrim") && !shown(app, "platforms-reading") && !any_install(c));
        // H: the licence read ends while the person looks at another page: no dialog opens there, nothing installs
        JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 aeaeaea") && settle(app) && app.frame(0.016f));
        click(app, "platform-action-" + std::to_string(row_with(app, "platform-name-", "Android")));
        app.show_page("about");
        JAGE_CHECK(settle(app) && app.frame(0.016f) && !shown(app, "licence-scrim") && !any_install(h));
        JAGE_CHECK(text_of(app, "platforms-line") == "Install the Android tools: the licence was read while another page was shown; nothing was installed.");
        app.show_page("platforms");
        // D: Remove writes for 3 s; a quit meanwhile asks and waits for it, the person keeps the window
        JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 ddddddd") && settle(app) && app.frame(0.016f));
        n = std::to_string(row_with(app, "platform-name-", "Android"));
        click(app, "platform-remove-" + n);
        click(app, "box-ok");
        JAGE_CHECK(app.operation_running());
        app.request_quit();
        JAGE_CHECK(app.quit_asked() && text_of(app, "quit-cancel") == "Quit when it has ended");
        JAGE_CHECK(text_of(app, "quit-text") == "Remove the Android tools is running and is never ended in the middle: the Hub quits when it has ended, or keep it running in the window.");
        click(app, "quit-keep");
        JAGE_CHECK(calm(app) && app.frame(0.016f) && text_of(app, "platforms-line") == "Remove the Android tools: removed tool, kit.");
        // E: a part of another version: Update reads the licence and installs with the person's acceptance
        JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 eeeeeee") && settle(app) && app.frame(0.016f));
        n = std::to_string(row_with(app, "platform-name-", "Android"));
        JAGE_CHECK(text_of(app, "platform-action-" + n) == "Update tools (439 bytes)" && text_of(app, "platform-state-" + n) == "runtime available; tools update, 439 bytes to download");
        click(app, "platform-action-" + n);
        JAGE_CHECK(settle(app) && app.frame(0.016f) && shown(app, "licence-scrim") && text_of(app, "licence-total") == "Downloads 439 bytes.");
        click(app, "licence-accept");
        JAGE_CHECK(calm(app) && app.frame(0.016f));
        const std::vector<std::vector<std::string>> on_e = hubtest::calls(e);
        JAGE_CHECK(std::find(on_e.begin(), on_e.end(), (std::vector<std::string>{"engine", "module", "install", "android", "--accept-licence", "fixture-licence=" + hash, "--progress"})) != on_e.end());
        // F: Cancel of a module's fix ends its tree and the line says so
        JAGE_CHECK(pick(app, "platforms-engine", "0.1.0-dev \xC2\xB7 fffffff") && settle(app) && app.frame(0.016f));
        n = std::to_string(row_with(app, "platform-name-", "Android"));
        click(app, "platform-details-" + n);
        click(app, "platform-fix-" + n + "-0");
        JAGE_CHECK(frames_until(app, [&] { return text_of(app, "status-text-0") == "Fix platform.android.tools: download tool, 0 of 265 bytes"; }));
        click(app, "status-cancel-0");
        JAGE_CHECK(frames_until(app, [&] { return !app.operation_running(); }) && settle(app) && app.frame(0.016f));
        JAGE_CHECK(text_of(app, "platforms-line") == "Fix platform.android.tools was cancelled: a part that was not finished is not in place.");
    }
    // a quit never waits on a read: the licence read that does not end is ended at once, long before its 60 s
    {
        hubtest::Standin q;
        const std::string quit_home = tmp.child("home-quit");
        JAGE_CHECK(hubtest::install_standin(quit_home, "acacacacacac", stuck, work, scratch, true, q));
        auto app = std::make_unique<HubApp>(options(tmp.child("state-quit"), false, quit_home));
        if (!app->init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
        app->set_size(1100, 1000);
        app->show_page("platforms");
        JAGE_CHECK(settle(*app) && app->frame(0.016f));
        click(*app, "platform-action-" + std::to_string(row_with(*app, "platform-name-", "Android")));
        JAGE_CHECK(frames_until(*app, [&] { return shown(*app, "platforms-reading"); }));
        app->request_quit();
        JAGE_CHECK(!app->quit_asked() && !app->frame(0.016f));
        const std::int64_t t0 = p::monotonic_ns();
        app.reset();
        JAGE_CHECK(jage::test::hang_guard("the quit while a licence read hangs for 60 s", static_cast<double>(p::monotonic_ns() - t0) / 1e9, 20.0, "s"));
    }
    // a slow device read: the loop waits as when idle, it never spins while the read is in flight
    {
        hubtest::Standin s;
        const std::string slow_home = tmp.child("home-slow");
        JAGE_CHECK(hubtest::install_standin(slow_home, "adadadadadad", slow, work, scratch, true, s));
        HubApp app(options(tmp.child("state-slow"), false, slow_home));
        if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
        app.set_size(1100, 1000);
        app.show_page("platforms");
        JAGE_CHECK(settle(app) && app.frame(0.016f));
        const std::string n = std::to_string(row_with(app, "platform-name-", "Android"));
        click(app, "platform-details-" + n);
        click(app, "platform-devices-look-" + n);
        // Refresh reads the page again beside the look; the button stays off, so a second press is no second list
        JAGE_CHECK(frames_until(app, [&] { return text_of(app, "platform-devices-look-" + n) == "Looking ..."; }));
        const std::uint64_t before = app.platforms().generation;
        click(app, "platforms-refresh");
        JAGE_CHECK(frames_until(app, [&] { return app.platforms().generation > before && !app.platforms().reading; }) && app.frame(0.016f));
        JAGE_CHECK(text_of(app, "platform-devices-look-" + n) == "Looking ...");
        click(app, "platform-devices-look-" + n);
        const std::int64_t t0 = p::monotonic_ns();
        const std::int64_t c0 = p::process_cpu_ns();
        std::uint64_t frames = 0, spins = 0;
        while (p::monotonic_ns() - t0 < 10'000'000'000) {
            const double wait = app.idle_wait();
            if (wait > 0) p::sleep_ns(static_cast<std::int64_t>(std::min(wait, 0.05) * 1e9));
            else ++spins;
            (void)app.frame(0.016f);
            ++frames;
        }
        const double cpu = static_cast<double>(p::process_cpu_ns() - c0) / 1e9;
        std::printf("    slow device reads: %llu frames, %llu without a wait, %.2f s of CPU in 10 s\n", static_cast<unsigned long long>(frames), static_cast<unsigned long long>(spins), cpu);
        JAGE_CHECK(c0 >= 0 && frames < 1000 && spins < 50 && jage::test::hang_guard("the CPU of 10 s of the loop while device reads take 6 s", cpu, 2.0, "s"));
        std::size_t lists = 0;
        for (const std::vector<std::string>& call : hubtest::calls(s)) lists += call.size() > 3 && call[1] == "devices" && call[3] == "android";
        JAGE_CHECK(lists == 1 && text_of(app, "platform-devices-look-" + n) == "Look for connected devices" && app.document().find("platform-device-" + n + "-0") != nullptr);
    }
}

JAGE_TEST(window, a_missing_data_file_or_shader_set_is_a_start_error_that_names_its_path) {
    const jage::test::TempDir tmp("hub-window-data");
    const std::string copy = tmp.child("data");
    JAGE_CHECK(p::create_directories(p::join(copy, "fonts")));
    std::string error;
    JAGE_CHECK(!jage::hub::prepare_data(copy, tmp.path(), error) && error == "JAGE Hub's data lacks " + p::join(copy, "hub.uss"));
    for (const char* f : {"hub.uss", "tokens.uss", "hub.uxml"}) {
        std::string text;
        JAGE_CHECK(p::read_text(p::join(HUB_DATA_DIR, f), text) && p::write_text(p::join(copy, f), text));
    }
    JAGE_CHECK(!jage::hub::prepare_data(copy, tmp.path(), error) && error.find("lacks the font " + p::join(copy, "fonts")) != std::string::npos);
    std::vector<std::uint8_t> font;
    JAGE_CHECK(p::read_file(p::join(p::join(HUB_DATA_DIR, "fonts"), "Roboto-Regular.ttf"), font) && p::write_file(p::join(p::join(copy, "fonts"), "Roboto-Regular.ttf"), font));
    JAGE_CHECK(!jage::hub::prepare_data(copy, tmp.path(), error) && error == "JAGE Hub's compiled canvas shaders are missing: " + p::join(p::join(copy, "shaders"), "library") + " is no folder");
    JAGE_CHECK(p::create_directories(p::join(p::join(copy, "shaders"), "library")));
    JAGE_CHECK(!jage::hub::prepare_data(copy, tmp.path(), error) && error.find("lack") != std::string::npos);
    // the real set answers every request from the set alone
    JAGE_CHECK(jage::hub::prepare_data(HUB_DATA_DIR, tmp.path(), error));
}

namespace {

// Pictures for the three templates the recording gives one, drawn here: which templates the engine beside the Hub carries is no matter of these tests.
bool place_pictures(const hubtest::Standin& s) {
    struct Drawn { const char* id; std::uint8_t red; };
    for (const Drawn& d : {Drawn{"game", 40}, Drawn{"2d", 200}, Drawn{"coop", 120}}) {
        jage::assets::Image picture;
        picture.width = 384;
        picture.height = 216;
        for (int y = 0; y < 216; ++y)
            for (int x = 0; x < 384; ++x) {
                const bool disc = (x - 192) * (x - 192) + (y - 108) * (y - 108) < 60 * 60;
                const std::uint8_t colour[4] = {disc ? std::uint8_t{250} : d.red, static_cast<std::uint8_t>(disc ? 240 : 40 + x / 2), static_cast<std::uint8_t>(disc ? 210 : 220 - y / 2), 255};
                picture.pixels.insert(picture.pixels.end(), colour, colour + 4);
            }
        const std::vector<std::uint8_t> png = jage::assets::encode_png(picture);
        const std::string to = p::join(s.engine, std::string("share/jage/templates/") + d.id + "/template.png");
        if (!p::create_directories(std::string(p::parent_path(to))) || !p::write_file(to, png)) return false;
    }
    return true;
}

// The pictures of the engine's own templates over the drawn ones, for the stills a person looks at.
bool place_engine_pictures(const hubtest::Standin& s) {
    std::vector<p::FileInfo> folders;
    if (!p::list_directory(HUB_ENGINE_TEMPLATES, folders)) return false;
    std::size_t placed = 0;
    for (const p::FileInfo& f : folders) {
        const std::string png = p::join(p::join(HUB_ENGINE_TEMPLATES, f.name), "template.png");
        if (!f.directory || !p::exists(png)) continue;
        std::vector<std::uint8_t> bytes;
        if (!p::read_file(png, bytes)) return false;
        const std::string to = p::join(s.engine, "share/jage/templates/" + f.name + "/template.png");
        if (!p::create_directories(std::string(p::parent_path(to))) || !p::write_file(to, bytes)) return false;
        ++placed;
    }
    return placed > 0;
}

// The index of the recorded run of `feature` for the New project page whose name is `name`, counting from `skip` such runs; -1 when none.
int page_run(const std::string& recording, std::string_view feature, std::string_view name, int skip = 0) {
    jage::core::json::Value doc;
    if (!hubtest::read_json(p::join(recording, std::string(feature) + ".json"), doc) || doc.find("runs") == nullptr) return -1;
    const auto& runs = doc.find("runs")->as_array();
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const jage::core::json::Value* params = runs[i].find("params");
        if (params == nullptr || params->find("new_project") == nullptr || params->find("name") == nullptr || params->find("name")->as_string() != name) continue;
        if (skip-- == 0) return static_cast<int>(i);
    }
    return -1;
}

std::size_t check_calls(const hubtest::Standin& s) {
    std::size_t n = 0;
    for (const std::vector<std::string>& c : hubtest::calls(s)) n += std::find(c.begin(), c.end(), "--check") != c.end();
    return n;
}

// The live check of what the fields hold now has its answer; a hang guard of 30 s, not a measure.
bool checked(HubApp& app) {
    return frames_until(app, [&] { return !app.new_project().checking && !app.new_project().check_due && (app.new_project().has_answer || !app.new_project().check_error.empty()); });
}

}  // namespace

namespace {

// What overlaps on a page: a shown element whose box leaves its parent's sideways, or that covers its neighbour in a row.
void find_overlaps(const ui::Element& e, std::vector<std::string>& out) {
    if (e.style().display == ui::Display::None) return;
    const ui::Rect b = e.box().world;
    const ui::Element* last = nullptr;
    for (const ui::ElementPtr& c : e.children()) {
        if (c->style().display == ui::Display::None || c->style().position == ui::Position::Absolute || c->box().world.width <= 0) continue;
        const ui::Rect r = c->box().world;
        const std::string name = c->name().empty() ? std::string(c->type()) + " in " + std::string(e.name()) : std::string(c->name());
        if (r.x < b.x - 0.5f || r.x + r.width > b.x + b.width + 0.5f) out.push_back(name + " leaves its parent");
        if (last != nullptr && e.style().flex_direction == ui::FlexDirection::Row && r.y < last->box().world.y + last->box().world.height &&
            last->box().world.y < r.y + r.height && r.x < last->box().world.x + last->box().world.width - 0.5f)
            out.push_back(name + " covers its neighbour");
        last = c.get();
        find_overlaps(*c, out);
    }
}

}  // namespace

// The window keeps its minimum size, and at the minimum no page's head, bar or card overlaps.
JAGE_TEST(window, the_window_keeps_its_minimum_size_and_no_page_overlaps_there) {
    const jage::test::TempDir tmp("hub-window-minimum");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    hubtest::Standin a;
    JAGE_CHECK(hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded(hubtest::recorded_numbers().back()), work, scratch, true, a));
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{work, "A project with a long name that the row cuts", {}, "aaaaaaaaaaaa", 1}));
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    JAGE_CHECK(app.main_window().points_width() == HubApp::kDefaultWidth && app.main_window().points_height() == HubApp::kDefaultHeight);
    app.set_size(640, 400);
    JAGE_CHECK(app.main_window().points_width() == HubApp::kMinimumWidth && app.main_window().points_height() == HubApp::kMinimumHeight);
    // a window system that makes it smaller anyway gets the minimum back at the next frame
    p::Event ev;
    ev.window = app.main_window().window;
    ev.type = p::EventType::WindowResize;
    ev.width = 700;
    ev.height = 500;
    app.host().handle_event(ev);
    JAGE_CHECK(app.frame(0.016f) && app.main_window().points_width() == HubApp::kMinimumWidth && app.main_window().points_height() == HubApp::kMinimumHeight);
    for (const jage::hub::Page& page : jage::hub::pages()) {
        app.show_page(page.id);
        JAGE_CHECK(calm(app));
        (void)app.document().update();
        std::vector<std::string> overlaps;
        find_overlaps(app.document().root(), overlaps);
        for (const std::string& o : overlaps) std::printf("    %.*s: %s\n", static_cast<int>(page.id.size()), page.id.data(), o.c_str());
        JAGE_CHECK(overlaps.empty());
    }
}

JAGE_TEST(window, reference) {
    if (!jage::test::require_native_backend("the Hub's page images")) return;
    const jage::test::TempDir tmp("hub-window-reference");
    HubApp app(options(tmp.path()));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    // the references are drawn at the window's minimum, where every page still lays out
    app.set_size(HubApp::kMinimumWidth, HubApp::kMinimumHeight);
    const jage::rhi::Backend backend = app.host().device()->capabilities().backend;
    // one file per page, Metal's: Direct3D 12 compares inside two levels, Vulkan inside six, for the glyph edges its software device filters with fewer bits
    const int levels = backend == jage::rhi::Backend::Vulkan ? 6 : 2;
    const auto compare = [&](HubApp& window, std::string_view id) {
        std::vector<std::uint8_t> pixels;
        if (!window.screenshot(pixels, error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
        JAGE_CHECK(pixels.size() == std::size_t{HubApp::kMinimumWidth} * HubApp::kMinimumHeight * 4u);
        const std::string ref_file = std::string(HUB_REFS) + "/" + std::string(id) + ".rgba";
        std::vector<std::uint8_t> ref;
        if (jage::test::load_reference(ref_file, pixels, ref, backend == jage::rhi::Backend::Metal)) {
            const std::size_t diff = jage::rhi::compare_reference(pixels, ref, levels);
            if (diff != 0) { std::printf("    %.*s: %zu bytes differ from the reference\n", static_cast<int>(id.size()), id.data(), diff); jage::test::keep_actual(ref_file, pixels); }
            JAGE_CHECK(diff == 0);
        }
    };
    for (const jage::hub::Page& page : jage::hub::pages()) {
        app.show_page(page.id);
        JAGE_CHECK(app.frame(0.016f));
        // the empty Engines, New project and Platforms pages are drawn in turn, so each later page starts from the same rail; their files show them with rows
        if (page.id != "engines" && page.id != "platforms" && page.id != "new-project") compare(app, page.id);
    }
    // the Engines page with its rows: two installed engines, the offers and feeds of a fixed answer, Update to, two operations running
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch"), steps = tmp.child("steps");
    const std::string offers = R"({"home": "/srv/jage", "engines": [], "refused": [], "feeds": [)"
                               R"({"name": "nightly", "location": "/srv/jage/nightly", "token_file": "", "pin": "", "reachable": true, "error": "", "engines": [)"
                               R"({"commit": "bbbbbbbbbbbb", "version": "0.1.0-dev", "class": "public", "file": "engine-b.jageexport", "sequence": 3, "size": 52428800, "installed": false, "newer": true},)"
                               R"({"commit": "aaaaaaaaaaaa", "version": "0.1.0-dev", "class": "public", "file": "engine-a.jageexport", "sequence": 1, "size": 52428800, "installed": true, "newer": false}]},)"
                               R"({"name": "studio", "location": "https://feeds.example.com", "token_file": "/srv/jage/studio.jageaccess", "pin": "", "reachable": false,)"
                               R"( "error": "the feed service https://feeds.example.com does not answer", "engines": []}],)"
                               R"( "update": {"commit": "bbbbbbbbbbbb", "version": "0.1.0-dev", "feed": "nightly", "sequence": 3}})";
    hubtest::Standin a, d, hub;
    JAGE_CHECK(p::create_directories(steps) && hubtest::add_run(steps, "engine-list", {"engine", "list", "--feeds", "--progress"}, "{\"ok\": true, \"result\": " + offers + ", \"seconds\": 0}\n", 0));
    JAGE_CHECK(hubtest::add_run(steps, "engine-update", {"engine", "update", "--progress"}, "{\"progress\": {\"step\": \"download bbbbbbbbbbbb\", \"done\": 1048576, \"total\": 4194304}}\n", 0,
                                "hang_after_ms", 30000));
    // the second feed check reads on and on
    jage::core::json::Value list_runs;
    JAGE_CHECK(hubtest::read_json(p::join(steps, "engine-list.json"), list_runs) && list_runs.find("runs") != nullptr);
    if (list_runs.find("runs") != nullptr) {
        jage::core::json::Value again = list_runs.find("runs")->as_array().front();
        again.set("stdout", jage::core::json::Value("{\"progress\": {\"step\": \"read feed nightly\", \"done\": 0, \"total\": 0}}\n"));
        again.set("hang_after_ms", jage::core::json::Value(std::int64_t{30000}));
        list_runs.find("runs")->as_array().push_back(std::move(again));
        JAGE_CHECK(hubtest::write_json(p::join(steps, "engine-list.json"), list_runs));
    }
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded("1.11"), work, scratch, true, a) ||
        !hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, scratch, false, d) || !hubtest::make_standin(tmp.child("hub"), steps, work, hub) ||
        !p::create_directories(tmp.child("nightly")) || !jage::build::add_feed_source(home, jage::build::FeedSource{"nightly", tmp.child("nightly"), {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    HubApp::Options o = options(tmp.child("state"), false, home);
    o.hub_program = hub.program;
    HubApp rows(o);
    if (!rows.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    rows.set_size(640, 400);
    rows.show_page("engines");
    JAGE_CHECK(calm(rows) && rows.engine_rows().size() == 2);
    click(rows, "engines-check");
    JAGE_CHECK(calm(rows) && rows.feeds_read() && shown(rows, "engines-update"));
    click(rows, "engines-update");
    click(rows, "engines-check");
    const bool both = frames_until(rows, [&] { return text_of(rows, "status-text-0").find("download") != std::string::npos && text_of(rows, "status-text-1").find("read source") != std::string::npos; });
    if (!both) std::printf("    status: '%s', '%s'; engines: '%s'\n", text_of(rows, "status-text-0").c_str(), text_of(rows, "status-text-1").c_str(), text_of(rows, "engines-status").c_str());
    JAGE_CHECK(both);
    for (int i = 0; i < 60 && rows.idle_wait() <= 0; ++i) JAGE_CHECK(rows.frame(0.016f));
    // the engine and feed folders lie in this run's temporary folder: the picture shows a fixed one in its place
    for (const std::string& from : {p::resolved_path(tmp.path()), tmp.path()})
        rows.document().root().visit([&](ui::Element& e) {
            for (std::size_t at = e.text().find(from); at != std::string::npos; at = e.text().find(from)) e.set_text(e.text().substr(0, at) + "/srv/jage-test" + e.text().substr(at + from.size()));
        });
    // the stand-in engines are built for this machine's system: the picture shows the reference machine's
    for (std::size_t i = 0; i < rows.engine_rows().size(); ++i)
        if (ui::Element* chip = rows.document().find("engine-system-" + std::to_string(i))) chip->set_text("Apple Silicon");
    JAGE_CHECK(rows.frame(0.016f));
    compare(rows, "engines");
    // the Platforms page with its rows: the engine's answers at the pin with a fixed folder in place of the test's
    const std::string fixed = tmp.child("platforms-recording"), phome = tmp.child("platforms-home");
    JAGE_CHECK(platforms_recording(hubtest::recorded("1.13"), fixed));
    std::vector<p::FileInfo> files;
    JAGE_CHECK(p::list_directory(fixed, files));
    for (const p::FileInfo& f : files) {
        std::string text;
        if (f.directory || !p::read_text(p::join(fixed, f.name), text)) continue;
        for (std::size_t at = text.find("{work}"); at != std::string::npos; at = text.find("{work}", at)) text.replace(at, 6, "/Users/someone/jage");
        JAGE_CHECK(p::write_text(p::join(fixed, f.name), text));
    }
    hubtest::Standin pa;
    JAGE_CHECK(hubtest::install_standin(phome, "aaaaaaaaaaaa", fixed, work, scratch, true, pa));
    HubApp platforms(options(tmp.child("platforms-state"), false, phome));
    if (!platforms.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    platforms.set_size(640, 400);
    platforms.show_page("platforms");
    JAGE_CHECK(calm(platforms));
    for (int i = 0; i < 60 && platforms.idle_wait() <= 0; ++i) JAGE_CHECK(platforms.frame(0.016f));
    compare(platforms, "platforms");
    // the New project page with the engine's gallery and its pictures, a name the engine took and the location with a character outside ASCII
    // a share's path is a full path on every system and reads the same on each, so one image holds for all backends
    constexpr std::string_view kSharedWork = "//Users/someone/jage";
    const std::string nfixed = tmp.child("new-recording"), nhome = tmp.child("new-home");
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), nfixed));
    files.clear();
    JAGE_CHECK(p::list_directory(nfixed, files));
    for (const p::FileInfo& f : files) {
        std::string text;
        if (f.directory || !p::read_text(p::join(nfixed, f.name), text)) continue;
        for (std::size_t at = text.find("{work}"); at != std::string::npos; at = text.find("{work}", at)) text.replace(at, 6, kSharedWork);
        JAGE_CHECK(p::write_text(p::join(nfixed, f.name), text));
    }
    hubtest::Standin na;
    JAGE_CHECK(hubtest::install_standin(nhome, "aaaaaaaaaaaa", nfixed, work, scratch, true, na) && place_pictures(na));
    HubApp gallery(options(tmp.child("new-state"), false, nhome));
    if (!gallery.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    gallery.set_size(640, 400);
    gallery.show_page("new-project");
    JAGE_CHECK(calm(gallery) && frames_until(gallery, [&] { return gallery.thumbnails().size() == 5; }));
    click(gallery, "template-card-2d");
    type_into(gallery, "new-location", std::string(kSharedWork) + "/Meine Spiele \xC3\x9C");
    type_into(gallery, "new-name", "Pocket");
    JAGE_CHECK(checked(gallery) && enabled(gallery, "new-create"));
    for (int i = 0; i < 60 && gallery.idle_wait() <= 0; ++i) JAGE_CHECK(gallery.frame(0.016f));
    compare(gallery, "new-project");
}

JAGE_TEST(window, the_console_program_renders_a_page_into_a_file) {
    if (!jage::test::require_native_backend("the console program's page render")) return;
    const jage::test::TempDir tmp("hub-window-render");
    const std::string png = tmp.child("about.png");
    p::ProcessResult r;
    const std::string_view args[] = {"open", "--headless", "--page", "about", "--size", "900x600", "--scale", "2", "--screenshot", png, "--json"};
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", tmp.path()}, {"JAGE_EXPORT_HOME", tmp.child("home")}};
    JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, args, r, {}, env));
    if (r.exit_code != 0) std::printf("    %s%s\n", r.stdout_text.c_str(), r.stderr_text.c_str());
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\"page\": \"about\"") != std::string::npos);
    jage::assets::Image img;
    JAGE_CHECK(jage::assets::load_image_rgba8(png, img, "hub") && img.width == 1800 && img.height == 1200);
    // a render is no person's start: no lock taken, no request served, the person's last page untouched
    JAGE_CHECK(jage::hub::last_page(jage::hub::read_settings(tmp.path())).empty());
    // the start's --project selects its row when the list has it, else the render names none
    JAGE_CHECK(p::create_directories(tmp.child("Game")) && jage::hub::record_project(tmp.path(), jage::hub::ProjectEntry{p::resolved_path(tmp.child("Game")), "Game", {}, {}, 0}));
    for (const std::string& folder : {tmp.child("Game"), tmp.child("Other")}) {
        const std::string_view with[] = {"open", "--headless", "--page", "projects", "--project", folder, "--size", "640x400", "--screenshot", png, "--json"};
        JAGE_CHECK(p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, with, r, {}, env) && r.exit_code == 0);
        const bool listed = folder == tmp.child("Game");
        JAGE_CHECK((r.stdout_text.find("\"project\": \"" + p::resolved_path(tmp.child("Game")) + "\"") != std::string::npos) == listed);
        JAGE_CHECK(listed || r.stdout_text.find("\"project\"") == std::string::npos);
    }
}

JAGE_TEST(window, a_persons_start_error_reaches_the_message_box_and_a_scripted_run_only_the_log) {
    p::clear_dialog_answers();
    jage::hub::report_start_error("JAGE Hub's data lacks /nowhere/hub.uss (scripted run)", false);
    JAGE_CHECK(p::last_dialog().text != "JAGE Hub's data lacks /nowhere/hub.uss (scripted run)");
    p::queue_dialog_answer(p::DialogAnswer{});
    jage::hub::report_start_error("JAGE Hub's data lacks /nowhere/hub.uss", true);
    const p::DialogRecord shown = p::last_dialog();
    JAGE_CHECK(shown.kind == "fatal" && shown.title == "JAGE Hub" && shown.text == "JAGE Hub's data lacks /nowhere/hub.uss" && p::dialog_answers_pending() == 0);
}

namespace {

// Runs `open` with `args` while the window reads its requests; the forwarding start ends once the window took its request.
p::ProcessResult forward_to(HubApp& app, const std::string& state, std::vector<std::string_view> args) {
    p::ProcessResult r;
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", state}, {"JAGE_BATCH", ""}};
    p::Process child;
    if (!child.start(p::ProgramClass::Engine, HUB_PROGRAM, args, {}, false, env)) { std::printf("    cannot start %s\n", HUB_PROGRAM); return r; }
    std::string out;
    for (int i = 0; i < 400 && child.running(); ++i) {
        app.poll_requests();
        (void)child.read(out, 10);
    }
    r.exit_code = child.wait(5000);
    while (child.read(out, 10)) {}
    r.stdout_text = out;
    return r;
}

template <typename F>
bool wait_until(F&& done, int seconds) {
    for (int i = 0; i < seconds * 20; ++i) {
        if (done()) return true;
        p::sleep_ns(50'000'000);
    }
    return done();
}

}  // namespace

JAGE_TEST(instance, a_second_start_reaches_the_running_window_through_the_request_folder) {
    const jage::test::TempDir tmp("hub-instance");
    HubApp app(options(tmp.path(), true));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    // the window's lock, as the open command takes it for the window
    p::FileLock window;
    if (!window.acquire(jage::hub::instance_lock_path(tmp.path()))) { JAGE_CHECK(false); return; }
    JAGE_CHECK(forward_to(app, tmp.path(), {"open", "--page", "engines"}).exit_code == 0);
    JAGE_CHECK(app.page() == "engines" && app.focus_requests() == 1);
    // a plain second start brings the window forward on its page; a page this Hub lacks changes nothing
    JAGE_CHECK(forward_to(app, tmp.path(), {}).exit_code == 0);
    JAGE_CHECK(forward_to(app, tmp.path(), {"open", "--page", "marketplace"}).exit_code == 0);
    JAGE_CHECK(app.page() == "engines" && app.focus_requests() == 3);
    std::vector<p::FileInfo> left;
    JAGE_CHECK(p::list_directory(jage::hub::requests_directory(tmp.path()), left) && left.empty());
    // the person's window keeps its page for the next start
    JAGE_CHECK(jage::hub::last_page(jage::hub::read_settings(tmp.path())) == "engines");
    // a request that waited is read by the next frame a second after the last read
    std::string file;
    // so is a projects.json another writer changed, once the rows of the last page change are built
    JAGE_CHECK(app.frame(0.016f) && app.projects().empty() && jage::hub::record_project(tmp.path(), jage::hub::ProjectEntry{tmp.child("Other"), "Other", {}, {}, 0}));
    JAGE_CHECK(jage::hub::write_request(tmp.path(), jage::hub::OpenRequest{"about", 0, {}, {}}, file, error));
    p::sleep_ns(1'050'000'000);
    JAGE_CHECK(app.frame(0.016f) && app.page() == "about" && app.projects().size() == 1 && app.projects()[0].name == "Other");
}

JAGE_TEST(window, paths_are_typed_in_the_window_where_the_system_has_no_file_chooser) {
    const jage::test::TempDir tmp("hub-window-paths");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), fixture = p::join(work, "Fixture");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state);
    hubtest::Standin a, b;
    std::string archive, error;
    JAGE_CHECK(p::create_directories(fixture) && p::write_text(p::join(fixture, "project.json"), "{}\n"));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, tmp.child("scratch"), true, a) ||
        !hubtest::pack_standin(home, "bbbbbbbbbbbb", recording, work, tmp.child("scratch-b"), tmp.child("chosen"), b, archive)) { JAGE_CHECK(false); return; }
    HubApp::Options o = options(state, false, home);
    o.types_paths = true;
    HubApp app(o);
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    click(app, "projects-open");
    JAGE_CHECK(shown(app, "path-scrim") && text_of(app, "path-title") == "Open a JAGE project folder" && app.document().focused() == app.document().find("path-field"));
    // nothing typed, a relative path and a folder that is not there are named and the dialog stays
    click(app, "path-ok");
    JAGE_CHECK(shown(app, "path-scrim") && text_of(app, "path-line") == "A path is needed.");
    type_into(app, "path-field", "Fixture");
    click(app, "path-ok");
    JAGE_CHECK(shown(app, "path-scrim") && text_of(app, "path-line") == "Fixture is a relative path: choose the folder by its full path.");
    type_into(app, "path-field", p::join(work, "Missing"));
    click(app, "path-ok");
    JAGE_CHECK(shown(app, "path-scrim") && text_of(app, "path-line") == "There is no folder " + p::join(work, "Missing") + ".");
    // Escape leaves without a change; Enter in the field takes the path, blanks around it dropped
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "path-scrim") && app.projects().empty());
    key(app, p::Key::O, true);
    JAGE_CHECK(shown(app, "path-scrim") && text_of(app, "path-field").empty());
    type_into(app, "path-field", " " + fixture + " ");
    key(app, p::Key::Enter);
    JAGE_CHECK(!shown(app, "path-scrim") && settle(app) && app.projects().size() == 1 && app.selected_project() == p::resolved_path(fixture) && editor_ended(app, fixture));
    // a file: a folder is refused, the archive installs
    app.show_page("engines");
    JAGE_CHECK(settle(app));
    click(app, "engines-install-file");
    type_into(app, "path-field", work);
    click(app, "path-ok");
    JAGE_CHECK(shown(app, "path-scrim") && text_of(app, "path-line") == "There is no file " + work + ".");
    type_into(app, "path-field", archive);
    click(app, "path-ok");
    JAGE_CHECK(!shown(app, "path-scrim") && settle(app) && jage::hub::find_engine(jage::hub::installed_engines(home), "bbbbbbbbbbbb") != nullptr);
    // over the feed dialog: the chosen folder goes into its field, and Escape closes one dialog at a time
    click(app, "feeds-add");
    click(app, "feed-folder");
    type_into(app, "path-field", work);
    click(app, "path-ok");
    JAGE_CHECK(!shown(app, "path-scrim") && shown(app, "feed-scrim") && text_of(app, "feed-location") == work);
    click(app, "feed-token");
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "path-scrim") && shown(app, "feed-scrim") && text_of(app, "feed-token-text") == "none");
    key(app, p::Key::Escape);
    JAGE_CHECK(!shown(app, "feed-scrim"));
    // New project starts from the folder its field names
    app.show_page("new-project");
    JAGE_CHECK(settle(app));
    type_into(app, "new-location", work);
    click(app, "new-browse");
    JAGE_CHECK(shown(app, "path-scrim") && text_of(app, "path-field") == work);
}

JAGE_TEST(window, an_engine_file_dropped_on_the_window_installs_and_every_other_drop_is_refused_with_its_reason) {
    const jage::test::TempDir tmp("hub-window-drop");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w"));
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state);
    hubtest::Standin a;
    std::string archive, error;
    if (!hubtest::pack_standin(home, "aaaaaaaaaaaa", hubtest::recorded(hubtest::recorded_numbers().back()), work, tmp.child("scratch"), tmp.child("chosen"), a, archive)) { JAGE_CHECK(false); return; }
    HubApp app(options(state, false, home));
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    JAGE_CHECK(settle(app));
    const auto send = [&](p::EventType type, std::vector<std::string> files) {
        p::set_dragged_files(std::move(files));
        p::Event e;
        e.window = app.main_window().window;
        e.type = type;
        e.x = 450;
        e.y = 300;
        app.host().handle_event(e);
        (void)app.frame(0.016f);
    };
    // what the window says beside the pointer while the files hang over it
    const auto said = [&](std::vector<std::string> files) {
        send(p::EventType::FileDragMove, std::move(files));
        const std::vector<ui::Element*> verb = app.document().query(".jage-drag-ghost__verb");
        const std::string text = verb.empty() ? std::string() : verb.front()->text();
        send(p::EventType::FileDragLeave, {});
        return text;
    };
    JAGE_CHECK(said({archive}) == "Install this engine");
    JAGE_CHECK(said({archive, archive}) == "One engine file at a time");
    JAGE_CHECK(said({p::join(work, "notes.txt")}) == "JAGE Hub takes engine files, .jageexport");
    send(p::EventType::FileDrop, {p::join(work, "notes.txt")});
    JAGE_CHECK(app.page() == "projects" && app.operations().list().empty());
    // an open dialog keeps the file out
    app.show_page("engines");
    click(app, "feeds-add");
    JAGE_CHECK(said({archive}) == "Close the open dialog first");
    send(p::EventType::FileDrop, {archive});
    JAGE_CHECK(app.operations().list().empty());
    key(app, p::Key::Escape);
    app.show_page("projects");
    // dropped on any page it installs as Install from file does
    send(p::EventType::FileDrop, {archive});
    JAGE_CHECK(app.page() == "engines" && settle(app) && jage::hub::find_engine(jage::hub::installed_engines(home), "aaaaaaaaaaaa") != nullptr);
    JAGE_CHECK(text_of(app, "engines-status") == "Installed engine 0.1.0-dev aaaaaaaaaaaa from " + std::string(p::file_name(archive)) + ".");
    p::set_dragged_files({});
}

JAGE_TEST(window, about_offers_the_applications_menu_entry_on_linux_alone_and_writes_it_only_on_the_press) {
    const jage::test::TempDir tmp("hub-window-menu-entry");
    const std::string state = tmp.child("state"), home = tmp.child("home");
    HubApp::Options o = options(state, false, home);
    o.roots = {};
    o.roots.applications = tmp.child("share/applications");
    o.roots.icons = tmp.child("share/icons");
    o.roots.register_with_system = false;
    std::string error;
    {
        HubApp app(o);
        JAGE_CHECK(app.init(error));
        app.set_size(900, 600);
        app.show_page("about");
        JAGE_CHECK(app.frame(0.016f) && !shown(app, "about-menu"));
    }
#if defined(__linux__)
    o.menu_entry = true;
    HubApp app(o);
    JAGE_CHECK(app.init(error));
    app.set_size(900, 600);
    app.show_page("about");
    const std::string entry = p::join(o.roots.applications, "io.jage.hub.desktop");
    JAGE_CHECK(app.frame(0.016f) && shown(app, "about-menu") && text_of(app, "about-menu-change") == "Add to the applications menu" && !p::exists(entry) && !p::exists(home));
    click(app, "about-menu-change");
    std::string text;
    JAGE_CHECK(p::read_text(entry, text) && text.find("Name=JAGE Hub\n") != std::string::npos && text.find(p::executable_path()) != std::string::npos);
    JAGE_CHECK(p::exists(p::join(o.roots.icons, "hicolor/256x256/apps/io.jage.hub.png")) && text_of(app, "about-menu-change") == "Remove from the applications menu");
    std::vector<p::FileInfo> left;
    JAGE_CHECK(p::list_directory(p::join(home, "hub"), left) && left.size() == 1);
    click(app, "about-menu-change");
    JAGE_CHECK(!p::exists(entry) && !p::exists(p::join(o.roots.icons, "hicolor/256x256/apps/io.jage.hub.png")) && text_of(app, "about-menu-change") == "Add to the applications menu");
#endif
}

JAGE_TEST(instance, the_program_becomes_the_window_or_starts_it_and_a_next_open_reaches_it) {
    if (!jage::test::windows_allowed()) return;
    const jage::test::TempDir tmp("hub-instance-program");
    const std::string state = tmp.child("state");
    const std::string lock_path = jage::hub::instance_lock_path(state);
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", state}, {"JAGE_EXPORT_HOME", tmp.child("home")}, {"JAGE_BATCH", ""}};
    const auto page = [&] { return jage::hub::last_page(jage::hub::read_settings(state)); };
    std::string error;
    // a request a crashed window left is dropped by the next window's start
    const std::string stale = p::join(jage::hub::requests_directory(state), "00000000000000000001-1.json");
    const std::string stale_text = "{\"format\": \"jage-hub-request\", \"version\": 1, \"command\": \"open\", \"page\": \"learn\"}";
    JAGE_CHECK(jage::hub::make_state_directory(state, error) &&
               p::create_private(stale, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(stale_text.data()), stale_text.size())));
    // a window that ends while an open waits on it: the open takes the lock and the window comes up on its page
    p::FileLock ending;
    if (!ending.acquire(lock_path)) { JAGE_CHECK(false); return; }
    p::Process first;
    const std::string_view first_args[] = {"open", "--page", "about", "--json"};
    if (!first.start(p::ProgramClass::Engine, HUB_PROGRAM, first_args, {}, false, env)) { JAGE_CHECK(false); return; }
    std::vector<p::FileInfo> waiting;
    JAGE_CHECK(wait_until([&] { return p::list_directory(jage::hub::requests_directory(state), waiting) && waiting.size() == 2; }, 20));
    ending.release();
    std::string note;
    const bool up = wait_until([&] { return p::FileLock::read_note(lock_path, note) && note.starts_with("JAGE Hub window"); }, 60) &&
                    wait_until([&] { return page() == "about"; }, 60);
    JAGE_CHECK(up);
#if defined(_WIN32)
    std::uint32_t window_pid = 0;
    // the console program started JAGE Hub.exe, which became the window
    std::string out;
    JAGE_CHECK(first.wait(10000) == 0);
    while (first.read(out, 10)) {}
    jage::core::json::Value v;
    jage::core::json::ParseError perror;
    if (jage::core::json::parse(out, v, perror) && v.find("pid") != nullptr) window_pid = static_cast<std::uint32_t>(v.find("pid")->as_int());
    JAGE_CHECK(v.find("window") != nullptr && v.find("window")->as_string() == "started" && window_pid != 0);
    JAGE_CHECK(note == "JAGE Hub window, process " + std::to_string(window_pid));
#else
    JAGE_CHECK(first.running() && note == "JAGE Hub window, process " + std::to_string(first.pid()));
#endif
    // the stale request was dropped, not shown at the next read a second on
    p::sleep_ns(1'500'000'000);
    JAGE_CHECK(!p::exists(stale) && page() == "about");
    // a next open reaches the window through the request folder
    const std::string_view next_args[] = {"open", "--page", "engines"};
    p::Process next;
    std::string next_out;
    JAGE_CHECK(next.start(p::ProgramClass::Engine, HUB_PROGRAM, next_args, {}, false, env));
    const int next_code = next.wait(30000);
    if (next.running()) next.kill();
    while (next.read(next_out, 10)) {}
    JAGE_CHECK(next_code == 0 && next_out == "JAGE Hub runs: its window comes forward on engines\n");
    JAGE_CHECK(wait_until([&] { return page() == "engines"; }, 20));
#if defined(_WIN32)
    if (window_pid != 0) {
        std::string root = "C:/Windows";
        (void)p::get_env("SystemRoot", root);
        const std::string pid_text = std::to_string(window_pid);
        const std::string_view kill_args[] = {"/PID", pid_text, "/F"};
        p::ProcessResult killed;
        JAGE_CHECK(p::run_process(p::ProgramClass::Toolchain, p::join(p::join(root, "System32"), "taskkill.exe"), kill_args, killed) && killed.exit_code == 0);
    }
#else
    first.kill();
    (void)first.wait(10000);
#endif
    // the system frees the lock of an ended window
    p::FileLock after;
    JAGE_CHECK(wait_until([&] { return after.acquire(lock_path); }, 20));
}

JAGE_TEST(window, a_hub_outside_the_home_installs_itself_and_the_installed_hub_opens_on_add_a_feed) {
    const jage::test::TempDir tmp("hub-window-first-install");
    const std::string state = tmp.child("state"), home = tmp.child("home"), feed = tmp.child("feed"), access = tmp.child("office.jageaccess");
    JAGE_CHECK(p::create_directories(state) && p::create_directories(home) && p::create_directories(feed));
    const jage::build::SigningKey a = hubtest::test_key('1');
    hubtest::Env env;
    env.set("JAGE_HUB_TEST_KEYS", a.public_hex());
    env.set("JAGE_EXPORT_HOME", home);
    env.set("JAGE_HUB_STATE", state);
    const std::string archive = tmp.child("hub.jageexport");
    hubtest::Release release = hubtest::release_of("1.0.0", "aaaaaaaaaaaa", std::string(jage::core::build_platform()));
#if defined(_WIN32)
    release.layout = hubtest::Layout::Windows;
#endif
    JAGE_CHECK(hubtest::write_release(archive, release, a));
    struct Call {
        std::string program;
        std::vector<std::string> args;
    };
    std::vector<Call> calls;
    HubApp::Options o = options(state, false, home);
    o.way = jage::hub::StartWay::Install;
    o.install = jage::hub::InstallSource{jage::hub::InstallKind::Archive, archive};
    bool released = false, released_first = false;
    o.release_instance = [&released] { released = true; };
    o.launch = [&calls, &released, &released_first](std::string_view program, std::span<const std::string_view> args) {
        released_first = released;
        calls.push_back(Call{std::string(program), std::vector<std::string>(args.begin(), args.end())});
        return std::uint32_t{4242};
    };
    o.roots.applications = tmp.child("Start Menu/Programs");
    o.roots.registry_hive = tmp.child("hive.dat");
    o.roots.register_with_system = false;
    std::string error;
    HubApp app(o);
    JAGE_CHECK(app.init(error));
    // the empty home: one page in place of the rail, with the home's path and the bytes it needs
    JAGE_CHECK(app.install_page() && shown(app, "page-install") && !shown(app, "rail") && !shown(app, "menubar"));
    JAGE_CHECK(text_of(app, "install-home").find(p::join(home, "hub")) != std::string::npos && text_of(app, "install-bytes").starts_with("It needs "));
    // a person reads the version without the build's commit, and sizes in the unit that fits them
    JAGE_CHECK(text_of(app, "install-home").starts_with("JAGE Hub ") && text_of(app, "install-home").find('+') == std::string::npos && text_of(app, "install-bytes").ends_with(" are free."));
    click(app, "install-start");
    JAGE_CHECK(settle(app));
    if (!text_of(app, "install-line").starts_with("JAGE Hub 1.0.0 is installed")) std::printf("    %s\n", text_of(app, "install-line").c_str());
    JAGE_CHECK(app.installed() && p::is_directory(p::join(p::join(home, "hub"), "1.0.0")));
    const std::string terminal(jage::hub::terminal_sentence(jage::core::build_platform()));
    JAGE_CHECK(text_of(app, "install-line").ends_with(terminal));
    // the installed Hub is started on Engines with the feed dialog, and this window ends
    JAGE_CHECK(calls.size() == 1 && calls[0].program.starts_with(p::join(home, "hub/1.0.0") + "/"));
    JAGE_CHECK(calls.size() == 1 && std::find(calls[0].args.begin(), calls[0].args.end(), "--add-feed") != calls[0].args.end() &&
               std::find(calls[0].args.begin(), calls[0].args.end(), "--installed-at") != calls[0].args.end());
    // the window let its instance lock go before it started the installed Hub, which takes that lock
    JAGE_CHECK(released_first);
    JAGE_CHECK(!app.frame(0.016f));
    // the installed Hub's first start: Engines with "Add a feed"; the test's folder feed is added by its access file
    JAGE_CHECK(p::write_text(access, jage::build::write_feed_access(jage::build::FeedAccess{"http://127.0.0.1:9/jage", "office-token-7f3a", {}, "office", p::wall_ns() / 1'000'000'000 + 86400})));
    HubApp::Options first = options(state, false, home);
    first.installed_at_ns = p::wall_ns();
    HubApp next(first);
    JAGE_CHECK(next.init(error));
    next.ask_for_feed();
    JAGE_CHECK(next.page() == "engines" && shown(next, "feed-scrim") && shown(next, "rail"));
    JAGE_CHECK(text_of(next, "feed-line") == terminal && shown(next, "feed-line") == !terminal.empty());
    p::clear_dialog_answers();
    p::queue_dialog_answer(p::DialogAnswer{true, {access}});
    click(next, "feed-access");
    JAGE_CHECK(settle(next) && !shown(next, "feed-scrim"));
    std::vector<jage::build::FeedSource> feeds;
    JAGE_CHECK(jage::build::read_feed_sources(home, feeds, error) && feeds.size() == 1 && feeds[0].name == "office");
}

JAGE_TEST(window, about_uninstall_asks_twice_keeps_the_engines_on_the_second_answer_and_never_a_project) {
    const jage::test::TempDir tmp("hub-window-uninstall");
    const std::string state = tmp.child("state"), home = tmp.child("home"), project = tmp.child("Game");
    JAGE_CHECK(p::create_directories(state) && p::create_directories(p::join(home, "tools/android")) && p::create_directories(project));
    JAGE_CHECK(p::write_text(p::join(project, "project.json"), "{}") && jage::hub::record_project(state, jage::hub::ProjectEntry{project, "Game", {}, {}, 0}));
    const jage::build::SigningKey a = hubtest::test_key('1');
    hubtest::Env env;
    env.set("JAGE_HUB_TEST_KEYS", a.public_hex());
    env.set("JAGE_EXPORT_HOME", home);
    env.set("JAGE_HUB_STATE", state);
    const std::string archive = tmp.child("hub.jageexport");
    JAGE_CHECK(hubtest::write_release(archive, hubtest::release_of("1.0.0", "aaaaaaaaaaaa", std::string(jage::core::build_platform())), a));
    jage::hub::Installed x;
    std::string error;
    JAGE_CHECK(jage::hub::install_archive(home, archive, [](std::string_view, std::uint64_t& n) { n = std::uint64_t{1} << 40; return true; }, x, error));
    HubApp::Options o = options(state, false, home);
    std::vector<std::string> launched;
    o.launch = [&launched](std::string_view program, std::span<const std::string_view>) { launched.emplace_back(program); return std::uint32_t{4242}; };
    HubApp app(o);
    JAGE_CHECK(app.init(error));
    app.show_page("about");
    // the first box names the Hub's versions and its state; Cancel leaves everything
    // an editor started from the home's engines runs: nothing is asked and nothing goes
    JAGE_CHECK(jage::hub::record_editor(state, jage::hub::EditorRecord{"aaaaaaaaaaaa", project, p::current_process_id(), {}}));
    click(app, "about-uninstall");
    JAGE_CHECK(!shown(app, "box-scrim") && text_of(app, "about-uninstall-line").starts_with("JAGE Hub is not uninstalled while the editor of"));
    JAGE_CHECK(p::remove_file(p::join(state, "editors.json")));
    click(app, "about-uninstall");
    JAGE_CHECK(shown(app, "box-scrim") && text_of(app, "box-text").starts_with("Uninstall JAGE Hub?") && text_of(app, "box-line-0").find("1.0.0") != std::string::npos);
    click(app, "box-cancel");
    JAGE_CHECK(!shown(app, "box-scrim") && p::exists(p::join(home, "hub/1.0.0")));
    // the second box: Cancel removes nothing
    click(app, "about-uninstall");
    click(app, "box-ok");
    JAGE_CHECK(shown(app, "box-other") && text_of(app, "box-other") == "Keep them" && text_of(app, "box-cancel") == "Cancel");
    click(app, "box-cancel");
    JAGE_CHECK(!shown(app, "box-scrim") && !app.uninstalled() && p::exists(p::join(home, "hub/1.0.0")));
    // a second start's request with --uninstall asks in this window (the Windows uninstall entry while the Hub runs)
    std::string written;
    JAGE_CHECK(jage::hub::write_request(state, jage::hub::OpenRequest{{}, 0, {}, {}, true, false}, written, error));
    app.poll_requests();
    JAGE_CHECK(shown(app, "box-scrim") && text_of(app, "box-text").starts_with("Uninstall JAGE Hub?"));
    click(app, "box-cancel");
    // the second box asks for the engines; Keep them removes the Hub alone
    click(app, "about-uninstall");
    click(app, "box-ok");
    JAGE_CHECK(shown(app, "box-scrim") && text_of(app, "box-text").starts_with("Remove the engines too?"));
    click(app, "box-other");
#if defined(_WIN32)
    // Windows: a copy of the console program removes it all once this window ended
    JAGE_CHECK(launched.size() == 1 && launched[0].ends_with("jage-hub.exe") && app.uninstalled() && !app.frame(0.016f));
    // the copy that removes its own folder never started here
    JAGE_CHECK(launched.size() == 1 && p::remove_directory(p::parent_path(launched[0])));
#else
    JAGE_CHECK(settle(app) && app.uninstalled() && text_of(app, "box-text").starts_with("JAGE Hub is uninstalled."));
    JAGE_CHECK(!p::exists(p::join(home, "hub")) && !p::exists(p::join(state, "projects.json")) && p::exists(p::join(home, "tools/android")) && p::exists(p::join(project, "project.json")));
    // the window ends however the box is closed, and no page writes the state folder again
    app.show_page("engines");
    JAGE_CHECK(app.page() == "about" && !p::exists(p::join(state, "settings.json")));
    key(app, p::Key::Escape);
    JAGE_CHECK(!app.frame(0.016f));
#endif
}

// Bug: an operation counted as ended with its result, while its group took no other until its process ended, so a click in between was refused.
JAGE_TEST(window, an_operation_runs_until_its_process_ended_so_the_next_of_its_group_starts) {
    const jage::test::TempDir tmp("hub-window-late-exit");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), steps = tmp.child("steps");
    std::string error;
    hubtest::Standin hub;
    JAGE_CHECK(p::create_directories(work) && p::create_directories(steps) && p::create_directories(tmp.child("feed")));
    JAGE_CHECK(hubtest::add_run(steps, "engine-list", {"engine", "list", "--feeds", "--progress"}, "{\"ok\": true, \"result\": {\"engines\": [], \"feeds\": []}, \"seconds\": 0}\n", 0, "hang_after_ms", 1000));
    JAGE_CHECK(jage::build::add_feed_source(home, jage::build::FeedSource{"local", tmp.child("feed"), {}, {}}, error) && hubtest::make_standin(tmp.child("hub"), steps, work, hub));
    HubApp::Options o = options(state, false, home);
    o.hub_program = hub.program;
    HubApp app(o);
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("engines");
    for (std::size_t n = 1; n <= 2; ++n) {
        JAGE_CHECK(calm(app));
        click(app, "engines-check");
        JAGE_CHECK(settle(app));
        if (hubtest::calls(hub).size() != n) std::printf("    engines: '%s'\n", text_of(app, "engines-status").c_str());
        JAGE_CHECK(hubtest::calls(hub).size() == n);
    }
}

// Bug: a Cancel between the install's result and the end of its process was taken, and the project opened all the same.
JAGE_TEST(window, a_cancel_after_the_installs_result_keeps_the_engine_and_opens_no_project) {
    const jage::test::TempDir tmp("hub-window-late-cancel");
    const ScopedEnv person("JAGE_BATCH", "");
    JAGE_CHECK(p::create_directories(tmp.child("w")) && p::create_directories(tmp.child("steps")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), created = p::join(work, "Created"), steps = tmp.child("steps");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    hubtest::Standin a, c, hub;
    std::string archive, error;
    JAGE_CHECK(p::create_directories(created) && p::write_text(p::join(created, "project.json"), "{}\n"));
    JAGE_CHECK(hubtest::add_run(steps, "engine-install", {"engine", "install", "--commit", "cccccccccccc", "--feed", "local", "--progress"}, "{\"progress\": {\"step\": \"register\", \"done\": 0, \"total\": 0}}\n{\"ok\": true, \"result\": {}, \"seconds\": 0}\n", 0,
                                "hang_after_ms", 30000));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, tmp.child("scratch"), true, a) ||
        !hubtest::pack_standin(home, "cccccccccccc", recording, work, tmp.child("scratch"), tmp.child("feed"), c, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", tmp.child("feed"), {}, {}}, error) || !hubtest::make_standin(tmp.child("hub"), steps, work, hub)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{created, "Created", {}, "cccccccccccc", 0}));
    HubApp::Options o = options(state, false, home);
    o.hub_program = hub.program;
    HubApp app(o);
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(900, 600);
    app.show_page("projects");
    JAGE_CHECK(app.frame(0.016f));
    click(app, "project-0");
    JAGE_CHECK(settle(app) && shown(app, "dialog-install"));
    click(app, "dialog-install");
    // the step and the result are one write, so the result is out as soon as the step shows; whether the stage says so before the process ended is the engine library's rule
    const auto result_out = [&] {
        const auto all = app.operations().list();
        return !all.empty() && all.back().step == "register";
    };
    JAGE_CHECK(frames_until(app, result_out) && app.operation_running() && shown(app, "status-cancel-0"));
    click(app, "status-cancel-0");
    JAGE_CHECK(settle(app) && !app.operation_running() && !shown(app, "dialog-scrim"));
    JAGE_CHECK(text_of(app, "projects-line") == "Engine cccccccccccc is installed; the project was not opened, since you cancelled." && editor_starts(a) == 0 && editor_starts(c) == 0);
}

JAGE_TEST(window, a_hub_of_a_higher_sequence_reads_ready_and_about_keeps_the_channel_and_the_way_back) {
    const jage::test::TempDir tmp("hub-window-update");
    const std::string state = tmp.child("state"), home = tmp.child("home"), feed = tmp.child("feed");
    JAGE_CHECK(p::create_directories(state) && p::create_directories(home) && p::create_directories(p::join(feed, "hub")));
    const jage::build::SigningKey a = hubtest::test_key('1');
    hubtest::Env env;
    env.set("JAGE_HUB_TEST_KEYS", a.public_hex());
    env.set("JAGE_HUB_TEST_SELF_UPDATE", "1");
    env.set("JAGE_EXPORT_HOME", home);
    env.set("JAGE_HUB_STATE", state);
    std::string error;
    jage::build::HubListingEntry e;
    JAGE_CHECK(jage::build::add_feed_source(home, jage::build::FeedSource{"main", feed, {}, {}}, error));
    JAGE_CHECK(hubtest::add_release(feed, hubtest::release_of("99.0.0", "abcdefabcdef", std::string(jage::core::build_platform())), a, 1, false, e));
    JAGE_CHECK(hubtest::write_listing(feed, {e}, 1, hubtest::unix_now() + 3600, {a}));
    HubApp::Options o = options(state, false, home);
    o.identity.build_folder = false;
    HubApp app(o);
    JAGE_CHECK(app.init(error));
    app.set_size(1100, 900);
    JAGE_CHECK(!shown(app, "status-update"));
    // the check runs as the operation of the group hub; its download is verified and installed beside, then the bar offers the restart
    app.check_hub_update();
    JAGE_CHECK(settle(app));
    JAGE_CHECK(app.hub_ready() == "99.0.0" && shown(app, "status-update") && text_of(app, "status-update-text") == "JAGE Hub 99.0.0 is ready" && shown(app, "status-update-restart"));
    JAGE_CHECK(p::is_directory(p::join(p::join(home, "hub"), "99.0.0")));
    // About: the channel button writes the setting; the installed version can be made current by hand
    app.show_page("about");
    JAGE_CHECK(shown(app, "about-updates") && text_of(app, "about-channel").starts_with("Update channel: stable"));
    click(app, "about-channel-change");
    JAGE_CHECK(jage::hub::read_settings(state).find("channel") != nullptr && jage::hub::read_settings(state).find("channel")->as_string() == "nightly");
    JAGE_CHECK(text_of(app, "about-channel").starts_with("Update channel: nightly") && text_of(app, "about-version-text-0").starts_with("JAGE Hub 99.0.0"));
    click(app, "about-version-use-0");
    JAGE_CHECK(settle(app));
    if (text_of(app, "about-update") != "JAGE Hub 99.0.0 is current from the next start.") std::printf("    about: '%s'\n", text_of(app, "about-update").c_str());
    JAGE_CHECK(text_of(app, "about-update") == "JAGE Hub 99.0.0 is current from the next start." && !shown(app, "status-update"));
    // the next check offers it again; Restart to update ends the window, whose process then applies the version
    app.check_hub_update();
    JAGE_CHECK(settle(app));
    JAGE_CHECK(shown(app, "status-update-restart"));
    click(app, "status-update-restart");
    JAGE_CHECK(app.restart_requested() && !app.frame(0.016f));
}


// A Hub no publisher signed: its pages name the download page, and nothing says that no newer Hub is offered.
JAGE_TEST(window, a_hub_without_a_publishers_signature_sends_the_person_to_the_download_page_for_a_new_version) {
    const jage::test::TempDir tmp("hub-window-setup-updates");
    const std::string state = tmp.child("state"), page(jage::hub::hub_download_page());
    HubApp::Options o = options(state);
    o.identity.build_folder = false;
    o.identity.setup_updates = true;
    std::string error;
    HubApp app(o);
    JAGE_CHECK(app.init(error) && page.starts_with("https://"));
    app.set_size(1100, 900);
    app.show_page("about");
    JAGE_CHECK(shown(app, "about-updates") && text_of(app, "about-channel") == jage::hub::kSetupUpdates && !shown(app, "about-channel-change"));
    app.check_hub_update();
    JAGE_CHECK(settle(app) && text_of(app, "about-update") == "No newer JAGE Hub is offered." && !shown(app, "status-update"));
    click(app, "about-download");
    JAGE_CHECK(app.opened_address() == page);
    o.way = jage::hub::StartWay::Install;
    HubApp first(o);
    JAGE_CHECK(first.init(error) && text_of(first, "install-updates") == jage::hub::kSetupUpdates && text_of(first, "install-sub").find("updates itself") == std::string::npos);
    (void)first.frame(0.016f);
    click(first, "install-download");
    JAGE_CHECK(first.opened_address() == page);
    // every other Hub keeps its channel and its own update
    o.identity.setup_updates = false;
    HubApp other(o);
    JAGE_CHECK(other.init(error) && text_of(other, "install-sub").ends_with("updates itself.") && !shown(other, "install-updates") && !shown(other, "install-updates-row"));
}

JAGE_TEST(window, a_hub_without_a_publishers_signature_says_that_a_newer_version_is_there_and_takes_nothing_of_it) {
    const jage::test::TempDir tmp("hub-window-setup-newer");
    const std::string state = tmp.child("state"), home = tmp.child("home"), feed = tmp.child("feed");
    JAGE_CHECK(p::create_directories(state) && p::create_directories(home) && p::create_directories(p::join(feed, "hub")));
    const jage::build::SigningKey a = hubtest::test_key('1');
    hubtest::Env env;
    env.set("JAGE_HUB_TEST_KEYS", a.public_hex());
    env.set("JAGE_EXPORT_HOME", home);
    env.set("JAGE_HUB_STATE", state);
    std::string error;
    jage::build::HubListingEntry e;
    JAGE_CHECK(jage::build::add_feed_source(home, jage::build::FeedSource{"main", feed, {}, {}}, error));
    JAGE_CHECK(hubtest::add_release(feed, hubtest::release_of("99.0.0", "abcdefabcdef", std::string(jage::core::build_platform())), a, 1, false, e));
    JAGE_CHECK(hubtest::write_listing(feed, {e}, 1, hubtest::unix_now() + 3600, {a}));
    HubApp::Options o = options(state, false, home);
    o.identity.build_folder = false;
    o.identity.setup_updates = true;
    HubApp app(o);
    JAGE_CHECK(app.init(error));
    app.set_size(1100, 900);
    app.check_hub_update();
    JAGE_CHECK(settle(app));
    if (app.hub_newer().empty()) std::printf("    about: '%s'\n", text_of(app, "about-update").c_str());
    JAGE_CHECK(app.hub_newer() == "99.0.0" && shown(app, "status-update") && text_of(app, "status-update-text") == "JAGE Hub 99.0.0 is there");
    JAGE_CHECK(shown(app, "status-update-download") && !shown(app, "status-update-restart") && app.opened_address().empty());
    click(app, "status-update-download");
    JAGE_CHECK(app.opened_address() == jage::hub::hub_download_page() && !app.restart_requested());
    app.show_page("about");
    JAGE_CHECK(text_of(app, "about-update") == "JAGE Hub 99.0.0 is there: its setup program is on the download page.");
    // nothing was downloaded, installed or made ready
    jage::core::json::Value hub_state;
    JAGE_CHECK(app.hub_ready().empty() && !p::exists(p::join(p::join(home, "hub"), "99.0.0")) && !p::exists(p::join(home, "downloads")));
    JAGE_CHECK(jage::hub::read_update_state(home, hub_state, error) && (hub_state.find("ready") == nullptr || hub_state.find("ready")->type() == jage::core::json::Type::Null));
}

JAGE_TEST(window, new_project_suggests_a_name_the_engine_takes_and_says_which_names_work_before_one_is_typed) {
    const jage::test::TempDir tmp("hub-window-new-name");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string home = tmp.child("home"), work = p::resolved_path(tmp.child("w"));
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded(hubtest::recorded_numbers().back()), work, tmp.child("scratch"), true, a)) { JAGE_CHECK(false); return; }
    HubApp app(options(tmp.child("state"), false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 700);
    app.show_page("new-project");
    JAGE_CHECK(calm(app));
    // the suggestion keeps the engine's rule: letters, digits and underscores, a letter first, 64 at most
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const std::string suggested = text_of(app, "new-name-placeholder");
    JAGE_CHECK(shown(app, "new-name-placeholder") && !suggested.empty() && suggested.size() <= 64 && letter(suggested[0]));
    JAGE_CHECK(std::all_of(suggested.begin(), suggested.end(), [&](char c) { return letter(c) || (c >= '0' && c <= '9') || c == '_'; }));
    // no name yet: the page says which names work, not as a fault, and nothing can be created
    const std::string rule = "A project name is up to 64 letters (A to Z), digits and underscores, starts with a letter and has no spaces.";
    JAGE_CHECK(shown(app, "new-check") && text_of(app, "new-check") == rule && !app.document().find("new-check")->has_class("hub-line-error") && !enabled(app, "new-create"));
    // the sentence stands until the engine's answer takes its place, and comes back with an empty field
    type_into(app, "new-location", work + "/Meine Spiele \xC3\x9C");
    click(app, "template-card-2d");
    type_into(app, "new-name", "9Lives");
    JAGE_CHECK(shown(app, "new-check") && text_of(app, "new-check") == rule);
    JAGE_CHECK(checked(app) && text_of(app, "new-check").starts_with("a project name is letters, digits and underscores and starts with a letter") && !enabled(app, "new-create"));
    type_into(app, "new-name", "");
    JAGE_CHECK(text_of(app, "new-check") == rule && !app.document().find("new-check")->has_class("hub-line-error") && !enabled(app, "new-create"));
}

JAGE_TEST(window, new_project_shows_the_gallery_checks_the_name_live_and_creates_into_a_folder_outside_ascii) {
    const jage::test::TempDir tmp("hub-window-new");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string location = work + "/Meine Spiele \xC3\x9C", pocket = location + "/Pocket", broken = tmp.child("broken");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    // beside the engine with the contract: one built before it, and one that does not start (exit 2 on contract, exit 1 on version)
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded("before"), broken) && hubtest::rewrite_stdout(broken, "version", "", 1));
    hubtest::Standin a, d, e;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, scratch, false, d) ||
        !hubtest::install_standin(home, "eeeeeeeeeeee", broken, work, scratch, false, e) || !place_pictures(a)) {
        JAGE_CHECK(false);
        return;
    }
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 700);
    click(app, "rail-new-project");
    JAGE_CHECK(app.page() == "new-project" && calm(app) && frames_until(app, [&] { return app.thumbnails().size() == 5; }));
    // the choice holds the engine with the contract; the two others are named with why New project does not use them
    JAGE_CHECK(app.new_project().offered.size() == 1 && shown_choice(app, "new-engine") == "0.1.0-dev \xC2\xB7 aaaaaaa");
    JAGE_CHECK(row_with(app, "new-left-out-", "Engine 0.1.0-dev dddddddddddd: built before JAGE Hub, New project " + jage::hub::needs_engine("contract") + ".") >= 0);
    JAGE_CHECK(row_with(app, "new-left-out-", "Engine 0.1.0-dev eeeeeeeeeeee: does not start on this system") >= 0);
    // the gallery: each card with its picture at the card's size in pixels
    const ui::Element* thumb = app.document().find("template-thumb-2d");
    JAGE_CHECK(thumb != nullptr && thumb->type() == "Image" && app.thumbnails().has(thumb->attribute("src")));
    if (thumb != nullptr) {
        const float scale = app.main_window().dpi;
        const std::string size = std::to_string(std::lround(thumb->box().world.width * scale)) + "x" + std::to_string(std::lround(thumb->box().world.height * scale)) + ":";
        JAGE_CHECK(std::string(thumb->attribute("src")).starts_with(size));
    }
    JAGE_CHECK(app.document().find("template-card-game") != nullptr && app.document().find("template-thumb-empty")->has_class("hub-template-nothumb"));
    // a click on the 2d card; Browse takes the location from the folder dialog
    click(app, "template-card-2d");
    JAGE_CHECK(app.document().find("template-card-2d")->has_class("selected") && !app.document().find("template-card-game")->has_class("selected"));
    p::clear_dialog_answers();
    p::DialogAnswer answer;
    answer.paths = {location};
    p::queue_dialog_answer(answer);
    click(app, "new-browse");
    JAGE_CHECK(p::last_dialog().kind == "folder" && text_of(app, "new-location") == location);
    // a name the engine refuses shows the engine's sentence and Create stays off
    type_keys(app, "new-name", "9Lives");
    JAGE_CHECK(!enabled(app, "new-create") && checked(app));
    JAGE_CHECK(text_of(app, "new-check").starts_with("a project name is letters, digits and underscores") && app.document().find("new-check")->has_class("hub-line-error"));
    JAGE_CHECK(!enabled(app, "new-create"));
    // the name that passes: the last answer stays dimmed and Create off until the answer of what the fields hold now is in
    type_keys(app, "new-name", "Pocket");
    JAGE_CHECK(!enabled(app, "new-create") && app.document().find("new-check")->has_class("stale"));
    JAGE_CHECK(checked(app) && enabled(app, "new-create") && !app.document().find("new-check")->has_class("stale"));
    JAGE_CHECK(text_of(app, "new-check") == "The engine starts the project there." && text_of(app, "new-target").find("Creates " + pocket + " and opens") != std::string::npos);
    JAGE_CHECK(check_calls(a) == 2);
    // Create: the engine's jage new, the entry, the editor with the template and the click's time; the window shows the new row
    click(app, "new-create");
    JAGE_CHECK(settle(app) && wait_editor(a, 1));
    const std::vector<std::vector<std::string>> calls = hubtest::calls(a);
    JAGE_CHECK(std::find(calls.begin(), calls.end(), (std::vector<std::string>{"new", "Pocket", "--folder", pocket, "--template", "2d"})) != calls.end());
    const std::vector<std::string> editor = calls.back();
    JAGE_CHECK(editor.size() == 6 && editor[0] == "editor" && editor[1] == p::resolved_path(pocket) && editor[2] == "--created-from" && editor[3] == "2d" && editor[4] == "--started-at");
    if (editor.size() == 6) JAGE_CHECK(editor[5] == std::to_string(app.new_project().started_at_ms) && app.new_project().started_at_ms > 0);
    JAGE_CHECK(app.page() == "projects" && app.selected_project() == p::resolved_path(pocket) && app.projects().size() == 1 && app.projects()[0].name == "Pocket");
    JAGE_CHECK(text_of(app, "projects-line").starts_with("Created Pocket from the template ") && p::exists(p::join(pocket, "project.json")));
    JAGE_CHECK(app.running_editor(p::resolved_path(pocket)) != 0 || editor_ended(app, p::resolved_path(pocket)));
    const jage::core::json::Value settings = jage::hub::read_settings(state);
    JAGE_CHECK(settings.find("new_location") != nullptr && settings.find("new_location")->as_string() == location);
    // back on the page the same name is a project already: the engine's sentence, Create off
    click(app, "rail-new-project");
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "new-check").starts_with("a project exists in "); }) && !enabled(app, "new-create"));
    JAGE_CHECK(settle(app));
}

JAGE_TEST(window, the_live_check_waits_300_ms_keeps_one_run_in_flight_says_checking_at_2_s_and_names_its_limit) {
    const jage::test::TempDir tmp("hub-window-new-check");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string location = work + "/Meine Spiele \xC3\x9C", copy = tmp.child("recording");
    // every check of Pocket answers after the page's limit of 5 s
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), copy));
    for (int skip : {0, 1}) JAGE_CHECK(hubtest::set_run_member(copy, "new.check", static_cast<std::size_t>(page_run(copy, "new.check", "Pocket", skip)), "hang_ms", jage::core::json::Value(std::int64_t{20000})));
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, scratch, true, a)) { JAGE_CHECK(false); return; }
    // a name the engine takes wherever it is asked
    JAGE_CHECK(hubtest::add_run(copy, "new.check.other", {"new", "--folder", "{work}/Meine Spiele \xC3\x9C/Other", "--template", "2d", "--check", "--", "Other"},
                                "{\"ok\": true, \"error\": \"\", \"conflicts\": []}\n", 0));
    // the page's clock is the test's: a frame carries no time of its own
    auto clock = std::make_shared<std::int64_t>(std::int64_t{1'000'000'000'000});
    const auto later = [clock](std::int64_t ms) { *clock += ms * 1'000'000; };
    HubApp::Options o = options(state, false, home);
    o.limits.query_ms = 5000;
    o.now_ns = [clock] { return *clock; };
    HubApp app(o);
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 700);
    app.show_page("new-project");
    JAGE_CHECK(calm(app));
    click(app, "template-card-2d");
    type_into(app, "new-location", location);
    // an answer of what the fields hold again is no answer while their check is due: Create waits for it
    type_into(app, "new-name", "Other");
    later(300);
    JAGE_CHECK(checked(app) && enabled(app, "new-create"));
    type_into(app, "new-location", location + "/x");
    type_into(app, "new-location", location);
    JAGE_CHECK(!enabled(app, "new-create"));
    later(300);
    JAGE_CHECK(checked(app) && enabled(app, "new-create"));
    // 300 ms after the last change: a change at 0, nothing at 299; a change at 299, nothing at 598 and the window asleep for the 1 ms left; the run at 599
    const std::uint64_t started = app.new_project().checks_started;
    const std::size_t calls_before = check_calls(a);
    type_into(app, "new-name", "Pocke");
    later(299);
    (void)app.frame(0.016f);
    JAGE_CHECK(app.new_project().checks_started == started && !enabled(app, "new-create"));
    type_into(app, "new-name", "Pocket");
    later(299);
    (void)app.frame(0.016f);
    JAGE_CHECK(app.new_project().checks_started == started && !app.new_project().checking);
    // Create's fade to its disabled colour runs on frame time, which the clock above does not move
    for (int i = 0; i < 20 && (app.document().has_active_transitions() || app.host().painted()); ++i) (void)app.frame(0.016f);
    const double wait = app.idle_wait();
    if (wait <= 0.0009 || wait >= 0.0011) std::printf("    the window waits %f s\n", wait);
    JAGE_CHECK(wait > 0.0009 && wait < 0.0011);
    later(1);
    (void)app.frame(0.016f);
    JAGE_CHECK(app.new_project().checks_started == started + 1 && app.new_project().checking && !enabled(app, "new-create"));
    // in flight: "checking" hidden at 1999 ms of the run, shown at 2000
    later(1999);
    (void)app.frame(0.016f);
    JAGE_CHECK(!shown(app, "new-checking") && app.new_project().checking);
    later(1);
    (void)app.frame(0.016f);
    JAGE_CHECK(shown(app, "new-checking") && app.new_project().checking);
    // a change while one runs starts no second run, however long it runs; it runs when the first ended
    type_into(app, "new-name", "9Lives");
    for (int i = 0; i < 10; ++i) {
        later(1000);
        (void)app.frame(0.016f);
    }
    JAGE_CHECK(app.new_project().checks_started == started + 1 && !enabled(app, "new-create"));
    // the engine's own line of that one run, once its process wrote it
    JAGE_CHECK(frames_until(app, [&] { return check_calls(a) >= calls_before + 1; }) && check_calls(a) == calls_before + 1 && app.new_project().checks_started == started + 1);
    JAGE_CHECK(checked(app) && app.new_project().checks_started == started + 2 && text_of(app, "new-check").starts_with("a project name is letters"));
    JAGE_CHECK(!shown(app, "new-checking"));
    // a check ended by leaving the page leaves the answer of another name: Create stays off on the way back and while the page reads again
    type_into(app, "new-name", "Other");
    later(300);
    JAGE_CHECK(checked(app) && enabled(app, "new-create"));
    // the answer of exactly what the fields hold is no answer while the page reads its engines again: Create waits for the read and the check
    app.show_page("projects");
    app.show_page("new-project");
    (void)app.frame(0.016f);
    JAGE_CHECK(app.new_project().reading && app.new_project().has_answer && !app.new_project().check_due && !enabled(app, "new-create"));
    JAGE_CHECK(frames_until(app, [&] { return !app.new_project().reading; }) && checked(app) && enabled(app, "new-create"));
    type_into(app, "new-name", "Pocket");
    later(300);
    JAGE_CHECK(frames_until(app, [&] { return app.new_project().checking; }));
    app.show_page("projects");
    JAGE_CHECK(frames_until(app, [&] { return !app.new_project().checking; }) && app.new_project().has_answer && !app.new_project().check_due);
    app.show_page("new-project");
    JAGE_CHECK(!enabled(app, "new-create"));
    (void)app.frame(0.016f);
    JAGE_CHECK(app.new_project().reading && !enabled(app, "new-create"));
    // once the templates are in, Pocket is asked again: its run reaches the limit, whose sentence shows, and Create stays off
    JAGE_CHECK(frames_until(app, [&] { return text_of(app, "new-check") == "engine 0.1.0-dev gave no answer to new.check within 5 s"; }) && !enabled(app, "new-create"));
    JAGE_CHECK(app.new_project().checks_started == started + 6);
    // a quit while a check runs ends it and does not ask
    type_into(app, "new-location", location + "/");
    later(300);
    JAGE_CHECK(frames_until(app, [&] { return app.new_project().checking; }));
    app.request_quit();
    JAGE_CHECK(!app.quit_asked() && !app.frame(0.016f));
}

JAGE_TEST(window, create_is_never_ended_in_the_middle_a_quit_waits_for_it_with_the_window_hidden) {
    const jage::test::TempDir tmp("hub-window-new-quit");
    // a person's quit asks first; a scripted run (JAGE_BATCH) ends its operations without asking
    const ScopedEnv person("JAGE_BATCH", "");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string location = work + "/Meine Spiele \xC3\x9C", pocket = location + "/Pocket", copy = tmp.child("recording");
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), copy));
    JAGE_CHECK(hubtest::set_run_member(copy, "new", static_cast<std::size_t>(page_run(copy, "new", "Pocket")), "hang_ms", jage::core::json::Value(std::int64_t{3000})));
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, scratch, true, a)) { JAGE_CHECK(false); return; }
    {
        HubApp app(options(state, false, home));
        std::string error;
        if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
        app.set_size(1100, 700);
        app.show_page("new-project");
        JAGE_CHECK(calm(app));
        click(app, "template-card-2d");
        type_into(app, "new-location", location);
        type_into(app, "new-name", "Pocket");
        JAGE_CHECK(checked(app) && enabled(app, "new-create"));
        click(app, "new-create");
        JAGE_CHECK(app.operation_running() && !enabled(app, "new-create") && !enabled(app, "new-name") && !enabled(app, "new-engine"));
        app.request_quit();
        JAGE_CHECK(app.quit_asked() && shown(app, "quit-scrim") && text_of(app, "quit-cancel") == "Quit when it has ended");
        JAGE_CHECK(text_of(app, "quit-text").starts_with("Create Pocket is running and is never ended in the middle: the Hub quits when it has ended"));
        click(app, "quit-cancel");
        JAGE_CHECK(!app.frame(0.016f));
    }
    // the window's end waited for the write: the engine's run ended and its project is whole
    JAGE_CHECK(p::exists(p::join(pocket, "project.json")) && jage::hub::read_projects(state).size() == 1);
}

JAGE_TEST(window, new_project_cleans_what_the_engine_names_and_shows_no_picture_from_outside_its_folder) {
    const jage::test::TempDir tmp("hub-window-new-clean");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string copy = tmp.child("recording"), outside = p::join(work, "outside.png");
    JAGE_CHECK(p::write_text(outside, "not a picture"));
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), copy));
    // 70 templates: the hostile one, one made for Android, a broken picture and six of the engine's pictures under their own names, then plain ones
    std::string list = "{\"templates\": [{\"id\": \"game\", \"title\": \"Ga\\u001b[2Jme\\u202e\\u200b\", \"description\": \"two\\nlines\\u2066\", \"order\": 10, \"tags\": [\"3D\"],"
                       " \"platforms\": [], \"thumbnail\": \"{work}/outside.png\", \"builtin\": false},"
                       " {\"id\": \"phone\", \"title\": \"Phone\", \"description\": \"\", \"order\": 30, \"tags\": [], \"platforms\": [\"android\"],"
                       " \"thumbnail\": \"{engine}/share/jage/templates/phone/template.png\", \"builtin\": false},"
                       " {\"id\": \"broken\", \"title\": \"Broken\", \"description\": \"\", \"order\": 40, \"tags\": [], \"platforms\": [],"
                       " \"thumbnail\": \"{engine}/share/jage/templates/broken.png\", \"builtin\": false}";
    const std::string plain = "\"description\": \"\", \"order\": 50, \"tags\": [], \"platforms\": [], \"builtin\": false";
    for (int i = 0; i < 6; ++i)
        list += ", {\"id\": \"pic" + std::to_string(i) + "\", \"title\": \"P\", " + plain + ", \"thumbnail\": \"{engine}/share/jage/templates/pic" + std::to_string(i) + ".png\"}";
    for (int i = 0; i < 61; ++i) list += ", {\"id\": \"t" + std::to_string(i) + "\", \"title\": \"T\", " + plain + ", \"thumbnail\": \"\"}";
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "templates", list + "]}\n", 0));
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, scratch, true, a) || !place_pictures(a)) { JAGE_CHECK(false); return; }
    std::vector<std::uint8_t> png;
    JAGE_CHECK(p::read_file(p::join(HUB_ENGINE_TEMPLATES, "game/template.png"), png) && png.size() > 64);
    JAGE_CHECK(p::create_directories(p::join(a.engine, "share/jage/templates/phone")) && p::write_file(p::join(a.engine, "share/jage/templates/phone/template.png"), png));
    for (int i = 0; i < 6; ++i) JAGE_CHECK(p::write_file(p::join(a.engine, "share/jage/templates/pic" + std::to_string(i) + ".png"), png));
    // a PNG cut in its middle: its header reads, its pixels do not
    JAGE_CHECK(p::write_file(p::join(a.engine, "share/jage/templates/broken.png"), std::vector<std::uint8_t>(png.begin(), png.begin() + static_cast<std::ptrdiff_t>(png.size() / 2))));
    const hubtest::LogCapture log;
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 700);
    app.show_page("new-project");
    // the pictures load two at a time, the rest in turn, until each is shown or failed
    std::size_t most = 0;
    JAGE_CHECK(frames_until(app, [&] {
        most = std::max(most, app.new_project().pictures_loading);
        return app.thumbnails().size() == 9 && app.new_project().pictures_failed.size() == 1 && !app.busy();
    }));
    JAGE_CHECK(most >= 1 && most <= 2 && app.new_project().picture_queue.empty());
    JAGE_CHECK(text_of(app, "template-title-game") == "Ga\xEF\xBF\xBD[2Jme\xEF\xBF\xBD\xEF\xBF\xBD" && text_of(app, "template-text-game") == "two lines\xEF\xBF\xBD");
    JAGE_CHECK(app.document().find("template-thumb-game")->has_class("hub-template-nothumb") && log.holds("lies outside that engine's folder"));
    JAGE_CHECK(app.document().find("template-thumb-phone")->type() == "Image" && app.document().find("template-thumb-pic5")->type() == "Image");
    // the template the Android module is for says so and links to Platforms
    JAGE_CHECK(text_of(app, "template-needs-phone") == "Android tools \xE2\x86\x92" && shown(app, "template-platforms-phone") && app.document().find("template-needs-game") == nullptr);
    // on a screen of twice the scale the pictures are asked again at twice the pixels
    const auto source = [&] { return std::string(app.document().find("template-thumb-phone")->attribute("src")); };
    const std::string before = source();
    const float scale = app.main_window().dpi > 0 ? app.main_window().dpi : 1.0f;
    app.set_dpi(scale * 2);
    JAGE_CHECK(frames_until(app, [&] { return source() != before && app.thumbnails().has(source()); }) && app.new_project().picture_scale == scale * 2);
    // a picture that does not decode shows "No picture"
    JAGE_CHECK(settle(app) && app.document().find("template-thumb-broken")->has_class("hub-template-nothumb") && log.holds("broken.png"));
    // the first 64 templates are shown, a line names the rest
    JAGE_CHECK(app.new_project().templates.size() == 64 && app.document().find("template-card-t54") != nullptr && app.document().find("template-card-t55") == nullptr);
    JAGE_CHECK(text_of(app, "new-line") == "Engine 0.1.0-dev (aaaaaaaaaaaa) names 70 templates: the first 64 are shown." && shown(app, "new-line"));
    // an engine with only the built-in empty project says it has no templates
    JAGE_CHECK(hubtest::rewrite_stdout(copy, "templates", "{\"templates\": [{\"id\": \"empty\", \"title\": \"Empty\", \"description\": \"\", \"order\": 0, \"tags\": [],"
                                                         " \"platforms\": [], \"thumbnail\": \"\", \"builtin\": true}]}\n", 0));
    app.show_page("projects");
    app.show_page("new-project");
    JAGE_CHECK(calm(app) && app.new_project().templates.size() == 1 && app.document().find("template-card-empty") != nullptr);
    JAGE_CHECK(text_of(app, "new-line") == "Engine 0.1.0-dev (aaaaaaaaaaaa): this engine has no templates, only the empty project.");
}

JAGE_TEST(window, new_project_takes_a_location_by_its_full_path_and_asks_no_engine_for_another_form) {
    const jage::test::TempDir tmp("hub-window-new-location");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded(hubtest::recorded_numbers().back()), work, scratch, true, a)) { JAGE_CHECK(false); return; }
    auto clock = std::make_shared<std::int64_t>(std::int64_t{1'000'000'000'000});
    HubApp::Options o = options(state, false, home);
    o.now_ns = [clock] { return *clock; };
    HubApp app(o);
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 700);
    app.show_page("new-project");
    JAGE_CHECK(calm(app));
    type_into(app, "new-name", "Pocket");
    // a relative location, and on Windows one relative to a drive's current folder: the sentence names it, no engine is asked, Create stays off
    const bool windows = p::host_path_form() == p::PathForm::Windows;
    std::vector<std::string> forms = {"Games", "./Games"};
    if (windows) forms.insert(forms.end(), {"C:Games", "\\Games"});
    for (const std::string& form : forms) {
        const std::size_t calls = check_calls(a);
        type_into(app, "new-location", form);
        *clock += 400'000'000;
        (void)app.frame(0.016f);
        (void)app.frame(0.016f);
        const bool refused = text_of(app, "new-check").starts_with(form + " ") && app.document().find("new-check")->has_class("hub-line-error") && text_of(app, "new-target").find("Creates") == std::string::npos;
        if (!refused) std::printf("    %s: %s\n", form.c_str(), text_of(app, "new-check").c_str());
        JAGE_CHECK(refused && check_calls(a) == calls && !app.new_project().checking && !enabled(app, "new-create"));
    }
    // a leading ~ is the person's home, resolved once: the folder the page shows is the one the check would ask
    const std::string person = jage::hub::person_home();
    type_into(app, "new-location", "~/Meine Spiele");
    if (!person.empty()) JAGE_CHECK(text_of(app, "new-target").find("Creates " + p::normalize(p::join(person, "Meine Spiele/Pocket")) + " and opens") != std::string::npos && app.new_project().location_refusal.empty());
    // a full path asks the engine
    const std::size_t calls = check_calls(a);
    type_into(app, "new-location", work + "/Meine Spiele \xC3\x9C");
    *clock += 400'000'000;
    JAGE_CHECK(checked(app) && check_calls(a) == calls + 1 && text_of(app, "new-target").find("Creates " + work + "/Meine Spiele \xC3\x9C/Pocket and opens") != std::string::npos);
}

JAGE_TEST(window, a_create_that_ends_without_the_engines_answer_names_the_folder_and_offers_to_show_it) {
    const jage::test::TempDir tmp("hub-window-new-incomplete");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string location = work + "/Meine Spiele \xC3\x9C", pocket = location + "/Pocket", copy = tmp.child("recording");
    // jage new writes its files and ends with a code outside the contract, as a crash in the middle does
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), copy));
    JAGE_CHECK(hubtest::set_run_member(copy, "new", static_cast<std::size_t>(page_run(copy, "new", "Pocket")), "exit", jage::core::json::Value(std::int64_t{3})));
    hubtest::Standin a;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", copy, work, scratch, true, a)) { JAGE_CHECK(false); return; }
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 700);
    app.show_page("new-project");
    JAGE_CHECK(calm(app) && !shown(app, "new-show"));
    click(app, "template-card-2d");
    type_into(app, "new-location", location);
    type_into(app, "new-name", "Pocket");
    JAGE_CHECK(checked(app) && enabled(app, "new-create"));
    click(app, "new-create");
    JAGE_CHECK(settle(app) && !app.new_project().writing && app.page() == "new-project");
    const std::string line = text_of(app, "new-line");
    JAGE_CHECK(line == "engine 0.1.0-dev ended new with exit code 3. " + jage::hub::incomplete_text(p::normalize(pocket)) + "." && app.document().find("new-line")->has_class("hub-line-error"));
    // what the engine wrote stays and no entry names it; the button shows the folder
    JAGE_CHECK(p::exists(p::join(pocket, "project.json")) && jage::hub::read_projects(state).empty() && shown(app, "new-show"));
#if defined(__APPLE__)
    JAGE_CHECK(text_of(app, "new-show") == "Show in Finder");
#elif defined(_WIN32)
    JAGE_CHECK(text_of(app, "new-show") == "Show in Explorer");
#endif
    click(app, "new-show");
    JAGE_CHECK(app.shown_folder() == p::normalize(pocket));
}

JAGE_TEST(window, new_projects_handshakes_end_when_the_page_is_left_and_at_the_quit) {
    const jage::test::TempDir tmp("hub-window-new-handshake");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back()), silent = tmp.child("silent");
    // beside the current engine one whose contract answers after 120 s
    JAGE_CHECK(hubtest::copy_recording(recording, silent) && hubtest::answer_as(silent, "bbbbbbbbbbbb"));
    JAGE_CHECK(hubtest::set_run_member(silent, "contract", 0, "hang_ms", jage::core::json::Value(std::int64_t{120'000})));
    hubtest::Standin a, b;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", silent, work, scratch, false, b)) {
        JAGE_CHECK(false);
        return;
    }
    std::int64_t quit_ms = 0;
    {
        HubApp app(options(state, false, home));
        std::string error;
        if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
        app.set_size(1100, 700);
        app.show_page("new-project");
        // the silent engine delays no other: the gallery is read while its handshake runs
        JAGE_CHECK(frames_until(app, [&] { return app.new_project().read_done && !app.new_project().templates.empty(); }) && app.busy());
        JAGE_CHECK(app.new_project().offered.size() == 1);
        // leaving the page ends its handshake: the window has no work left
        app.show_page("projects");
        JAGE_CHECK(settle(app));
        // shown again it is asked again, and the quit ends that run too
        app.show_page("new-project");
        JAGE_CHECK(frames_until(app, [&] { return app.new_project().read_done; }) && app.busy());
        app.request_quit();
        JAGE_CHECK(!app.quit_asked() && !app.frame(0.016f));
        const std::int64_t at = p::monotonic_ns();
        quit_ms = at;
    }
    quit_ms = (p::monotonic_ns() - quit_ms) / 1'000'000;
    JAGE_CHECK(jage::test::hang_guard("the quit with a handshake running", static_cast<double>(quit_ms), 20'000.0, "ms"));
}

JAGE_TEST(window, new_project_follows_an_engine_made_current_while_it_is_shown) {
    const jage::test::TempDir tmp("hub-window-new-follow");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back()), as_b = tmp.child("recording-b"), slow = tmp.child("recording-c");
    const ScopedEnv export_home("JAGE_EXPORT_HOME", home), hub_state("JAGE_HUB_STATE", state), person("JAGE_BATCH", "");
    // c's start check takes 3 s, so Use, which reads every engine's row, ends while the New project page is shown
    JAGE_CHECK(hubtest::copy_recording(recording, as_b) && hubtest::answer_as(as_b, "bbbbbbbbbbbb"));
    JAGE_CHECK(hubtest::copy_recording(recording, slow) && hubtest::rewrite_stdout(slow, "contract", "", 1));
    JAGE_CHECK(hubtest::set_run_member(slow, "contract", 0, "hang_ms", jage::core::json::Value(std::int64_t{3000})));
    hubtest::Standin a, b, c;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", as_b, work, scratch, false, b) ||
        !hubtest::install_standin(home, "cccccccccccc", slow, work, scratch, false, c)) {
        JAGE_CHECK(false);
        return;
    }
    HubApp app(options(state, false, home));
    std::string error;
    if (!app.init(error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
    app.set_size(1100, 700);
    app.show_page("engines");
    JAGE_CHECK(calm(app));
    const int row_b = row_with(app, "engine-commit-", "bbbbbbbbbbbb");
    JAGE_CHECK(row_b >= 0);
    click(app, "engine-use-" + std::to_string(row_b));
    JAGE_CHECK(app.operation_running());
    click(app, "rail-new-project");
    JAGE_CHECK(frames_until(app, [&] { return app.new_project().read_done; }));
    // the page read the engines before Use switched them, as it does unless the machine starts the console program within a frame
    const bool before = shown_choice(app, "new-engine") == "0.1.0-dev \xC2\xB7 aaaaaaa" && app.operation_running();
    if (!before) std::printf("    Use ended before the page read its engines: the case shows nothing on this run\n");
    // Use ends while the page is shown: the page reads its engines again and offers b as the current one
    JAGE_CHECK(frames_until(app, [&] { return !app.operation_running() && app.new_project().read_done && shown_choice(app, "new-engine") == "0.1.0-dev \xC2\xB7 bbbbbbb"; }));
    JAGE_CHECK(app.new_project().engine == "bbbbbbbbbbbb" && app.page() == "new-project");
    JAGE_CHECK(calm(app));
}

JAGE_TEST(window, a_picture_is_kept_at_the_cards_pixels_from_the_middle_of_its_source) {
    // four by two to two by two: the middle two columns, one source pixel each
    const std::vector<std::uint8_t> src = {1, 0, 0, 255, 2, 0, 0, 255, 3, 0, 0, 255, 4, 0, 0, 255, 5, 0, 0, 255, 6, 0, 0, 255, 7, 0, 0, 255, 8, 0, 0, 255};
    jage::hub::Thumbnail out;
    JAGE_CHECK(jage::hub::scale_thumbnail(4, 2, src, 2, 2, out) && out.width == 2 && out.height == 2);
    JAGE_CHECK(out.rgba.size() == 16 && out.rgba[0] == 2 && out.rgba[4] == 3 && out.rgba[8] == 6 && out.rgba[12] == 7);
    // two to one: the mean weighted by alpha, so a clear pixel's colour does not tint
    const std::vector<std::uint8_t> half = {200, 0, 0, 255, 100, 0, 200, 0, 200, 0, 0, 255, 100, 0, 200, 0};
    JAGE_CHECK(jage::hub::scale_thumbnail(2, 2, half, 1, 1, out) && out.rgba == (std::vector<std::uint8_t>{200, 0, 0, 128}));
    JAGE_CHECK(!jage::hub::scale_thumbnail(2, 2, half, 0, 1, out) && !jage::hub::scale_thumbnail(4, 4, half, 2, 2, out));
    // the engine's own picture loads at the asked size; a file that is no PNG is refused
    const jage::test::TempDir tmp("hub-window-picture");
    std::string error;
    JAGE_CHECK(jage::hub::load_thumbnail(p::join(HUB_ENGINE_TEMPLATES, "game/template.png"), 192, 108, out, error) && out.width == 192 && out.rgba.size() == 192u * 108u * 4u);
    JAGE_CHECK(p::write_text(tmp.child("x.png"), "GIF89a not a png") && !jage::hub::load_thumbnail(tmp.child("x.png"), 10, 10, out, error) && error.ends_with("is no PNG file"));
    // the limits: 4096 pixels a side, 16 MiB a file; a PNG cut short does not decode
    jage::assets::Image wide;
    wide.width = 4097;
    wide.height = 1;
    wide.pixels.assign(std::size_t{4097} * 4, 255);
    JAGE_CHECK(p::write_file(tmp.child("wide.png"), jage::assets::encode_png(wide)) && !jage::hub::load_thumbnail(tmp.child("wide.png"), 10, 10, out, error));
    JAGE_CHECK(error.ends_with("is no PNG of at most 4096 pixels a side"));
    wide.width = 4096;
    wide.pixels.resize(std::size_t{4096} * 4);
    JAGE_CHECK(p::write_file(tmp.child("edge.png"), jage::assets::encode_png(wide)) && jage::hub::load_thumbnail(tmp.child("edge.png"), 16, 1, out, error));
    std::vector<std::uint8_t> big = jage::assets::encode_png(wide);
    big.resize((std::size_t{16} << 20) + 1, 0);
    JAGE_CHECK(p::write_file(tmp.child("big.png"), big) && !jage::hub::load_thumbnail(tmp.child("big.png"), 10, 10, out, error) && error.ends_with("(a picture is at most 16 MiB)"));
    big.resize(std::size_t{16} << 20);
    JAGE_CHECK(p::write_file(tmp.child("full.png"), big) && jage::hub::load_thumbnail(tmp.child("full.png"), 16, 1, out, error));
    std::vector<std::uint8_t> cut = jage::assets::encode_png(wide);
    // the signature, the header and the start of the next chunk: the header reads, the pixels are not there
    cut.resize(41);
    JAGE_CHECK(p::write_file(tmp.child("cut.png"), cut) && !jage::hub::load_thumbnail(tmp.child("cut.png"), 10, 10, out, error) && error.starts_with(tmp.child("cut.png")));
}

// Every page in its normal and its empty or warning states as PNG files in JAGE_HUB_PICTURES_OUT, the pictures a change of the look is
// reviewed with (docs/development.md "Page pictures"); without the variable it writes nothing.
JAGE_TEST(window, page_pictures) {
    std::string out;
    if (!p::get_env("JAGE_HUB_PICTURES_OUT", out) || out.empty()) {
        std::printf("    skipped: JAGE_HUB_PICTURES_OUT names no folder\n");
        return;
    }
    if (!jage::test::require_native_backend("the page pictures")) return;
    namespace j = jage::core::json;
    JAGE_CHECK(p::create_directories(out));
    const jage::test::TempDir tmp("hub-page-pictures");
    JAGE_CHECK(p::create_directories(tmp.child("w")));
    const std::string work = p::resolved_path(tmp.child("w")), scratch = tmp.child("scratch");
    // the answers of the newest recording, one per feature, so every window reads the state before any install
    const std::string rec = tmp.child("recording");
    JAGE_CHECK(platforms_recording(hubtest::recorded(hubtest::recorded_numbers().back()), rec));
    for (const char* feature : {"module.list", "export.available", "module.plan", "doctor"}) {
        j::Value doc;
        if (!hubtest::read_json(p::join(rec, std::string(feature) + ".json"), doc) || doc.find("runs") == nullptr || doc.find("runs")->as_array().empty()) continue;
        j::Array first{doc.find("runs")->as_array().front()};
        doc.set("runs", j::Value(std::move(first)));
        JAGE_CHECK(hubtest::write_json(p::join(rec, std::string(feature) + ".json"), doc));
    }
    // Learn reads the answer engine bc8046759 (contract 1.18) gave to `manual list --json`: its six guides and 44 chapters, paths below {engine}
    const std::string learn_rec = tmp.child("recording-learn");
    std::string real_manual;
    j::Value manual_answer;
    j::ParseError manual_error;
    JAGE_CHECK(hubtest::copy_recording(rec, learn_rec) && p::read_text(p::join(HUB_RECORDED, "../manual-bc8046759.json"), real_manual) && j::parse(real_manual, manual_answer, manual_error));
    JAGE_CHECK(manual_answer.find("guides") != nullptr && manual_answer.find("guides")->as_array().size() == 6 && hubtest::rewrite_stdout(learn_rec, "manual", j::write(manual_answer), 0));
    const auto learn_files = [&](const hubtest::Standin& s) {
        const std::string html = p::join(s.engine, "share/jage/docs/manual/html");
        if (!p::create_directories(html) || manual_answer.find("guides") == nullptr) return false;
        for (const j::Value& g : manual_answer.find("guides")->as_array())
            if (!p::write_text(p::join(html, "guide-" + g.find("id")->as_string() + ".html"), "<html></html>\n")) return false;
        return true;
    };
    // fifteen templates, as an engine with a large gallery offers
    const std::string many_rec = tmp.child("recording-many");
    JAGE_CHECK(hubtest::copy_recording(rec, many_rec));
    {
        j::Value doc;
        j::ParseError perr;
        JAGE_CHECK(j::parse(hubtest::run_stdout(many_rec, "templates", 0), doc, perr) && doc.find("templates") != nullptr);
        struct Extra {
            const char* id;
            const char* title;
            const char* text;
            std::vector<std::string> tags;
        };
        const Extra extras[] = {
            {"vr-experience", "VR / XR experience", "Head and hand tracking, teleport movement and grab interactions.", {"3D", "XR", "VR"}},
            {"multiplayer", "Multiplayer starter", "Host and join, replicated players, a lobby and a dedicated server build.", {"3D", "Multiplayer"}},
            {"racing", "Racing game", "A vehicle with suspension, a track spline, lap timing and a chase camera.", {"3D", "C#"}},
            {"puzzle-mobile", "Mobile puzzle", "A touch grid puzzle with levels, saves, haptics and portrait layout.", {"2D", "Mobile"}},
            {"shooter", "First-person shooter", "First-person controller, weapons, hit reactions and a small arena.", {"3D", "C#"}},
            {"top-down", "Top-down adventure", "Eight-way movement, dialogue, an inventory and a tiled world.", {"2D", "C#"}},
            {"ar-mobile", "AR on mobile", "Plane detection, anchors and models placed in the camera view.", {"3D", "AR", "Mobile"}},
            {"card-game", "Card game", "Decks, hands, drag and drop and a turn loop with simple rules.", {"2D", "UI"}},
            {"strategy", "Strategy map", "A camera rig, unit selection, path finding and fog of war.", {"3D", "C#"}},
            {"visual-novel", "Visual novel", "Scenes of text and choices with characters, saves and translations.", {"2D", "UI"}},
            {"arena-online", "Online arena", "Team matches over the network with rounds, scores and spectators.", {"3D", "Multiplayer"}},
        };
        std::int64_t order = 100;
        for (const Extra& e : extras) {
            j::Value t = doc.find("templates")->as_array().front();
            j::Array tags;
            for (const std::string& x : e.tags) tags.emplace_back(x);
            t.set("id", j::Value(e.id));
            t.set("title", j::Value(e.title));
            t.set("description", j::Value(e.text));
            t.set("order", j::Value(order++));
            t.set("tags", j::Value(std::move(tags)));
            t.set("platforms", j::Value(j::Array{}));
            t.set("thumbnail", j::Value(""));
            t.set("folder", j::Value(std::string("{engine}/share/jage/templates/") + e.id));
            doc.find("templates")->as_array().push_back(std::move(t));
        }
        JAGE_CHECK(hubtest::rewrite_stdout(many_rec, "templates", j::write(doc), 0));
    }
    const std::string walk_rec = tmp.child("recording-walk");
    JAGE_CHECK(walk_recording(walk_rec));
    const std::string walk = p::join(work, "Walk"), shared = p::join(work, "Shared");
    for (const std::string& f : {walk, shared}) JAGE_CHECK(p::create_directories(f) && p::write_text(p::join(f, "project.json"), "{}\n"));
    // the homes: one engine with guides, one with fifteen templates, one with the package walk, one without an engine
    std::size_t made = 0;
    const auto home_with = [&](const std::string& recording, bool learn) {
        const std::string home = tmp.child("home-" + std::to_string(made++));
        hubtest::Standin s;
        const bool ok = hubtest::install_standin(home, "29c802591d84", recording, work, scratch, true, s) && place_pictures(s) && place_engine_pictures(s) && (!learn || learn_files(s));
        JAGE_CHECK(ok);
        return home;
    };
    const std::string home = home_with(learn_rec, true), plain = home_with(rec, false), many = home_with(many_rec, false), walk_home = home_with(walk_rec, false);
    const std::string empty_home = tmp.child("home-empty");
    JAGE_CHECK(p::create_directories(empty_home));
    const auto save = [&](HubApp& app, const std::string& name) {
        for (int i = 0; i < 120 && app.idle_wait() <= 0; ++i) (void)app.frame(0.016f);
        for (int i = 0; i < 4; ++i) (void)app.frame(0.016f);
        std::vector<std::uint8_t> pixels;
        std::string error;
        if (!app.screenshot(pixels, error)) { std::printf("    %s\n", error.c_str()); JAGE_CHECK(false); return; }
        jage::assets::Image img;
        img.width = app.main_window().width;
        img.height = app.main_window().height;
        img.pixels = std::move(pixels);
        JAGE_CHECK(p::write_file(p::join(out, name + ".png"), jage::assets::encode_png(img)));
        std::printf("    wrote %s.png\n", name.c_str());
    };
    std::size_t opened = 0;
    const auto open = [&](std::string_view page, const std::string& in_home, const std::string& state = {}) {
        auto app = std::make_unique<HubApp>(options(state.empty() ? tmp.child("state-" + std::to_string(opened++)) : state, false, in_home));
        std::string error;
        if (!app->init(error)) { std::printf("    %s\n", error.c_str()); return std::unique_ptr<HubApp>(); }
        app->set_dpi(2.0f);
        app->set_size(HubApp::kDefaultWidth, HubApp::kDefaultHeight);
        app->show_page(page);
        JAGE_CHECK(calm(*app));
        return app;
    };
    // Projects: empty, then three projects of which one is gone
    if (auto app = open("projects", plain)) save(*app, "projects-empty");
    {
        const std::string state = tmp.child("state-projects");
        JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{walk, "Walk", {}, {}, 0}) && jage::hub::record_project(state, jage::hub::ProjectEntry{shared, "Shared", {}, {}, 0}));
        JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{p::join(work, "Moved away"), "Moved away", {}, {}, 0}));
        if (auto app = open("projects", plain, state)) save(*app, "projects");
    }
    // New project: the gallery, a name typed, fifteen templates, the 2D filter, a search without a match, no engine
    if (auto app = open("new-project", plain)) {
        JAGE_CHECK(frames_until(*app, [&] { return app->thumbnails().size() >= 4; }));
        save(*app, "new-project");
        click(*app, "template-card-2d");
        type_into(*app, "new-location", work + "/Meine Spiele \xC3\x9C");
        type_into(*app, "new-name", "Pocket");
        JAGE_CHECK(checked(*app));
        save(*app, "new-project-named");
    }
    if (auto app = open("new-project", many)) {
        JAGE_CHECK(frames_until(*app, [&] { return app->thumbnails().size() >= 4; }));
        save(*app, "new-project-many");
        click(*app, "new-pill-2d");
        save(*app, "new-project-many-2d");
        type_into(*app, "new-search", "zzz");
        save(*app, "new-project-no-match");
    }
    if (auto app = open("new-project", empty_home)) save(*app, "new-project-no-engine");
    // Engines: none, then the installed engine with a feed
    if (auto app = open("engines", empty_home)) save(*app, "engines-empty");
    // the first start: the card with the newest version, while it installs, after a stop, without an answer, ready
    {
        hubtest::FileServer server;
        hubtest::Standin s;
        std::string archive;
        const std::string site = tmp.child("site"), start_home = tmp.child("home-start"), start_state = tmp.child("state-start"), start_scratch = tmp.child("scratch-start");
        JAGE_CHECK(p::create_directories(start_home) && hubtest::add_ballast(start_scratch, "29c802591d84", 64) && hubtest::pack_standin(start_home, "29c802591d84", rec, work, start_scratch, tmp.child("site-feed"), s, archive, true, "1.0.0") &&
                   hubtest::lay_out_source(tmp.child("site-feed"), site) && server.start());
        server.serve(site);
        const ScopedEnv export_home("JAGE_EXPORT_HOME", start_home), hub_state("JAGE_HUB_STATE", start_state), person("JAGE_BATCH", ""), source("JAGE_HUB_TEST_SOURCE", server.address());
        if (auto app = open("engines", start_home, start_state)) {
            app->check_feeds();
            JAGE_CHECK(calm(*app));
            save(*app, "start-1-install");
            server.pace(10);
            click(*app, "start-go");
            JAGE_CHECK(frames_until(*app, [&] { return app->start().shown.bar > 35; }));
            save(*app, "start-2-installing");
            click(*app, "start-cancel");
            JAGE_CHECK(calm(*app));
            save(*app, "start-3-stopped");
            server.silence();
            click(*app, "start-go");
            JAGE_CHECK(calm(*app));
            save(*app, "start-4-no-answer");
            server.heal();
            click(*app, "start-go");
            JAGE_CHECK(calm(*app) && app->start().ready);
            save(*app, "start-5-ready");
            click(*app, "start-go");
            JAGE_CHECK(calm(*app));
            save(*app, "start-6-new-project");
        }
    }
    {
        std::string error;
        JAGE_CHECK(p::create_directories(tmp.child("nightly")) && jage::build::add_feed_source(plain, jage::build::FeedSource{"nightly", tmp.child("nightly"), {}, {}}, error));
        if (auto app = open("engines", plain)) save(*app, "engines");
    }
    // Platforms: the cards, one card's technical details, no engine
    if (auto app = open("platforms", plain)) {
        JAGE_CHECK(frames_until(*app, [&] {
            return !app->platforms().reading && !app->platforms().doctor_reading;
        }));
        save(*app, "platforms");
        click(*app, "platform-details-0");
        click(*app, "platform-devices-look-0");
        JAGE_CHECK(frames_until(*app, [&] {
            const auto& d = app->platforms().devices;
            return std::any_of(d.begin(), d.end(), [](const auto& x) { return x.listed; });
        }));
        save(*app, "platforms-details");
    }
    if (auto app = open("platforms", empty_home)) save(*app, "platforms-no-engine");
    // Packages: no project, then a project's packages with the missing lock's banner
    if (auto app = open("packages", plain)) save(*app, "packages-no-project");
    {
        const std::string state = tmp.child("state-packages");
        JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{walk, "Walk", {}, {}, 0}));
        if (auto app = open("packages", walk_home, state)) save(*app, "packages");
    }
    // Learn: the engine's guides and their topics, an engine that names no guides, no engine
    if (auto app = open("learn", home)) {
        JAGE_CHECK(frames_until(*app, [&] { return app->manual().ok; }));
        save(*app, "learn");
    }
    if (auto app = open("learn", plain)) {
        JAGE_CHECK(frames_until(*app, [&] { return app->manual().ok; }));
        save(*app, "learn-no-guides");
    }
    if (auto app = open("learn", empty_home)) save(*app, "learn-no-engine");
    if (auto app = open("about", plain)) save(*app, "about");
    // a Hub no publisher signed: About and the install page name the download page
    const std::string archive = tmp.child("hub.jageexport");
    JAGE_CHECK(hubtest::write_release(archive, hubtest::release_of("1.0.0", "aaaaaaaaaaaa", std::string(jage::core::build_platform())), jage::build::hub_development_key()));
    for (const bool install : {false, true}) {
        HubApp::Options o = options(tmp.child(install ? "state-install" : "state-about"), false, empty_home);
        o.identity.build_folder = false;
        o.identity.setup_updates = true;
        if (install) {
            o.way = jage::hub::StartWay::Install;
            o.install = jage::hub::InstallSource{jage::hub::InstallKind::Archive, archive};
        }
        HubApp app(o);
        std::string error;
        JAGE_CHECK(app.init(error));
        app.set_dpi(2.0f);
        app.set_size(HubApp::kDefaultWidth, HubApp::kDefaultHeight);
        if (!install) app.show_page("about");
        save(app, install ? "install-new-setup" : "about-new-setup");
    }
}
